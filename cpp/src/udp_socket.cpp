#include "dante/udp_socket.hpp"

#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "dante/platform.hpp"
#include "dante/wire.hpp"

namespace dante::net {

void ensure_sockets_initialized() {
#ifdef _WIN32
    static bool initialized = []() {
        WSADATA wsa {};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)initialized;
#endif
}

static std::string last_socket_error() {
#ifdef _WIN32
    return "WSA error " + std::to_string(WSAGetLastError());
#else
    return std::strerror(errno);
#endif
}

static void close_raw_socket(SocketHandle fd) {
    if (fd == kInvalidSocket) return;
#ifdef _WIN32
    closesocket(static_cast<SOCKET>(fd));
#else
    ::close(fd);
#endif
}

UdpSocket::UdpSocket() {
    ensure_sockets_initialized();
}

UdpSocket::~UdpSocket() {
    close();
}

UdpSocket::UdpSocket(UdpSocket&& other) noexcept : fd_(other.fd_) {
    other.fd_ = kInvalidSocket;
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = kInvalidSocket;
    }
    return *this;
}

bool UdpSocket::open(bool reuse_addr) {
    close();
    ensure_sockets_initialized();
#ifdef _WIN32
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    fd_ = static_cast<SocketHandle>(s);
#else
    int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return false;
    fd_ = s;
#endif
    if (reuse_addr) {
        int one = 1;
        setsockopt(static_cast<int>(fd_), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
#ifdef SO_REUSEPORT
        setsockopt(static_cast<int>(fd_), SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    }
    return true;
}

void UdpSocket::close() {
    if (fd_ != kInvalidSocket) {
        close_raw_socket(fd_);
        fd_ = kInvalidSocket;
    }
}

bool UdpSocket::bind_ipv4(const std::string& ip, uint16_t port, std::string* err) {
    if (!is_open()) {
        if (err) *err = "Socket non aperto";
        return false;
    }
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (ip.empty() || ip == "0.0.0.0") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        if (err) *err = "Indirizzo IPv4 non valido: " + ip;
        return false;
    }
    if (::bind(static_cast<int>(fd_), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

bool UdpSocket::set_multicast_ttl(int ttl, std::string* err) {
    if (!is_open()) return false;
    unsigned char t = static_cast<unsigned char>(ttl);
    if (setsockopt(static_cast<int>(fd_), IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&t), sizeof(t)) != 0) {
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

bool UdpSocket::set_multicast_loopback(bool enabled, std::string* err) {
    if (!is_open()) return false;
    unsigned char loop = enabled ? 1 : 0;
    if (setsockopt(static_cast<int>(fd_), IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop), sizeof(loop)) != 0) {
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

bool UdpSocket::set_multicast_interface(const std::string& iface_ip, std::string* err) {
    if (!is_open()) return false;
    in_addr addr {};
    if (inet_pton(AF_INET, iface_ip.c_str(), &addr) != 1) {
        if (err) *err = "IP interfaccia non valido: " + iface_ip;
        return false;
    }
    if (setsockopt(static_cast<int>(fd_), IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&addr), sizeof(addr)) != 0) {
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

bool UdpSocket::join_multicast(const std::string& group_ip, const std::string& iface_ip, std::string* err) {
    if (!is_open()) return false;
    ip_mreq mreq {};
    if (inet_pton(AF_INET, group_ip.c_str(), &mreq.imr_multiaddr) != 1) {
        if (err) *err = "Gruppo multicast non valido: " + group_ip;
        return false;
    }
    if (iface_ip.empty() || iface_ip == "0.0.0.0" || iface_ip == "127.0.0.1") {
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, iface_ip.c_str(), &mreq.imr_interface) != 1) {
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    }
    if (setsockopt(static_cast<int>(fd_), IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq)) != 0) {
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

bool UdpSocket::send_to(const std::string& ip, uint16_t port, const uint8_t* data, size_t len, std::string* err) {
    if (!is_open()) {
        if (err) *err = "Socket non aperto";
        return false;
    }
    sockaddr_in dst {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &dst.sin_addr) != 1) {
        if (err) *err = "IP destinazione non valido: " + ip;
        return false;
    }
#ifdef _WIN32
    int sent = ::sendto(static_cast<SOCKET>(fd_), reinterpret_cast<const char*>(data), static_cast<int>(len), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    if (sent == SOCKET_ERROR) {
#else
    ssize_t sent = ::sendto(fd_, data, len, 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    if (sent < 0) {
#endif
        if (err) *err = last_socket_error();
        return false;
    }
    return true;
}

UdpSocket::RecvResult UdpSocket::recv_from(int timeout_ms, size_t max_bytes) {
    RecvResult res;
    if (!is_open()) {
        res.error = "Socket chiuso";
        return res;
    }
#ifdef _WIN32
    WSAPOLLFD pfd {};
    pfd.fd = static_cast<SOCKET>(fd_);
    pfd.events = POLLIN;
    int pr = WSAPoll(&pfd, 1, timeout_ms);
#else
    struct pollfd pfd {};
    pfd.fd = fd_;
    pfd.events = POLLIN;
    int pr = ::poll(&pfd, 1, timeout_ms);
#endif
    if (pr == 0) {
        res.status = RecvResult::Status::Timeout;
        return res;
    }
    if (pr < 0) {
        res.status = RecvResult::Status::Error;
        res.error = last_socket_error();
        return res;
    }

    res.data.resize(max_bytes);
    sockaddr_in src {};
    socklen_t src_len = sizeof(src);
#ifdef _WIN32
    int n = ::recvfrom(static_cast<SOCKET>(fd_), reinterpret_cast<char*>(res.data.data()), static_cast<int>(max_bytes), 0, reinterpret_cast<sockaddr*>(&src), &src_len);
    if (n == SOCKET_ERROR) {
#else
    ssize_t n = ::recvfrom(fd_, res.data.data(), max_bytes, 0, reinterpret_cast<sockaddr*>(&src), &src_len);
    if (n < 0) {
#endif
        res.data.clear();
        res.status = RecvResult::Status::Error;
        res.error = last_socket_error();
        return res;
    }
    res.data.resize(static_cast<size_t>(n));
    char ipbuf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
    res.from_ip = ipbuf;
    res.from_port = ntohs(src.sin_port);
    res.status = RecvResult::Status::Ok;
    return res;
}

ExchangeResult udp_exchange(
    const std::string& ip,
    uint16_t port,
    const std::vector<uint8_t>& frame,
    int timeout_ms
) {
    ExchangeResult out;
    out.tx_hex = wire::format_wire_hex_dump(frame);
    UdpSocket sock;
    if (!sock.open(false)) {
        out.error_message = "Impossibile creare il socket UDP";
        return out;
    }
    std::string err;
    int64_t start_ns = platform::monotonic_ns_now();
    if (!sock.send_to(ip, port, frame, &err)) {
        out.status = ExchangeResult::Status::Error;
        out.error_message = err;
        return out;
    }
    auto recv = sock.recv_from(timeout_ms);
    if (recv.status == UdpSocket::RecvResult::Status::Ok) {
        out.status = ExchangeResult::Status::Reply;
        out.rtt_ms = static_cast<double>(platform::monotonic_ns_now() - start_ns) / 1'000'000.0;
        out.rx_bytes = std::move(recv.data);
        out.rx_hex = wire::format_wire_hex_dump(out.rx_bytes);
    } else if (recv.status == UdpSocket::RecvResult::Status::Timeout) {
        out.status = ExchangeResult::Status::Timeout;
    } else {
        out.status = ExchangeResult::Status::Error;
        out.error_message = recv.error;
    }
    return out;
}

} // namespace dante::net
