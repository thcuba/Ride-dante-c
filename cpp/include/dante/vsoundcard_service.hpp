#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dante/aes67_engine.hpp"
#include "dante/json.hpp"
#include "dante/udp_socket.hpp"

namespace dante::vsoundcard {

struct ConfigValidation {
    bool ok = false;
    aes67::VirtualSoundcardConfig config;
    std::string error;
};

ConfigValidation validate_config(const json::Value& raw);
aes67::LinuxAudioToolsStatus detect_linux_audio_tools();

class VirtualSoundcardManager {
public:
    VirtualSoundcardManager();
    ~VirtualSoundcardManager();

    json::Value get_status_json();
    json::Value start(const aes67::VirtualSoundcardConfig& config);
    json::Value stop();
    json::Value update_config(const aes67::VirtualSoundcardConfig& config);
    json::Value send_one_shot_sap_probe();
    void clear_discovered();

    bool is_running() const { return running_.load(); }

private:
    struct TxRuntime {
        aes67::VirtualTxStreamConfig cfg;
        net::UdpSocket socket;
        uint16_t sequence_number = 0;
        uint32_t timestamp = 0;
        uint32_t ssrc = 0;
        int64_t next_send_ns = 0;
        int64_t interval_ns = 1000000;
        int samples_per_ch = 48;
        std::string session_id;
        std::string sdp;
        uint16_t msg_id_hash = 0;
        aes67::PcmGenState gen_state;
        uint64_t packets = 0;
        uint64_t bytes = 0;
        uint64_t bitrate_window_bytes = 0;
        int64_t bitrate_window_start_ms = 0;
        double bitrate_mbps = 0.0;
        std::vector<aes67::ChannelLevelMeter> levels;
        int64_t last_packet_ms = 0;
        int64_t last_meter_ms = 0;
        std::string last_error;
    };

    struct RxRuntime {
        aes67::VirtualRxStreamConfig cfg;
        net::UdpSocket socket;
        std::thread worker;
        uint64_t packets = 0;
        uint64_t bytes = 0;
        uint64_t lost_packets = 0;
        uint64_t out_of_order_packets = 0;
        bool has_seq = false;
        uint16_t last_seq = 0;
        bool has_ssrc = false;
        uint32_t last_ssrc = 0;
        bool has_ts = false;
        uint32_t last_ts = 0;
        aes67::JitterState jitter;
        uint64_t bitrate_window_bytes = 0;
        int64_t bitrate_window_start_ms = 0;
        double bitrate_mbps = 0.0;
        std::vector<aes67::ChannelLevelMeter> levels;
        int64_t last_packet_ms = 0;
        int64_t last_meter_ms = 0;
        std::string last_error;
        bool active = false;
    };

    void stop_unlocked();
    void init_arc_state_unlocked();
    void push_warning_unlocked(const std::string& w);
    void start_sap_unlocked();
    void send_sap_unlocked(const TxRuntime& rt, bool is_delete);
    void start_tx_unlocked();
    void start_rx_unlocked();
    void start_dante_bridge_unlocked();

    void rtp_tx_loop();
    void sap_rx_loop();
    void rx_stream_loop(RxRuntime* rt);
    void arc_bridge_loop();
    void conmon_bridge_loop();

    static std::vector<aes67::ChannelLevelMeter> silent_meters(int channels);

    std::mutex op_mu_;
    std::mutex state_mu_;

    aes67::VirtualSoundcardConfig config_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::string started_at_;

    std::vector<std::unique_ptr<TxRuntime>> tx_runtimes_;
    std::vector<std::unique_ptr<RxRuntime>> rx_runtimes_;

    net::UdpSocket sap_socket_;
    bool sap_listening_ = false;
    std::thread sap_rx_thread_;
    std::thread rtp_tx_thread_;

    net::UdpSocket arc_socket_;
    bool arc_active_ = false;
    std::thread arc_thread_;

    net::UdpSocket conmon_socket_;
    bool conmon_active_ = false;
    std::thread conmon_thread_;

    std::vector<std::string> warnings_;
    std::map<std::string, aes67::DiscoveredAes67Stream> discovered_;

    // Optional ARC bridge state
    std::string arc_device_name_;
    std::vector<std::string> arc_tx_labels_;
    std::vector<std::string> arc_rx_labels_;
    std::map<int, std::pair<std::string, std::string>> arc_subscriptions_; // rxId -> (txLabel, txDevice)
    int64_t arc_uptime_start_ms_ = 0;
};

json::Value config_to_json(const aes67::VirtualSoundcardConfig& cfg);

} // namespace dante::vsoundcard
