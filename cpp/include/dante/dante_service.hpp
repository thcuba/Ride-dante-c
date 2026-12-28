#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "dante/json.hpp"
#include "dante/types.hpp"
#include "dante/wire.hpp"

namespace dante::service {

struct MdnsBrowseResult {
    std::string status; // ok or sandbox
    std::vector<uint8_t> query_bytes;
    std::string query_hex;
    json::Value responses = json::Value::array();
    std::vector<wire::DiscoveredMdnsService> services;
    std::string note;
};

struct SyncDeviceResult {
    bool ok = false;
    std::string status; // reply, timeout, error
    double rtt_ms = 0.0;
    json::Value device;
    std::vector<PacketTrace> packets;
    std::string note;
};

class DanteService {
public:
    explicit DanteService(std::string data_dir, std::string app_version);

    const std::string& data_dir() const { return data_dir_; }
    const std::string& app_version() const { return app_version_; }

    json::Value get_health_json() const;
    json::Value get_network_interfaces_json() const;
    json::Value post_network_scan_json(const json::Value& body) const;

    // Presets
    json::Value list_presets_json();
    std::pair<int, json::Value> create_preset(const json::Value& body);
    std::pair<int, json::Value> delete_preset(const std::string& id);

    // Protocol actions
    std::pair<int, json::Value> probe(const json::Value& body);
    json::Value mdns_browse();
    json::Value discover(const json::Value& body);
    std::pair<int, json::Value> subnet_scan(const json::Value& body);
    std::pair<int, json::Value> sync_device(const json::Value& body);
    std::pair<int, json::Value> telemetry(const json::Value& body);
    std::pair<int, json::Value> arc_send(const json::Value& body);

    // Reusable low-level ops for CLI too
    MdnsBrowseResult browse_mdns_raw(const std::string& service_name, int listen_ms = 1100);
    SyncDeviceResult interrogate_device(
        const std::string& ip,
        uint16_t port,
        const wire::DiscoveredMdnsService* meta = nullptr,
        const std::string& discovered_via = "udp-ip",
        uint16_t conmon_port = 8700
    );

    static PacketTrace make_packet_trace(
        const std::string& direction,
        const std::string& protocol,
        int port,
        const std::string& target,
        const std::string& opcode_name,
        const std::vector<uint8_t>& bytes,
        const std::string& summary
    );

private:
    std::vector<PresetRecord> read_presets_unlocked() const;
    void write_presets_unlocked(const std::vector<PresetRecord>& presets) const;

    std::string data_dir_;
    std::string presets_file_;
    std::string app_version_;
    std::mutex presets_mu_;
};

json::Value packet_trace_to_json(const PacketTrace& p);

} // namespace dante::service
