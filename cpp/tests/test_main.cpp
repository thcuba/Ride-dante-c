#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "dante/activator_modules.hpp"
#include "dante/aes67_engine.hpp"
#include "dante/audio_bridge.hpp"
#include "dante/engine.hpp"
#include "dante/http_server.hpp"
#include "dante/json.hpp"
#include "dante/subnet_scanner.hpp"
#include "dante/udp_socket.hpp"
#include "dante/update.hpp"
#include "dante/vsoundcard_service.hpp"
#include "dante/wire.hpp"

#ifndef _WIN32
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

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

    std::string avahi = "=;eth0;IPv4;FOH-Console;_netaudio-arc._udp;local;foh.local;192.168.1.50;4440;\"manf=Yamaha\" \"model=Rio\"\n";
    auto avahi_svcs = parse_avahi_browse_output(avahi);
    check(avahi_svcs.size() == 1 && avahi_svcs[0].ip == "192.168.1.50" && avahi_svcs[0].port == 4440, "Avahi parse");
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

void test_activator_modules() {
    using namespace dante::activator;
    auto mods = inspect_modules();
    check(mods.size() == 10, "all 10 CLI Dante Activator modules present");

    bool has_openssl = false, has_curl = false, has_sodium = false, has_mdns = false, has_ws = false, has_zlib = false;
    for (const auto& m : mods) {
        if (m.id == "openssl") has_openssl = true;
        if (m.id == "curl") has_curl = true;
        if (m.id == "libsodium") has_sodium = true;
        if (m.id == "mdnsresponder") has_mdns = true;
        if (m.id == "websocketpp") has_ws = true;
        if (m.id == "zlib") has_zlib = true;
    }
    check(has_openssl && has_curl && has_sodium && has_mdns && has_ws && has_zlib, "key activator module ids present");

    auto report = modules_report_json();
    check(report.at_or_null("totalCount").as_int() == 10, "modules_report_json totalCount is 10");

    std::string sha_backend;
    check(sha256_hex("abc", &sha_backend) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "activator sha256 matches FIPS vector");
    check(sha_backend == "openssl" || sha_backend == "openssl-dlopen" || sha_backend == "builtin-fips-sha256",
          "activator sha256 reports valid backend: " + sha_backend);

    // Confirm update::sha256_hex matches activator::sha256_hex
    check(dante::update::sha256_hex("abc") == sha256_hex("abc"), "update::sha256_hex delegates to activator");

    uint8_t rnd[32]{};
    std::string rng_backend;
    check(csprng_bytes(rnd, sizeof(rnd), &rng_backend), "activator CSPRNG returns 32 bytes");
    bool nonzero = false;
    for (uint8_t b : rnd) if (b != 0) nonzero = true;
    check(nonzero, "activator CSPRNG output non-zero (" + rng_backend + ")");

    check(validate_https_url("https://api.audinate.com/v1/status"), "allow public HTTPS URL");
    check(!validate_https_url("http://api.audinate.com/"), "reject plaintext HTTP URL");
    check(!validate_https_url("https://user:pass@api.audinate.com/"), "reject embedded credentials");
    check(!validate_https_url("https://169.254.169.254/latest/meta-data/"), "reject metadata SSRF URL");
    check(!validate_https_url("https://127.0.0.1/admin"), "reject loopback HTTPS URL");

    auto j1 = jansson_validate_json(R"({"b":"ok","a":1})");
    check(j1.ok && j1.normalized.find("\"b\":\"ok\"") != std::string::npos, "jansson adapter JSON ok (" + j1.backend + ")");
    check(dante::json::active_parser_backend() == j1.backend, "json::parse uses activator JSON backend");
    auto j2 = jsoncpp_roundtrip_json(R"({"x":[1,2,3]})");
    check(j2.ok && j2.normalized.find("[1,2,3]") != std::string::npos, "jsoncpp adapter JSON ok");

    // Repetitive XML payload confirms real zlib DEFLATE compression shrinks size when zlib is active
    std::string xml_blob;
    for (int i = 0; i < 40; ++i) xml_blob += "<channel id=\"1\" label=\"FOH-Main-Left\"/>";
    std::vector<uint8_t> sample(xml_blob.begin(), xml_blob.end());
    auto comp = zlib_compress(sample);
    check(comp.ok, "zlib compress succeeds (" + comp.backend + ")");
    if (comp.backend == "zlib" || comp.backend == "zlib-dlopen") {
        check(comp.data.size() < sample.size() / 4, "real zlib DEFLATE compressed repetitive XML");
    }
    auto decomp = zlib_decompress(comp.data);
    check(decomp.ok && decomp.data == sample, "zlib decompress roundtrip");

    // Official RFC-6455 section 1.3 WebSocket handshake test vector
    check(websocket_accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
          "RFC-6455 Sec-WebSocket-Accept exact vector");
    check(!boost_backend_info().empty(), "boost backend info non-empty");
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
    test_audio_bridge();
    test_live_websocket();

    std::cout << "Risultati test C++20: " << g_passed << " passati, " << g_failed << " falliti.\n";
    return g_failed == 0 ? 0 : 1;
}
