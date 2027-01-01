#include "audio_core.h"

#include <algorithm>
#include <cmath>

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

} // namespace dante_vsc
