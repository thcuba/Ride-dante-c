#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace dante::http {

struct Request {
    std::string method;
    std::string path;
    std::string query;
    std::map<std::string, std::string> headers;
    std::string body;
    std::string remote_ip;

    std::string query_param(const std::string& key) const;
};

struct Response {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
    std::map<std::string, std::string> headers;

    static Response json(int status_code, const std::string& json_body);
    static Response text(int status_code, const std::string& text_body, const std::string& ct = "text/plain; charset=utf-8");
    static Response not_found(const std::string& message = "Endpoint API non trovato.");
};

using Handler = std::function<Response(const Request&)>;

class HttpServer {
public:
    HttpServer();
    ~HttpServer();

    void route(const std::string& method, const std::string& path, Handler handler);
    void set_static_dir(const std::string& dir);

    // Enable RFC-6455 WebSocket endpoint (e.g. "/ws/live")
    void enable_websocket(const std::string& path);
    void broadcast_ws(const std::string& path, const std::string& text_payload);
    size_t ws_client_count(const std::string& path = "") const;

    bool listen(const std::string& host, uint16_t port, std::string* err = nullptr);
    void stop();
    uint16_t port() const { return bound_port_; }
    bool is_running() const { return running_.load(); }

private:
    struct RouteEntry {
        std::string method;
        std::string path;
        Handler handler;
    };

    struct WsClient {
        uintptr_t fd = static_cast<uintptr_t>(-1);
        std::string path;
    };

    void accept_loop();
    void handle_client(uintptr_t client_fd, const std::string& remote_ip);
    void handle_websocket(uintptr_t client_fd, const Request& req);
    Response dispatch(const Request& req);
    Response serve_static(const std::string& req_path);

    static bool send_ws_frame(uintptr_t fd, uint8_t opcode, const std::string& payload);

    std::vector<RouteEntry> routes_;
    std::set<std::string> ws_paths_;
    mutable std::mutex ws_mu_;
    std::vector<WsClient> ws_clients_;
    std::string static_dir_;
    uintptr_t listen_fd_ = static_cast<uintptr_t>(-1);
    uint16_t bound_port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
};

} // namespace dante::http
