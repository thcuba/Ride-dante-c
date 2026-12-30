#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <unistd.h>
#endif

#include "dante/activator_modules.hpp"
#include "dante/aes67_engine.hpp"
#include "dante/audio_bridge.hpp"
#include "dante/engine.hpp"
#include "dante/http_server.hpp"
#include "dante/json.hpp"
#include "dante/mdns_embedded_bridge.h"
#include "dante/subnet_scanner.hpp"
#include "dante/udp_socket.hpp"
#include "dante/update.hpp"
#include "dante/vsoundcard_service.hpp"
#include "dante/wire.hpp"

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const std::string& label) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << label << "\n";
    }
}

void test_json() {
    auto res = dante::json::parse(R"({"name":"Mix-1","rate":48000,"ok":true,"arr":[1,2,3],"n":null})");
    check(res.ok, "json parse succeeds");
    const auto& parsed = res.value;
    check(parsed.at_or_null("name").as_string() == "Mix-1", "json string field");
    check(parsed.at_or_null("rate").as_int() == 48000, "json int field");
    check(parsed.at_or_null("ok").as_bool() == true, "json bool field");
    const auto& arr = parsed.at_or_null("arr").as_array();
    check(arr.size() == 3 && arr[2].as_int() == 3, "json array access");
    check(parsed.at_or_null("n").is_null(), "json null value");

    std::string serialized = parsed.dump();
    auto roundtrip = dante::json::parse(serialized);
    check(roundtrip.ok, "json roundtrip parse");
    check(roundtrip.value.at_or_null("name").as_string() == "Mix-1", "json roundtrip value");
}

void test_wire() {
    using namespace dante::wire;
    check(is_strict_ipv4("192.168.1.10"), "strict ipv4 valid");
    check(!is_strict_ipv4("192.168.1.999"), "strict ipv4 rejects >255");
    check(!is_strict_ipv4("192.168.1.10;ls"), "strict ipv4 rejects injection");

    check(is_allowed_dante_target_ip("10.0.0.5"), "allow RFC1918 10.x");
    check(is_allowed_dante_target_ip("172.16.10.1"), "allow RFC1918 172.16.x");
    check(is_allowed_dante_target_ip("192.168.1.20"), "allow RFC1918 192.168.x");
    check(is_allowed_dante_target_ip("127.0.0.1"), "allow loopback");
    check(is_allowed_dante_target_ip("169.254.10.5"), "allow link-local");
    check(!is_allowed_dante_target_ip("169.254.169.254"), "block cloud metadata");
    check(!is_allowed_dante_target_ip("8.8.8.8"), "block public IP");

    check(is_allowed_multicast_ipv4("239.69.1.10"), "allow multicast 239.x");
    check(!is_allowed_multicast_ipv4("192.168.1.10"), "reject unicast as multicast");
    check(is_allowed_aes67_prefix("239.69"), "allow aes67 prefix");
    check(is_valid_dante_label("FOH-Left_1"), "valid dante label");
    check(!is_valid_dante_label("bad@label"), "invalid dante label");
    check(is_valid_pin("1234"), "valid pin");
    check(!is_valid_pin("12a4"), "invalid pin");

    auto name_pkt = encode_arc_get_device_name(42);
    auto hdr = decode_arc_header(name_pkt);
    check(hdr.valid && hdr.sequence_id == 42 && hdr.opcode == arc_opcode::GET_DEVICE_NAME, "ARC header roundtrip");

    std::vector<uint8_t> name_payload = {'M', 'i', 'x', 'e', 'r', 0};
    auto name_reply = make_arc_reply(42, arc_opcode::GET_DEVICE_NAME, 0x0001, name_payload);
    auto decoded_name = decode_arc_device_name_reply(name_reply);
    check(decoded_name.has_value() && *decoded_name == "Mixer", "ARC device name decode");

    std::vector<uint8_t> count_payload = {0x00, 0x08, 0x00, 0x04};
    auto count_reply = make_arc_reply(43, arc_opcode::GET_CHANNEL_COUNT, 0x0001, count_payload);
    auto counts = decode_arc_channel_count_reply(count_reply);
    check(counts.has_value() && counts->first == 8 && counts->second == 4, "ARC channel count decode");

    ConMonTelemetryData tm;
    tm.temperature_c = 42.5;
    tm.uptime_hours = 12.25;
    tm.offset_us = 0.4;
    tm.jitter_us = 1.2;
    tm.frequency_offset_ppm = -0.3;
    tm.primary_link_up = true;
    tm.primary_speed_mbps = 1000;
    tm.rx_errors = 3;
    tm.latency_histogram = {10, 20, 30, 4, 0, 0};
    tm.tx_levels_db = {-20, -24};
    tm.rx_levels_db = {-30, -96};

    auto tm_reply = encode_conmon_telemetry_reply(7, tm);
    auto tm_dec = decode_conmon_telemetry_reply(tm_reply);
    check(tm_dec.has_value(), "ConMon telemetry decode succeeds");
    check(tm_dec && std::abs(tm_dec->temperature_c - 42.5) < 0.2, "ConMon temp roundtrip");
    check(tm_dec && tm_dec->primary_link_up && tm_dec->primary_speed_mbps == 1000, "ConMon link roundtrip");
    check(tm_dec && tm_dec->tx_levels_db.size() == 2 && tm_dec->tx_levels_db[0] == -20, "ConMon tx meters");

    auto mdns_q = build_mdns_ptr_query_bytes("_netaudio-arc._udp.local");
    check(mdns_q.size() > 12 && mdns_q[5] == 1, "mDNS PTR query built");

    // ARC / ConMon layout version table & nearest-known-at-or-below fallback
    auto l_legacy = resolve_arc_layout(0x2729);
    auto l_def = resolve_arc_layout(0x27ff);
    auto l_2809 = resolve_arc_layout(0x2809);
    auto l_fb_280e = resolve_arc_layout(0x280e);
    auto l_fb_2750 = resolve_arc_layout(0x2750);
    check(l_legacy && l_legacy->exact && !l_legacy->fallback && std::string(l_legacy->profile.id) == "arc-legacy-2729", "ARC exact 0x2729");
    check(l_def && l_def->exact && std::string(l_def->profile.id) == "arc-27ff", "ARC exact 0x27FF");
    auto l_2801 = resolve_arc_layout(0x2801);
    auto l_280c = resolve_arc_layout(0x280c);
    auto l_280f = resolve_arc_layout(0x280f);
    auto l_fb_2808 = resolve_arc_layout(0x2808);
    auto l_fb_2810 = resolve_arc_layout(0x2810);
    check(l_2801 && l_2801->exact && std::string(l_2801->profile.id) == "arc-2801", "ARC exact 0x2801");
    check(l_280c && l_280c->exact && std::string(l_280c->profile.id) == "arc-280c", "ARC exact 0x280C");
    check(l_280f && l_280f->exact && std::string(l_280f->profile.id) == "arc-280f", "ARC exact 0x280F");
    check(l_fb_2808 && l_fb_2808->fallback && std::string(l_fb_2808->profile.id) == "arc-2801", "ARC fallback 0x2808 -> 0x2801");
    check(l_fb_2810 && l_fb_2810->fallback && std::string(l_fb_2810->profile.id) == "arc-280f", "ARC fallback 0x2810 -> 0x280F");
    check(l_2809 && l_2809->exact && std::string(l_2809->profile.id) == "arc-2809", "ARC exact 0x2809");
    check(l_fb_280e && !l_fb_280e->exact && l_fb_280e->fallback && std::string(l_fb_280e->profile.id) == "arc-280c", "ARC fallback 0x280E -> 0x280C");
    check(l_fb_2750 && l_fb_2750->fallback && std::string(l_fb_2750->profile.id) == "arc-legacy-2729", "ARC fallback 0x2750 -> 0x2729");
    auto l_fb_272a = resolve_arc_layout(0x272a);
    auto l_fb_2800 = resolve_arc_layout(0x2800);
    auto l_fb_28ff = resolve_arc_layout(0x28ff);
    check(l_fb_272a && l_fb_272a->fallback && std::string(l_fb_272a->profile.id) == "arc-legacy-2729", "ARC fallback 0x272A -> 0x2729");
    check(l_fb_2800 && l_fb_2800->fallback && std::string(l_fb_2800->profile.id) == "arc-27ff", "ARC fallback 0x2800 -> 0x27FF");
    check(l_fb_28ff && l_fb_28ff->fallback && std::string(l_fb_28ff->profile.id) == "arc-280f", "ARC fallback 0x28FF -> 0x280F");
    check(!resolve_arc_layout(0x2700).has_value(), "ARC reject 0x2700 below minimum 0x2729");
    check(!resolve_arc_layout(0x2728).has_value(), "ARC reject 0x2728 just below 0x2729");
    check(!resolve_arc_layout(0x4e4f).has_value(), "ARC reject non-ARC garbage");
    check(!resolve_arc_layout(0x2900).has_value(), "ARC reject out-of-range 0x2900");

    auto reply_280e = count_reply;
    reply_280e[0] = 0x28;
    reply_280e[1] = 0x0e;
    auto hdr_280e = decode_arc_header(reply_280e);
    check(hdr_280e.valid && hdr_280e.protocol_version == 0x280e && hdr_280e.layout_id == "arc-280c" && hdr_280e.layout_fallback, "ARC header fallback metadata");
    auto counts_280e = decode_arc_channel_count_reply(reply_280e);
    check(counts_280e.has_value() && counts_280e->first == 8 && counts_280e->second == 4, "ARC count decode with 0x280E fallback");

    auto cm_ok = resolve_conmon_layout(0xffff);
    check(cm_ok && cm_ok->exact && std::string(cm_ok->profile.id) == "conmon-dcl-ffff", "ConMon exact 0xFFFF");
    check(!resolve_conmon_layout(0x1234).has_value(), "ConMon reject unknown header");

    // Reject header/table-aliasing string pool offsets
    auto bad_tx = make_arc_reply(1, arc_opcode::GET_TX_CHANNELS, 0x0000, {0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 'A', 0});
    auto bad_tx_res = decode_arc_tx_channels_reply(bad_tx);
    check(bad_tx_res.size() == 1 && bad_tx_res[0].id == 1 && bad_tx_res[0].label == "01", "ARC TX rejects header-aliasing offset");

    auto bad_rx = make_arc_reply(2, arc_opcode::GET_RX_CHANNELS, 0x0000, {0x00, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x04, 0x00, 0x0c, 'B', 0});
    auto bad_rx_res = decode_arc_rx_channels_reply(bad_rx);
    check(bad_rx_res.size() == 1 && bad_rx_res[0].id == 1 && bad_rx_res[0].label == "01" &&
          !bad_rx_res[0].tx_channel_label.has_value() && !bad_rx_res[0].tx_device_name.has_value(),
          "ARC RX rejects header/table-aliasing offsets");

    // Reject nullptr header safely and reject NACK status codes on all ARC reply decoders
    auto null_hdr = decode_arc_header(nullptr, 10);
    check(!null_hdr.valid && null_hdr.length == 0, "ARC header nullptr guard");
    auto nack_name = make_arc_reply(3, arc_opcode::GET_DEVICE_NAME, 0x0002, {'E', 'R', 'R', 0});
    check(!decode_arc_device_name_reply(nack_name).has_value(), "ARC device name rejects NACK");
    auto nack_tx = make_arc_reply(4, arc_opcode::GET_TX_CHANNELS, 0x0002, {0x00, 0x01, 0x00, 0x01, 0x00, 0x10, 'A', 0});
    check(decode_arc_tx_channels_reply(nack_tx).empty(), "ARC TX rejects NACK");
    auto nack_rx = make_arc_reply(5, arc_opcode::GET_RX_CHANNELS, 0x0002, {0x00, 0x01, 0x00, 0x01, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 'B', 0});
    check(decode_arc_rx_channels_reply(nack_rx).empty(), "ARC RX rejects NACK");
}

void test_subnet_scanner() {
    using namespace dante::scanner;
    auto p1 = parse_subnet_cidr("192.168.10.55/24");
    check(p1.ok && p1.network_ip == "192.168.10.0" && p1.normalized_cidr == "192.168.10.0/24", "CIDR normalization");

    auto e_single = expand_allowed_subnet_targets("127.0.0.1/32");
    check(e_single.ok && e_single.targets.size() == 1 && e_single.targets[0] == "127.0.0.1", "CIDR /32 loopback");

    auto e_bad_pub = expand_allowed_subnet_targets("8.8.8.0/24");
    check(!e_bad_pub.ok, "reject public CIDR");

    auto e_too_big = expand_allowed_subnet_targets("10.0.0.0/16");
    check(!e_too_big.ok, "reject CIDR broader than /24");

    auto e_24 = expand_allowed_subnet_targets("192.168.1.0/24");
    check(e_24.ok && e_24.targets.size() == 254, "CIDR /24 expands to 254 hosts");

    auto derived = derive_local_subnet_cidr("192.168.4.12", "255.255.255.0");
    check(derived.has_value() && *derived == "192.168.4.0/24", "derive local subnet CIDR");
}

void test_engine() {
    using namespace dante;
    check(engine::validate_device_name("Stage-Box", {"FOH"}).valid, "valid device name");
    check(!engine::validate_device_name("FOH", {"FOH"}).valid, "reject duplicate device name");
    check(!engine::validate_device_name("-bad", {}).valid, "reject leading hyphen");

    DanteDevice tx;
    tx.id = "d1";
    tx.name = "Stagebox";
    tx.sample_rate = 48000;
    tx.encoding = AudioEncoding::PCM24;
    tx.max_tx_flows = 4;
    tx.max_rx_flows = 4;
    tx.primary_net.ip = "192.168.1.10";
    tx.primary_net.subnet_mask = "255.255.255.0";
    tx.primary_net.mac = "00:1d:c1:00:00:01";
    tx.primary_net.link_up = true;
    tx.clock.preferred_leader = true;
    tx.clock.priority1 = 100;
    tx.tx_channels = {{1, "Mic-1", -20.0}, {2, "Mic-2", -35.0}, {3, "Mic-3", std::nullopt}};
    tx.rx_channels = {{1, "Ret-1", std::nullopt}};

    DanteDevice rx;
    rx.id = "d2";
    rx.name = "Console";
    rx.sample_rate = 48000;
    rx.encoding = AudioEncoding::PCM24;
    rx.max_tx_flows = 4;
    rx.max_rx_flows = 4;
    rx.primary_net.ip = "192.168.1.20";
    rx.primary_net.subnet_mask = "255.255.255.0";
    rx.primary_net.mac = "00:1d:c1:00:00:02";
    rx.primary_net.link_up = true;
    rx.tx_channels = {{1, "Out-1", std::nullopt}};
    rx.rx_channels = {{1, "In-1", std::nullopt}, {2, "In-2", std::nullopt}};
    rx.subscriptions = {{1, "Stagebox", "Mic-1", "2026-01-01T00:00:00Z"}};

    auto clocks = engine::compute_clock_states({tx, rx});
    check(clocks["d1"].role == ClockRole::Leader, "BMCA preferred leader");
    check(clocks["d2"].role == ClockRole::Follower, "BMCA follower");

    auto bw = engine::calculate_stream_bandwidth_mbps(4, 48000, AudioEncoding::PCM24);
    check(bw > 4.0 && bw < 6.0, "bandwidth estimate realistic");

    auto resolved = engine::resolve_all_subscriptions({tx, rx});
    check(resolved.size() == 1 && resolved[0].status == SubscriptionStatus::Connected, "subscription resolves connected");

    auto xml = engine::export_preset_xml({tx, rx}, "TestShow");
    auto parsed_xml = engine::parse_preset_xml(xml);
    check(parsed_xml.ok && parsed_xml.preset_name == "TestShow" && parsed_xml.devices.size() == 2, "XML preset roundtrip");

    auto diag = engine::compute_diagonal_patch_targets(tx, 1, rx, 1, true, 4);
    check(diag.size() == 2 && diag[1].tx_channel_id == 2 && diag[1].rx_channel_id == 2, "diagonal patch targets");

    check(engine::classify_signal_dot(-20.0, true) == "signal", "signal dot signal");
    check(engine::classify_signal_dot(-2.0, true) == "clip", "signal dot clip");
    check(engine::classify_signal_dot(-70.0, true) == "idle", "signal dot idle");
    check(engine::classify_signal_dot(std::nullopt, false) == "off", "signal dot off");
}

void test_update() {
    using namespace dante::update;
    check(compare_semver("v1.2.3", "1.2.3") == 0, "semver equal");
    check(is_newer_version("1.3.0", "1.2.9"), "semver newer minor");
    check(!is_newer_version("1.2.0-beta.1", "1.2.0"), "semver prerelease older than release");
    check(is_loopback_address("127.0.0.1") && is_loopback_address("::1"), "loopback check");
    check(!is_loopback_address("192.168.1.5"), "non-loopback rejected");

    // FIPS 180-4 SHA-256 test vector for "abc"
    check(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 FIPS abc");

    auto sc = parse_sha256_sidecar(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  dante-linux.tar.gz\n",
        "dante-linux.tar.gz"
    );
    check(sc.has_value() && sc->filename == "dante-linux.tar.gz", "sha256 sidecar parse");

    check(is_trusted_download_url(
        "https://github.com/thcuba/Ride-dante/releases/download/v1.0.0/app.tar.gz",
        "v1.0.0",
        "app.tar.gz"
    ), "trusted GitHub release URL");
    check(!is_trusted_download_url("https://evil.example/app.tar.gz", "v1.0.0", "app.tar.gz"), "block untrusted URL");

    check(is_unsafe_tar_entry_name("../etc/passwd"), "tar traversal rejected");
    auto tv = validate_tar_entries("release/\nrelease/bin/\nrelease/bin/app\n");
    check(tv.ok && tv.top_dir == "release", "valid tar listing");
}

void test_aes67_engine() {
    using namespace dante::aes67;
    check(is_allowed_aes67_stream_ip("239.69.1.1"), "aes67 allow multicast");
    check(is_allowed_aes67_stream_ip("127.0.0.1"), "aes67 allow loopback");
    check(!is_allowed_aes67_stream_ip("8.8.8.8"), "aes67 block public");
    check(rtp_sequence_delta(2, 65534) == 4, "RTP sequence wraparound delta");
    check(rtp_timestamp_delta(100, 0xFFFFFFFCu) == 104, "RTP timestamp wraparound delta");
    check(samples_per_rtp_packet(48000, 1.0) == 48, "samples per 1ms packet @48k");

    PcmGenState gs;
    auto samples = generate_pcm_frame_samples(48, 2, 48000, "sine_1khz_minus20", gs);
    check(samples.size() == 96, "PCM generator sample count");

    for (const std::string enc : {"L24", "L16"}) {
        auto pkt = encode_rtp_audio_packet(96, 12, 4800, 0x11223344u, enc, samples, false);
        auto dec = decode_rtp_audio_packet(pkt);
        check(dec.has_value() && dec->header.sequence_number == 12 && dec->header.ssrc == 0x11223344u, "RTP roundtrip " + enc);
        auto meters = measure_pcm_payload_levels(dec->payload.data(), dec->payload.size(), 2, enc);
        check(meters.size() == 2 && meters[0].peak_dbfs > -25.0 && meters[0].peak_dbfs < -15.0, "RTP meter -20dBFS " + enc);
    }

    Aes67SdpSession sess;
    sess.session_name = "Studio-TX";
    sess.origin_ip = "192.168.1.10";
    sess.address = "239.69.1.10";
    sess.port = 5004;
    sess.channels = 8;
    sess.sample_rate = 48000;
    sess.encoding = "L24";
    sess.packet_time_ms = 1.0;

    auto sdp = generate_aes67_session_sdp(sess);
    auto sdp_parsed = parse_aes67_sdp(sdp);
    check(sdp_parsed.has_value() && sdp_parsed->address == "239.69.1.10" && sdp_parsed->channels == 8, "SDP roundtrip");

    auto sap = encode_sap_announcement_packet("192.168.1.10", 0x1234, sdp, false);
    auto sap_dec = decode_sap_announcement_packet(sap);
    check(sap_dec.has_value() && sap_dec->msg_id_hash == 0x1234 && sap_dec->sdp.has_value(), "SAP roundtrip");

    auto cfg = create_default_config("127.0.0.1", "lo");
    check(generate_pipewire_aes67_config(cfg).find("libpipewire-module-rtp-sink") != std::string::npos, "PipeWire config gen");
    check(generate_aes67_daemon_json(cfg).find("rtp_mcast_base") != std::string::npos, "aes67-daemon JSON gen");
    check(generate_wineasio_setup_script(cfg).find("WINEASIO_NUMBER_INPUTS") != std::string::npos, "WineASIO script gen");
    check(generate_flexasio_toml_config(cfg).find("WASAPI") != std::string::npos, "FlexASIO TOML gen");
}

void test_live_udp_loopback() {
    using namespace dante;
    auto cfg = aes67::create_default_config("127.0.0.1", "lo");
    cfg.device_name = "Loopback-VSC";
    cfg.dante_arc_bridge = true;
    cfg.dante_arc_port = 14440;
    cfg.dante_conmon_port = 18700;
    cfg.tx_channels = 2;
    cfg.rx_channels = 2;
    cfg.tx_streams[0].address = "127.0.0.1";
    cfg.tx_streams[0].port = 15004;
    cfg.tx_streams[0].channels = 2;
    cfg.tx_streams[0].signal_source = "sine_1khz_minus20";
    cfg.tx_streams[0].enabled = true;
    aes67::VirtualRxStreamConfig rx_cfg;
    rx_cfg.id = "rx-loopback-1";
    rx_cfg.name = "VSC-In-1-2";
    rx_cfg.address = "127.0.0.1";
    rx_cfg.port = 15004;
    rx_cfg.channels = 2;
    rx_cfg.encoding = "L24";
    rx_cfg.sample_rate = 48000;
    rx_cfg.payload_type = 96;
    rx_cfg.enabled = true;
    cfg.rx_streams.push_back(rx_cfg);

    vsoundcard::VirtualSoundcardManager mgr;
    auto started = mgr.start(cfg);
    check(started.at_or_null("running").as_bool(), "live VSC start succeeds");

    // 1. Live ARC GET_DEVICE_NAME
    auto name_res = net::udp_exchange("127.0.0.1", 14440, wire::encode_arc_get_device_name(1), 500);
    check(name_res.status == net::ExchangeResult::Status::Reply, "live ARC GET_DEVICE_NAME replied");
    auto dev_name = wire::decode_arc_device_name_reply(name_res.rx_bytes);
    check(dev_name.has_value() && *dev_name == "Loopback-VSC", "live ARC device name matches");

    // 2. Live ARC GET_CHANNEL_COUNT
    auto cnt_res = net::udp_exchange("127.0.0.1", 14440, wire::encode_arc_get_channel_count(2), 500);
    auto counts = wire::decode_arc_channel_count_reply(cnt_res.rx_bytes);
    check(counts.has_value() && counts->first == 2 && counts->second == 2, "live ARC channel counts match");

    // 3. Live ARC ADD_SUBSCRIPTION
    auto sub_res = net::udp_exchange(
        "127.0.0.1",
        14440,
        wire::encode_arc_add_subscription(3, 1, "Tx-01", "Loopback-VSC"),
        500
    );
    check(sub_res.status == net::ExchangeResult::Status::Reply &&
          wire::decode_arc_header(sub_res.rx_bytes).status_code == 0x0001, "live ARC ADD_SUBSCRIPTION ACK");

    // 4. Live ConMon telemetry
    auto tm_res = net::udp_exchange("127.0.0.1", 18700, wire::encode_conmon_telemetry_request(4), 500);
    auto tm = wire::decode_conmon_telemetry_reply(tm_res.rx_bytes);
    check(tm.has_value() && tm->primary_link_up, "live ConMon telemetry replied");

    // 5. Wait for live RTP loopback packets and verify -20 dBFS sine metering
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    auto st = mgr.get_status_json();
    const auto& tx_arr = st.at_or_null("txStats").as_array();
    const auto& rx_arr = st.at_or_null("rxStats").as_array();
    uint64_t tx_pkts = tx_arr.empty() ? 0 : static_cast<uint64_t>(tx_arr[0].at_or_null("packets").as_double());
    uint64_t rx_pkts = rx_arr.empty() ? 0 : static_cast<uint64_t>(rx_arr[0].at_or_null("packets").as_double());
    check(tx_pkts >= 50, "live RTP TX transmitted packets (" + std::to_string(tx_pkts) + ")");
    check(rx_pkts >= 40, "live RTP RX received packets (" + std::to_string(rx_pkts) + ")");

    double rx_peak = -96.0;
    if (!rx_arr.empty()) {
        const auto& lvls = rx_arr[0].at_or_null("levels").as_array();
        if (!lvls.empty()) {
            rx_peak = lvls[0].at_or_null("peakDbfs").as_double(-96.0);
        }
    }
    check(rx_peak > -26.0 && rx_peak < -14.0, "live RTP RX peak meter near -20 dBFS (" + std::to_string(rx_peak) + ")");

    mgr.stop();
    check(!mgr.is_running(), "live VSC stop succeeds");
}

std::string http_raw_get(uint16_t port, const std::string& accept_encoding, bool* ok) {
    *ok = false;
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {};
    timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }
    std::string req = "GET /api/big HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
    if (!accept_encoding.empty()) req += "Accept-Encoding: " + accept_encoding + "\r\n";
    req += "\r\n";
    size_t sent = 0;
    while (sent < req.size()) {
        ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            ::close(fd);
            return {};
        }
        sent += static_cast<size_t>(n);
    }
    std::string raw;
    char buf[4096];
    for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    *ok = true;
    return raw;
}

void test_activator_modules() {
    using namespace dante::activator;
    auto mods = inspect_modules();
    check(mods.size() == 10, "all 10 CLI Dante Activator modules present");

    const std::vector<std::string> expected_ids = {
        "asio", "boost", "curl", "jansson", "jsoncpp", "libsodium",
        "mdnsresponder", "openssl", "websocketpp", "zlib"
    };
    for (const auto& id : expected_ids) {
        bool found = false;
        for (const auto& m : mods) {
            if (m.id == id) found = true;
        }
        check(found, "module id present: " + id);
    }
    for (const auto& m : mods) {
        check(m.availability == ModuleAvailability::CompiledIn, m.id + " availability is compiled-in");
        check(m.headers_compiled, m.id + " headers compiled");
        check(m.used, m.id + " marked as used");
        check(!m.runtime_so_found && m.runtime_so_path.empty(), m.id + " not loaded via runtime .so");
        check(!m.active_backend.empty(), m.id + " has active backend (" + m.active_backend + ")");
        check(!m.detected_version.empty() && m.detected_version == m.reference_version,
              m.id + " detected version equals reference (" + m.detected_version + " vs " + m.reference_version + ")");
        check(m.version_match, m.id + " version match flag set");
        check(m.pinned_sha256.size() == 64, m.id + " pinned sha256 recorded");
        check(m.upstream_url.rfind("https://", 0) == 0, m.id + " upstream url is HTTPS");
    }

    auto report = modules_report_json();
    check(report.at_or_null("totalCount").as_int() == 10, "modules_report_json totalCount is 10");
    check(report.at_or_null("compiledInCount").as_int() == 10, "modules_report_json compiledInCount is 10");
    check(report.at_or_null("runtimeSoCount").as_int() == 0, "modules_report_json runtimeSoCount is 0");
    check(report.at_or_null("activeExternalBackends").as_int() == 10, "modules_report_json activeExternalBackends is 10");
    check(report.at_or_null("usedModules").as_int() == 10, "modules_report_json usedModules is 10");
    check(report.at_or_null("versionMatched").as_int() == 10, "modules_report_json versionMatched is 10");
    check(report.at_or_null("sourceUrl").as_string() == std::string(AUDINATE_LICENSES_URL),
          "modules_report_json sourceUrl is the Audinate license page");
    check(report.at_or_null("profile").as_string().find("CLI Dante Activator") != std::string::npos,
          "modules_report_json profile names CLI Dante Activator");
    const auto& report_mods = report.at_or_null("modules").as_array();
    check(report_mods.size() == 10, "modules_report_json modules array has 10 entries");
    for (const auto& m : report_mods) {
        const std::string id = m.at_or_null("id").as_string();
        check(m.at_or_null("availability").as_string() == "compiled-in", id + " report availability compiled-in");
        check(m.at_or_null("headersCompiled").as_bool(), id + " report headersCompiled true");
        check(!m.at_or_null("runtimeSoFound").as_bool(), id + " report runtimeSoFound false");
        check(m.at_or_null("runtimeSoPath").is_null(), id + " report runtimeSoPath null");
        check(!m.at_or_null("activeBackend").as_string().empty(), id + " report activeBackend non-empty");
        check(m.at_or_null("used").as_bool(), id + " report used true");
        check(m.at_or_null("versionMatch").as_bool(), id + " report versionMatch true");
        check(m.at_or_null("pinnedSha256").as_string().size() == 64, id + " report pinnedSha256 recorded");
        check(m.at_or_null("upstreamUrl").as_string().rfind("https://", 0) == 0, id + " report upstreamUrl HTTPS");
        check(!m.at_or_null("detectedVersion").is_null() &&
                  m.at_or_null("detectedVersion").as_string() == m.at_or_null("referenceVersion").as_string(),
              id + " report detectedVersion equals referenceVersion");
    }
    check(dante::json::parse(report.dump()).ok, "modules_report_json serializes to valid strict JSON");

    auto summary = modules_summary_json();
    check(summary.at_or_null("total").as_int() == 10, "modules_summary_json total is 10");
    check(summary.at_or_null("compiledIn").as_int() == 10, "modules_summary_json compiledIn is 10");
    check(summary.at_or_null("runtimeSoPresent").as_int() == 0, "modules_summary_json runtimeSoPresent is 0");
    check(summary.at_or_null("activeExternalBackends").as_int() == 10, "modules_summary_json activeExternalBackends is 10");
    check(summary.at_or_null("builtinFallback").as_int() == 0, "modules_summary_json builtinFallback is 0");
    check(summary.at_or_null("usedModules").as_int() == 10, "modules_summary_json usedModules is 10");
    check(summary.at_or_null("versionMatched").as_int() == 10, "modules_summary_json versionMatched is 10");
    check(summary.at_or_null("profile").as_string().find("CLI Dante Activator") != std::string::npos,
          "modules_summary_json profile names CLI Dante Activator");

    std::string sha_backend;
    check(sha256_hex("abc", &sha_backend) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "activator sha256 matches FIPS vector");
    check(sha_backend == "openssl", "activator sha256 reports OpenSSL backend: " + sha_backend);
    check(dante::update::sha256_hex("abc") == sha256_hex("abc"), "update::sha256_hex delegates to activator");

    uint8_t rnd[32]{};
    std::string rng_backend;
    check(csprng_bytes(rnd, sizeof(rnd), &rng_backend), "activator CSPRNG returns 32 bytes");
    bool nonzero = false;
    for (uint8_t b : rnd) {
        if (b != 0) nonzero = true;
    }
    check(nonzero, "activator CSPRNG output non-zero");
    check(rng_backend == "libsodium", "activator CSPRNG reports libsodium backend: " + rng_backend);

    check(validate_https_url("https://api.audinate.com/v1/status"), "allow public HTTPS URL");
    check(!validate_https_url("http://api.audinate.com/"), "reject plaintext HTTP URL");
    check(!validate_https_url("https://user:pass@api.audinate.com/"), "reject embedded credentials");
    check(!validate_https_url("https://169.254.169.254/latest/meta-data/"), "reject metadata SSRF URL");
    check(!validate_https_url("https://127.0.0.1/admin"), "reject loopback HTTPS URL");

    auto blocked_http = https_get("http://api.audinate.com/");
    check(!blocked_http.ok && blocked_http.backend == "validator" && blocked_http.status_code == 0 && !blocked_http.error.empty(),
          "https_get rejects non-HTTPS URL at validator before libcurl");
    auto blocked_ssrf = https_get("https://169.254.169.254/latest/meta-data/");
    check(!blocked_ssrf.ok && blocked_ssrf.backend == "validator" && blocked_ssrf.status_code == 0 && !blocked_ssrf.error.empty(),
          "https_get rejects metadata SSRF URL at validator before libcurl");

    auto j1 = jansson_validate_json(R"({"b":"ok","a":1})");
    check(j1.ok && j1.backend == "jansson" && j1.normalized.find("\"b\":\"ok\"") != std::string::npos,
          "jansson adapter JSON ok (" + j1.backend + ")");
    check(dante::json::active_parser_backend() == "jansson+jsoncpp",
          "json::parse uses jansson+jsoncpp pipeline (" + dante::json::active_parser_backend() + ")");
    auto j2 = jsoncpp_roundtrip_json(R"({"x":[1,2,3]})");
    check(j2.ok && j2.backend == "jsoncpp" && j2.normalized.find("[1,2,3]") != std::string::npos,
          "jsoncpp adapter JSON ok (" + j2.backend + ")");

    const std::vector<std::string> strict_rejects = {
        R"({"a":1,"a":2})",
        R"({"a":1 /*x*/})",
        R"({"a":1} x)",
        R"({"a":1,})"
    };
    for (const auto& bad : strict_rejects) {
        auto jr = jansson_validate_json(bad);
        check(!jr.ok && jr.backend == "jansson" && !jr.error.empty() && jr.normalized.empty(),
              "jansson rejects invalid/strict JSON: " + bad);
        auto cr = jsoncpp_roundtrip_json(bad);
        check(!cr.ok && cr.backend == "jsoncpp" && !cr.error.empty() && cr.normalized.empty(),
              "jsoncpp rejects invalid/strict JSON: " + bad);
        auto pr = dante::json::parse(bad);
        check(!pr.ok && pr.error.rfind("jansson: ", 0) == 0, "json::parse rejects via jansson: " + bad);
    }
    auto j_null = jansson_validate_json("null");
    check(j_null.ok && j_null.backend == "jansson", "jansson accepts scalar null root");

    // Repetitive XML payload confirms real zlib DEFLATE compression shrinks size
    std::string xml_blob;
    for (int i = 0; i < 40; ++i) xml_blob += "<channel id=\"1\" label=\"FOH-Main-Left\"/>";
    std::vector<uint8_t> sample(xml_blob.begin(), xml_blob.end());
    auto comp = zlib_compress(sample);
    check(comp.ok && comp.backend == "zlib", "zlib compress succeeds (" + comp.backend + ")");
    check(comp.data.size() < sample.size() / 4, "real zlib DEFLATE compressed repetitive XML");
    auto decomp = zlib_decompress(comp.data);
    check(decomp.ok && decomp.backend == "zlib" && decomp.data == sample, "zlib decompress roundtrip");

    auto gz = zlib_gzip_compress(sample);
    check(gz.ok && gz.backend == "zlib" && gz.data.size() >= 2 && gz.data[0] == 0x1f && gz.data[1] == 0x8b,
          "zlib gzip encoder produces RFC-1952 header");
    auto gz_rt = zlib_decompress(gz.data);
    check(gz_rt.ok && gz_rt.data == sample, "zlib decompress auto-detects gzip wrapper");

    auto df = zlib_deflate_compress(sample);
    check(df.ok && df.backend == "zlib" && !df.data.empty() && df.data[0] == 0x78,
          "zlib deflate encoder produces RFC-1950 zlib header");
    auto df_rt = zlib_decompress(df.data);
    check(df_rt.ok && df_rt.data == sample, "zlib decompress auto-detects zlib wrapper");

    std::vector<uint8_t> truncated(comp.data.begin(), comp.data.begin() + static_cast<std::ptrdiff_t>(comp.data.size() / 2));
    auto trunc_res = zlib_decompress(truncated);
    check(!trunc_res.ok && trunc_res.backend == "zlib" && !trunc_res.error.empty() && trunc_res.data.empty(),
          "zlib decompress rejects truncated stream");
    auto corrupt_res = zlib_decompress(std::vector<uint8_t>{0xde, 0xad, 0xbe, 0xef});
    check(!corrupt_res.ok && corrupt_res.backend == "zlib" && corrupt_res.data.empty(),
          "zlib decompress rejects corrupt stream");
    auto limit_res = zlib_decompress(comp.data, 16);
    check(!limit_res.ok && limit_res.error.find("limite") != std::string::npos && limit_res.data.empty(),
          "zlib decompress enforces output limit");
    auto empty_res = zlib_decompress({});
    check(!empty_res.ok && !empty_res.error.empty(), "zlib decompress rejects empty input");

    auto empty_comp = zlib_compress({});
    check(empty_comp.ok && empty_comp.backend == "zlib", "zlib compress accepts empty input");
    auto empty_rt = zlib_decompress(empty_comp.data);
    check(empty_rt.ok && empty_rt.data.empty(), "zlib empty payload roundtrip");

    // Official RFC-6455 section 1.3 WebSocket handshake test vector
    check(websocket_accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
          "RFC-6455 Sec-WebSocket-Accept exact vector");
    check(boost_backend_info() == "boost-system-1.83.0", "boost backend info reports Boost.System 1.83.0: " + boost_backend_info());
}

void test_activator_http_zlib() {
    using namespace dante::activator;
    dante::http::HttpServer srv;
    std::string big_json = "{\"payload\":\"" + std::string(2048, 'A') + "\"}";
    srv.route("GET", "/api/big", [&big_json](const dante::http::Request&) {
        return dante::http::Response::json(200, big_json);
    });
    std::string err;
    check(srv.listen("127.0.0.1", 0, &err), "http loopback listen: " + err);
    uint16_t port = srv.port();
    check(port != 0, "http server reports bound port");

    auto fetch = [port](const std::string& ae, bool* ok, std::string* headers, std::string* body) {
        std::string raw = http_raw_get(port, ae, ok);
        size_t split = raw.find("\r\n\r\n");
        if (split == std::string::npos) {
            *ok = false;
            return;
        }
        *headers = raw.substr(0, split);
        *body = raw.substr(split + 4);
        std::transform(headers->begin(), headers->end(), headers->begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    };

    bool ok = false;
    std::string h, b;

    fetch("gzip", &ok, &h, &b);
    check(ok && h.rfind("http/1.1 200", 0) == 0, "http gzip response is 200");
    check(h.find("content-encoding: gzip") != std::string::npos && h.find("vary: accept-encoding") != std::string::npos,
          "http gzip negotiation headers");
    auto gz_dec = zlib_decompress(std::vector<uint8_t>(b.begin(), b.end()));
    check(gz_dec.ok && std::string(gz_dec.data.begin(), gz_dec.data.end()) == big_json, "http gzip body inflates to JSON");

    fetch("deflate", &ok, &h, &b);
    check(ok && h.find("content-encoding: deflate") != std::string::npos && h.find("vary: accept-encoding") != std::string::npos,
          "http deflate negotiation headers");
    auto df_dec = zlib_decompress(std::vector<uint8_t>(b.begin(), b.end()));
    check(df_dec.ok && std::string(df_dec.data.begin(), df_dec.data.end()) == big_json, "http deflate body inflates to JSON");

    fetch("gzip;q=0.5, deflate;q=1.0", &ok, &h, &b);
    check(ok && h.find("content-encoding: deflate") != std::string::npos && h.find("content-encoding: gzip") == std::string::npos,
          "http negotiation honors q-values (deflate preferred)");

    fetch("gzip, deflate", &ok, &h, &b);
    check(ok && h.find("content-encoding: gzip") != std::string::npos, "http negotiation prefers gzip on tie");

    fetch("gzip;q=0, deflate;q=0", &ok, &h, &b);
    check(ok && h.find("content-encoding:") == std::string::npos && b == big_json, "http negotiation honors q=0 as refusal");

    fetch("identity", &ok, &h, &b);
    check(ok && h.find("content-encoding:") == std::string::npos && b == big_json, "http identity returns uncompressed JSON");

    fetch("", &ok, &h, &b);
    check(ok && h.find("content-encoding:") == std::string::npos && b == big_json, "http without Accept-Encoding returns uncompressed JSON");

    srv.stop();
    check(!srv.is_running(), "http loopback server stops");
}

void test_activator_asio_udp() {
    using namespace dante::activator;

    dante::net::UdpSocket echo_sock;
    check(echo_sock.open(false), "asio test echo socket opens");
    std::string err;
    check(echo_sock.bind_ipv4("127.0.0.1", 0, &err), "asio test echo socket binds: " + err);
    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    uint16_t echo_port = 0;
    if (::getsockname(echo_sock.handle(), reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        echo_port = ntohs(bound.sin_port);
    }
    check(echo_port != 0, "asio test echo socket has ephemeral port");
    std::thread echo([&echo_sock]() {
        auto rr = echo_sock.recv_from(2000);
        if (rr.status == dante::net::UdpSocket::RecvResult::Status::Ok) {
            echo_sock.send_to(rr.from_ip, rr.from_port, rr.data);
        }
    });
    auto r = asio_udp_exchange("127.0.0.1", echo_port, std::vector<uint8_t>{1, 2, 3}, 800);
    echo.join();
    check(r.ok && r.backend == "asio+boost-system" && r.error.empty() && !r.timed_out,
          "asio UDP exchange succeeds over loopback (" + r.error + ")");
    check(r.rx_bytes == std::vector<uint8_t>({1, 2, 3}), "asio UDP exchange receives echoed payload");
    check(r.rtt_ms >= 0.0, "asio UDP exchange reports non-negative RTT");
    echo_sock.close();

    dante::net::UdpSocket silent_sock;
    check(silent_sock.open(false) && silent_sock.bind_ipv4("127.0.0.1", 0, &err), "asio test silent socket binds: " + err);
    sockaddr_in silent_bound{};
    socklen_t silent_len = sizeof(silent_bound);
    uint16_t silent_port = 0;
    if (::getsockname(silent_sock.handle(), reinterpret_cast<sockaddr*>(&silent_bound), &silent_len) == 0) {
        silent_port = ntohs(silent_bound.sin_port);
    }
    check(silent_port != 0, "asio test silent socket has ephemeral port");
    auto t0 = std::chrono::steady_clock::now();
    auto tr = asio_udp_exchange("127.0.0.1", silent_port, std::vector<uint8_t>{1, 2, 3}, 150);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    check(!tr.ok && tr.timed_out && tr.error == "timeout" && tr.rx_bytes.empty() && tr.backend == "asio+boost-system",
          "asio UDP exchange times out when no reply arrives (" + tr.error + ")");
    check(elapsed_ms >= 100 && elapsed_ms < 2500, "asio UDP timeout respects requested duration (" + std::to_string(elapsed_ms) + " ms)");
    silent_sock.close();

    auto bad = asio_udp_exchange("8.8.8.8", 4440, std::vector<uint8_t>{1}, 100);
    check(!bad.ok && !bad.timed_out && !bad.error.empty() && bad.backend.empty(),
          "asio UDP exchange rejects disallowed target IP before socket I/O");
}

void test_activator_dnssd() {
    using namespace dante::activator;
    check(std::string(dante_mdns_bridge_info()).find("mDNSResponder") != std::string::npos &&
              std::string(dante_mdns_bridge_info()).find("379.27.1") != std::string::npos,
          "embedded mDNSResponder bridge reports 379.27.1 core");

    check(dante_mdns_browse("_netaudio-arc._udp", 50, nullptr) == -1, "dante_mdns_browse rejects null output buffer");

    static dante_mdns_browse_result missing{};
    check(dante_mdns_browse("", 50, &missing) == -1 && missing.error[0] != '\0' && missing.supported == 0,
          "dante_mdns_browse rejects empty service type");

    static dante_mdns_browse_result raw{};
    int rc = dante_mdns_browse("_netaudio-arc._udp", 50, &raw);
    bool core_ok = rc == 0 && raw.supported == 1;
    check(core_ok, std::string("embedded mDNSResponder browse runs (rc=") + std::to_string(rc) +
                       ", status=" + std::to_string(raw.init_status) + ", error=" + raw.error + ")");
    if (core_ok) {
        check(raw.count <= DANTE_MDNS_MAX_SERVICES, "embedded mDNSResponder browse result bounded");
    }

    auto dnssd = dnssd_browse_services("_netaudio-arc._udp", 50);
    if (core_ok) {
        check(dnssd.supported, "dnssd_browse_services reports embedded mDNSResponder supported");
        check(dnssd.note.find("servizi DNS-SD risolti via") != std::string::npos &&
                  dnssd.note.find("mDNSResponder") != std::string::npos,
              "dnssd_browse_services note names embedded mDNSResponder (" + dnssd.note + ")");
        check(dnssd.services.size() == raw.count, "dnssd_browse_services maps every resolved service");
    } else {
        check(!dnssd.supported && dnssd.note.find("mDNSResponder") != std::string::npos,
              "dnssd_browse_services surfaces embedded mDNSResponder error (" + dnssd.note + ")");
    }
}

void test_audio_bridge() {
    using namespace dante::audio_bridge;
    check(validate_and_sanitize_name("Studio;rm -rf /", "Fallback") == "Studiorm-rf",
          "audio_bridge sanitizes shell chars from node name");

    BridgeConfig cfg;
    cfg.node_name = "TestVSC";
    cfg.interface_name = "eth0";
    cfg.tx_multicast_ip = "239.69.2.1";
    cfg.rx_multicast_ip = "239.69.2.2";
    cfg.sample_rate = 48000;
    cfg.quantum_samples = 128;
    cfg.encoding = "L24";

    std::string pw = generate_pipewire_dropin_config(cfg);
    check(pw.find("libpipewire-module-rtp-sink") != std::string::npos, "PipeWire config has rtp-sink");
    check(pw.find("libpipewire-module-rtp-source") != std::string::npos, "PipeWire config has rtp-source");
    check(pw.find("S24BE") != std::string::npos, "PipeWire config maps L24 -> S24BE");

    std::string jk = generate_jack_startup_command(cfg);
    check(jk.find("jackd -d dummy -r 48000 -p 128") != std::string::npos, "JACK script includes rate and quantum");

    std::string win = generate_windows_bridge_notes(cfg);
    check(win.find("Windows WASAPI") != std::string::npos, "Windows profile includes WASAPI");

    AudioBridgeManager mgr;
    dante::json::Value bad_ip = dante::json::Value::object();
    bad_ip["txMulticastIp"] = "169.254.169.254";
    check(!mgr.update_config(bad_ip).first, "audio_bridge rejects cloud metadata IP");

    dante::json::Value bad_sr = dante::json::Value::object();
    bad_sr["sampleRate"] = 12345;
    check(!mgr.update_config(bad_sr).first, "audio_bridge rejects invalid sample rate");

    dante::json::Value good = dante::json::Value::object();
    good["backend"] = "jack";
    good["sampleRate"] = 96000;
    good["quantumSamples"] = 64;
    check(mgr.update_config(good).first, "audio_bridge accepts valid JACK 96kHz/64 config");

    auto st = mgr.status_json();
    check(st.at_or_null("config").at_or_null("backend").as_string() == "jack", "status_json reflects JACK backend");
    check(st.at_or_null("estimatedLatencyMs").as_double() > 0.0, "status_json reports positive latency estimate");
}

void test_live_websocket() {
#ifndef _WIN32
    dante::http::HttpServer server;
    server.enable_websocket("/ws/live");
    std::string err;
    check(server.listen("127.0.0.1", 0, &err), "WS test HttpServer listens on ephemeral port");
    uint16_t port = server.port();

    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    check(fd >= 0, "WS test TCP client socket created");
    if (fd >= 0) {
        struct timeval tv {};
        tv.tv_sec = 2;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        bool connected = (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        check(connected, "WS test TCP connected");

        if (connected) {
            std::string req =
                "GET /ws/live HTTP/1.1\r\n"
                "Host: 127.0.0.1\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n";
            ssize_t w = ::send(fd, req.data(), req.size(), 0);
            check(w == static_cast<ssize_t>(req.size()), "WS upgrade request sent");

            char buf[1024]{};
            ssize_t r = ::recv(fd, buf, sizeof(buf) - 1, 0);
            std::string hs = (r > 0) ? std::string(buf, static_cast<size_t>(r)) : "";
            check(hs.find("101 Switching Protocols") != std::string::npos, "WS handshake returned 101");
            check(hs.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos, "WS handshake accept key valid");

            // Give server thread a moment to register client
            for (int i = 0; i < 20 && server.ws_client_count("/ws/live") == 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            check(server.ws_client_count("/ws/live") == 1, "WS server registered 1 client");

            const std::string payload = R"({"type":"telemetry","ok":true})";
            server.broadcast_ws("/ws/live", payload);

            uint8_t fbuf[256]{};
            ssize_t fr = ::recv(fd, fbuf, sizeof(fbuf), 0);
            check(fr >= static_cast<ssize_t>(2 + payload.size()), "WS received broadcast frame");
            if (fr >= static_cast<ssize_t>(2 + payload.size())) {
                check(fbuf[0] == 0x81, "WS frame is FIN+Text opcode 0x81");
                check(fbuf[1] == payload.size(), "WS frame length matches payload");
                std::string got(reinterpret_cast<const char*>(fbuf + 2), payload.size());
                check(got == payload, "WS broadcast payload exact match");
            }

            // Send masked Close frame (opcode 0x8)
            uint8_t close_frame[6] = {0x88, 0x80, 0x11, 0x22, 0x33, 0x44};
            ::send(fd, close_frame, sizeof(close_frame), 0);
        }
        ::close(fd);
    }
    server.stop();
#endif
}

} // namespace

int main() {
    test_json();
    test_wire();
    test_subnet_scanner();
    test_engine();
    test_update();
    test_aes67_engine();
    test_live_udp_loopback();
    test_activator_modules();
    test_activator_http_zlib();
    test_activator_asio_udp();
    test_activator_dnssd();
    test_audio_bridge();
    test_live_websocket();

    std::cout << "Risultati test C++20: " << g_passed << " passati, " << g_failed << " falliti.\n";
    return g_failed == 0 ? 0 : 1;
}
