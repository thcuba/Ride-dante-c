// Unit tests for the portable audio core (compiled with cl, no test framework).
#include "../src/core/audio_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace dante_vsc;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static void test_format_roundtrip() {
    for (PcmFormat f : {PcmFormat::Int16, PcmFormat::Int24, PcmFormat::Int32, PcmFormat::Float32}) {
        const float vals[] = {-1.0f, -0.5f, 0.0f, 0.25f, 0.999f};
        const size_t n = sizeof(vals) / sizeof(vals[0]);
        std::vector<uint8_t> raw(n * bytes_per_sample(f));
        encode_interleaved(f, vals, n, raw.data());
        std::vector<float> back(n);
        decode_interleaved(f, raw.data(), n, back.data());
        const float tol = f == PcmFormat::Int16 ? 1.0f / 32768.0f + 1e-4f : 1e-3f;
        for (size_t i = 0; i < n; ++i) CHECK(std::fabs(back[i] - vals[i]) <= tol);
    }
    // Saturation clamps without wrapping.
    uint8_t raw[8];
    encode_sample(PcmFormat::Int16, 5.0f, raw);
    CHECK(decode_sample(PcmFormat::Int16, raw) > 0.999f);
    encode_sample(PcmFormat::Int16, -5.0f, raw);
    CHECK(decode_sample(PcmFormat::Int16, raw) == -1.0f);
    encode_sample(PcmFormat::Int24, 1.5f, raw);
    int32_t s24 = static_cast<int32_t>(raw[0]) | (static_cast<int32_t>(raw[1]) << 8) | (static_cast<int32_t>(raw[2]) << 16);
    CHECK(s24 == 8388607);
    encode_sample(PcmFormat::Int32, 1.5f, raw);
    int32_t s32;
    std::memcpy(&s32, raw, 4);
    CHECK(s32 == 2147483647);
}

static void test_buffer_and_rate_rules() {
    CHECK(is_valid_buffer_size(32));
    CHECK(is_valid_buffer_size(512));
    CHECK(is_valid_buffer_size(2048));
    CHECK(!is_valid_buffer_size(0));
    CHECK(!is_valid_buffer_size(48));
    CHECK(!is_valid_buffer_size(4096));
    CHECK(is_valid_sample_rate(48000.0));
    CHECK(is_valid_sample_rate(96000.0));
    CHECK(!is_valid_sample_rate(12345.0));
}

static void test_ring() {
    FloatRing ring(2, 8);
    CHECK(ring.available() == 0);
    float in[16];
    for (int i = 0; i < 16; ++i) in[i] = static_cast<float>(i);
    CHECK(ring.write(in, 12) == 8);
    CHECK(ring.available() == 8);
    float out[16] = {0};
    CHECK(ring.read(out, 5) == 5);
    for (int i = 0; i < 10; ++i) CHECK(out[i] == static_cast<float>(i));
    CHECK(ring.write(in, 5) == 5); // wraps
    float out2[16] = {0};
    CHECK(ring.read(out2, 10) == 8);
    for (int i = 0; i < 6; ++i) CHECK(out2[i] == static_cast<float>(10 + i));
    CHECK(ring.available() == 0);
}

static void test_rtp_packet_layout() {
    using namespace aes67;
    float stereo[4] = {0.0f, 1.0f, -1.0f, 0.5f}; // 2 frames, 2 channels
    RtpHeader hdr;
    hdr.marker = true;
    hdr.sequence = 0x1234;
    hdr.timestamp = 0x11223344;
    hdr.ssrc = 0xaabbccdd;
    uint8_t pkt[64];
    size_t n = encode_rtp_packet(hdr, PayloadEncoding::L16, stereo, 2, 2, pkt, sizeof(pkt));
    CHECK(n == 12 + 8);
    CHECK(pkt[0] == 0x80);
    CHECK(pkt[1] == (0x80 | 96));
    CHECK(pkt[2] == 0x12 && pkt[3] == 0x34);
    CHECK(pkt[4] == 0x11 && pkt[7] == 0x44);
    CHECK(pkt[8] == 0xaa && pkt[11] == 0xdd);
    // +1.0 saturates to 0.99996948 * 32767 -> 32766 / 32767
    int16_t s0 = static_cast<int16_t>((pkt[12] << 8) | pkt[13]);
    int16_t s1 = static_cast<int16_t>((pkt[14] << 8) | pkt[15]);
    CHECK(s0 == 0);
    CHECK(s1 == 32766);
    int16_t s3 = static_cast<int16_t>((pkt[18] << 8) | pkt[19]);
    CHECK(s3 == 16384);

    n = encode_rtp_packet(hdr, PayloadEncoding::L24, stereo, 2, 2, pkt, sizeof(pkt));
    CHECK(n == 12 + 12);
    CHECK(pkt[12] == 0x00 && pkt[13] == 0x00 && pkt[14] == 0x00);
    CHECK(pkt[15] == 0x7f && pkt[16] == 0xff && pkt[17] == 0xfe); // +1 clamped to 0.99999988 * 8388607
    CHECK(pkt[18] == 0x80 && pkt[19] == 0x00 && pkt[20] == 0x01); // -1.0 -> -8388607
    CHECK(pkt[21] == 0x40 && pkt[22] == 0x00 && pkt[23] == 0x00); // +0.5 rounds to 4194304

    RtpHeader parsed;
    size_t consumed = parse_rtp_header(pkt, n, parsed);
    CHECK(consumed == 12);
    CHECK(parsed.marker);
    CHECK(parsed.payload_type == 96);
    CHECK(parsed.sequence == 0x1234);
    CHECK(parsed.timestamp == 0x11223344);
    CHECK(parsed.ssrc == 0xaabbccdd);
    float decoded[4] = {0};
    size_t frames = decode_rtp_payload(pkt + consumed, n - consumed, PayloadEncoding::L24, 2, decoded, 2);
    CHECK(frames == 2);
    CHECK(std::fabs(decoded[0]) < 1e-6f);
    CHECK(std::fabs(decoded[1] - 1.0f) < 1e-6f);
    CHECK(std::fabs(decoded[2] + 1.0f) < 1e-6f);
    CHECK(std::fabs(decoded[3] - 0.5f) < 1e-6f);

    // Short/overflow handling.
    CHECK(encode_rtp_packet(hdr, PayloadEncoding::L16, stereo, 2, 2, pkt, 4) == 0);
    uint8_t bad[4] = {0x80, 0, 0, 0};
    CHECK(parse_rtp_header(bad, 4, parsed) == 0);

    StreamState st;
    uint8_t big[4096];
    float mono[200] = {0};
    st.sequence = 65534; // wraps
    auto r1 = packetize(st, PayloadEncoding::L24, mono, 1, 200, big, sizeof(big));
    CHECK(r1.total_bytes == 12 + 200 * 3);
    CHECK(r1.frames_consumed == 200);
    auto r2 = packetize(st, PayloadEncoding::L24, mono, 1, 200, big, sizeof(big));
    CHECK(r2.sequence == 65535);
    auto r3 = packetize(st, PayloadEncoding::L24, mono, 1, 200, big, sizeof(big));
    CHECK(r3.sequence == 0);
    CHECK(st.timestamp == 600);
    CHECK(st.sequence == 1);
}

int main() {
    test_format_roundtrip();
    test_buffer_and_rate_rules();
    test_ring();
    test_rtp_packet_layout();
    if (g_failures == 0) std::printf("audio_core: all tests passed\n");
    else std::printf("audio_core: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}