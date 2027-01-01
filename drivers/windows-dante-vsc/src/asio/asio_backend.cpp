#include "asio_backend.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace dante_vsc {

namespace {

bool read_env_raw(const char* name, std::string& out) {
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

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// Reads a top-level key from the flat JSON bridge config written by the Virtual Soundcard.
bool read_config_file_value(const char* env_name, std::string& out) {
    constexpr size_t kPrefixLen = 11; // "DANTE_ASIO_"
    if (std::strncmp(env_name, "DANTE_ASIO_", kPrefixLen) != 0) return false;
    const std::string want = lower_ascii(std::string(env_name + kPrefixLen));

    std::string path;
    if (read_env_raw("DANTE_ASIO_CONFIG", path) && !trim(path).empty()) {
        path = trim(path);
    } else {
        std::string localAppData;
        if (!read_env_raw("LOCALAPPDATA", localAppData) || trim(localAppData).empty()) return false;
        path = trim(localAppData) + "\\AES67VirtualSoundcard\\asio-bridge.json";
    }

    HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 65536) {
        CloseHandle(file);
        return false;
    }
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    const BOOL ok = ReadFile(file, &data[0], static_cast<DWORD>(data.size()), &got, nullptr);
    CloseHandle(file);
    if (!ok) return false;
    data.resize(got);

    size_t pos = 0;
    if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF &&
        static_cast<unsigned char>(data[1]) == 0xBB && static_cast<unsigned char>(data[2]) == 0xBF) {
        pos = 3;
    }

    auto skip_ws = [&](size_t p) {
        while (p < data.size() && (data[p] == ' ' || data[p] == '\t' || data[p] == '\r' || data[p] == '\n')) ++p;
        return p;
    };

    while (true) {
        pos = data.find('"', pos);
        if (pos == std::string::npos) return false;
        const size_t end_quote = data.find('"', pos + 1);
        if (end_quote == std::string::npos) return false;
        const std::string token = data.substr(pos + 1, end_quote - pos - 1);
        size_t p = skip_ws(end_quote + 1);
        if (p >= data.size() || data[p] != ':') {
            pos = end_quote + 1;
            continue;
        }
        p = skip_ws(p + 1);
        if (p >= data.size()) return false;
        std::string value;
        size_t next = p;
        if (data[p] == '"') {
            size_t i = p + 1;
            while (i < data.size() && data[i] != '"') {
                if (data[i] == '\\' && i + 1 < data.size()) ++i;
                value.push_back(data[i]);
                ++i;
            }
            next = i < data.size() ? i + 1 : i;
        } else {
            size_t i = p;
            while (i < data.size() && data[i] != ',' && data[i] != '}' && data[i] != '\r' && data[i] != '\n' &&
                   data[i] != ' ' && data[i] != '\t') {
                value.push_back(data[i]);
                ++i;
            }
            next = i;
        }
        if (lower_ascii(token) == want) {
            out = value;
            return true;
        }
        pos = next;
    }
}

bool read_env(const char* name, std::string& out) { return read_bridge_setting(name, out); }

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

// Native Dante media backend. Single unicast flow per direction:
//  - output PCM is buffered and emitted as one media datagram per fpp frames, paced against a
//    steady_clock sample position (host timer, not PTP-disciplined) with the transmit timestamp
//    offset slightly into the past;
//  - transmission requires reverse keepalives from the peer (empty datagram, "KEEPALIVE\0" or the
//    compact [0x13,0x37] form). A 5 s initial grace applies; without keepalives the transmitter
//    stops after 4 s and resumes when they return;
//  - received media packets are validated (marker 0x02, subsec < sample_rate, whole frames) and
//    decoded into a playout ring; the last media source receives "KEEPALIVE\0" every 250 ms.
// No disposition, discovery or flow-control allocation is performed by this backend.
class DanteBackend final : public AudioBackend {
public:
    ~DanteBackend() override { stop(); }

    bool start(const BackendConfig& cfg, std::string& error) override {
        stop();
        cfg_ = cfg;
        const uint32_t sr = static_cast<uint32_t>(std::llround(cfg.sample_rate));
        if (cfg.output_channels > dante::kMaxChannelsInFlow || cfg.input_channels > dante::kMaxChannelsInFlow) {
            error = "dante backend supports at most 8 channels per flow";
            return false;
        }
        const uint16_t fpp = cfg.dante_fpp;
        if (fpp < dante::kFppMin || fpp > dante::kFppMax) {
            error = "invalid DANTE_ASIO_FPP (use 2..256)";
            return false;
        }
        if (cfg.output_channels > 0) {
            const size_t payload_bytes = static_cast<size_t>(cfg.output_channels) * dante::media_sample_bytes(cfg.media_encoding) * fpp;
            if (payload_bytes > dante::kMaxPayloadBytes) {
                error = "DANTE_ASIO_FPP too large for the enabled output channels and encoding";
                return false;
            }
        }
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            error = "WSAStartup failed";
            return false;
        }
        wsa_started_ = true;

        if (cfg.output_channels > 0) {
            tx_socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (tx_socket_ == INVALID_SOCKET) {
                error = "cannot create Dante TX socket";
                stop();
                return false;
            }
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_ANY);
            local.sin_port = 0;
            if (bind(tx_socket_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
                error = "cannot bind Dante TX socket";
                stop();
                return false;
            }
            u_long nonblocking = 1;
            ioctlsocket(tx_socket_, FIONBIO, &nonblocking);
            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(cfg.tx_port);
            if (inet_pton(AF_INET, cfg.tx_host.c_str(), &dst.sin_addr) != 1) {
                error = "invalid DANTE_ASIO_TX_HOST (expected IPv4 address)";
                stop();
                return false;
            }
            std::memcpy(&tx_addr_, &dst, sizeof(dst));
            tx_ring_ = std::make_unique<FloatRing>(cfg.output_channels, 96000);
            tx_scratch_.assign(static_cast<size_t>(fpp) * cfg.output_channels, 0.0f);
            tx_packet_.assign(dante::kMediaHeaderBytes + dante::kMaxPayloadBytes, 0);
        }
        if (cfg.input_channels > 0) {
            rx_socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (rx_socket_ == INVALID_SOCKET) {
                error = "cannot create Dante RX socket";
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
                error = "cannot bind Dante RX UDP port";
                stop();
                return false;
            }
            DWORD timeout_ms = 10;
            setsockopt(rx_socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
            in_ring_ = std::make_unique<FloatRing>(cfg.input_channels, 96000);
            decode_scratch_.assign(static_cast<size_t>(cfg.input_channels) * 2048, 0.0f);
        }
        sample_rate_ = sr;
        running_.store(true, std::memory_order_release);
        if (tx_socket_ != INVALID_SOCKET) tx_thread_ = std::thread([this] { tx_loop(); });
        if (rx_socket_ != INVALID_SOCKET) rx_thread_ = std::thread([this] { rx_loop(); });
        return true;
    }

    void stop() override {
        running_.store(false, std::memory_order_release);
        if (tx_thread_.joinable()) tx_thread_.join();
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
        tx_ring_.reset();
    }

    uint32_t read_input(float* interleaved, uint32_t frames) override {
        if (!in_ring_) return 0;
        return in_ring_->read(interleaved, std::min(frames, kMaxBufferFrames));
    }

    uint32_t write_output(const float* interleaved, uint32_t frames) override {
        if (!tx_ring_ || frames == 0) return 0;
        return tx_ring_->write(interleaved, std::min(frames, kMaxBufferFrames));
    }

    const char* name() const override { return "dante"; }

private:
    static constexpr uint64_t kInitialKeepaliveGraceMs = 5000;
    static constexpr uint64_t kKeepaliveTimeoutMs = 4000;
    static constexpr uint64_t kReverseKeepaliveHoldMs = 4000;
    static constexpr uint64_t kTxLatencyMs = 4;

    static uint64_t now_ns() {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
    }

    uint64_t sample_position(uint64_t now, uint64_t start) const {
        return static_cast<uint64_t>((now - start) * sample_rate_ / 1000000000ull);
    }

    bool alive_from_keepalives(uint64_t now, uint64_t start, bool& last_state) {
        const uint64_t last = last_keepalive_ns_.load(std::memory_order_acquire);
        bool alive;
        if (last != 0) alive = now >= last && (now - last) / 1000000ull < kKeepaliveTimeoutMs;
        else alive = now >= start && (now - start) / 1000000ull < kInitialKeepaliveGraceMs;
        if (alive != last_state) {
            last_state = alive;
            if (alive && tx_ring_) tx_ring_->reset();
        }
        return alive;
    }

    void tx_loop() {
        const uint32_t ch = cfg_.output_channels;
        const uint16_t fpp = cfg_.dante_fpp;
        const dante::MediaEncoding enc = cfg_.media_encoding;
        const int64_t offset_samples = static_cast<int64_t>(dante::kClockOffsetNs * static_cast<int64_t>(sample_rate_) / 1000000000LL);
        const int64_t max_lag = static_cast<int64_t>(sample_rate_) * kTxLatencyMs / 1000;
        const int64_t discontinuity = std::min<int64_t>(dante::kDiscontinuityThresholdSamples, static_cast<int64_t>(sample_rate_));
        const uint64_t start = now_ns();
        int64_t next_ts = -1;
        bool was_alive = true;

        while (running_.load(std::memory_order_acquire)) {
            uint64_t now = now_ns();
            // Drain datagrams arriving on the TX socket: reverse keepalives from the peer.
            for (;;) {
                uint8_t ka[64];
                sockaddr_in src{};
                int src_len = sizeof(src);
                int n = recvfrom(tx_socket_, reinterpret_cast<char*>(ka), sizeof(ka), 0,
                                 reinterpret_cast<sockaddr*>(&src), &src_len);
                if (n < 0) break;
                if (src.sin_addr.S_un.S_addr == tx_addr_.sin_addr.S_un.S_addr && src.sin_port == tx_addr_.sin_port &&
                    dante::is_peer_keepalive(ka, static_cast<size_t>(n))) {
                    last_keepalive_ns_.store(now, std::memory_order_release);
                }
            }

            if (!alive_from_keepalives(now, start, was_alive)) {
                next_ts = -1;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            const int64_t now_samples = static_cast<int64_t>(sample_position(now, start));
            if (next_ts < 0) {
                next_ts = now_samples + (static_cast<int64_t>(fpp) - now_samples % static_cast<int64_t>(fpp));
            }
            const int64_t lag = now_samples - next_ts;
            if (lag > max_lag || lag < -discontinuity) {
                next_ts = now_samples + (static_cast<int64_t>(fpp) - now_samples % static_cast<int64_t>(fpp));
            }

            if (now_samples >= next_ts) {
                const int64_t packet_ts = std::max<int64_t>(0, next_ts + offset_samples);
                dante::MediaHeader hdr;
                dante::timestamp_to_seconds_subsec(static_cast<uint64_t>(packet_ts), sample_rate_, hdr.seconds, hdr.subsec);
                const uint32_t got = tx_ring_ ? tx_ring_->read(tx_scratch_.data(), fpp) : 0;
                if (got < fpp) std::fill(tx_scratch_.begin() + static_cast<size_t>(got) * ch, tx_scratch_.end(), 0.0f);
                const size_t bytes = dante::encode_media_packet(hdr, enc, tx_scratch_.data(), ch, fpp,
                                                                tx_packet_.data(), tx_packet_.size());
                if (bytes > 0) {
                    const int sent = sendto(tx_socket_, reinterpret_cast<const char*>(tx_packet_.data()),
                                            static_cast<int>(bytes), 0, reinterpret_cast<const sockaddr*>(&tx_addr_),
                                            sizeof(tx_addr_));
                    if (sent == static_cast<int>(bytes)) {
                        next_ts += fpp;
                        continue;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    }

    void rx_loop() {
        std::vector<uint8_t> packet(2048);
        sockaddr_in last_src{};
        bool have_src = false;
        uint64_t last_media_ns = 0;
        uint64_t last_keepalive_sent_ns = 0;
        while (running_.load(std::memory_order_acquire)) {
            sockaddr_in src{};
            int src_len = sizeof(src);
            int n = recvfrom(rx_socket_, reinterpret_cast<char*>(packet.data()), static_cast<int>(packet.size()), 0,
                             reinterpret_cast<sockaddr*>(&src), &src_len);
            uint64_t now = now_ns();
            if (n > 0) {
                dante::MediaHeader hdr;
                size_t header_bytes = dante::parse_media_packet(packet.data(), static_cast<size_t>(n), hdr);
                const size_t payload_bytes = static_cast<size_t>(n) - header_bytes;
                const size_t frame_bytes = static_cast<size_t>(cfg_.input_channels) * dante::media_sample_bytes(cfg_.media_encoding);
                if (header_bytes != 0 && hdr.marker == dante::kMediaMarker && hdr.subsec < sample_rate_ &&
                    payload_bytes > 0 && frame_bytes > 0 && payload_bytes % frame_bytes == 0) {
                    const size_t frames = dante::decode_media_payload(packet.data() + header_bytes, payload_bytes,
                                                                      cfg_.media_encoding, cfg_.input_channels,
                                                                      decode_scratch_.data(), 2048);
                    if (frames > 0) {
                        in_ring_->write(decode_scratch_.data(), static_cast<uint32_t>(frames));
                        last_src = src;
                        have_src = true;
                        last_media_ns = now;
                    }
                }
            }
            if (have_src && now - last_media_ns < kReverseKeepaliveHoldMs * 1000000ull &&
                now - last_keepalive_sent_ns >= dante::kKeepaliveIntervalMs * 1000000ull) {
                static const char kTag[10] = {'K', 'E', 'E', 'P', 'A', 'L', 'I', 'V', 'E', '\0'};
                sendto(rx_socket_, kTag, sizeof(kTag), 0, reinterpret_cast<const sockaddr*>(&last_src), sizeof(last_src));
                last_keepalive_sent_ns = now;
            }
        }
    }

    BackendConfig cfg_{};
    uint32_t sample_rate_ = 48000;
    bool wsa_started_ = false;
    SOCKET tx_socket_ = INVALID_SOCKET;
    SOCKET rx_socket_ = INVALID_SOCKET;
    sockaddr_in tx_addr_{};
    std::thread tx_thread_;
    std::thread rx_thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> last_keepalive_ns_{0};
    std::unique_ptr<FloatRing> in_ring_;
    std::unique_ptr<FloatRing> tx_ring_;
    std::vector<float> decode_scratch_;
    std::vector<float> tx_scratch_;
    std::vector<uint8_t> tx_packet_;
};

} // namespace

bool read_bridge_setting(const char* env_name, std::string& out) {
    if (read_env_raw(env_name, out)) return true;
    return read_config_file_value(env_name, out);
}

std::unique_ptr<AudioBackend> create_loopback_backend() { return std::make_unique<LoopbackBackend>(); }
std::unique_ptr<AudioBackend> create_aes67_backend() { return std::make_unique<Aes67Backend>(); }
std::unique_ptr<AudioBackend> create_dante_backend() { return std::make_unique<DanteBackend>(); }

std::string backend_config_from_env(BackendConfig& cfg, std::string& error) {
    std::string v;
    std::string kind = "loopback";
    if (read_env("DANTE_ASIO_BACKEND", v)) kind = trim(v);
    if (kind != "loopback" && kind != "aes67" && kind != "dante") {
        error = "unknown DANTE_ASIO_BACKEND (use loopback, aes67 or dante)";
        return kind;
    }
    if (kind == "dante") {
        cfg.tx_port = dante::kDefaultMediaPort;
        cfg.rx_port = dante::kDefaultMediaPort;
        cfg.media_encoding = dante::MediaEncoding::S24;
        cfg.dante_fpp = dante::kFppDefault;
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
        if (kind == "dante") {
            if (v == "s16" || v == "S16") cfg.media_encoding = dante::MediaEncoding::S16;
            else if (v == "s24" || v == "S24") cfg.media_encoding = dante::MediaEncoding::S24;
            else if (v == "s31" || v == "S31" || v == "s32" || v == "S32") cfg.media_encoding = dante::MediaEncoding::S32;
            else error = "invalid DANTE_ASIO_PAYLOAD (use s16, s24 or s32 for the dante backend)";
        } else {
            if (v == "l16" || v == "L16") cfg.payload = aes67::PayloadEncoding::L16;
            else if (v == "l24" || v == "L24") cfg.payload = aes67::PayloadEncoding::L24;
            else if (kind == "loopback" && (v == "s16" || v == "s24" || v == "s32"))
                cfg.media_encoding = v == "s16" ? dante::MediaEncoding::S16
                                                : (v == "s24" ? dante::MediaEncoding::S24 : dante::MediaEncoding::S32);
            else error = "invalid DANTE_ASIO_PAYLOAD (use l16 or l24; the dante backend uses s16, s24 or s32)";
        }
    }
    if (kind == "dante") {
        uint32_t fpp = cfg.dante_fpp;
        if (read_env("DANTE_ASIO_FPP", v)) {
            char* end = nullptr;
            unsigned long n = std::strtoul(trim(v).c_str(), &end, 10);
            if (end && *end == '\0' && n >= dante::kFppMin && n <= dante::kFppMax) fpp = static_cast<uint32_t>(n);
            else error = "invalid DANTE_ASIO_FPP (use 2..256)";
        }
        cfg.dante_fpp = static_cast<uint16_t>(fpp);
        if (cfg.input_channels > dante::kMaxChannelsInFlow || cfg.output_channels > dante::kMaxChannelsInFlow)
            error = "dante backend supports at most 8 channels per flow";
        else if (cfg.output_channels > 0 &&
                 static_cast<size_t>(cfg.output_channels) * dante::media_sample_bytes(cfg.media_encoding) * cfg.dante_fpp >
                     dante::kMaxPayloadBytes)
            error = "DANTE_ASIO_FPP too large for the enabled output channels and encoding";
    }
    if (cfg.input_channels == 0 && cfg.output_channels == 0) error = "at least one ASIO channel must be enabled";
    return kind;
}

} // namespace dante_vsc