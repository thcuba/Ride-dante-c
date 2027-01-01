// Unit tests for the portable audio core (compiled with cl, no test framework).
#include "../src/core/audio_core.h"

#include "../src/asio/asio_backend.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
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

static void test_dante_media_codec() {
    using namespace dante;
    uint32_t sec = 0, sub = 0;
    timestamp_to_seconds_subsec(48000 * 3 + 17, 48000, sec, sub);
    CHECK(sec == 3 && sub == 17);
    CHECK(timestamp_from_seconds_subsec(sec, sub, 48000) == 48000 * 3 + 17);

    // Stereo, 2 frames, S16: header + BE samples.
    const float stereo16[] = {1.0f, -1.0f, 0.5f, -0.5f};
    MediaHeader hdr;
    hdr.marker = kMediaMarker;
    timestamp_to_seconds_subsec(48000 * 2 + 100, 48000, hdr.seconds, hdr.subsec);
    uint8_t pkt[64] = {0};
    size_t n = encode_media_packet(hdr, MediaEncoding::S16, stereo16, 2, 2, pkt, sizeof(pkt));
    CHECK(n == kMediaHeaderBytes + 8);
    CHECK(pkt[0] == 0x02);
    CHECK(pkt[1] == 0 && pkt[2] == 0 && pkt[3] == 0 && pkt[4] == 2);
    CHECK(pkt[5] == 0 && pkt[6] == 0 && pkt[7] == 0 && pkt[8] == 100);
    CHECK(pkt[9] == 0x7f && pkt[10] == 0xff);
    CHECK(pkt[11] == 0x80 && pkt[12] == 0x00);
    CHECK(pkt[13] == 0x40 && pkt[14] == 0x00);
    CHECK(pkt[15] == 0xc0 && pkt[16] == 0x00);
    MediaHeader parsed;
    CHECK(parse_media_packet(pkt, n, parsed) == kMediaHeaderBytes);
    CHECK(parsed.marker == kMediaMarker && parsed.seconds == 2 && parsed.subsec == 100);
    CHECK(parse_media_packet(pkt, 8, parsed) == 0);

    // Round-trip and saturation for every wire encoding.
    for (MediaEncoding enc : {MediaEncoding::S16, MediaEncoding::S24, MediaEncoding::S32}) {
        const float vals[] = {-1.0f, -0.75f, 0.0f, 0.25f, 0.999f, 1.0f, 5.0f, -5.0f};
        const size_t samples = sizeof(vals) / sizeof(vals[0]);
        std::vector<uint8_t> buf(kMediaHeaderBytes + samples * media_sample_bytes(enc));
        size_t written = encode_media_packet(MediaHeader{}, enc, vals, 2, samples / 2, buf.data(), buf.size());
        CHECK(written == buf.size());
        float back[8] = {0};
        CHECK(decode_media_payload(buf.data() + kMediaHeaderBytes, written - kMediaHeaderBytes, enc, 2, back, 4) == 4);
        CHECK(media_payload_frames(written - kMediaHeaderBytes, enc, 2) == 4);
        const float tol = enc == MediaEncoding::S16 ? 1.0f / 32000.0f : 1.0f / 8000000.0f;
        for (size_t i = 0; i < samples; ++i) CHECK(std::fabs(back[i] - vals[i]) <= tol || vals[i] > 1.0f || vals[i] < -1.0f);
        CHECK(back[6] > 0.9999f && back[6] <= 1.0f);
        CHECK(back[7] < -0.9999f && back[7] >= -1.0f);
    }

    // Invalid inputs are rejected.
    float mono[700] = {0};
    std::vector<uint8_t> small(16);
    CHECK(encode_media_packet(MediaHeader{}, MediaEncoding::S16, stereo16, 2, 2, small.data(), 8) == 0);
    // 8 channels * 100 frames * S24 = 2400 payload bytes, above the 1400-byte budget.
    std::vector<uint8_t> big(kMediaHeaderBytes + 8 * 3 * 100);
    CHECK(encode_media_packet(MediaHeader{}, MediaEncoding::S24, mono, 8, 100, big.data(), big.size()) == 0);
    CHECK(encode_media_packet(MediaHeader{}, MediaEncoding::S24, mono, 0, 4, big.data(), big.size()) == 0);
    CHECK(encode_media_packet(MediaHeader{}, MediaEncoding::S24, mono, 1, 0, big.data(), big.size()) == 0);
    CHECK(media_payload_frames(10, MediaEncoding::S24, 0) == 0);
    float decoded[64] = {0};
    // 9 payload bytes as mono S24 = 3 samples, capped to 3 frames.
    const uint8_t nine[9] = {0x7f, 0xff, 0xff, 0x80, 0x00, 0x00, 0x40, 0x00, 0x00};
    CHECK(decode_media_payload(nine, 9, MediaEncoding::S24, 1, decoded, 3) == 3);
    CHECK(decoded[0] > 0.9999f && decoded[0] <= 1.0f);
    CHECK(decoded[1] == -1.0f && decoded[2] == 0.5f);
    CHECK(decode_media_payload(nine, 9, MediaEncoding::S24, 1, decoded, 2) == 2); // max_frames cap
    // Partial trailing frame is ignored, not over-read.
    float partial[4] = {0};
    const uint8_t five[5] = {0x00, 0x00, 0x01, 0x00, 0x00};
    CHECK(decode_media_payload(five, 5, MediaEncoding::S24, 2, partial, 3) == 0); // < one stereo frame
    float partial2[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
    CHECK(decode_media_payload(five, 5, MediaEncoding::S24, 1, partial2, 3) == 1); // 1 frame, trailing 2 bytes ignored
    CHECK(partial2[0] > 0.0f && partial2[0] < 1.0e-6f && partial2[1] == -1.0f);
}

static void test_dante_flow_control() {
    using namespace dante;
    // Header decode and reply ownership.
    ControlHeader hdr;
    const uint8_t req_hdr[10] = {0x11, 0x02, 0x00, 0x10, 0x12, 0x34, 0x01, 0x00, 0x00, 0x00};
    CHECK(parse_control_header(req_hdr, 10, hdr) == false); // declared 16 != 10
    uint8_t sized[16] = {0};
    std::memcpy(sized, req_hdr, 10);
    sized[3] = 16;
    CHECK(parse_control_header(sized, 16, hdr));
    CHECK(hdr.revision == 0x1102 && hdr.declared_length == 16 && hdr.sequence == 0x1234 && hdr.operation == 0x0100 && hdr.result == 0);
    CHECK(parse_control_header(sized, 9, hdr) == false);
    ControlHeader reply = hdr;
    reply.sequence = 1;
    reply.result = 1;
    CHECK(!control_reply_owns(hdr, reply)); // wrong sequence
    reply.sequence = hdr.sequence;
    CHECK(control_reply_owns(hdr, reply));
    reply.result = 0;
    CHECK(!control_reply_owns(hdr, reply)); // a request is not a reply
    reply.result = 1;
    reply.operation = kOpStopFlow;
    CHECK(!control_reply_owns(hdr, reply));
    reply.operation = kOpRequestFlow;
    reply.revision = 0x1101;
    CHECK(!control_reply_owns(hdr, reply));

    // Allocate request layout (2 channels).
    const uint16_t slots[2] = {1, 0};
    FlowRequest fr;
    fr.receiver_hostname = "rx-host";
    fr.receiver_flow_name = "flow-a";
    fr.rx_port = 4321;
    fr.rx_ip[0] = 192; fr.rx_ip[1] = 168; fr.rx_ip[2] = 1; fr.rx_ip[3] = 20;
    fr.sample_rate = 48000;
    fr.bytes_per_sample = 3;
    fr.fpp = 32;
    fr.channel_ids = slots;
    fr.channel_count = 2;
    uint8_t out[kMaxControlBytes + 16] = {0};
    size_t n = build_flow_request(fr, 7, out, sizeof(out));
    // extension = 32, hostname = 52, flow_name = 60, "flow-a\0" -> 67 -> align 8 -> endpoint 72, total 80.
    CHECK(n == 80);
    CHECK(out[0] == 0x11 && out[1] == 0x02 && out[2] == 0 && out[3] == 80);
    CHECK(out[4] == 0 && out[5] == 7 && out[6] == 0x01 && out[7] == 0x00 && out[8] == 0 && out[9] == 0);
    CHECK(out[10] == 0 && out[11] == 52);
    CHECK(out[12] == 0 && out[13] == 0 && out[14] == 0xbb && out[15] == 0x80); // 48000
    CHECK(out[16] == 0 && out[17] == 0 && out[18] == 0 && out[19] == 24);
    CHECK(out[20] == 0 && out[21] == 1);
    CHECK(out[22] == 0 && out[23] == 2);
    CHECK(out[24] == 0 && out[25] == 72);
    CHECK(out[26] == 0 && out[27] == 1 && out[28] == 0 && out[29] == 0);
    CHECK(out[30] == 0 && out[31] == 32); // trailing word of the slot directory = extension offset
    CHECK(out[32] == 10 && out[33] == 0 && out[34] == 0 && out[35] == 2); // sub-block count at extension+2
    CHECK(out[36] == 0 && out[37] == 32); // fpp at extension+4
    CHECK(out[38] == 0 && out[39] == 60); // flow name offset at extension+6
    CHECK(std::memcmp(out + 52, "rx-host", 8) == 0 && out[59] == 0);
    CHECK(std::memcmp(out + 60, "flow-a", 7) == 0 && out[66] == 0);
    CHECK(out[72] == 8 && out[73] == 2 && out[74] == 0x10 && out[75] == 0xe1);
    CHECK(out[76] == 192 && out[77] == 168 && out[78] == 1 && out[79] == 20);

    // Validation mirrors receiver-side requirements.
    FlowRequest bad = fr;
    const uint16_t none[2] = {0, 0};
    bad.channel_ids = none;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.channel_count = 0;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.fpp = 0;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.rx_port = 0;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.rx_ip[0] = 0; bad.rx_ip[1] = 0; bad.rx_ip[2] = 0; bad.rx_ip[3] = 0;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.rx_ip[0] = 239; bad.rx_ip[1] = 255; bad.rx_ip[2] = 255; bad.rx_ip[3] = 250;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.bytes_per_sample = 5;
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.receiver_hostname = "";
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    bad = fr; bad.receiver_flow_name = "";
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0);
    CHECK(build_flow_request(fr, 1, out, 79) == 0); // capacity too small
    CHECK(build_flow_request(fr, 1, out, 80) == 80);
    std::string long_name(1400, 'x');
    bad = fr; bad.receiver_flow_name = long_name.c_str();
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) == 0); // 1400-byte name overflows the 1400-byte budget
    std::string ok_name(300, 'y');
    bad = fr; bad.receiver_flow_name = ok_name.c_str();
    CHECK(build_flow_request(bad, 1, out, sizeof(out)) > 0); // long but within budget
    // Names without NUL inside: the terminating NUL is written at the next offset, nothing is clobbered.
    bad = fr; bad.receiver_hostname = "rx-host-with-a-longer-name";
    n = build_flow_request(bad, 2, out, sizeof(out));
    CHECK(n > 80 && out[n - 8] == 8 && out[n - 7] == 2 && out[10] == 0 && out[11] == static_cast<uint8_t>(32 + 20));

    // Stop and update framing.
    FlowHandle h;
    h.bytes[0] = 0x20; h.bytes[1] = 0x03; h.bytes[2] = 0x30; h.bytes[3] = 0x75; h.bytes[4] = 0x20; h.bytes[5] = 0x32;
    CHECK(flow_handle_valid(h));
    n = build_flow_stop(h, 9, out, sizeof(out));
    CHECK(n == 16);
    CHECK(out[0] == 0x11 && out[1] == 0x02 && out[2] == 0 && out[3] == 16 && out[5] == 9 && out[7] == 0x01 && out[9] == 0);
    CHECK(std::memcmp(out + 10, h.bytes, 6) == 0);
    CHECK(build_flow_stop(FlowHandle{}, 9, out, sizeof(out)) == 0);
    const uint16_t upd[2] = {3, 4};
    n = build_flow_update(h, upd, 2, 10, out, sizeof(out));
    CHECK(n == 10 + 6 + 2 + 4);
    CHECK(out[7] == 0x02 && out[3] == 22 && out[10] == 0x20 && out[16] == 0 && out[17] == 2);
    CHECK(out[18] == 0 && out[19] == 3 && out[20] == 0 && out[21] == 4);
    CHECK(build_flow_update(FlowHandle{}, upd, 2, 10, out, sizeof(out)) == 0);

    // Allocation reply parsing.
    uint8_t reply_pkt[32] = {0};
    reply_pkt[0] = 0x11; reply_pkt[1] = 0x02; reply_pkt[2] = 0; reply_pkt[3] = 16;
    reply_pkt[4] = 0; reply_pkt[5] = 0xaa; reply_pkt[6] = 0x01; reply_pkt[7] = 0x00;
    reply_pkt[8] = 0; reply_pkt[9] = 1;
    std::memcpy(reply_pkt + 10, h.bytes, 6);
    FlowHandle got;
    CHECK(parse_allocation_reply(reply_pkt, 16, 0xaa, got));
    CHECK(std::memcmp(got.bytes, h.bytes, 6) == 0);
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xab, got)); // sequence mismatch
    reply_pkt[9] = 0;
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xaa, got)); // result 0
    reply_pkt[9] = 0x03;
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xaa, got)); // error code carries no handle
    reply_pkt[9] = 1;
    std::memset(reply_pkt + 10, 0, 6); // zeroed handle -> invalid
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xaa, got));
    std::memcpy(reply_pkt + 10, h.bytes, 6);
    reply_pkt[7] = 0x02; // wrong operation
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xaa, got));
    CHECK(!parse_allocation_reply(reply_pkt, 12, 0xaa, got)); // short
    reply_pkt[7] = 0x00;
    // Detailed-outcomes reply (result bit 0x8000): handle, interface count, outcomes, extension pointer.
    reply_pkt[8] = 0x80; reply_pkt[9] = 0x01; // result 0x8001
    reply_pkt[16] = 0x00; reply_pkt[17] = 0x02; // 2 interface outcomes -> base = 10+6+2+4+2 = 24
    CHECK(!parse_allocation_reply(reply_pkt, 16, 0xaa, got)); // directory truncated
    uint8_t detailed[48] = {0};
    std::memcpy(detailed, reply_pkt, 18);
    detailed[2] = 0; detailed[3] = sizeof(detailed);
    detailed[18] = 0; detailed[19] = 1; // interface 0 outcome
    detailed[20] = 0; detailed[21] = 0; // interface 1 outcome
    detailed[22] = 0; detailed[23] = 0; // no extension
    CHECK(parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    CHECK(std::memcmp(got.bytes, h.bytes, 6) == 0);
    // Misaligned or overlapping extension pointers are rejected; a valid one is accepted.
    detailed[23] = 25;
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got)); // odd pointer
    detailed[22] = 0; detailed[23] = 20;
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got)); // below base
    detailed[30] = 0; detailed[31] = 26; // even and >= base 24: extension starts at 26
    detailed[26] = 0; detailed[27] = 6; // 6 words -> end = 26 + 12 = 38
    detailed[28] = 0; detailed[29] = 2; // detail count 2, pointer 26 -> overlap/truncated
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    detailed[28] = 0; detailed[29] = 0;
    detailed[30] = 0; detailed[31] = 0;
    detailed[26] = 0; detailed[27] = 0;
    detailed[22] = 0; detailed[23] = 24;
    detailed[24] = 0; detailed[25] = 0; // zero-word extension is too short for the mandatory 12 bytes
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    // A non-zero extension must be at least 12 bytes up to its declared word extent.
    detailed[24] = 0; detailed[25] = 6; // end = 24 + 12 = 36
    detailed[22] = 0; detailed[23] = 24;
    CHECK(parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    detailed[25] = 2; // end 28 < 36: required fields omitted
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    detailed[25] = 7; // end = 24 + 14 = 38
    CHECK(parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    // Channel detail array overlapping the extension prefix is rejected; outside it is accepted.
    detailed[24] = 0; detailed[25] = 6;
    detailed[28] = 0; detailed[29] = 2; // detail count
    detailed[30] = 0; detailed[31] = 25; // pointer inside the extension -> overlap
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    detailed[30] = 0; detailed[31] = 36; // immediately after the extension
    detailed[36] = 0; detailed[37] = 9; detailed[38] = 0; detailed[39] = 10;
    CHECK(parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
    detailed[31] = 46; // even and outside the extension, but the detail array runs past the datagram
    CHECK(!parse_allocation_reply(detailed, sizeof(detailed), 0xaa, got));
}

static void test_dante_keepalive_framing() {
    using namespace dante;
    const uint8_t tag[10] = {'K', 'E', 'E', 'P', 'A', 'L', 'I', 'V', 'E', '\0'};
    const uint8_t compact[2] = {0x13, 0x37};
    const uint8_t junk[3] = {'K', 'E', 'E'};
    CHECK(is_reverse_keepalive(tag, 10));
    CHECK(is_reverse_keepalive(nullptr, 0));
    CHECK(!is_reverse_keepalive(tag, 9));
    CHECK(!is_reverse_keepalive(tag, 11));
    CHECK(!is_reverse_keepalive(junk, 3));
    CHECK(is_compact_keepalive(compact, 2));
    CHECK(!is_compact_keepalive(tag, 10));
    CHECK(is_peer_keepalive(tag, 10) && is_peer_keepalive(compact, 2) && is_peer_keepalive(nullptr, 0));
    CHECK(!is_peer_keepalive(junk, 3));
    CHECK(kKeepaliveIntervalMs == 250 && kDefaultMediaPort == 4321 && kFlowControlPort == 4455);
}

#ifdef _WIN32
static bool write_file(const std::string& path, const std::string& body) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    fwrite(body.data(), 1, body.size(), f);
    fclose(f);
    return true;
}

static void clear_bridge_env() {
    for (const char* n : {"DANTE_ASIO_CONFIG", "LOCALAPPDATA", "DANTE_ASIO_BACKEND", "DANTE_ASIO_INPUT_CHANNELS",
                          "DANTE_ASIO_OUTPUT_CHANNELS", "DANTE_ASIO_TX_PORT", "DANTE_ASIO_RX_PORT", "DANTE_ASIO_TX_HOST",
                          "DANTE_ASIO_PAYLOAD", "DANTE_ASIO_SAMPLE_RATE", "DANTE_ASIO_BUFFER_SIZE", "DANTE_ASIO_FORMAT"}) {
        SetEnvironmentVariableA(n, nullptr);
    }
}

static void test_bridge_config_file() {
    using namespace dante_vsc;
    char tmpDir[MAX_PATH + 1] = {0};
    CHECK(GetTempPathA(MAX_PATH, tmpDir) > 0);
    std::string dir = tmpDir;
    if (!dir.empty() && dir.back() != '\\') dir += "\\";
    dir += "dante_vsc_test_" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(dir.c_str(), nullptr);
    const std::string custom = dir + "\\custom.json";
    const std::string defDir = dir + "\\localappdata";
    CreateDirectoryA(defDir.c_str(), nullptr);
    CreateDirectoryA((defDir + "\\AES67VirtualSoundcard").c_str(), nullptr);
    const std::string defPath = defDir + "\\AES67VirtualSoundcard\\asio-bridge.json";

    // Flat JSON as written by the Virtual Soundcard native bridge (with UTF-8 BOM).
    const std::string json =
        "\xEF\xBB\xBF{\n"
        "  \"backend\": \"aes67\",\n"
        "  \"tx_host\": \"127.0.0.1\",\n"
        "  \"tx_port\": 47120,\n"
        "  \"rx_port\": 47121,\n"
        "  \"payload\": \"l24\",\n"
        "  \"input_channels\": 4,\n"
        "  \"output_channels\": 2,\n"
        "  \"sample_rate\": 48000,\n"
        "  \"ssrc\": 1,\n"
        "  \"format\": \"int24\",\n"
        "  \"buffer_size\": 256\n"
        "}\n";
    CHECK(write_file(custom, json));
    CHECK(write_file(defPath, "{\"tx_port\": 5555, \"input_channels\": 6, \"format\": \"float32\", \"PAYLOAD\": \"L24\"}"));

    clear_bridge_env();
    SetEnvironmentVariableA("DANTE_ASIO_CONFIG", custom.c_str());
    std::string v;
    CHECK(read_bridge_setting("DANTE_ASIO_TX_PORT", v) && v == "47120");
    CHECK(read_bridge_setting("DANTE_ASIO_OUTPUT_CHANNELS", v) && v == "2");
    CHECK(read_bridge_setting("DANTE_ASIO_TX_HOST", v) && v == "127.0.0.1");
    CHECK(read_bridge_setting("DANTE_ASIO_PAYLOAD", v) && v == "l24");
    CHECK(!read_bridge_setting("DANTE_ASIO_BUFFER_SIZE", v) || v == "256"); // chiave snake_case minuscola
    CHECK(read_bridge_setting("DANTE_ASIO_BUFFER_SIZE", v) && v == "256");

    // Le variabili d'ambiente hanno precedenza sul file.
    SetEnvironmentVariableA("DANTE_ASIO_TX_PORT", "6000");
    CHECK(read_bridge_setting("DANTE_ASIO_TX_PORT", v) && v == "6000");
    clear_bridge_env();
    SetEnvironmentVariableA("DANTE_ASIO_CONFIG", custom.c_str());

    BackendConfig cfg{};
    std::string error;
    CHECK(backend_config_from_env(cfg, error) == "aes67");
    CHECK(error.empty());
    CHECK(cfg.input_channels == 4 && cfg.output_channels == 2);
    CHECK(cfg.tx_port == 47120 && cfg.rx_port == 47121);
    CHECK(cfg.tx_host == "127.0.0.1");
    CHECK(cfg.payload == aes67::PayloadEncoding::L24);
    CHECK(cfg.ssrc == 1);

    // Fallback: %LOCALAPPDATA%\\AES67VirtualSoundcard\\asio-bridge.json, chiavi case-insensitive.
    clear_bridge_env();
    SetEnvironmentVariableA("LOCALAPPDATA", defDir.c_str());
    CHECK(read_bridge_setting("DANTE_ASIO_TX_PORT", v) && v == "5555");
    CHECK(read_bridge_setting("DANTE_ASIO_INPUT_CHANNELS", v) && v == "6");
    CHECK(read_bridge_setting("DANTE_ASIO_FORMAT", v) && v == "float32");
    CHECK(read_bridge_setting("DANTE_ASIO_PAYLOAD", v) && v == "L24");

    // File assente: nessuna impostazione, il driver resta sui default.
    DeleteFileA(custom.c_str());
    DeleteFileA(defPath.c_str());
    clear_bridge_env();
    SetEnvironmentVariableA("LOCALAPPDATA", defDir.c_str());
    CHECK(!read_bridge_setting("DANTE_ASIO_TX_PORT", v));
    BackendConfig defaults{};
    error.clear();
    CHECK(backend_config_from_env(defaults, error) == "loopback");
    CHECK(error.empty());
    CHECK(defaults.input_channels == 16 && defaults.output_channels == 16 && defaults.tx_port == 5004 && defaults.sample_rate == 48000.0);

    RemoveDirectoryA((defDir + "\\AES67VirtualSoundcard").c_str());
    RemoveDirectoryA(defDir.c_str());
    RemoveDirectoryA(dir.c_str());
    clear_bridge_env();
}
#endif

int main() {
    test_format_roundtrip();
    test_buffer_and_rate_rules();
    test_ring();
    test_rtp_packet_layout();
    test_dante_media_codec();
    test_dante_flow_control();
    test_dante_keepalive_framing();
#ifdef _WIN32
    test_bridge_config_file();
#endif
    if (g_failures == 0) std::printf("audio_core: all tests passed\n");
    else std::printf("audio_core: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}