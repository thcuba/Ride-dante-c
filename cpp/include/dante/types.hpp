#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dante {

enum class AudioEncoding { PCM16, PCM24, PCM32 };
enum class SwitchMode { Switched, Redundant };
enum class IpMode { DHCP, Static };
enum class EventSeverity { Info, Warning, Error };
enum class ClockRole { Leader, Follower, External, SyncError };
enum class SubscriptionStatus {
    Connected,
    Multicast,
    SampleRateMismatch,
    Unresolved,
    FlowLimitExceeded
};

struct DanteChannel {
    int id = 0; // 1-indexed
    std::string label;
    std::optional<double> signal_db;
};

struct DanteSubscription {
    int rx_channel_id = 0;
    std::string tx_device_name;
    std::string tx_channel_label;
    std::string created_at;
};

struct MulticastFlow {
    std::string id;
    std::string address;
    int port = 4321;
    std::vector<int> channel_ids;
    std::string created_at;
    bool is_aes67 = false;
};

struct NetworkInterfaceConfig {
    IpMode mode = IpMode::DHCP;
    std::string ip;
    std::string subnet_mask;
    std::string gateway;
    std::string mac = "00:00:00:00:00:00";
    bool link_up = false;
    int link_speed_mbps = 0; // 0, 100, 1000, 10000
    std::string duplex = "None"; // Full, Half, None
    uint32_t rx_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t crc_errors = 0;
    uint32_t dropped_packets = 0;
};

struct ClockConfig {
    bool preferred_leader = false;
    bool sync_to_external = false;
    int domain = 0;
    std::string ptp_version = "PTPv2";
    int priority1 = 128;
    int priority2 = 128;
    double offset_us = 0.0;
    double jitter_us = 0.0;
    double frequency_offset_ppm = 0.0;
    int grandmaster_changes = 0;
};

struct DeviceSecurity {
    bool locked = false;
    std::string pin = "0000";
};

struct Aes67Config {
    bool supported = true;
    bool enabled = false;
    std::string prefix = "239.69";
    int sap_interval_sec = 30;
};

struct DanteDevice {
    std::string id;
    std::string name;
    std::string manufacturer;
    std::string model;
    std::string product_version;
    std::string dante_version;
    std::string firmware_version;
    SwitchMode switch_mode = SwitchMode::Switched;
    int sample_rate = 48000;
    AudioEncoding encoding = AudioEncoding::PCM24;
    double latency_ms = 1.0;
    int max_tx_flows = 8;
    int max_rx_flows = 8;
    std::vector<DanteChannel> tx_channels;
    std::vector<DanteChannel> rx_channels;
    std::vector<DanteSubscription> subscriptions;
    std::vector<MulticastFlow> multicast_flows;
    NetworkInterfaceConfig primary_net;
    NetworkInterfaceConfig secondary_net;
    ClockConfig clock;
    Aes67Config aes67;
    DeviceSecurity security;
    bool identifying = false;
    double uptime_hours = 0.0;
    double temperature_c = 0.0;
    std::vector<int> latency_histogram = {0, 0, 0, 0, 0, 0};
    int arc_port = 4440;
    int conmon_port = 8700;
    std::string last_sync_at;
    std::string last_sync_status; // ack, timeout, error, nack
    std::string discovered_via;   // mdns-dnssd (mDNSResponder embedded), mdns-raw, subnet-arc, udp-ip, manual
};

struct ComputedClockState {
    std::string device_id;
    ClockRole role = ClockRole::SyncError;
    std::string leader_device_name;
    std::string leader_mac;
    bool muted = false;
    std::string reason;
};

struct ResolvedSubscription {
    std::string rx_device_id;
    int rx_channel_id = 0;
    std::optional<std::string> tx_device_id;
    std::string tx_device_name;
    std::optional<int> tx_channel_id;
    std::string tx_channel_label;
    SubscriptionStatus status = SubscriptionStatus::Unresolved;
    std::string detail;
};

struct PacketTrace {
    std::string id;
    std::string timestamp;
    std::string direction; // TX or RX
    std::string protocol;  // ARC, ConMon, mDNS, SAP/SDP
    int port = 0;
    std::string target;
    std::string opcode_name;
    size_t length = 0;
    std::string summary;
    std::string hex_dump;
};

struct HostNetworkInterface {
    std::string name;
    std::string address;
    std::string netmask;
    std::string mac;
    std::string cidr;
    std::string family = "IPv4";
    bool internal = false;
};

struct PresetRecord {
    std::string id;
    std::string name;
    std::string updated_at;
    int device_count = 0;
    int subscription_count = 0;
    std::string xml;
};

inline std::string to_string(AudioEncoding enc) {
    switch (enc) {
        case AudioEncoding::PCM16: return "PCM16";
        case AudioEncoding::PCM24: return "PCM24";
        case AudioEncoding::PCM32: return "PCM32";
    }
    return "PCM24";
}

inline std::string to_string(SwitchMode mode) {
    return mode == SwitchMode::Redundant ? "Redundant" : "Switched";
}

inline std::string to_string(IpMode mode) {
    return mode == IpMode::Static ? "Static" : "DHCP";
}

inline std::string to_string(ClockRole role) {
    switch (role) {
        case ClockRole::Leader: return "Leader";
        case ClockRole::Follower: return "Follower";
        case ClockRole::External: return "External";
        case ClockRole::SyncError: return "Sync Error";
    }
    return "Sync Error";
}

inline std::string to_string(SubscriptionStatus status) {
    switch (status) {
        case SubscriptionStatus::Connected: return "connected";
        case SubscriptionStatus::Multicast: return "multicast";
        case SubscriptionStatus::SampleRateMismatch: return "sample_rate_mismatch";
        case SubscriptionStatus::Unresolved: return "unresolved";
        case SubscriptionStatus::FlowLimitExceeded: return "flow_limit_exceeded";
    }
    return "unresolved";
}

} // namespace dante
