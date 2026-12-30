#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dante::wire {

namespace arc_opcode {
constexpr uint16_t GET_CHANNEL_COUNT    = 0x1000;
constexpr uint16_t GET_DEVICE_INFO      = 0x1001;
constexpr uint16_t GET_DEVICE_NAME      = 0x1002;
constexpr uint16_t SET_DEVICE_NAME      = 0x1003;
constexpr uint16_t SET_SAMPLE_RATE      = 0x1004;
constexpr uint16_t SET_ENCODING         = 0x1005;
constexpr uint16_t SET_LATENCY          = 0x1100;
constexpr uint16_t SET_CLOCK_CONFIG     = 0x1200;
constexpr uint16_t SET_AES67_CONFIG     = 0x1210;
constexpr uint16_t SET_NETWORK_CONFIG   = 0x1300;
constexpr uint16_t SET_SWITCH_MODE      = 0x1304;
constexpr uint16_t SET_IDENTIFY         = 0x1400;
constexpr uint16_t SET_DEVICE_LOCK      = 0x1410;
constexpr uint16_t GET_TX_CHANNELS      = 0x2000;
constexpr uint16_t SET_TX_CHANNEL_NAME  = 0x2010;
constexpr uint16_t ADD_MULTICAST_FLOW   = 0x2200;
constexpr uint16_t DELETE_MULTICAST_FLOW = 0x2204;
constexpr uint16_t GET_RX_CHANNELS      = 0x3000;
constexpr uint16_t SET_RX_CHANNEL_NAME  = 0x3001;
constexpr uint16_t ADD_SUBSCRIPTION     = 0x3010;
constexpr uint16_t CLEAR_SUBSCRIPTION   = 0x3014;
} // namespace arc_opcode

constexpr uint16_t CONMON_HEADER = 0xffff;
constexpr uint16_t CONMON_TELEMETRY_OPCODE = 0x0010;

// ARC & ConMon version/layout table with nearest-known-at-or-below fallback.
// Fallback strategy inspired by chris-ritsen/network-audio-controller (Unlicense).
// Offset conventions (p, c=p-10, r=p-24, absolute u16 pointers) and ARC version IDs
// (0x2729, 0x27FF, 0x2801, 0x2809, 0x280C, 0x280F) referenced for interoperability only from
// armio/OpenVirtualSoundcard docs/PROTOCOL.md (GPL-3.0-or-later, no GPL code copied).
// See docs/PROTOCOL_LAYOUTS.md for full table and credits.
struct ArcLayoutProfile {
    uint16_t version = 0x27ff;
    const char* id = "";
    const char* label = "";
    uint16_t header_bytes = 10;
    uint16_t content_offset = 10; // c = p - 10
    uint16_t status_offset = 8;
    uint16_t default_port = 4440;
};

struct ConMonLayoutProfile {
    uint16_t header = 0xffff;
    const char* id = "";
    const char* label = "";
    uint16_t header_bytes = 8;
    uint16_t status_offset = 8;
    uint16_t record_offset = 24; // native Audinate ConMon ref (r = p - 24); internal opcode 0x0010 payload starts at p = 10
    uint16_t default_port = 8700;
    uint16_t status_port = 8702;
    uint16_t cmc_port = 8800;
};

template <typename Profile>
struct ResolvedLayout {
    Profile profile{};
    uint16_t advertised_version = 0;
    bool exact = false;
    bool fallback = false;
};

constexpr std::array<ArcLayoutProfile, 6> ARC_LAYOUT_PROFILES = {{
    {0x2729, "arc-legacy-2729", "ARC 0x2729 (legacy 2.7.x)", 10, 10, 8, 4440},
    {0x27ff, "arc-27ff", "ARC 0x27FF (Dante Control Linux default)", 10, 10, 8, 4440},
    {0x2801, "arc-2801", "ARC 0x2801 (2.8.1)", 10, 10, 8, 4440},
    {0x2809, "arc-2809", "ARC 0x2809 (2.8.x)", 10, 10, 8, 4440},
    {0x280c, "arc-280c", "ARC 0x280C (2.8.12)", 10, 10, 8, 4440},
    {0x280f, "arc-280f", "ARC 0x280F (2.8.15)", 10, 10, 8, 4440},
}};

constexpr std::array<ConMonLayoutProfile, 1> CONMON_LAYOUT_PROFILES = {{
    {0xffff, "conmon-dcl-ffff", "ConMon 0xFFFF (Dante Control Linux telemetry v1)", 8, 8, 24, 8700, 8702, 8800},
}};

std::optional<ResolvedLayout<ArcLayoutProfile>> resolve_arc_layout(uint16_t version_word);
std::optional<ResolvedLayout<ConMonLayoutProfile>> resolve_conmon_layout(uint16_t header_word);

constexpr std::array<int, 6> ALLOWED_SAMPLE_RATES = {44100, 48000, 88200, 96000, 176400, 192000};
constexpr std::array<double, 6> ALLOWED_LATENCIES_MS = {0.15, 0.25, 0.5, 1.0, 2.0, 5.0};

struct ConMonTelemetryData {
    double temperature_c = 0.0;
    double uptime_hours = 0.0;
    double offset_us = 0.0;
    double jitter_us = 0.0;
    double frequency_offset_ppm = 0.0;
    bool primary_link_up = false;
    bool secondary_link_up = false;
    int primary_speed_mbps = 0;   // 0, 100, 1000, 10000
    int secondary_speed_mbps = 0; // 0, 100, 1000, 10000
    uint32_t rx_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t crc_errors = 0;
    uint32_t dropped_packets = 0;
    std::array<int, 6> latency_histogram = {0, 0, 0, 0, 0, 0};
    std::vector<int> tx_levels_db;
    std::vector<int> rx_levels_db;
};

struct ArcHeader {
    bool valid = false;
    uint16_t length = 0;
    uint16_t sequence_id = 0;
    uint16_t opcode = 0;
    uint16_t status_code = 0xffff;
    uint16_t protocol_version = 0;
    std::string layout_id;
    bool layout_fallback = false;
};

struct DecodedChannelEntry {
    int id = 0;
    std::string label;
};

struct DecodedRxChannelEntry {
    int id = 0;
    std::string label;
    std::optional<std::string> tx_channel_label;
    std::optional<std::string> tx_device_name;
};

struct DiscoveredMdnsService {
    std::string instance_name;
    std::string service;
    std::string interface_name;
    std::string host;
    std::string ip;
    int port = 4440;
    std::map<std::string, std::string> txt;
};

// Validators
bool is_strict_ipv4(const std::string& value);
bool is_allowed_dante_target_ip(const std::string& value);
bool is_valid_dante_label(const std::string& value);
bool is_allowed_multicast_ipv4(const std::string& value);
bool is_allowed_aes67_prefix(const std::string& value);
bool is_valid_pin(const std::string& value);
bool is_allowed_sample_rate(int rate);
bool is_allowed_latency_ms(double lat);
bool is_allowed_encoding(const std::string& enc);

std::string format_wire_hex_dump(const uint8_t* data, size_t len, size_t max_bytes = 256);
std::string format_wire_hex_dump(const std::vector<uint8_t>& bytes, size_t max_bytes = 256);

// ARC encoders
std::vector<uint8_t> encode_arc_get_channel_count(uint16_t seq);
std::vector<uint8_t> encode_arc_get_device_name(uint16_t seq);
std::vector<uint8_t> encode_arc_set_device_name(uint16_t seq, const std::string& new_name);
std::vector<uint8_t> encode_arc_set_sample_rate(uint16_t seq, int sample_rate);
std::vector<uint8_t> encode_arc_get_tx_channels(uint16_t seq, uint16_t start_channel = 1);
std::vector<uint8_t> encode_arc_set_tx_channel_name(uint16_t seq, uint16_t channel_id, const std::string& new_label);
std::vector<uint8_t> encode_arc_get_rx_channels(uint16_t seq, uint16_t start_channel = 1);
std::vector<uint8_t> encode_arc_set_rx_channel_name(uint16_t seq, uint16_t channel_id, const std::string& new_label);
std::vector<uint8_t> encode_arc_add_subscription(uint16_t seq, uint16_t rx_channel_id, const std::string& tx_channel_label, const std::string& tx_device_name);
std::vector<uint8_t> encode_arc_clear_subscription(uint16_t seq, uint16_t rx_channel_id);
std::vector<uint8_t> encode_arc_set_encoding(uint16_t seq, const std::string& encoding);
std::vector<uint8_t> encode_arc_set_latency(uint16_t seq, double latency_ms);
std::vector<uint8_t> encode_arc_set_clock_config(uint16_t seq, bool preferred_leader, bool sync_to_external, int domain = 0, int priority1 = 128);
std::vector<uint8_t> encode_arc_set_aes67_config(uint16_t seq, bool enabled, const std::string& prefix = "239.69");
std::vector<uint8_t> encode_arc_add_multicast_flow(uint16_t seq, const std::string& address, uint16_t port, const std::vector<int>& channel_ids, bool is_aes67 = false);
std::vector<uint8_t> encode_arc_delete_multicast_flow(uint16_t seq, const std::string& address);
std::vector<uint8_t> encode_arc_set_network_config(uint16_t seq, const std::string& iface, bool dhcp, const std::string& ip, const std::string& netmask, const std::string& gateway);
std::vector<uint8_t> encode_arc_set_switch_mode(uint16_t seq, const std::string& mode);
std::vector<uint8_t> encode_arc_set_identify(uint16_t seq, bool enabled);
std::vector<uint8_t> encode_arc_set_device_lock(uint16_t seq, bool locked, const std::string& pin);

// ARC reply builder (used by Virtual Soundcard ARC bridge)
std::vector<uint8_t> make_arc_reply(uint16_t seq, uint16_t opcode, uint16_t status, const std::vector<uint8_t>& payload = {});

// ARC decoders
ArcHeader decode_arc_header(const uint8_t* data, size_t len);
ArcHeader decode_arc_header(const std::vector<uint8_t>& bytes);
std::optional<std::string> decode_arc_device_name_reply(const std::vector<uint8_t>& bytes);
std::optional<std::pair<int, int>> decode_arc_channel_count_reply(const std::vector<uint8_t>& bytes);
std::vector<DecodedChannelEntry> decode_arc_tx_channels_reply(const std::vector<uint8_t>& bytes);
std::vector<DecodedRxChannelEntry> decode_arc_rx_channels_reply(const std::vector<uint8_t>& bytes);

// ConMon codecs
std::vector<uint8_t> encode_conmon_telemetry_request(uint16_t seq);
std::vector<uint8_t> encode_conmon_telemetry_reply(uint16_t seq, const ConMonTelemetryData& data);
std::optional<ConMonTelemetryData> decode_conmon_telemetry_reply(const std::vector<uint8_t>& bytes);

// mDNS codecs
std::vector<uint8_t> build_mdns_ptr_query_bytes(const std::string& service_name);

// Helper
std::string read_null_terminated(const uint8_t* data, size_t len, size_t offset);

} // namespace dante::wire
