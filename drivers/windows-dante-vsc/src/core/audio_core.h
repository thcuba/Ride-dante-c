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

// Native Dante (AoIP) media framing. Clean-room implementation of the wire format observed
// by third-party research (teodly/inferno, bondagit/aes67-linux-daemon): no code copied.
// Packet = 9-byte header + interleaved big-endian PCM:
//   [0]      marker (0x02 in packets observed on the wire)
//   [1..5]   u32 BE seconds  = packet_ts / sample_rate
//   [5..9]   u32 BE subsec   = packet_ts % sample_rate  (sample offset inside the second)
//   [9..]    channels * frames samples, per-frame channel interleave, BE S16/S24/S32.
namespace dante {

constexpr uint16_t kDefaultMediaPort = 4321;
constexpr size_t kMediaHeaderBytes = 9;
constexpr uint8_t kMediaMarker = 0x02;
constexpr uint32_t kMaxPayloadBytes = 1400;
constexpr uint32_t kMaxChannelsInFlow = 8;
constexpr uint16_t kFppMin = 2;
constexpr uint16_t kFppMax = 256;
constexpr uint16_t kFppDefault = 32;
// Transmit timestamps are placed slightly in the past so receivers see a stable latency.
constexpr int64_t kClockOffsetNs = -500000;
// A jump larger than 1 s of samples in either direction re-bootstraps packet pacing.
constexpr int64_t kDiscontinuityThresholdSamples = 192000;

// Wire sample size in bytes (also the nominal bytes-per-sample field of the flow).
enum class MediaEncoding : uint8_t { S16 = 2, S24 = 3, S32 = 4 };

inline uint8_t media_sample_bytes(MediaEncoding e) { return static_cast<uint8_t>(e); }

struct MediaHeader {
    uint8_t marker = kMediaMarker;
    uint32_t seconds = 0;
    uint32_t subsec = 0;
};

// Splits an absolute media timestamp (samples since the media epoch) into the two wire fields.
void timestamp_to_seconds_subsec(uint64_t packet_ts, uint32_t sample_rate, uint32_t& seconds, uint32_t& subsec);
// Rebuilds an absolute media timestamp from the two wire fields.
uint64_t timestamp_from_seconds_subsec(uint32_t seconds, uint32_t subsec, uint32_t sample_rate);

// Encodes interleaved normalized floats as big-endian S16/S24/S32 after the 9-byte header.
// Samples at +/-1.0 saturate (never wrap around). Returns total bytes or 0 on invalid input.
size_t encode_media_packet(const MediaHeader& hdr, MediaEncoding enc, const float* interleaved,
                           size_t channels, size_t frames, uint8_t* out, size_t out_capacity);

// Parses and validates the 9-byte header. Returns bytes consumed, 0 if packet is too short.
size_t parse_media_packet(const uint8_t* data, size_t size, MediaHeader& hdr);

// Decodes interleaved big-endian payload to floats. Returns whole frames decoded.
size_t decode_media_payload(const uint8_t* payload, size_t payload_bytes, MediaEncoding enc,
                            size_t channels, float* interleaved, size_t max_frames);

// Number of whole frames carried by a media packet payload of `payload_bytes`.
size_t media_payload_frames(size_t payload_bytes, MediaEncoding enc, size_t channels);

// ---- Flow-control channel (UDP 4455) and keepalive framing --------------------------------
// Requests carry a 10-byte big-endian header:
//   [0..2] revision (0x1102), [2..4] declared length, [4..6] sequence, [6..8] operation,
//   [8..10] result (0 in requests, non-zero in replies).
constexpr uint16_t kFlowControlPort = 4455;
constexpr uint16_t kControlRevision = 0x1102;
constexpr size_t kControlHeaderBytes = 10;
constexpr uint16_t kMaxControlBytes = 1400;
constexpr uint16_t kOpRequestFlow = 0x0100;
constexpr uint16_t kOpStopFlow = 0x0101;
constexpr uint16_t kOpUpdateFlow = 0x0102;
// Reply result code carrying the allocated flow handle (6 bytes right after the header).
constexpr uint16_t kResultHandleAllocated = 1;
// Bit set in `result` when detailed per-interface outcomes follow the handle.
constexpr uint16_t kResultDetailedOutcomes = 0x8000;
constexpr size_t kKeepaliveIntervalMs = 250;

struct FlowHandle {
    uint8_t bytes[6] = {0, 0, 0, 0, 0, 0};
};

inline bool flow_handle_valid(const FlowHandle& h) {
    return (h.bytes[0] | h.bytes[1] | h.bytes[2] | h.bytes[3] | h.bytes[4] | h.bytes[5]) != 0;
}

struct ControlHeader {
    uint16_t revision = 0;
    uint16_t declared_length = 0;
    uint16_t sequence = 0;
    uint16_t operation = 0;
    uint16_t result = 0;
};

struct FlowRequest {
    const char* receiver_hostname = nullptr;
    const char* receiver_flow_name = nullptr;
    uint16_t rx_port = 0;
    uint8_t rx_ip[4] = {0, 0, 0, 0}; // unicast IPv4 in network order (a.b.c.d)
    uint32_t sample_rate = 48000;
    uint8_t bytes_per_sample = 3;    // 2, 3 or 4
    uint16_t fpp = kFppDefault;      // frames per packet
    const uint16_t* channel_ids = nullptr; // flow slots: 0 = unused, 1.. = device channel
    size_t channel_count = 0;
};

// Parses and validates a control header (10..1400 bytes, declared length equals datagram size).
bool parse_control_header(const uint8_t* data, size_t size, ControlHeader& hdr);

// True when `reply` is the reply for `request`: same revision/sequence/operation and non-zero result.
bool control_reply_owns(const ControlHeader& request, const ControlHeader& reply);

// True when `hdr` is a successful reply to an allocation request.
bool is_allocation_reply(const ControlHeader& hdr);

// Builds a "request flow" (0x0100) datagram. Returns bytes written or 0 if invalid/too large.
// Rejects unknown encodings, empty channel lists, all-zero slot maps, fpp 0, port 0, non-unicast
// destinations, empty names or names containing NUL.
size_t build_flow_request(const FlowRequest& req, uint16_t sequence, uint8_t* out, size_t out_capacity);

// Builds an "update flow" (0x0102) datagram. Returns bytes written or 0 if invalid.
size_t build_flow_update(const FlowHandle& handle, const uint16_t* channel_ids, size_t channel_count,
                         uint16_t sequence, uint8_t* out, size_t out_capacity);

// Builds a "stop flow" (0x0101) datagram. Returns bytes written or 0 if invalid.
size_t build_flow_stop(const FlowHandle& handle, uint16_t sequence, uint8_t* out, size_t out_capacity);

// Extracts the flow handle from allocation reply modes that carry one (result & kResultHandleAllocated
// or kResultDetailedOutcomes). Error outcomes are rejected so callers cannot mistake them for a handle.
bool parse_allocation_reply(const uint8_t* reply, size_t size, uint16_t sequence, FlowHandle& handle);

// Reverse keepalive emitted by a receiver: 10 bytes "KEEPALIVE\0" (an empty datagram is also
// accepted as a liveness hint). Returns true for exactly those forms.
bool is_reverse_keepalive(const uint8_t* data, size_t size);

// Compact 2-byte keepalive ([0x13, 0x37]) emitted by another implementation; accepted on input.
bool is_compact_keepalive(const uint8_t* data, size_t size);

// Any liveness datagram a transmitter may treat as keepalive from its peer.
bool is_peer_keepalive(const uint8_t* data, size_t size);

} // namespace dante

} // namespace dante_vsc
