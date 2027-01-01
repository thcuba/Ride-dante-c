#include "audio_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dante_vsc {

namespace {

inline float clamp_unit(float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); }

inline float int_to_float(int32_t v, float scale) { return static_cast<float>(v) * scale; }

inline int32_t float_to_int(float v, double scale, int32_t lo, int32_t hi) {
    double s = static_cast<double>(clamp_unit(v)) * scale;
    // round half away from zero
    s = s >= 0.0 ? s + 0.5 : s - 0.5;
    int32_t i = static_cast<int32_t>(s);
    return i < lo ? lo : (i > hi ? hi : i);
}

} // namespace

float decode_sample(PcmFormat f, const uint8_t* src) {
    switch (f) {
    case PcmFormat::Int16: {
        int16_t v;
        std::memcpy(&v, src, sizeof(v));
        return int_to_float(v, 1.0f / 32768.0f);
    }
    case PcmFormat::Int24: {
        int32_t v = static_cast<int32_t>(src[0]) | (static_cast<int32_t>(src[1]) << 8) |
                    (static_cast<int32_t>(static_cast<int8_t>(src[2])) << 16);
        return int_to_float(v, 1.0f / 8388608.0f);
    }
    case PcmFormat::Int32: {
        int32_t v;
        std::memcpy(&v, src, sizeof(v));
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    case PcmFormat::Float32: {
        float v;
        std::memcpy(&v, src, sizeof(v));
        return v;
    }
    }
    return 0.0f;
}

void encode_sample(PcmFormat f, float v, uint8_t* dst) {
    switch (f) {
    case PcmFormat::Int16: {
        int16_t s = static_cast<int16_t>(float_to_int(v, 32768.0, -32768, 32767));
        std::memcpy(dst, &s, sizeof(s));
        return;
    }
    case PcmFormat::Int24: {
        int32_t s = float_to_int(v, 8388608.0, -8388608, 8388607);
        dst[0] = static_cast<uint8_t>(s & 0xff);
        dst[1] = static_cast<uint8_t>((s >> 8) & 0xff);
        dst[2] = static_cast<uint8_t>((s >> 16) & 0xff);
        return;
    }
    case PcmFormat::Int32: {
        double scaled = static_cast<double>(clamp_unit(v)) * 2147483648.0;
        scaled = scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5;
        int64_t wide = static_cast<int64_t>(scaled);
        if (wide > 2147483647LL) wide = 2147483647LL;
        if (wide < -2147483648LL) wide = -2147483648LL;
        int32_t s = static_cast<int32_t>(wide);
        std::memcpy(dst, &s, sizeof(s));
        return;
    }
    case PcmFormat::Float32: {
        std::memcpy(dst, &v, sizeof(v));
        return;
    }
    }
}

void decode_interleaved(PcmFormat f, const uint8_t* src, size_t samples, float* dst) {
    const uint32_t bps = bytes_per_sample(f);
    switch (f) {
    case PcmFormat::Int16:
        for (size_t i = 0; i < samples; ++i) dst[i] = decode_sample(f, src + i * bps);
        break;
    case PcmFormat::Int24:
        for (size_t i = 0; i < samples; ++i) dst[i] = decode_sample(f, src + i * bps);
        break;
    case PcmFormat::Int32:
        for (size_t i = 0; i < samples; ++i) dst[i] = decode_sample(f, src + i * bps);
        break;
    case PcmFormat::Float32:
        std::memcpy(dst, src, samples * sizeof(float));
        break;
    }
}

void encode_interleaved(PcmFormat f, const float* src, size_t samples, uint8_t* dst) {
    const uint32_t bps = bytes_per_sample(f);
    switch (f) {
    case PcmFormat::Int16:
    case PcmFormat::Int24:
    case PcmFormat::Int32:
        for (size_t i = 0; i < samples; ++i) encode_sample(f, src[i], dst + i * bps);
        break;
    case PcmFormat::Float32:
        std::memcpy(dst, src, samples * sizeof(float));
        break;
    }
}

FloatRing::FloatRing(uint32_t channels, uint32_t capacity_frames)
    : channels_(channels ? channels : 1),
      capacity_(capacity_frames ? capacity_frames : 1),
      data_(static_cast<size_t>(channels_) * capacity_, 0.0f) {}

FloatRing::~FloatRing() = default;

void FloatRing::reset() {
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
}

uint32_t FloatRing::available() const {
    uint64_t h = head_.load(std::memory_order_acquire);
    uint64_t t = tail_.load(std::memory_order_acquire);
    return static_cast<uint32_t>(h - t);
}

uint32_t FloatRing::write(const float* interleaved, uint32_t frames) {
    uint64_t h = head_.load(std::memory_order_relaxed);
    uint64_t t = tail_.load(std::memory_order_acquire);
    uint64_t free_frames = static_cast<uint64_t>(capacity_) - (h - t);
    uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(free_frames, frames));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t pos = static_cast<uint32_t>((h + i) % capacity_);
        std::memcpy(&data_[static_cast<size_t>(pos) * channels_], interleaved + static_cast<size_t>(i) * channels_,
                    static_cast<size_t>(channels_) * sizeof(float));
    }
    head_.store(h + n, std::memory_order_release);
    return n;
}

uint32_t FloatRing::read(float* interleaved, uint32_t frames) {
    uint64_t t = tail_.load(std::memory_order_relaxed);
    uint64_t h = head_.load(std::memory_order_acquire);
    uint64_t avail = h - t;
    uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(avail, frames));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t pos = static_cast<uint32_t>((t + i) % capacity_);
        std::memcpy(interleaved + static_cast<size_t>(i) * channels_, &data_[static_cast<size_t>(pos) * channels_],
                    static_cast<size_t>(channels_) * sizeof(float));
    }
    tail_.store(t + n, std::memory_order_release);
    return n;
}

namespace aes67 {

namespace {

inline void put_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xff);
}
inline void put_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v & 0xff);
}
inline uint16_t get_be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
inline uint32_t get_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

size_t encode_payload(PayloadEncoding enc, const float* interleaved, size_t samples, uint8_t* out) {
    if (enc == PayloadEncoding::L16) {
        for (size_t i = 0; i < samples; ++i) {
            // Match aes67Engine.ts: clamp [-1, 0.99996948] * 32767, round to nearest integer.
            float v = interleaved[i];
            if (v > 0.99996948f) v = 0.99996948f;
            if (v < -1.0f) v = -1.0f;
            int32_t s = static_cast<int32_t>(std::lround(static_cast<double>(v) * 32767.0));
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            put_be16(out + i * 2, static_cast<uint16_t>(static_cast<int16_t>(s)));
        }
        return samples * 2;
    }
    for (size_t i = 0; i < samples; ++i) {
        float v = interleaved[i];
        if (v > 0.99999988f) v = 0.99999988f;
        if (v < -1.0f) v = -1.0f;
        int32_t s = static_cast<int32_t>(std::lround(static_cast<double>(v) * 8388607.0));
        if (s > 8388607) s = 8388607;
        if (s < -8388608) s = -8388608;
        uint32_t u = static_cast<uint32_t>(s) & 0xffffffu;
        out[i * 3] = static_cast<uint8_t>((u >> 16) & 0xff);
        out[i * 3 + 1] = static_cast<uint8_t>((u >> 8) & 0xff);
        out[i * 3 + 2] = static_cast<uint8_t>(u & 0xff);
    }
    return samples * 3;
}

} // namespace

size_t encode_rtp_packet(const RtpHeader& hdr, PayloadEncoding enc, const float* interleaved,
                         size_t channels, size_t frames, uint8_t* out, size_t out_capacity) {
    const size_t sample_bytes = enc == PayloadEncoding::L16 ? 2 : 3;
    if (!out || channels == 0 || frames == 0) return 0;
    const size_t payload_bytes = frames * channels * sample_bytes;
    if (payload_bytes > kMaxPayloadBytes || out_capacity < kRtpHeaderBytes + payload_bytes) return 0;
    out[0] = static_cast<uint8_t>(0x80u | ((hdr.version & 0x3u) << 6));
    out[1] = static_cast<uint8_t>((hdr.marker ? 0x80u : 0u) | (hdr.payload_type & 0x7fu));
    put_be16(out + 2, hdr.sequence);
    put_be32(out + 4, hdr.timestamp);
    put_be32(out + 8, hdr.ssrc);
    if (enc == PayloadEncoding::L16) {
        for (size_t i = 0; i < frames * channels; ++i) {
            float v = interleaved[i];
            if (v > 0.99996948f) v = 0.99996948f;
            if (v < -1.0f) v = -1.0f;
            int32_t s = static_cast<int32_t>(std::lround(static_cast<double>(v) * 32767.0));
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            put_be16(out + kRtpHeaderBytes + i * 2, static_cast<uint16_t>(static_cast<int16_t>(s)));
        }
    } else {
        encode_payload(enc, interleaved, frames * channels, out + kRtpHeaderBytes);
    }
    return kRtpHeaderBytes + payload_bytes;
}

size_t parse_rtp_header(const uint8_t* data, size_t size, RtpHeader& hdr) {
    if (!data || size < kRtpHeaderBytes) return 0;
    if ((data[0] >> 6) != 2) return 0;
    const size_t csrc_count = data[0] & 0x0f;
    const size_t header_bytes = kRtpHeaderBytes + csrc_count * 4;
    if (size < header_bytes) return 0;
    hdr.version = 2;
    hdr.marker = (data[1] & 0x80) != 0;
    hdr.payload_type = data[1] & 0x7f;
    hdr.sequence = get_be16(data + 2);
    hdr.timestamp = get_be32(data + 4);
    hdr.ssrc = get_be32(data + 8);
    return header_bytes;
}

size_t decode_rtp_payload(const uint8_t* payload, size_t payload_bytes, PayloadEncoding enc,
                          size_t channels, float* interleaved, size_t max_frames) {
    if (!payload || channels == 0 || !interleaved) return 0;
    const size_t sample_bytes = enc == PayloadEncoding::L16 ? 2 : 3;
    size_t samples = payload_bytes / sample_bytes;
    size_t frames = std::min(samples / channels, max_frames);
    samples = frames * channels;
    if (enc == PayloadEncoding::L16) {
        for (size_t i = 0; i < samples; ++i) {
            int16_t s = static_cast<int16_t>(get_be16(payload + i * 2));
            interleaved[i] = static_cast<float>(s) / 32768.0f;
        }
    } else {
        for (size_t i = 0; i < samples; ++i) {
            const uint8_t* p = payload + i * 3;
            int32_t s = (static_cast<int32_t>(p[0]) << 16) | (static_cast<int32_t>(p[1]) << 8) |
                        static_cast<int32_t>(p[2]);
            if (s & 0x800000) s |= ~0xffffff;
            interleaved[i] = static_cast<float>(static_cast<double>(s) / 8388608.0);
        }
    }
    return frames;
}

PacketizedResult packetize(StreamState& state, PayloadEncoding enc, const float* interleaved,
                           size_t channels, size_t frames, uint8_t* out, size_t out_capacity) {
    PacketizedResult r{};
    if (!out || channels == 0 || frames == 0) return r;
    const size_t sample_bytes = enc == PayloadEncoding::L16 ? 2 : 3;
    size_t max_frames = kMaxPayloadBytes / (channels * sample_bytes);
    if (max_frames == 0) return r;
    size_t n = std::min(frames, max_frames);
    RtpHeader hdr;
    hdr.marker = state.sequence == 0;
    hdr.payload_type = state.payload_type;
    hdr.sequence = state.sequence;
    hdr.timestamp = state.timestamp;
    hdr.ssrc = state.ssrc;
    size_t bytes = encode_rtp_packet(hdr, enc, interleaved, channels, n, out, out_capacity);
    if (bytes == 0) return r;
    r.total_bytes = bytes;
    r.frames_consumed = n;
    r.sequence = state.sequence;
    state.sequence = static_cast<uint16_t>(state.sequence + 1);
    state.timestamp += static_cast<uint32_t>(n);
    return r;
}

} // namespace aes67

namespace dante {

namespace {

inline void put_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xff);
}
inline void put_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v & 0xff);
}
inline uint32_t get_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline int32_t float_to_s32(float v) {
    // Full-scale spans map to [-2^31, 2^31-1]: asymmetric endpoints like -1.0 stay exact on read-back.
    double scaled = static_cast<double>(clamp_unit(v)) * 2147483648.0;
    scaled = scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5;
    int64_t wide = static_cast<int64_t>(scaled);
    if (wide > 2147483647LL) wide = 2147483647LL;
    if (wide < -2147483648LL) wide = -2147483648LL;
    return static_cast<int32_t>(wide);
}

// Big-endian sample writers: positive/negative full scale saturate instead of wrapping.
void write_s16(float v, uint8_t* dst) {
    int32_t s = static_cast<int32_t>(std::lround(static_cast<double>(clamp_unit(v)) * 32768.0));
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    put_be16(dst, static_cast<uint16_t>(static_cast<int16_t>(s)));
}

void write_s24(float v, uint8_t* dst) {
    int32_t s = static_cast<int32_t>(std::lround(static_cast<double>(clamp_unit(v)) * 8388608.0));
    if (s > 8388607) s = 8388607;
    if (s < -8388608) s = -8388608;
    uint32_t u = static_cast<uint32_t>(s) & 0xffffffu;
    dst[0] = static_cast<uint8_t>((u >> 16) & 0xff);
    dst[1] = static_cast<uint8_t>((u >> 8) & 0xff);
    dst[2] = static_cast<uint8_t>(u & 0xff);
}

void write_s32(float v, uint8_t* dst) { put_be32(dst, static_cast<uint32_t>(float_to_s32(v))); }

float read_s16(const uint8_t* p) {
    int16_t s = static_cast<int16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
    return static_cast<float>(s) / 32768.0f;
}

float read_s24(const uint8_t* p) {
    int32_t s = (static_cast<int32_t>(p[0]) << 16) | (static_cast<int32_t>(p[1]) << 8) | static_cast<int32_t>(p[2]);
    if (s & 0x800000) s |= ~0xffffff;
    return static_cast<float>(static_cast<double>(s) / 8388608.0);
}

float read_s32(const uint8_t* p) {
    int32_t s = static_cast<int32_t>(get_be32(p));
    return static_cast<float>(static_cast<double>(s) / 2147483648.0);
}

} // namespace

void timestamp_to_seconds_subsec(uint64_t packet_ts, uint32_t sample_rate, uint32_t& seconds, uint32_t& subsec) {
    if (sample_rate == 0) sample_rate = 48000;
    seconds = static_cast<uint32_t>(packet_ts / sample_rate);
    subsec = static_cast<uint32_t>(packet_ts % sample_rate);
}

uint64_t timestamp_from_seconds_subsec(uint32_t seconds, uint32_t subsec, uint32_t sample_rate) {
    if (sample_rate == 0) sample_rate = 48000;
    return static_cast<uint64_t>(seconds) * sample_rate + static_cast<uint64_t>(subsec);
}

size_t encode_media_packet(const MediaHeader& hdr, MediaEncoding enc, const float* interleaved,
                           size_t channels, size_t frames, uint8_t* out, size_t out_capacity) {
    const size_t bps = media_sample_bytes(enc);
    if (!out || channels == 0 || frames == 0) return 0;
    const size_t payload_bytes = frames * channels * bps;
    if (payload_bytes > kMaxPayloadBytes || out_capacity < kMediaHeaderBytes + payload_bytes) return 0;
    out[0] = hdr.marker;
    put_be32(out + 1, hdr.seconds);
    put_be32(out + 5, hdr.subsec);
    uint8_t* p = out + kMediaHeaderBytes;
    const size_t samples = frames * channels;
    switch (enc) {
    case MediaEncoding::S16:
        for (size_t i = 0; i < samples; ++i) write_s16(interleaved[i], p + i * 2);
        break;
    case MediaEncoding::S24:
        for (size_t i = 0; i < samples; ++i) write_s24(interleaved[i], p + i * 3);
        break;
    case MediaEncoding::S32:
        for (size_t i = 0; i < samples; ++i) write_s32(interleaved[i], p + i * 4);
        break;
    }
    return kMediaHeaderBytes + payload_bytes;
}

size_t parse_media_packet(const uint8_t* data, size_t size, MediaHeader& hdr) {
    if (!data || size < kMediaHeaderBytes) return 0;
    hdr.marker = data[0];
    hdr.seconds = get_be32(data + 1);
    hdr.subsec = get_be32(data + 5);
    return kMediaHeaderBytes;
}

size_t media_payload_frames(size_t payload_bytes, MediaEncoding enc, size_t channels) {
    const size_t bps = media_sample_bytes(enc);
    if (channels == 0 || bps == 0) return 0;
    return payload_bytes / (channels * bps);
}

size_t decode_media_payload(const uint8_t* payload, size_t payload_bytes, MediaEncoding enc,
                            size_t channels, float* interleaved, size_t max_frames) {
    if (!payload || channels == 0 || !interleaved) return 0;
    const size_t bps = media_sample_bytes(enc);
    const size_t frames = std::min(media_payload_frames(payload_bytes, enc, channels), max_frames);
    const size_t samples = frames * channels;
    switch (enc) {
    case MediaEncoding::S16:
        for (size_t i = 0; i < samples; ++i) interleaved[i] = read_s16(payload + i * 2);
        break;
    case MediaEncoding::S24:
        for (size_t i = 0; i < samples; ++i) interleaved[i] = read_s24(payload + i * 3);
        break;
    case MediaEncoding::S32:
        for (size_t i = 0; i < samples; ++i) interleaved[i] = read_s32(payload + i * 4);
        break;
    }
    return frames;
}

namespace {

inline uint16_t get_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void put_control_header(uint8_t* out, uint16_t declared_length, uint16_t sequence, uint16_t operation) {
    put_be16(out + 0, kControlRevision);
    put_be16(out + 2, declared_length);
    put_be16(out + 4, sequence);
    put_be16(out + 6, operation);
    put_be16(out + 8, 0);
}

bool control_payload_size_ok(size_t size) {
    return size >= kControlHeaderBytes && size <= kMaxControlBytes;
}

} // namespace

bool parse_control_header(const uint8_t* data, size_t size, ControlHeader& hdr) {
    if (!data || !control_payload_size_ok(size)) return false;
    ControlHeader h;
    h.revision = get_be16(data + 0);
    h.declared_length = get_be16(data + 2);
    h.sequence = get_be16(data + 4);
    h.operation = get_be16(data + 6);
    h.result = get_be16(data + 8);
    if (h.declared_length != size) return false;
    hdr = h;
    return true;
}

bool control_reply_owns(const ControlHeader& request, const ControlHeader& reply) {
    return reply.revision == request.revision && reply.sequence == request.sequence &&
           reply.operation == request.operation && reply.result != 0;
}

bool is_allocation_reply(const ControlHeader& hdr) {
    return hdr.operation == kOpRequestFlow && hdr.result != 0;
}

size_t build_flow_request(const FlowRequest& req, uint16_t sequence, uint8_t* out, size_t out_capacity) {
    if (!out || !req.receiver_hostname || !req.receiver_flow_name || !req.channel_ids) return 0;
    if (req.channel_count == 0 || req.channel_count > 0x1000) return 0;
    bool any_channel = false;
    for (size_t i = 0; i < req.channel_count; ++i) {
        if (req.channel_ids[i] != 0) any_channel = true;
    }
    if (!any_channel) return 0;
    if (req.bytes_per_sample != 2 && req.bytes_per_sample != 3 && req.bytes_per_sample != 4) return 0;
    if (req.fpp == 0) return 0;
    if (req.rx_port == 0) return 0;
    const uint8_t first = req.rx_ip[0];
    if (first == 0 || first >= 224) return 0;

    const size_t hostname_len = std::strlen(req.receiver_hostname);
    const size_t flow_name_len = std::strlen(req.receiver_flow_name);
    if (hostname_len == 0 || flow_name_len == 0) return 0;
    if (hostname_len > kMaxControlBytes || flow_name_len > kMaxControlBytes) return 0;

    const size_t n = req.channel_count;
    const size_t extension = 28 + 2 * n;
    const size_t hostname_offset = extension + 20;
    const size_t flow_name_offset = hostname_offset + hostname_len + 1;
    const size_t endpoint_offset = (flow_name_offset + flow_name_len + 1 + 7) & ~static_cast<size_t>(7);
    const size_t total = endpoint_offset + 8;
    if (total > kMaxControlBytes || out_capacity < total) return 0;

    std::memset(out, 0, total);
    put_control_header(out, static_cast<uint16_t>(total), sequence, kOpRequestFlow);
    put_be16(out + 10, static_cast<uint16_t>(hostname_offset));
    put_be32(out + 12, req.sample_rate);
    put_be32(out + 16, static_cast<uint32_t>(req.bytes_per_sample) * 8u);
    put_be16(out + 20, 1);
    put_be16(out + 22, static_cast<uint16_t>(n));
    put_be16(out + 24, static_cast<uint16_t>(endpoint_offset));
    for (size_t i = 0; i < n; ++i) put_be16(out + 26 + 2 * i, req.channel_ids[i]);
    put_be16(out + extension - 2, static_cast<uint16_t>(extension));
    out[extension] = 10;
    put_be16(out + extension + 2, 2);
    put_be16(out + extension + 4, req.fpp);
    put_be16(out + extension + 6, static_cast<uint16_t>(flow_name_offset));
    std::memcpy(out + hostname_offset, req.receiver_hostname, hostname_len);
    out[hostname_offset + hostname_len] = '\0';
    std::memcpy(out + flow_name_offset, req.receiver_flow_name, flow_name_len);
    out[flow_name_offset + flow_name_len] = '\0';
    out[endpoint_offset] = 8;
    out[endpoint_offset + 1] = 2;
    put_be16(out + endpoint_offset + 2, req.rx_port);
    std::memcpy(out + endpoint_offset + 4, req.rx_ip, 4);
    return total;
}

size_t build_flow_update(const FlowHandle& handle, const uint16_t* channel_ids, size_t channel_count,
                         uint16_t sequence, uint8_t* out, size_t out_capacity) {
    if (!out || !channel_ids || !flow_handle_valid(handle)) return 0;
    if (channel_count == 0 || channel_count > 0x1000) return 0;
    const size_t total = kControlHeaderBytes + 6 + 2 + 2 * channel_count;
    if (total > kMaxControlBytes || out_capacity < total) return 0;
    put_control_header(out, static_cast<uint16_t>(total), sequence, kOpUpdateFlow);
    std::memcpy(out + 10, handle.bytes, 6);
    put_be16(out + 16, static_cast<uint16_t>(channel_count));
    for (size_t i = 0; i < channel_count; ++i) put_be16(out + 18 + 2 * i, channel_ids[i]);
    return total;
}

size_t build_flow_stop(const FlowHandle& handle, uint16_t sequence, uint8_t* out, size_t out_capacity) {
    if (!out || !flow_handle_valid(handle)) return 0;
    const size_t total = kControlHeaderBytes + 6;
    if (out_capacity < total) return 0;
    put_control_header(out, static_cast<uint16_t>(total), sequence, kOpStopFlow);
    std::memcpy(out + 10, handle.bytes, 6);
    return total;
}

bool parse_allocation_reply(const uint8_t* reply, size_t size, uint16_t sequence, FlowHandle& handle) {
    ControlHeader hdr;
    if (!parse_control_header(reply, size, hdr)) return false;
    if (hdr.revision != kControlRevision || hdr.sequence != sequence) return false;
    if (!is_allocation_reply(hdr)) return false;
    if (hdr.result != kResultHandleAllocated && (hdr.result & kResultDetailedOutcomes) == 0) return false;
    if (size < kControlHeaderBytes + 6) return false;
    FlowHandle h;
    std::memcpy(h.bytes, reply + 10, 6);
    if (!flow_handle_valid(h)) return false;
    // Detailed outcomes must carry a consistent interface directory: handle, outcome count,
    // per-interface outcomes and an optional extension pointer.
    if (hdr.result & kResultDetailedOutcomes) {
        if (size < kControlHeaderBytes + 6 + 2) return false;
        const size_t outcomes = get_be16(reply + 16);
        const size_t base = kControlHeaderBytes + 6 + 2 + 2 * outcomes + 2;
        if (size < base) return false;
        const size_t extension = get_be16(reply + base - 2);
        if (extension != 0) {
            if (extension < base || (extension & 1) != 0 || size < extension + 12) return false;
            const size_t extension_end = extension + 2 * static_cast<size_t>(get_be16(reply + extension));
            if (extension_end < extension + 12 || size < extension_end) return false;
            const size_t detail_count = get_be16(reply + extension + 4);
            const size_t detail_pointer = get_be16(reply + extension + 6);
            if (detail_count != 0 && detail_pointer != 0) {
                const size_t array_end = detail_pointer + 2 * detail_count;
                if (detail_pointer < base || (detail_pointer & 1) != 0 || size < array_end) return false;
                if (detail_pointer < extension_end && array_end > extension) return false;
            }
        }
    }
    handle = h;
    return true;
}

bool is_reverse_keepalive(const uint8_t* data, size_t size) {
    if (size == 0) return true;
    static const char kTag[] = "KEEPALIVE";
    return size == 10 && data && std::memcmp(data, kTag, 10) == 0;
}

bool is_compact_keepalive(const uint8_t* data, size_t size) {
    return size == 2 && data && data[0] == 0x13 && data[1] == 0x37;
}

bool is_peer_keepalive(const uint8_t* data, size_t size) {
    return is_reverse_keepalive(data, size) || is_compact_keepalive(data, size);
}

} // namespace dante

} // namespace dante_vsc
