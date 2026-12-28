#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dante::net {

#ifdef _WIN32
using SocketHandle = uintptr_t;
constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(~0ULL);
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
#endif

void ensure_sockets_initialized();

class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    bool open(bool reuse_addr = true);
    void close();
    bool is_open() const { return fd_ != kInvalidSocket; }
    SocketHandle handle() const { return fd_; }

    bool bind_ipv4(const std::string& ip, uint16_t port, std::string* err = nullptr);
    bool set_multicast_ttl(int ttl, std::string* err = nullptr);
    bool set_multicast_loopback(bool enabled, std::string* err = nullptr);
    bool set_multicast_interface(const std::string& iface_ip, std::string* err = nullptr);
    bool join_multicast(const std::string& group_ip, const std::string& iface_ip = "0.0.0.0", std::string* err = nullptr);

    bool send_to(const std::string& ip, uint16_t port, const uint8_t* data, size_t len, std::string* err = nullptr);
    bool send_to(const std::string& ip, uint16_t port, const std::vector<uint8_t>& data, std::string* err = nullptr) {
        return send_to(ip, port, data.data(), data.size(), err);
    }

    struct RecvResult {
        enum class Status { Ok, Timeout, Error };
        Status status = Status::Error;
        std::vector<uint8_t> data;
        std::string from_ip;
        uint16_t from_port = 0;
        std::string error;
    };

    RecvResult recv_from(int timeout_ms, size_t max_bytes = 65535);

private:
    SocketHandle fd_ = kInvalidSocket;
};

struct ExchangeResult {
    enum class Status { Reply, Timeout, Error };
    Status status = Status::Error;
    double rtt_ms = 0.0;
    std::vector<uint8_t> rx_bytes;
    std::string tx_hex;
    std::string rx_hex;
    std::string error_message;
};

ExchangeResult udp_exchange(
    const std::string& ip,
    uint16_t port,
    const std::vector<uint8_t>& frame,
    int timeout_ms = 800
);

} // namespace dante::net
