#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dante::aes67 {

constexpr const char* AES67_SAP_MULTICAST_ADDR = "239.255.255.255";
constexpr uint16_t AES67_SAP_PORT = 9875;
constexpr uint16_t AES67_DEFAULT_RTP_PORT = 5004;
constexpr const char* AES67_DEFAULT_MULTICAST_PREFIX = "239.69.1";

struct AsioConfig {
    bool enabled = true;
    std::string driver_name = "DanteVSC-ASIO";
    int buffer_size_samples = 128;
    std::string sample_format = "ASIOSTInt24LSB";
    std::string bridge_mode = "wineasio_pipewire";
    std::string clock_source = "ptp_aes67";
    int input_channels = 8;
    int output_channels = 8;
};

struct AsioLatencyEstimate {
    double one_way_buffer_ms = 0.0;
    double round_trip_buffer_ms = 0.0;
    double aes67_network_ms = 0.0;
    double total_round_trip_ms = 0.0;
};

struct RtpHeader {
    uint8_t version = 2;
    bool padding = false;
    bool extension = false;
    uint8_t csrc_count = 0;
    bool marker = false;
    uint8_t payload_type = 96;
    uint16_t sequence_number = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
    size_t header_length = 12;
};

struct DecodedRtpPacket {
    RtpHeader header;
    std::vector<uint8_t> payload;
};

struct Aes67SdpSession {
    std::string session_name;
    std::string origin_ip = "0.0.0.0";
    std::string session_id = "1";
    std::string session_version = "1";
    std::string address;
    int ttl = 32;
    int port = AES67_DEFAULT_RTP_PORT;
    int payload_type = 96;
    std::string encoding = "L24";
    int sample_rate = 48000;
    int channels = 2;
    double packet_time_ms = 1.0;
    int ptp_domain = 0;
    std::string grandmaster_id = "00-00-00-FF-FE-00-00-00";
    std::string direction = "sendonly";
};

struct DecodedSapPacket {
    int version = 1;
    bool is_delete = false;
    uint16_t msg_id_hash = 0;
    std::string origin_ip;
    std::string mime_type;
    std::string sdp_raw;
    std::optional<Aes67SdpSession> sdp;
};

struct ChannelLevelMeter {
    int channel = 1;
    double peak_dbfs = -96.0;
    double rms_dbfs = -96.0;
};

struct VirtualTxStreamConfig {
    std::string id;
    std::string name;
    std::string address;
    int port = AES67_DEFAULT_RTP_PORT;
    int channels = 8;
    std::string encoding = "L24";
    int sample_rate = 48000;
    double packet_time_ms = 1.0;
    int payload_type = 96;
    int ptp_domain = 0;
    std::string signal_source = "silence"; // silence, sine_1khz_minus20, pink_minus20
    bool enabled = true;
};

struct VirtualRxStreamConfig {
    std::string id;
    std::string name;
    std::string address;
    int port = AES67_DEFAULT_RTP_PORT;
    int channels = 8;
    std::string encoding = "L24";
    int sample_rate = 48000;
    int payload_type = 96;
    bool enabled = true;
};

struct VirtualSoundcardConfig {
    std::string device_name = "Linux-AES67-VSC";
    std::string bind_ip = "127.0.0.1";
    std::string interface_name = "lo";
    int sample_rate = 48000;
    std::string encoding = "L24";
    double packet_time_ms = 1.0;
    int ptp_domain = 0;
    int tx_channels = 8;
    int rx_channels = 8;
    int sap_announce_interval_sec = 5;
    bool dante_arc_bridge = false;
    int dante_arc_port = 4440;
    int dante_conmon_port = 8700;
    std::vector<VirtualTxStreamConfig> tx_streams;
    std::vector<VirtualRxStreamConfig> rx_streams;
    AsioConfig asio;
};

struct VirtualStreamStats {
    std::string id;
    std::string name;
    std::string direction; // tx or rx
    std::string address;
    int port = 0;
    int channels = 0;
    std::string encoding;
    int sample_rate = 48000;
    uint64_t packets = 0;
    uint64_t bytes = 0;
    uint64_t lost_packets = 0;
    uint64_t out_of_order_packets = 0;
    double jitter_us = 0.0;
    double bitrate_mbps = 0.0;
    bool active = false;
    std::string last_error;
    std::string last_packet_at;
    std::string sdp;
    std::vector<ChannelLevelMeter> levels;
};

struct DiscoveredAes67Stream {
    std::string key;
    std::string origin_ip;
    std::string session_name;
    std::string address;
    int port = 0;
    int channels = 0;
    std::string encoding;
    int sample_rate = 48000;
    double packet_time_ms = 1.0;
    int payload_type = 96;
    int ptp_domain = 0;
    std::string last_seen_at;
    int64_t last_seen_ms = 0;
    std::string sdp_raw;
};

struct LinuxAudioToolsStatus {
    bool pipewire = false;
    bool pw_cli = false;
    bool pw_jack = false;
    bool pactl = false;
    bool jackd = false;
    bool aplay = false;
    bool arecord = false;
    bool ptp4l = false;
    bool wine = false;
    bool wineasio_installed = false;
    bool snd_aloop_loaded = false;
    bool ravenna_lkm_loaded = false;
    std::vector<std::string> windows_asio_drivers;
};

struct PcmGenState {
    double phase = 0.0;
    double b0 = 0.0;
    double b1 = 0.0;
    double b2 = 0.0;
    uint32_t seed = 1337;
};

// Validation & helpers
bool is_valid_rtp_port(int port);
bool is_allowed_aes67_stream_ip(const std::string& ip);
bool is_valid_aes67_session_name(const std::string& name);
bool is_valid_asio_driver_name(const std::string& name);
std::string sanitize_linux_iface(const std::string& iface);

int samples_per_rtp_packet(int sample_rate, double packet_time_ms);
int bytes_per_sample(const std::string& encoding);
double estimated_aes67_bitrate_mbps(int sample_rate, int channels, const std::string& encoding, double packet_time_ms);
int rtp_packet_ip_size_bytes(int sample_rate, int channels, const std::string& encoding, double packet_time_ms);
int32_t rtp_timestamp_delta(uint32_t next_ts, uint32_t prev_ts);
int32_t rtp_sequence_delta(uint16_t next_seq, uint16_t prev_seq);
uint16_t hash_string_to_msg_id(const std::string& value);

std::vector<float> generate_pcm_frame_samples(
    int samples_per_channel,
    int channels,
    int sample_rate,
    const std::string& signal_source,
    PcmGenState& state
);

std::vector<uint8_t> encode_rtp_audio_packet(
    uint8_t payload_type,
    uint16_t sequence_number,
    uint32_t timestamp,
    uint32_t ssrc,
    const std::string& encoding,
    const std::vector<float>& samples,
    bool marker = false
);

std::optional<DecodedRtpPacket> decode_rtp_audio_packet(const uint8_t* data, size_t len);
std::optional<DecodedRtpPacket> decode_rtp_audio_packet(const std::vector<uint8_t>& packet);

std::vector<ChannelLevelMeter> measure_pcm_payload_levels(
    const uint8_t* payload,
    size_t len,
    int channels,
    const std::string& encoding
);

struct JitterState {
    double jitter_samples = 0.0;
    double transit_samples = 0.0;
    bool has_transit = false;
    double jitter_us = 0.0;
};

JitterState update_rfc3550_jitter_us(
    const JitterState& prev,
    double arrival_time_ms,
    uint32_t rtp_timestamp,
    int sample_rate,
    std::optional<uint32_t> prev_rtp_timestamp = std::nullopt
);

std::string generate_aes67_session_sdp(const Aes67SdpSession& session);
std::optional<Aes67SdpSession> parse_aes67_sdp(const std::string& sdp_raw);

std::vector<uint8_t> encode_sap_announcement_packet(
    const std::string& origin_ip,
    uint16_t msg_id_hash,
    const std::string& sdp,
    bool is_delete = false
);

std::optional<DecodedSapPacket> decode_sap_announcement_packet(const uint8_t* data, size_t len);
std::optional<DecodedSapPacket> decode_sap_announcement_packet(const std::vector<uint8_t>& packet);

// Config builders & generators
AsioConfig create_default_asio_config(int input_channels = 8, int output_channels = 8);
VirtualSoundcardConfig create_default_config(const std::string& bind_ip = "127.0.0.1", const std::string& iface = "lo");
AsioLatencyEstimate calculate_asio_latency(int sample_rate, int buffer_size_samples, double packet_time_ms);

std::string generate_pipewire_aes67_config(const VirtualSoundcardConfig& config);
std::string generate_aes67_daemon_json(const VirtualSoundcardConfig& config);
std::string generate_aes67_ptp_commands(const VirtualSoundcardConfig& config);
std::string generate_wineasio_setup_script(const VirtualSoundcardConfig& config);
std::string generate_flexasio_toml_config(const VirtualSoundcardConfig& config);
std::string generate_asio_bridge_profile_json(const VirtualSoundcardConfig& config);

} // namespace dante::aes67
