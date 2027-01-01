#include "asio_backend.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace dante_vsc {

namespace {

bool read_env(const char* name, std::string& out) {
    char buf[512];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return false;
    out.assign(buf, n);
    return true;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return s.substr(a, b - a);
}

class LoopbackBackend final : public AudioBackend {
public:
    bool start(const BackendConfig& cfg, std::string&) override {
        cfg_ = cfg;
        ring_channels_ = std::max<uint32_t>(cfg.input_channels, cfg.output_channels);
        ring_ = std::make_unique<FloatRing>(ring_channels_, 48000);
        // One block of latency so capture never reflects the block being rendered right now.
        std::vector<float> zeros(static_cast<size_t>(ring_channels_) * cfg.block_frames, 0.0f);
        ring_->write(zeros.data(), cfg.block_frames);
        scratch_.assign(static_cast<size_t>(ring_channels_) * kMaxBufferFrames, 0.0f);
        return true;
    }
    void stop() override { ring_.reset(); }
    uint32_t read_input(float* interleaved, uint32_t frames) override {
        if (!ring_) return 0;
        frames = std::min(frames, kMaxBufferFrames);
        uint32_t got = ring_->read(scratch_.data(), frames);
        for (uint32_t f = 0; f < got; ++f)
            std::memcpy(interleaved + static_cast<size_t>(f) * cfg_.input_channels,
                        &scratch_[static_cast<size_t>(f) * ring_channels_],
                        static_cast<size_t>(cfg_.input_channels) * sizeof(float));
        return got;
    }
    uint32_t write_output(const float* interleaved, uint32_t frames) override {
        if (!ring_) return 0;
        frames = std::min(frames, kMaxBufferFrames);
        if (ring_channels_ == cfg_.output_channels) return ring_->write(interleaved, frames);
        std::fill(scratch_.begin(), scratch_.begin() + static_cast<size_t>(frames) * ring_channels_, 0.0f);
        for (uint32_t f = 0; f < frames; ++f)
            std::memcpy(&scratch_[static_cast<size_t>(f) * ring_channels_],
                        interleaved + static_cast<size_t>(f) * cfg_.output_channels,
                        static_cast<size_t>(cfg_.output_channels) * sizeof(float));
        return ring_->write(scratch_.data(), frames);
    }
    const char* name() const override { return "loopback"; }

private:
    BackendConfig cfg_{};
    uint32_t ring_channels_ = 0;
    std::unique_ptr<FloatRing> ring_;
    std::vector<float> scratch_;
};

class Aes67Backend final : public AudioBackend {
public:
    ~Aes67Backend() override { stop(); }

    bool start(const BackendConfig& cfg, std::string& error) override {
        stop();
        cfg_ = cfg;
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            error = "WSAStartup failed";
            return false;
        }
        wsa_started_ = true;
        tx_socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (tx_socket_ == INVALID_SOCKET) {
            error = "cannot create AES67 TX socket";
            stop();
            return false;
        }
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(cfg.tx_port);
        if (inet_pton(AF_INET, cfg.tx_host.c_str(), &dst.sin_addr) != 1) {
            error = "invalid DANTE_ASIO_TX_HOST (expected IPv4 address)";
            stop();
            return false;
        }
        std::memcpy(&tx_addr_, &dst, sizeof(dst));
        tx_enabled_ = true;

        rx_socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (rx_socket_ == INVALID_SOCKET) {
            error = "cannot create AES67 RX socket";
            stop();
            return false;
        }
        BOOL reuse = TRUE;
        setsockopt(rx_socket_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind_addr.sin_port = htons(cfg.rx_port);
        if (bind(rx_socket_, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
            error = "cannot bind AES67 RX UDP port";
            stop();
            return false;
        }
        DWORD timeout_ms = 10;
        setsockopt(rx_socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
        const uint32_t ring_channels = std::max<uint32_t>(cfg.input_channels, 1);
        in_ring_ = std::make_unique<FloatRing>(ring_channels, 96000);
        decode_scratch_.assign(static_cast<size_t>(ring_channels) * 2048, 0.0f);
        rtp_state_.ssrc = cfg.ssrc;
        tx_scratch_.reserve(2048);
        running_.store(true, std::memory_order_release);
        rx_thread_ = std::thread([this] { rx_loop(); });
        return true;
    }

    void stop() override {
        running_.store(false, std::memory_order_release);
        if (rx_thread_.joinable()) rx_thread_.join();
        if (rx_socket_ != INVALID_SOCKET) {
            closesocket(rx_socket_);
            rx_socket_ = INVALID_SOCKET;
        }
        if (tx_socket_ != INVALID_SOCKET) {
            closesocket(tx_socket_);
            tx_socket_ = INVALID_SOCKET;
        }
        if (wsa_started_) {
            WSACleanup();
            wsa_started_ = false;
        }
        in_ring_.reset();
        tx_enabled_ = false;
    }

    uint32_t read_input(float* interleaved, uint32_t frames) override {
        if (!in_ring_) return 0;
        uint32_t got = in_ring_->read(interleaved, std::min(frames, kMaxBufferFrames));
        return got;
    }

    uint32_t write_output(const float* interleaved, uint32_t frames) override {
        if (!tx_enabled_ || frames == 0) return 0;
        const size_t sample_bytes = cfg_.payload == aes67::PayloadEncoding::L16 ? 2 : 3;
        const size_t per_frame = cfg_.output_channels * sample_bytes;
        const size_t max_frames = std::max<size_t>(1, aes67::kMaxPayloadBytes / std::max<size_t>(1, per_frame));
        uint32_t sent = 0;
        while (sent < frames) {
            uint32_t chunk = static_cast<uint32_t>(std::min<size_t>(frames - sent, max_frames));
            auto res = aes67::packetize(rtp_state_, cfg_.payload, interleaved + static_cast<size_t>(sent) * cfg_.output_channels,
                                        cfg_.output_channels, chunk, tx_scratch_.data(), tx_scratch_.size());
            if (res.total_bytes == 0 || res.frames_consumed == 0) break;
            sendto(tx_socket_, reinterpret_cast<const char*>(tx_scratch_.data()), static_cast<int>(res.total_bytes), 0,
                   reinterpret_cast<const sockaddr*>(&tx_addr_), sizeof(tx_addr_));
            sent += static_cast<uint32_t>(res.frames_consumed);
        }
        return sent;
    }

    const char* name() const override { return "aes67"; }

private:
    void rx_loop() {
        std::vector<uint8_t> packet(2048);
        while (running_.load(std::memory_order_acquire)) {
            int n = recvfrom(rx_socket_, reinterpret_cast<char*>(packet.data()), static_cast<int>(packet.size()), 0, nullptr, nullptr);
            if (n <= 0) continue;
            aes67::RtpHeader hdr;
            size_t consumed = aes67::parse_rtp_header(packet.data(), static_cast<size_t>(n), hdr);
            if (consumed == 0 || hdr.payload_type != aes67::kDefaultPayloadType) continue;
            // Only the packed (non-padded) case is handled, which is what RTP audio senders emit.
            if ((packet[0] & 0x20) != 0 || (packet[0] & 0x10) != 0) continue;
            size_t payload_bytes = static_cast<size_t>(n) - consumed;
            size_t frames = aes67::decode_rtp_payload(packet.data() + consumed, payload_bytes, cfg_.payload,
                                                      cfg_.input_channels, decode_scratch_.data(), 2048);
            if (frames) in_ring_->write(decode_scratch_.data(), static_cast<uint32_t>(frames));
        }
    }

    BackendConfig cfg_{};
    bool wsa_started_ = false;
    bool tx_enabled_ = false;
    SOCKET tx_socket_ = INVALID_SOCKET;
    SOCKET rx_socket_ = INVALID_SOCKET;
    sockaddr_in tx_addr_{};
    std::thread rx_thread_;
    std::atomic<bool> running_{false};
    std::unique_ptr<FloatRing> in_ring_;
    std::vector<float> decode_scratch_;
    std::vector<uint8_t> tx_scratch_ = std::vector<uint8_t>(2048);
    aes67::StreamState rtp_state_;
};

} // namespace

std::unique_ptr<AudioBackend> create_loopback_backend() { return std::make_unique<LoopbackBackend>(); }
std::unique_ptr<AudioBackend> create_aes67_backend() { return std::make_unique<Aes67Backend>(); }

std::string backend_config_from_env(BackendConfig& cfg, std::string& error) {
    std::string v;
    std::string kind = "loopback";
    if (read_env("DANTE_ASIO_BACKEND", v)) kind = trim(v);
    if (kind != "loopback" && kind != "aes67") {
        error = "unknown DANTE_ASIO_BACKEND (use loopback or aes67)";
        return kind;
    }
    auto parse_u32 = [&](const char* name, uint32_t lo, uint32_t hi, uint32_t& dst) {
        if (!read_env(name, v)) return;
        char* end = nullptr;
        unsigned long n = std::strtoul(trim(v).c_str(), &end, 10);
        if (end && *end == '\0' && n >= lo && n <= hi) dst = static_cast<uint32_t>(n);
        else error = std::string("invalid value for ") + name;
    };
    parse_u32("DANTE_ASIO_INPUT_CHANNELS", 0, kMaxChannels, cfg.input_channels);
    parse_u32("DANTE_ASIO_OUTPUT_CHANNELS", 0, kMaxChannels, cfg.output_channels);
        uint32_t port = cfg.tx_port;
        parse_u32("DANTE_ASIO_TX_PORT", 1, 65535, port);
        cfg.tx_port = static_cast<uint16_t>(port);
        port = cfg.rx_port;
        parse_u32("DANTE_ASIO_RX_PORT", 1, 65535, port);
        cfg.rx_port = static_cast<uint16_t>(port);
    parse_u32("DANTE_ASIO_SSRC", 1, 0xffffffffu, cfg.ssrc);
    if (read_env("DANTE_ASIO_SAMPLE_RATE", v)) {
        double r = std::atof(trim(v).c_str());
        if (is_valid_sample_rate(r)) cfg.sample_rate = r;
        else error = "invalid DANTE_ASIO_SAMPLE_RATE";
    }
    if (read_env("DANTE_ASIO_TX_HOST", v)) cfg.tx_host = trim(v);
    if (read_env("DANTE_ASIO_PAYLOAD", v)) {
        v = trim(v);
        if (v == "l16" || v == "L16") cfg.payload = aes67::PayloadEncoding::L16;
        else if (v == "l24" || v == "L24") cfg.payload = aes67::PayloadEncoding::L24;
        else error = "invalid DANTE_ASIO_PAYLOAD (use l16 or l24)";
    }
    if (cfg.input_channels == 0 && cfg.output_channels == 0) error = "at least one ASIO channel must be enabled";
    return kind;
}

} // namespace dante_vsc