#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "dante/json.hpp"

namespace dante::audio_bridge {

enum class BridgeBackend {
    PipeWire,
    Jack,
    WindowsAsioWasapi
};

struct BridgeConfig {
    BridgeBackend backend = BridgeBackend::PipeWire;
    std::string node_name = "DanteAES67VSC";
    std::string interface_name = "eth0";
    std::string tx_multicast_ip = "239.69.1.10";
    int tx_port = 5004;
    std::string rx_multicast_ip = "239.69.1.11";
    int rx_port = 5006;
    int sample_rate = 48000;
    int quantum_samples = 128;
    int tx_channels = 8;
    int rx_channels = 8;
    double packet_time_ms = 1.0;
    std::string encoding = "L24"; // L16 or L24
};

struct DetectedAudioNode {
    std::string id;
    std::string name;
    std::string media_class;
};

struct BridgeTools {
    bool pipewire = false;
    bool pw_cli = false;
    bool pw_dump = false;
    bool pw_loopback = false;
    bool pw_jack = false;
    bool pactl = false;
    bool jackd = false;
    bool jack_lsp = false;
    bool ptp4l = false;
    bool pipewire_daemon_active = false;
    bool jack_daemon_active = false;
    bool windows_host = false;
};

std::string backend_to_string(BridgeBackend b);
BridgeBackend backend_from_string(const std::string& raw);
std::string validate_and_sanitize_name(const std::string& raw, const std::string& fallback);
std::string generate_pipewire_dropin_config(const BridgeConfig& cfg);
std::string generate_jack_startup_command(const BridgeConfig& cfg);
std::string generate_windows_bridge_notes(const BridgeConfig& cfg);
BridgeTools detect_audio_tools();

class AudioBridgeManager {
public:
    AudioBridgeManager();

    BridgeConfig get_config() const;
    std::pair<bool, std::string> update_config(const json::Value& body);
    json::Value apply_bridge();
    json::Value stop_bridge();
    json::Value status_json() const;

private:
    std::vector<DetectedAudioNode> query_live_nodes() const;
    std::string resolve_config_path() const;

    mutable std::mutex mu_;
    BridgeConfig cfg_;
    bool active_ = false;
    std::string last_applied_path_;
    std::string last_message_;
    std::string updated_at_;
};

} // namespace dante::audio_bridge
