// Dependency-free audio core shared by the ASIO DLL and (conceptually) the WDM driver.
// Clean-room implementation; no third-party code.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dante_vsc {

constexpr uint32_t kMaxChannels = 64;
constexpr uint32_t kMinBufferFrames = 32;
constexpr uint32_t kMaxBufferFrames = 2048;

// Sample encodings exposed to ASIO hosts (LSB variants only; MSB hosts are rare on Windows).
enum class PcmFormat : int32_t {
    Int16 = 0,
    Int24 = 1,
    Int32 = 2,
    Float32 = 3
};

inline uint32_t bytes_per_sample(PcmFormat f) {
    switch (f) {
    case PcmFormat::Int16: return 2;
    case PcmFormat::Int24: return 3;
    case PcmFormat::Int32: return 4;
    case PcmFormat::Float32: return 4;
    }
    return 0;
}

// Number of significant bits in the WAVEFORMATEXTENSIBLE sense (24 LSB samples packed in 4 bytes use 24).
inline uint32_t container_bits(PcmFormat f) {
    switch (f) {
    case PcmFormat::Int16: return 16;
    case PcmFormat::Int24: return 24;
    case PcmFormat::Int32: return 32;
    case PcmFormat::Float32: return 32;
    }
    return 0;
}

inline bool is_valid_buffer_size(long frames) {
    if (frames < static_cast<long>(kMinBufferFrames) || frames > static_cast<long>(kMaxBufferFrames))
        return false;
    return (frames & (frames - 1)) == 0;
}

inline bool is_valid_sample_rate(double rate) {
    return rate == 44100.0 || rate == 48000.0 || rate == 88200.0 || rate == 96000.0 ||
           rate == 176400.0 || rate == 192000.0;
}

// Decode one sample at `src` to normalized float. Int formats are scaled to [-1, 1).
float decode_sample(PcmFormat f, const uint8_t* src);
// Encode normalized float into `dst` with clamping.
void encode_sample(PcmFormat f, float v, uint8_t* dst);

// Decode a planar-ish interleaved block: `frames * channels` samples.
void decode_interleaved(PcmFormat f, const uint8_t* src, size_t samples, float* dst);
// Encode interleaved block; rounds and saturates.
void encode_interleaved(PcmFormat f, const float* src, size_t samples, uint8_t* dst);

// Single-producer / single-consumer lock-free ring of float frames.
class FloatRing {
public:
    explicit FloatRing(uint32_t channels = 2, uint32_t capacity_frames = 16384);
    ~FloatRing();

    uint32_t channels() const { return channels_; }
    uint32_t capacity_frames() const { return capacity_; }
    void reset();

    // Producer: pushes up to `frames`; returns frames actually written.
    uint32_t write(const float* interleaved, uint32_t frames);
    // Consumer: pops up to `frames`; returns frames actually read. Missing frames are zero-filled by caller.
    uint32_t read(float* interleaved, uint32_t frames);
    uint32_t available() const;

private:
    uint32_t channels_;
    uint32_t capacity_;
    std::vector<float> data_;
    std::atomic<uint64_t> head_{0}; // write index in frames
    std::atomic<uint64_t> tail_{0}; // read index in frames
};

// AES67/RTP helpers matching packages/virtual-soundcard/src/aes67Engine.ts wire format.
namespace aes67 {

constexpr uint16_t kDefaultRtpPort = 5004;
constexpr uint8_t kDefaultPayloadType = 96;
constexpr size_t kRtpHeaderBytes = 12;
constexpr uint32_t kMaxPayloadBytes = 1200;

enum class PayloadEncoding { L16, L24 };

struct RtpHeader {
    uint8_t version = 2;
    bool marker = false;
    uint8_t payload_type = kDefaultPayloadType;
    uint16_t sequence = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
};

// Encodes interleaved normalized float samples as big-endian L16/L24 RTP payload.
// Returns total bytes written or 0 on invalid input / overflow.
size_t encode_rtp_packet(const RtpHeader& hdr, PayloadEncoding enc, const float* interleaved,
                         size_t channels, size_t frames, uint8_t* out, size_t out_capacity);

// Parses a 12-byte (plus optional CSRC) RTP header. Returns bytes consumed by header, 0 if invalid.
size_t parse_rtp_header(const uint8_t* data, size_t size, RtpHeader& hdr);

// Decodes payload to interleaved floats. Returns frames decoded.
size_t decode_rtp_payload(const uint8_t* payload, size_t payload_bytes, PayloadEncoding enc,
                          size_t channels, float* interleaved, size_t max_frames);

// Running RTP packetizer state (sequence/timestamp).
struct StreamState {
    uint16_t sequence = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 1;
    uint8_t payload_type = kDefaultPayloadType;
};

struct PacketizedResult {
    size_t total_bytes = 0;
    size_t frames_consumed = 0;
    uint16_t sequence = 0;
};

// Packs as many whole packets as fit within max_frames into `out` as a single RTP packet
// (payload limited to kMaxPayloadBytes). Advances sequence/timestamp.
PacketizedResult packetize(StreamState& state, PayloadEncoding enc, const float* interleaved,
                           size_t channels, size_t frames, uint8_t* out, size_t out_capacity);

} // namespace aes67

} // namespace dante_vsc
