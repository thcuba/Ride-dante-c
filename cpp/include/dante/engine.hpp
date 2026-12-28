#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "dante/types.hpp"

namespace dante::engine {

struct ValidationResult {
    bool valid = false;
    std::string error;
};

struct FlowUsage {
    int tx_flows_used = 0;
    int rx_flows_used = 0;
    double tx_bandwidth_mbps = 0.0;
    double rx_bandwidth_mbps = 0.0;
};

struct DiagonalPatchPair {
    int tx_channel_id = 0;
    std::string tx_label;
    int rx_channel_id = 0;
    std::string rx_label;
};

struct ParsedPresetDevicePatch {
    std::string name;
    std::optional<int> sample_rate;
    std::optional<AudioEncoding> encoding;
    std::optional<double> latency_ms;
    bool preferred_leader = false;
    bool sync_to_external = false;
    bool aes67_enabled = false;
    std::map<int, std::string> tx_labels;
    std::map<int, std::string> rx_labels;
    std::vector<DanteSubscription> subscriptions;
    std::vector<MulticastFlow> multicast_flows;
};

struct ParsedPreset {
    bool ok = false;
    std::string preset_name;
    std::vector<ParsedPresetDevicePatch> devices;
    std::string error;
};

struct LinuxCommandSnippets {
    std::string discovery;
    std::string firewall;
    std::string ptp;
    std::string pipewire_aes67;
    std::string qos;
};

ValidationResult validate_device_name(
    const std::string& name,
    const std::vector<std::string>& existing_names,
    const std::string& current_name = ""
);

ValidationResult validate_channel_label(
    const std::string& label,
    const std::vector<std::string>& existing_labels,
    const std::string& current_label = ""
);

bool are_in_same_subnet(const std::string& ip_a, const std::string& ip_b, const std::string& mask);
std::vector<std::string> detect_subnet_mismatches(const std::vector<DanteDevice>& devices);

std::map<std::string, ComputedClockState> compute_clock_states(const std::vector<DanteDevice>& devices);
const MulticastFlow* find_multicast_flow_for_channel(const DanteDevice& device, int tx_channel_id);
double calculate_stream_bandwidth_mbps(int channel_count, int sample_rate, AudioEncoding encoding);
std::map<std::string, FlowUsage> calculate_flow_usage(const std::vector<DanteDevice>& devices);
std::vector<ResolvedSubscription> resolve_all_subscriptions(const std::vector<DanteDevice>& devices);
std::string generate_next_multicast_address(const std::vector<std::string>& existing_addresses, const std::string& prefix = "239.69");

std::string export_preset_xml(const std::vector<DanteDevice>& devices, const std::string& preset_name = "Linux-Dante-Preset");
ParsedPreset parse_preset_xml(const std::string& xml_text);
LinuxCommandSnippets generate_linux_commands(const std::string& iface_name, const std::string& aes67_prefix = "239.69");

std::vector<DiagonalPatchPair> compute_diagonal_patch_targets(
    const DanteDevice& tx_device,
    int tx_channel_id,
    const DanteDevice& rx_device,
    int rx_channel_id,
    bool diagonal_mode,
    int max_span = 4
);

std::string classify_signal_dot(std::optional<double> signal_db, bool is_connected);

} // namespace dante::engine
