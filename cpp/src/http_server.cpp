#include "dante/http_server.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  pragma comment(lib, "ws2_32.lib")
   using sock_t = SOCKET;
   constexpr sock_t BAD_SOCK = INVALID_SOCKET;
   inline int close_sock(sock_t s) { return closesocket(s); }
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>
   using sock_t = int;
   constexpr sock_t BAD_SOCK = -1;
   inline int close_sock(sock_t s) { return ::close(s); }
#endif

#include "dante/activator_modules.hpp"
#include "dante/json.hpp"
#include "dante/udp_socket.hpp"

namespace dante::http {
namespace {

constexpr size_t MAX_HEADER_BYTES = 64 * 1024;
constexpr size_t MAX_BODY_BYTES = 2 * 1024 * 1024; // 2 MB

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(s[i + 1]);
            int lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (s[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

const char* reason_phrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

std::string mime_type_for_path(const std::filesystem::path& p) {
    std::string ext = to_lower(p.extension().string());
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif") return "image/gif";
    if (ext == ".webp") return "image/webp";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".woff") return "font/woff";
    if (ext == ".woff2") return "font/woff2";
    if (ext == ".ttf") return "font/ttf";
    if (ext == ".wasm") return "application/wasm";
    if (ext == ".txt" || ext == ".md") return "text/plain; charset=utf-8";
    if (ext == ".xml") return "application/xml; charset=utf-8";
    if (ext == ".map") return "application/json; charset=utf-8";
    return "application/octet-stream";
}

bool match_route_pattern(const std::string& pattern, const std::string& path) {
    if (pattern == path) return true;
    // Match exact segment count with ":param" wildcards
    size_t pi = 0, xi = 0;
    while (pi < pattern.size() && xi < path.size()) {
        size_t p_end = pattern.find('/', pi);
        size_t x_end = path.find('/', xi);
        if (p_end == std::string::npos) p_end = pattern.size();
        if (x_end == std::string::npos) x_end = path.size();
        std::string p_seg = pattern.substr(pi, p_end - pi);
        std::string x_seg = path.substr(xi, x_end - xi);
        if (!p_seg.empty() && p_seg[0] == ':') {
            if (x_seg.empty()) return false;
        } else if (p_seg != x_seg) {
            return false;
        }
        pi = (p_end == pattern.size()) ? p_end : p_end + 1;
        xi = (x_end == path.size()) ? x_end : x_end + 1;
        if ((p_end == pattern.size()) != (x_end == path.size())) return false;
    }
    return pi == pattern.size() && xi == path.size();
}

void send_all(sock_t fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = ::send(fd, data + sent, static_cast<int>(len - sent), 0);
#else
        ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

std::string media_type_of(const std::string& content_type) {
    size_t semi = content_type.find(';');
    return to_lower(trim(semi == std::string::npos ? content_type : content_type.substr(0, semi)));
}

bool is_compressible_content_type(const std::string& content_type) {
    const std::string mt = media_type_of(content_type);
    if (mt.rfind("text/", 0) == 0) return true;
    return mt == "application/json" || mt == "application/javascript" || mt == "application/xml" ||
           mt == "application/x-javascript" || mt == "image/svg+xml";
}

// Returns the q-weight of a coding in an Accept-Encoding header, or -1 when not listed.
double coding_quality(const std::string& accept_encoding, const std::string& coding) {
    double explicit_q = -1.0;
    double star_q = -1.0;
    size_t pos = 0;
    while (pos <= accept_encoding.size()) {
        size_t comma = accept_encoding.find(',', pos);
        if (comma == std::string::npos) comma = accept_encoding.size();
        std::string item = accept_encoding.substr(pos, comma - pos);
        pos = comma + 1;
        size_t semi = item.find(';');
        std::string name = to_lower(trim(semi == std::string::npos ? item : item.substr(0, semi)));
        double q = 1.0;
        if (semi != std::string::npos) {
            std::string params = item.substr(semi + 1);
            std::istringstream ps(params);
            std::string param;
            while (std::getline(ps, param, ';')) {
                param = to_lower(trim(param));
                if (param.rfind("q=", 0) == 0) {
                    try {
                        q = std::stod(param.substr(2));
                    } catch (...) {
                        q = 0.0;
                    }
                }
            }
        }
        if (name == coding) explicit_q = q;
        else if (name == "*") star_q = q;
        if (comma == accept_encoding.size()) break;
    }
    if (explicit_q >= 0.0) return explicit_q;
    return star_q;
}

constexpr size_t MIN_COMPRESS_BYTES = 256;

// HTTP content negotiation backed by zlib 1.2.11 (gzip preferred, then deflate).
Response compress_response_for(Response resp, const std::string& accept_encoding) {
    if (resp.body.size() < MIN_COMPRESS_BYTES) return resp;
    if (resp.status == 204 || resp.status == 205 || resp.status == 304) return resp;
    if (!is_compressible_content_type(resp.content_type)) return resp;
    if (resp.headers.count("Content-Encoding") || resp.headers.count("Vary")) return resp;
    const double gzip_q = coding_quality(accept_encoding, "gzip");
    const double deflate_q = coding_quality(accept_encoding, "deflate");
    std::string encoding;
    dante::activator::BinaryResult packed;
    if (gzip_q > 0.0 && gzip_q >= deflate_q) {
        packed = dante::activator::zlib_gzip_compress(std::vector<uint8_t>(resp.body.begin(), resp.body.end()));
        encoding = "gzip";
    } else if (deflate_q > 0.0) {
        packed = dante::activator::zlib_deflate_compress(std::vector<uint8_t>(resp.body.begin(), resp.body.end()));
        encoding = "deflate";
    } else {
        return resp;
    }
    if (!packed.ok || packed.data.empty() || packed.data.size() >= resp.body.size()) return resp;
    resp.body.assign(packed.data.begin(), packed.data.end());
    resp.headers["Content-Encoding"] = encoding;
    resp.headers["Vary"] = "Accept-Encoding";
    return resp;
}

void send_response(sock_t fd, const Response& resp, bool head_only) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << resp.status << " " << reason_phrase(resp.status) << "\r\n";
    oss << "Content-Type: " << resp.content_type << "\r\n";
    oss << "Content-Length: " << resp.body.size() << "\r\n";
    oss << "X-Content-Type-Options: nosniff\r\n";
    oss << "X-Frame-Options: SAMEORIGIN\r\n";
    oss << "Connection: close\r\n";
    for (const auto& [k, v] : resp.headers) {
        oss << k << ": " << v << "\r\n";
    }
    oss << "\r\n";
    std::string head = oss.str();
    send_all(fd, head.data(), head.size());
    if (!head_only && !resp.body.empty()) {
        send_all(fd, resp.body.data(), resp.body.size());
    }
}

void set_socket_rw_timeout(sock_t fd, int timeout_ms) {
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv {};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

} // namespace

std::string Request::query_param(const std::string& key) const {
    if (query.empty()) return {};
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        std::string pair = query.substr(pos, amp - pos);
        size_t eq = pair.find('=');
        std::string k = (eq == std::string::npos) ? pair : pair.substr(0, eq);
        if (url_decode(k) == key) {
            return (eq == std::string::npos) ? "" : url_decode(pair.substr(eq + 1));
        }
        pos = amp + 1;
    }
    return {};
}

Response Response::json(int status_code, const std::string& json_body) {
    Response r;
    r.status = status_code;
    r.content_type = "application/json; charset=utf-8";
    r.body = json_body;
    r.headers["Cache-Control"] = "no-store";
    return r;
}

Response Response::text(int status_code, const std::string& text_body, const std::string& ct) {
    Response r;
    r.status = status_code;
    r.content_type = ct;
    r.body = text_body;
    return r;
}

Response Response::not_found(const std::string& message) {
    json::Value obj = json::Value::object();
    obj["error"] = message;
    return Response::json(404, obj.dump());
}

HttpServer::HttpServer() {
    net::ensure_sockets_initialized();
}

HttpServer::~HttpServer() {
    stop();
}

void HttpServer::route(const std::string& method, const std::string& path, Handler handler) {
    routes_.push_back({method, path, std::move(handler)});
}

void HttpServer::set_static_dir(const std::string& dir) {
    static_dir_ = dir;
}

void HttpServer::enable_websocket(const std::string& path) {
    std::lock_guard<std::mutex> lk(ws_mu_);
    ws_paths_.insert(path);
}

bool HttpServer::send_ws_frame(uintptr_t fd_val, uint8_t opcode, const std::string& payload) {
    sock_t fd = static_cast<sock_t>(fd_val);
    if (fd == BAD_SOCK) return false;

    std::string frame;
    frame.reserve(payload.size() + 10);
    frame.push_back(static_cast<char>(0x80 | (opcode & 0x0F))); // FIN=1

    size_t len = payload.size();
    if (len < 126) {
        frame.push_back(static_cast<char>(len));
    } else if (len <= 0xFFFF) {
        frame.push_back(static_cast<char>(126));
        frame.push_back(static_cast<char>((len >> 8) & 0xFF));
        frame.push_back(static_cast<char>(len & 0xFF));
    } else {
        frame.push_back(static_cast<char>(127));
        uint64_t len64 = static_cast<uint64_t>(len);
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<char>((len64 >> shift) & 0xFF));
        }
    }
    frame.append(payload);

    size_t sent = 0;
    while (sent < frame.size()) {
#ifdef _WIN32
        int n = ::send(fd, frame.data() + sent, static_cast<int>(frame.size() - sent), 0);
#else
        ssize_t n = ::send(fd, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void HttpServer::broadcast_ws(const std::string& path, const std::string& text_payload) {
    std::lock_guard<std::mutex> lk(ws_mu_);
    for (auto it = ws_clients_.begin(); it != ws_clients_.end(); ) {
        if (!path.empty() && it->path != path) {
            ++it;
            continue;
        }
        if (!send_ws_frame(it->fd, 0x1, text_payload)) {
            sock_t fd = static_cast<sock_t>(it->fd);
#ifdef _WIN32
            ::shutdown(fd, SD_BOTH);
#else
            ::shutdown(fd, SHUT_RDWR);
#endif
            it = ws_clients_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t HttpServer::ws_client_count(const std::string& path) const {
    std::lock_guard<std::mutex> lk(ws_mu_);
    if (path.empty()) return ws_clients_.size();
    size_t count = 0;
    for (const auto& c : ws_clients_) {
        if (c.path == path) ++count;
    }
    return count;
}

bool HttpServer::listen(const std::string& host, uint16_t port, std::string* err) {
    if (running_.load()) {
        if (err) *err = "Server già in esecuzione.";
        return false;
    }
    sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == BAD_SOCK) {
        if (err) *err = "Impossibile creare socket TCP HTTP.";
        return false;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (host.empty() || host == "0.0.0.0") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        close_sock(fd);
        if (err) *err = "Indirizzo di bind HTTP non valido: " + host;
        return false;
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        int e = errno;
        close_sock(fd);
        if (err) *err = "Impossibile fare bind HTTP su " + host + ":" + std::to_string(port) + " (" + std::strerror(e) + ")";
        return false;
    }

    if (::listen(fd, 64) != 0) {
        int e = errno;
        close_sock(fd);
        if (err) *err = "Impossibile avviare listen HTTP: " + std::string(std::strerror(e));
        return false;
    }

    sockaddr_in actual{};
#ifdef _WIN32
    int alen = sizeof(actual);
#else
    socklen_t alen = sizeof(actual);
#endif
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&actual), &alen) == 0) {
        bound_port_ = ntohs(actual.sin_port);
    } else {
        bound_port_ = port;
    }

    listen_fd_ = static_cast<uintptr_t>(fd);
    running_.store(true);
    accept_thread_ = std::thread(&HttpServer::accept_loop, this);
    return true;
}

void HttpServer::stop() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) return;
    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        for (const auto& c : ws_clients_) {
            sock_t cfd = static_cast<sock_t>(c.fd);
            if (cfd != BAD_SOCK) {
                send_ws_frame(c.fd, 0x8, "");
#ifdef _WIN32
                ::shutdown(cfd, SD_BOTH);
#else
                ::shutdown(cfd, SHUT_RDWR);
#endif
            }
        }
        ws_clients_.clear();
    }
    sock_t fd = static_cast<sock_t>(listen_fd_);
    if (fd != BAD_SOCK) {
#ifdef _WIN32
        ::shutdown(fd, SD_BOTH);
#else
        ::shutdown(fd, SHUT_RDWR);
#endif
        close_sock(fd);
        listen_fd_ = static_cast<uintptr_t>(BAD_SOCK);
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
}

void HttpServer::accept_loop() {
    while (running_.load()) {
        sock_t listen_fd = static_cast<sock_t>(listen_fd_);
        if (listen_fd == BAD_SOCK) break;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        struct timeval tv {};
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        int sel = ::select(static_cast<int>(listen_fd + 1), &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) continue;

        sockaddr_in cli{};
#ifdef _WIN32
        int clen = sizeof(cli);
#else
        socklen_t clen = sizeof(cli);
#endif
        sock_t cfd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&cli), &clen);
        if (cfd == BAD_SOCK) {
            if (!running_.load()) break;
            continue;
        }
        char ip_buf[INET_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET, &cli.sin_addr, ip_buf, sizeof(ip_buf));
        std::string remote_ip = ip_buf;
        uintptr_t fd_val = static_cast<uintptr_t>(cfd);
        std::thread(&HttpServer::handle_client, this, fd_val, remote_ip).detach();
    }
}

void HttpServer::handle_client(uintptr_t client_fd, const std::string& remote_ip) {
    sock_t fd = static_cast<sock_t>(client_fd);
    set_socket_rw_timeout(fd, 5000);

    std::string raw;
    raw.reserve(4096);
    char buf[4096];
    size_t header_end = std::string::npos;

    while (raw.size() < MAX_HEADER_BYTES) {
        auto n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            close_sock(fd);
            return;
        }
        raw.append(buf, static_cast<size_t>(n));
        header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos) break;
    }
    if (header_end == std::string::npos) {
        send_response(fd, Response::json(400, R"({"error":"Header HTTP non validi."})"), false);
        close_sock(fd);
        return;
    }

    std::string header_block = raw.substr(0, header_end);
    std::string body_part = raw.substr(header_end + 4);

    std::istringstream iss(header_block);
    std::string req_line;
    if (!std::getline(iss, req_line)) {
        close_sock(fd);
        return;
    }
    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

    std::istringstream rls(req_line);
    std::string method, target, version;
    rls >> method >> target >> version;
    if (method.empty() || target.empty()) {
        send_response(fd, Response::json(400, R"({"error":"Request line HTTP non valida."})"), false);
        close_sock(fd);
        return;
    }

    Request req;
    req.method = method;
    req.remote_ip = remote_ip;

    size_t qpos = target.find('?');
    if (qpos == std::string::npos) {
        req.path = target;
    } else {
        req.path = target.substr(0, qpos);
        req.query = target.substr(qpos + 1);
    }

    std::string line;
    size_t content_length = 0;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = to_lower(trim(line.substr(0, colon)));
        std::string val = trim(line.substr(colon + 1));
        req.headers[key] = val;
        if (key == "content-length") {
            try {
                size_t parsed_pos = 0;
                long long cl = std::stoll(val, &parsed_pos);
                if (cl < 0 || parsed_pos != val.size()) {
                    send_response(fd, Response::json(400, R"({"error":"Content-Length non valido."})"), false);
                    close_sock(fd);
                    return;
                }
                content_length = static_cast<size_t>(cl);
            } catch (...) {
                send_response(fd, Response::json(400, R"({"error":"Content-Length non valido."})"), false);
                close_sock(fd);
                return;
            }
        }
    }

    if (content_length > MAX_BODY_BYTES) {
        send_response(fd, Response::json(413, R"({"error":"Payload troppo grande (max 2 MB)."})"), false);
        close_sock(fd);
        return;
    }

    while (body_part.size() < content_length) {
        size_t remain = content_length - body_part.size();
        size_t chunk = std::min(remain, sizeof(buf));
        auto n = ::recv(fd, buf, chunk, 0);
        if (n <= 0) break;
        body_part.append(buf, static_cast<size_t>(n));
    }
    if (body_part.size() > content_length) {
        body_part.resize(content_length);
    }
    req.body = std::move(body_part);

    // Check for RFC-6455 WebSocket Upgrade on enabled paths
    if (method == "GET") {
        auto it_up = req.headers.find("upgrade");
        auto it_conn = req.headers.find("connection");
        auto it_key = req.headers.find("sec-websocket-key");
        bool is_ws_req = (it_up != req.headers.end() && to_lower(it_up->second) == "websocket" &&
                          it_conn != req.headers.end() && to_lower(it_conn->second).find("upgrade") != std::string::npos &&
                          it_key != req.headers.end() && !it_key->second.empty());
        if (is_ws_req) {
            bool enabled = false;
            {
                std::lock_guard<std::mutex> lk(ws_mu_);
                enabled = ws_paths_.count(req.path) > 0;
            }
            if (enabled) {
                handle_websocket(client_fd, req);
                return;
            }
        }
    }

    Response resp = dispatch(req);
    const auto ae = req.headers.find("accept-encoding");
    if (ae != req.headers.end()) {
        resp = compress_response_for(std::move(resp), ae->second);
    }
    send_response(fd, resp, method == "HEAD");
    close_sock(fd);
}

void HttpServer::handle_websocket(uintptr_t client_fd, const Request& req) {
    sock_t fd = static_cast<sock_t>(client_fd);
    auto it_key = req.headers.find("sec-websocket-key");
    if (it_key == req.headers.end() || it_key->second.empty()) {
        send_response(fd, Response::json(400, R"({"error":"Header Sec-WebSocket-Key mancante."})"), false);
        close_sock(fd);
        return;
    }

    std::string accept_key = activator::websocket_accept_key(it_key->second);
    if (accept_key.empty()) {
        send_response(fd, Response::json(500, R"({"error":"Impossibile calcolare Sec-WebSocket-Accept."})"), false);
        close_sock(fd);
        return;
    }

    std::ostringstream hs;
    hs << "HTTP/1.1 101 Switching Protocols\r\n"
       << "Upgrade: websocket\r\n"
       << "Connection: Upgrade\r\n"
       << "Sec-WebSocket-Accept: " << accept_key << "\r\n\r\n";
    std::string hs_str = hs.str();
    send_all(fd, hs_str.data(), hs_str.size());

    // Keep-alive read timeout (1s ticks so stop() exits quickly)
    set_socket_rw_timeout(fd, 1000);

    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        ws_clients_.push_back({client_fd, req.path});
    }

    auto read_exact = [fd, this](uint8_t* dst, size_t n) -> bool {
        size_t got = 0;
        while (got < n && running_.load()) {
            auto r = ::recv(fd, reinterpret_cast<char*>(dst + got), n - got, 0);
            if (r > 0) {
                got += static_cast<size_t>(r);
            } else if (r == 0) {
                return false;
            } else {
#ifdef _WIN32
                int err = WSAGetLastError();
                if (err == WSAETIMEDOUT) continue;
#else
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
#endif
                return false;
            }
        }
        return got == n;
    };

    while (running_.load()) {
        uint8_t hdr[2]{};
        if (!read_exact(hdr, 2)) break;

        uint8_t opcode = hdr[0] & 0x0F;
        bool masked = (hdr[1] & 0x80) != 0;
        uint64_t payload_len = hdr[1] & 0x7F;

        if (payload_len == 126) {
            uint8_t ext[2]{};
            if (!read_exact(ext, 2)) break;
            payload_len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (payload_len == 127) {
            uint8_t ext[8]{};
            if (!read_exact(ext, 8)) break;
            payload_len = 0;
            for (int i = 0; i < 8; ++i) {
                payload_len = (payload_len << 8) | ext[i];
            }
        }

        if (payload_len > 64 * 1024) break; // Safety cap on client frames

        uint8_t mask[4]{};
        if (masked && !read_exact(mask, 4)) break;

        std::string payload(static_cast<size_t>(payload_len), '\0');
        if (payload_len > 0) {
            if (!read_exact(reinterpret_cast<uint8_t*>(payload.data()), static_cast<size_t>(payload_len))) break;
            if (masked) {
                for (size_t i = 0; i < payload.size(); ++i) {
                    payload[i] = static_cast<char>(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
                }
            }
        }

        if (opcode == 0x8) {
            // Close frame
            std::lock_guard<std::mutex> lk(ws_mu_);
            send_ws_frame(client_fd, 0x8, "");
            break;
        } else if (opcode == 0x9) {
            // Ping -> Pong
            std::lock_guard<std::mutex> lk(ws_mu_);
            if (!send_ws_frame(client_fd, 0xA, payload)) break;
        }
    }

    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        for (auto it = ws_clients_.begin(); it != ws_clients_.end(); ++it) {
            if (it->fd == client_fd) {
                ws_clients_.erase(it);
                break;
            }
        }
    }
    close_sock(fd);
}

Response HttpServer::dispatch(const Request& req) {
    std::string effective_method = (req.method == "HEAD") ? "GET" : req.method;

    for (const auto& entry : routes_) {
        if (entry.method == effective_method && match_route_pattern(entry.path, req.path)) {
            try {
                return entry.handler(req);
            } catch (const std::exception& e) {
                json::Value err = json::Value::object();
                err["error"] = std::string("Errore interno: ") + e.what();
                return Response::json(500, err.dump());
            } catch (...) {
                return Response::json(500, R"({"error":"Errore interno sconosciuto."})");
            }
        }
    }

    if (req.path.rfind("/api/", 0) == 0 || req.path == "/api") {
        return Response::not_found("Endpoint API non trovato.");
    }

    if (effective_method == "GET" && !static_dir_.empty()) {
        return serve_static(req.path);
    }

    return Response::not_found("Risorsa non trovata.");
}

Response HttpServer::serve_static(const std::string& req_path) {
    std::string decoded = url_decode(req_path);
    if (decoded.find('\0') != std::string::npos || decoded.find("..") != std::string::npos) {
        return Response::text(403, "Accesso negato.");
    }

    std::error_code ec;
    std::filesystem::path root = std::filesystem::weakly_canonical(static_dir_, ec);
    if (ec || !std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
        return Response::text(404, "Frontend statico non compilato (esegui npm run build).");
    }

    std::string rel = decoded;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    if (rel.empty()) rel = "index.html";

    std::filesystem::path candidate = std::filesystem::weakly_canonical(root / rel, ec);
    if (ec) {
        return Response::text(403, "Percorso non valido.");
    }
    auto root_str = root.string();
    auto cand_str = candidate.string();
    bool inside_root = (cand_str == root_str) ||
                       (cand_str.size() > root_str.size() &&
                        cand_str.compare(0, root_str.size(), root_str) == 0 &&
                        (cand_str[root_str.size()] == '/' || cand_str[root_str.size()] == '\\'));
    if (!inside_root) {
        return Response::text(403, "Accesso negato.");
    }

    if (std::filesystem::is_directory(candidate, ec)) {
        candidate = candidate / "index.html";
    }

    if (!std::filesystem::exists(candidate, ec) || !std::filesystem::is_regular_file(candidate, ec)) {
        // SPA fallback only for extension-less routes
        if (std::filesystem::path(rel).extension().empty()) {
            std::filesystem::path index_file = root / "index.html";
            if (std::filesystem::exists(index_file, ec) && std::filesystem::is_regular_file(index_file, ec)) {
                candidate = index_file;
            } else {
                return Response::text(404, "Risorsa non trovata.");
            }
        } else {
            return Response::text(404, "Risorsa non trovata.");
        }
    }

    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs) {
        return Response::text(500, "Impossibile leggere file statico.");
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    Response resp = Response::text(200, oss.str(), mime_type_for_path(candidate));
    if (candidate.filename() == "index.html") {
        resp.headers["Cache-Control"] = "no-cache";
    }
    return resp;
}

} // namespace dante::http
