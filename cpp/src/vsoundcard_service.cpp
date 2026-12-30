#include "dante/vsoundcard_service.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <thread>

#include "dante/platform.hpp"
#include "dante/wire.hpp"

namespace dante::vsoundcard {

namespace {

constexpr int64_t kMeterRefreshMs = 25;
constexpr int64_t kRxStaleTimeoutMs = 1500;
constexpr int64_t kSapEntryTtlMs = 60000;

std::string sanitize_id(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        if (out.size() >= 40) break;
    }
    return out.empty() ? fallback : out;
}

bool is_allowed_buffer_size(int v) {
    return v == 32 || v == 64 || v == 128 || v == 256 || v == 512 || v == 1024 || v == 2048;
}

bool is_allowed_asio_format(const std::string& s) {
    return s == "ASIOSTInt32LSB" || s == "ASIOSTInt24LSB" || s == "ASIOSTFloat32LSB";
}

bool is_allowed_bridge_mode(const std::string& s) {
    return s == "wineasio_pipewire" || s == "flexasio_wasapi" || s == "native_dante_vs";
}

void write_u16_be(std::vector<uint8_t>& buf, size_t off, uint16_t val) {
    buf[off] = static_cast<uint8_t>((val >> 8) & 0xff);
    buf[off + 1] = static_cast<uint8_t>(val & 0xff);
}

uint16_t read_u16_be(const std::vector<uint8_t>& buf, size_t off) {
    return static_cast<uint16_t>((static_cast<uint16_t>(buf[off]) << 8) | buf[off + 1]);
}

} // namespace

aes67::LinuxAudioToolsStatus detect_linux_audio_tools() {
    aes67::LinuxAudioToolsStatus s;
    s.pipewire = platform::command_exists("pipewire");
    s.pw_cli = platform::command_exists("pw-cli");
    s.pw_jack = platform::command_exists("pw-jack");
    s.pactl = platform::command_exists("pactl");
    s.jackd = platform::command_exists("jackd");
    s.aplay = platform::command_exists("aplay");
    s.arecord = platform::command_exists("arecord");
    s.ptp4l = platform::command_exists("ptp4l");
    s.wine = platform::command_exists("wine");
    if (!platform::is_windows()) {
        bool ok = false;
        std::string mods = platform::read_text_file("/proc/modules", &ok);
        if (ok) {
            s.snd_aloop_loaded = mods.find("snd_aloop ") != std::string::npos || mods.rfind("snd_aloop\t", 0) == 0;
            s.ravenna_lkm_loaded = mods.find("MergingRavenna") != std::string::npos || mods.find("ravenna_alsa") != std::string::npos;
        }
        s.wineasio_installed =
            platform::file_exists("/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/wineasio64.dll") ||
            platform::file_exists("/usr/lib/wine/x86_64-windows/wineasio64.dll");
    }
    return s;
}

ConfigValidation validate_config(const json::Value& raw) {
    ConfigValidation res;
    if (!raw.is_object()) {
        res.error = "Configurazione Virtual Soundcard non valida.";
        return res;
    }

    aes67::VirtualSoundcardConfig c;
    c.device_name = raw.at_or_null("deviceName").as_string();
    if (!wire::is_valid_dante_label(c.device_name)) {
        res.error = "Nome dispositivo non valido (1-31 caratteri RFC, senza @).";
        return res;
    }
    c.bind_ip = raw.at_or_null("bindIp").as_string_or("127.0.0.1");
    if (!wire::is_allowed_dante_target_ip(c.bind_ip)) {
        res.error = "Indirizzo IP di bind non consentito.";
        return res;
    }
    c.interface_name = aes67::sanitize_linux_iface(raw.at_or_null("interfaceName").as_string_or("lo"));
    c.sample_rate = static_cast<int>(raw.at_or_null("sampleRate").as_int(48000));
    if (c.sample_rate != 48000 && c.sample_rate != 96000) {
        res.error = "Sample rate AES67 non valido (ammessi 48000 o 96000 Hz).";
        return res;
    }
    c.encoding = raw.at_or_null("encoding").as_string_or("L24");
    if (c.encoding != "L24" && c.encoding != "L16") {
        res.error = "Encoding AES67 non valido (ammessi L24 o L16).";
        return res;
    }
    c.packet_time_ms = raw.at_or_null("packetTimeMs").as_double(1.0);
    if (std::fabs(c.packet_time_ms - 0.25) > 1e-6 && std::fabs(c.packet_time_ms - 1.0) > 1e-6) {
        res.error = "Packet time AES67 non valido (ammessi 0.25 o 1 ms).";
        return res;
    }
    c.ptp_domain = static_cast<int>(raw.at_or_null("ptpDomain").as_int(0));
    if (c.ptp_domain < 0 || c.ptp_domain > 127) {
        res.error = "Dominio PTPv2 non valido (0-127).";
        return res;
    }
    c.tx_channels = static_cast<int>(raw.at_or_null("txChannels").as_int(8));
    c.rx_channels = static_cast<int>(raw.at_or_null("rxChannels").as_int(8));
    if (c.tx_channels < 1 || c.tx_channels > 32 || c.rx_channels < 1 || c.rx_channels > 32) {
        res.error = "Numero canali Tx/Rx non valido (1-32).";
        return res;
    }
    c.sap_announce_interval_sec = std::clamp(static_cast<int>(raw.at_or_null("sapAnnounceIntervalSec").as_int(5)), 1, 60);
    c.dante_arc_bridge = raw.at_or_null("danteArcBridge").as_bool(false);
    c.dante_arc_port = static_cast<int>(raw.at_or_null("danteArcPort").as_int(4440));
    c.dante_conmon_port = static_cast<int>(raw.at_or_null("danteConmonPort").as_int(8700));
    if (!aes67::is_valid_rtp_port(c.dante_arc_port) || !aes67::is_valid_rtp_port(c.dante_conmon_port)) {
        res.error = "Porte ARC/ConMon non valide (1024-65535).";
        return res;
    }
    if (c.dante_arc_bridge && c.dante_arc_port == c.dante_conmon_port) {
        res.error = "Le porte Dante ARC e ConMon devono essere diverse.";
        return res;
    }

    if (const auto* txs = raw.find("txStreams"); txs && txs->is_array()) {
        if (txs->as_array().size() > 8) {
            res.error = "Massimo 8 flussi AES67 Tx.";
            return res;
        }
        size_t i = 0;
        for (const auto& s : txs->as_array()) {
            ++i;
            aes67::VirtualTxStreamConfig t;
            t.id = sanitize_id(s.at_or_null("id").as_string(), "tx-aes67-" + std::to_string(i));
            t.name = s.at_or_null("name").as_string();
            if (!aes67::is_valid_aes67_session_name(t.name)) {
                res.error = "Nome flusso Tx non valido.";
                return res;
            }
            t.address = s.at_or_null("address").as_string();
            if (!aes67::is_allowed_aes67_stream_ip(t.address)) {
                res.error = "Indirizzo flusso Tx non consentito.";
                return res;
            }
            t.port = static_cast<int>(s.at_or_null("port").as_int(0));
            if (!aes67::is_valid_rtp_port(t.port)) {
                res.error = "Porta RTP Tx non valida.";
                return res;
            }
            t.channels = static_cast<int>(s.at_or_null("channels").as_int(0));
            if (t.channels < 1 || t.channels > 16) {
                res.error = "Canali Tx non validi (1-16).";
                return res;
            }
            t.encoding = s.at_or_null("encoding").as_string_or(c.encoding);
            t.sample_rate = static_cast<int>(s.at_or_null("sampleRate").as_int(c.sample_rate));
            t.packet_time_ms = s.at_or_null("packetTimeMs").as_double(c.packet_time_ms);
            t.payload_type = static_cast<int>(s.at_or_null("payloadType").as_int(96));
            if (t.payload_type < 96 || t.payload_type > 127) {
                res.error = "Payload type Tx non valido (96-127).";
                return res;
            }
            t.ptp_domain = std::clamp(static_cast<int>(s.at_or_null("ptpDomain").as_int(c.ptp_domain)), 0, 127);
            t.signal_source = s.at_or_null("signalSource").as_string_or("silence");
            if (t.signal_source != "silence" && t.signal_source != "sine_1khz_minus20" && t.signal_source != "pink_minus20") {
                res.error = "Sorgente segnale Tx non valida.";
                return res;
            }
            t.enabled = s.contains("enabled") ? s.at_or_null("enabled").as_bool(true) : true;
            c.tx_streams.push_back(std::move(t));
        }
    }

    if (const auto* rxs = raw.find("rxStreams"); rxs && rxs->is_array()) {
        if (rxs->as_array().size() > 8) {
            res.error = "Massimo 8 flussi AES67 Rx.";
            return res;
        }
        size_t i = 0;
        for (const auto& s : rxs->as_array()) {
            ++i;
            aes67::VirtualRxStreamConfig r;
            r.id = sanitize_id(s.at_or_null("id").as_string(), "rx-aes67-" + std::to_string(i));
            r.name = s.at_or_null("name").as_string();
            if (!aes67::is_valid_aes67_session_name(r.name)) {
                res.error = "Nome flusso Rx non valido.";
                return res;
            }
            r.address = s.at_or_null("address").as_string();
            if (!aes67::is_allowed_aes67_stream_ip(r.address)) {
                res.error = "Indirizzo flusso Rx non consentito.";
                return res;
            }
            r.port = static_cast<int>(s.at_or_null("port").as_int(0));
            if (!aes67::is_valid_rtp_port(r.port)) {
                res.error = "Porta RTP Rx non valida.";
                return res;
            }
            r.channels = static_cast<int>(s.at_or_null("channels").as_int(0));
            if (r.channels < 1 || r.channels > 16) {
                res.error = "Canali Rx non validi (1-16).";
                return res;
            }
            r.encoding = s.at_or_null("encoding").as_string_or(c.encoding);
            r.sample_rate = static_cast<int>(s.at_or_null("sampleRate").as_int(c.sample_rate));
            r.payload_type = static_cast<int>(s.at_or_null("payloadType").as_int(96));
            if (r.payload_type < 96 || r.payload_type > 127) {
                res.error = "Payload type Rx non valido (96-127).";
                return res;
            }
            r.enabled = s.contains("enabled") ? s.at_or_null("enabled").as_bool(true) : true;
            c.rx_streams.push_back(std::move(r));
        }
    }

    c.asio = aes67::create_default_asio_config(c.rx_channels, c.tx_channels);
    if (const auto* raw_asio = raw.find("asio"); raw_asio && raw_asio->is_object()) {
        std::string drv = raw_asio->at_or_null("driverName").as_string_or(c.asio.driver_name);
        if (!aes67::is_valid_asio_driver_name(drv)) {
            res.error = "Nome driver ASIO non valido.";
            return res;
        }
        int buf_sz = static_cast<int>(raw_asio->at_or_null("bufferSizeSamples").as_int(c.asio.buffer_size_samples));
        if (!is_allowed_buffer_size(buf_sz)) {
            res.error = "Buffer size ASIO non valido.";
            return res;
        }
        std::string fmt = raw_asio->at_or_null("sampleFormat").as_string_or(c.asio.sample_format);
        if (!is_allowed_asio_format(fmt)) {
            res.error = "Formato sample ASIO non valido.";
            return res;
        }
        std::string bm = raw_asio->at_or_null("bridgeMode").as_string_or(c.asio.bridge_mode);
        if (!is_allowed_bridge_mode(bm)) {
            res.error = "Modalita bridge ASIO non valida.";
            return res;
        }
        c.asio.enabled = raw_asio->contains("enabled") ? raw_asio->at_or_null("enabled").as_bool(true) : true;
        c.asio.driver_name = drv;
        c.asio.buffer_size_samples = buf_sz;
        c.asio.sample_format = fmt;
        c.asio.bridge_mode = bm;
        c.asio.clock_source = raw_asio->at_or_null("clockSource").as_string_or("ptp_aes67") == "internal_asio"
            ? "internal_asio"
            : "ptp_aes67";
        c.asio.input_channels = std::clamp(static_cast<int>(raw_asio->at_or_null("inputChannels").as_int(c.rx_channels)), 2, 32);
        c.asio.output_channels = std::clamp(static_cast<int>(raw_asio->at_or_null("outputChannels").as_int(c.tx_channels)), 2, 32);
    }

    res.ok = true;
    res.config = std::move(c);
    return res;
}

json::Value config_to_json(const aes67::VirtualSoundcardConfig& cfg) {
    json::Value o = json::Value::object();
    o["deviceName"] = cfg.device_name;
    o["bindIp"] = cfg.bind_ip;
    o["interfaceName"] = cfg.interface_name;
    o["sampleRate"] = cfg.sample_rate;
    o["encoding"] = cfg.encoding;
    o["packetTimeMs"] = cfg.packet_time_ms;
    o["ptpDomain"] = cfg.ptp_domain;
    o["txChannels"] = cfg.tx_channels;
    o["rxChannels"] = cfg.rx_channels;
    o["sapAnnounceIntervalSec"] = cfg.sap_announce_interval_sec;
    o["danteArcBridge"] = cfg.dante_arc_bridge;
    o["danteArcPort"] = cfg.dante_arc_port;
    o["danteConmonPort"] = cfg.dante_conmon_port;

    json::Value txs = json::Value::array();
    for (const auto& t : cfg.tx_streams) {
        json::Value s = json::Value::object();
        s["id"] = t.id;
        s["name"] = t.name;
        s["address"] = t.address;
        s["port"] = t.port;
        s["channels"] = t.channels;
        s["encoding"] = t.encoding;
        s["sampleRate"] = t.sample_rate;
        s["packetTimeMs"] = t.packet_time_ms;
        s["payloadType"] = t.payload_type;
        s["ptpDomain"] = t.ptp_domain;
        s["signalSource"] = t.signal_source;
        s["enabled"] = t.enabled;
        txs.push_back(std::move(s));
    }
    o["txStreams"] = std::move(txs);

    json::Value rxs = json::Value::array();
    for (const auto& r : cfg.rx_streams) {
        json::Value s = json::Value::object();
        s["id"] = r.id;
        s["name"] = r.name;
        s["address"] = r.address;
        s["port"] = r.port;
        s["channels"] = r.channels;
        s["encoding"] = r.encoding;
        s["sampleRate"] = r.sample_rate;
        s["payloadType"] = r.payload_type;
        s["enabled"] = r.enabled;
        rxs.push_back(std::move(s));
    }
    o["rxStreams"] = std::move(rxs);

    json::Value a = json::Value::object();
    a["enabled"] = cfg.asio.enabled;
    a["driverName"] = cfg.asio.driver_name;
    a["bufferSizeSamples"] = cfg.asio.buffer_size_samples;
    a["sampleFormat"] = cfg.asio.sample_format;
    a["bridgeMode"] = cfg.asio.bridge_mode;
    a["clockSource"] = cfg.asio.clock_source;
    a["inputChannels"] = cfg.asio.input_channels;
    a["outputChannels"] = cfg.asio.output_channels;
    o["asio"] = std::move(a);
    return o;
}

VirtualSoundcardManager::VirtualSoundcardManager()
    : config_(aes67::create_default_config()) {}

VirtualSoundcardManager::~VirtualSoundcardManager() {
    std::lock_guard<std::mutex> lk(op_mu_);
    stop_unlocked();
}

std::vector<aes67::ChannelLevelMeter> VirtualSoundcardManager::silent_meters(int channels) {
    std::vector<aes67::ChannelLevelMeter> out;
    out.reserve(static_cast<size_t>(channels));
    for (int i = 1; i <= channels; ++i) out.push_back({i, -96.0, -96.0});
    return out;
}

void VirtualSoundcardManager::push_warning_unlocked(const std::string& w) {
    warnings_.push_back(w);
    if (warnings_.size() > 16) warnings_.erase(warnings_.begin());
}

void VirtualSoundcardManager::init_arc_state_unlocked() {
    arc_device_name_ = config_.device_name;
    arc_tx_labels_.clear();
    arc_rx_labels_.clear();
    for (int i = 1; i <= config_.tx_channels; ++i) arc_tx_labels_.push_back("VSC-Tx-" + std::to_string(i));
    for (int i = 1; i <= config_.rx_channels; ++i) arc_rx_labels_.push_back("VSC-Rx-" + std::to_string(i));
    arc_subscriptions_.clear();
    arc_uptime_start_ms_ = platform::epoch_ms_now();
}

json::Value VirtualSoundcardManager::get_status_json() {
    auto tools = detect_linux_audio_tools();
    int64_t now_ms = platform::epoch_ms_now();

    std::lock_guard<std::mutex> lk(state_mu_);
    json::Value out = json::Value::object();
    out["running"] = running_.load();
    out["startedAt"] = started_at_.empty() ? json::Value(nullptr) : json::Value(started_at_);
    out["config"] = config_to_json(config_);
    out["sapListening"] = sap_listening_;
    out["arcBridgeActive"] = arc_active_;
    out["conmonBridgeActive"] = conmon_active_;

    json::Value tx_stats = json::Value::array();
    for (const auto& rt : tx_runtimes_) {
        json::Value s = json::Value::object();
        s["id"] = rt->cfg.id;
        s["name"] = rt->cfg.name;
        s["direction"] = "tx";
        s["address"] = rt->cfg.address;
        s["port"] = rt->cfg.port;
        s["channels"] = rt->cfg.channels;
        s["encoding"] = rt->cfg.encoding;
        s["sampleRate"] = rt->cfg.sample_rate;
        s["packets"] = static_cast<uint64_t>(rt->packets);
        s["bytes"] = static_cast<uint64_t>(rt->bytes);
        s["lostPackets"] = 0;
        s["outOfOrderPackets"] = 0;
        s["jitterUs"] = 0;
        s["bitrateMbps"] = rt->bitrate_mbps;
        s["active"] = running_.load() && rt->last_error.empty();
        if (!rt->last_error.empty()) s["lastError"] = rt->last_error;
        s["sdp"] = rt->sdp;
        json::Value lvls = json::Value::array();
        for (const auto& m : rt->levels) {
            json::Value mo = json::Value::object();
            mo["channel"] = m.channel;
            mo["peakDbfs"] = m.peak_dbfs;
            mo["rmsDbfs"] = m.rms_dbfs;
            lvls.push_back(std::move(mo));
        }
        s["levels"] = std::move(lvls);
        tx_stats.push_back(std::move(s));
    }
    out["txStats"] = std::move(tx_stats);

    json::Value rx_stats = json::Value::array();
    for (const auto& rt : rx_runtimes_) {
        bool stale = (rt->last_packet_ms > 0) && (now_ms - rt->last_packet_ms > kRxStaleTimeoutMs);
        json::Value s = json::Value::object();
        s["id"] = rt->cfg.id;
        s["name"] = rt->cfg.name;
        s["direction"] = "rx";
        s["address"] = rt->cfg.address;
        s["port"] = rt->cfg.port;
        s["channels"] = rt->cfg.channels;
        s["encoding"] = rt->cfg.encoding;
        s["sampleRate"] = rt->cfg.sample_rate;
        s["packets"] = static_cast<uint64_t>(rt->packets);
        s["bytes"] = static_cast<uint64_t>(rt->bytes);
        s["lostPackets"] = static_cast<uint64_t>(rt->lost_packets);
        s["outOfOrderPackets"] = static_cast<uint64_t>(rt->out_of_order_packets);
        s["jitterUs"] = rt->jitter.jitter_us;
        s["bitrateMbps"] = stale ? 0.0 : rt->bitrate_mbps;
        s["active"] = running_.load() && rt->active;
        if (!rt->last_error.empty()) s["lastError"] = rt->last_error;
        json::Value lvls = json::Value::array();
        const auto meters = stale ? silent_meters(rt->cfg.channels) : rt->levels;
        for (const auto& m : meters) {
            json::Value mo = json::Value::object();
            mo["channel"] = m.channel;
            mo["peakDbfs"] = m.peak_dbfs;
            mo["rmsDbfs"] = m.rms_dbfs;
            lvls.push_back(std::move(mo));
        }
        s["levels"] = std::move(lvls);
        rx_stats.push_back(std::move(s));
    }
    out["rxStats"] = std::move(rx_stats);

    for (auto it = discovered_.begin(); it != discovered_.end(); ) {
        if (now_ms - it->second.last_seen_ms > kSapEntryTtlMs) {
            it = discovered_.erase(it);
        } else {
            ++it;
        }
    }

    json::Value disc = json::Value::array();
    for (const auto& [_, d] : discovered_) {
        json::Value doj = json::Value::object();
        doj["key"] = d.key;
        doj["originIp"] = d.origin_ip;
        doj["sessionName"] = d.session_name;
        doj["address"] = d.address;
        doj["port"] = d.port;
        doj["channels"] = d.channels;
        doj["encoding"] = d.encoding;
        doj["sampleRate"] = d.sample_rate;
        doj["packetTimeMs"] = d.packet_time_ms;
        doj["payloadType"] = d.payload_type;
        doj["ptpDomain"] = d.ptp_domain;
        doj["lastSeenAt"] = d.last_seen_at;
        doj["sdpRaw"] = d.sdp_raw;
        disc.push_back(std::move(doj));
    }
    out["discoveredStreams"] = std::move(disc);

    json::Value warns = json::Value::array();
    for (const auto& w : warnings_) warns.push_back(w);
    out["warnings"] = std::move(warns);

    json::Value lt = json::Value::object();
    lt["pipewire"] = tools.pipewire;
    lt["pwCli"] = tools.pw_cli;
    lt["pwJack"] = tools.pw_jack;
    lt["pactl"] = tools.pactl;
    lt["jackd"] = tools.jackd;
    lt["aplay"] = tools.aplay;
    lt["arecord"] = tools.arecord;
    lt["ptp4l"] = tools.ptp4l;
    lt["wine"] = tools.wine;
    lt["wineasioInstalled"] = tools.wineasio_installed;
    lt["sndAloopLoaded"] = tools.snd_aloop_loaded;
    lt["ravennaLkmLoaded"] = tools.ravenna_lkm_loaded;
    lt["windowsAsioDrivers"] = json::Value::array();
    out["linuxTools"] = std::move(lt);

    return out;
}

json::Value VirtualSoundcardManager::start(const aes67::VirtualSoundcardConfig& config) {
    {
        std::lock_guard<std::mutex> lk(op_mu_);
        stop_unlocked();
        {
            std::lock_guard<std::mutex> slk(state_mu_);
            config_ = config;
            warnings_.clear();
            init_arc_state_unlocked();
            stop_flag_.store(false);
            running_.store(true);
            started_at_ = platform::iso_timestamp_now();
            start_sap_unlocked();
            start_rx_unlocked();
            start_tx_unlocked();
            if (config_.dante_arc_bridge) {
                start_dante_bridge_unlocked();
            }
        }
    }
    return get_status_json();
}

json::Value VirtualSoundcardManager::stop() {
    {
        std::lock_guard<std::mutex> lk(op_mu_);
        stop_unlocked();
    }
    return get_status_json();
}

json::Value VirtualSoundcardManager::update_config(const aes67::VirtualSoundcardConfig& config) {
    if (running_.load()) {
        return start(config);
    }
    {
        std::lock_guard<std::mutex> slk(state_mu_);
        config_ = config;
        init_arc_state_unlocked();
    }
    return get_status_json();
}

void VirtualSoundcardManager::clear_discovered() {
    std::lock_guard<std::mutex> slk(state_mu_);
    discovered_.clear();
}

json::Value VirtualSoundcardManager::send_one_shot_sap_probe() {
    {
        std::lock_guard<std::mutex> slk(state_mu_);
        if (!sap_socket_.is_open()) start_sap_unlocked();
        for (const auto& rt : tx_runtimes_) send_sap_unlocked(*rt, false);
    }
    return get_status_json();
}

void VirtualSoundcardManager::stop_unlocked() {
    stop_flag_.store(true);
    running_.store(false);

    {
        std::lock_guard<std::mutex> slk(state_mu_);
        if (sap_socket_.is_open()) {
            for (const auto& rt : tx_runtimes_) {
                send_sap_unlocked(*rt, true);
            }
        }
    }

    if (rtp_tx_thread_.joinable()) rtp_tx_thread_.join();
    if (sap_rx_thread_.joinable()) sap_rx_thread_.join();
    for (auto& rt : rx_runtimes_) {
        if (rt->worker.joinable()) rt->worker.join();
    }
    if (arc_thread_.joinable()) arc_thread_.join();
    if (conmon_thread_.joinable()) conmon_thread_.join();

    std::lock_guard<std::mutex> slk(state_mu_);
    started_at_.clear();
    tx_runtimes_.clear();
    rx_runtimes_.clear();
    sap_socket_.close();
    sap_listening_ = false;
    arc_socket_.close();
    arc_active_ = false;
    conmon_socket_.close();
    conmon_active_ = false;
}

void VirtualSoundcardManager::start_sap_unlocked() {
    if (!sap_socket_.open(true)) {
        push_warning_unlocked("Impossibile aprire socket SAP UDP 9875.");
        return;
    }
    std::string err;
    if (!sap_socket_.bind_ipv4("0.0.0.0", aes67::AES67_SAP_PORT, &err)) {
        push_warning_unlocked("SAP UDP 9875: " + err);
        sap_socket_.close();
        return;
    }
    sap_listening_ = true;
    sap_socket_.set_multicast_ttl(32);
    sap_socket_.set_multicast_loopback(true);
    if (config_.bind_ip != "127.0.0.1") {
        sap_socket_.set_multicast_interface(config_.bind_ip);
    }
    if (!sap_socket_.join_multicast(aes67::AES67_SAP_MULTICAST_ADDR, config_.bind_ip, &err)) {
        push_warning_unlocked("Multicast SAP non disponibile (" + err + ").");
    }
    sap_rx_thread_ = std::thread(&VirtualSoundcardManager::sap_rx_loop, this);
}

void VirtualSoundcardManager::send_sap_unlocked(const TxRuntime& rt, bool is_delete) {
    if (!sap_socket_.is_open()) return;
    auto frame = aes67::encode_sap_announcement_packet(config_.bind_ip, rt.msg_id_hash, rt.sdp, is_delete);
    sap_socket_.send_to(aes67::AES67_SAP_MULTICAST_ADDR, aes67::AES67_SAP_PORT, frame);
    if (config_.bind_ip == "127.0.0.1") {
        sap_socket_.send_to("127.0.0.1", aes67::AES67_SAP_PORT, frame);
    }
}

void VirtualSoundcardManager::start_tx_unlocked() {
    std::string now_sec = std::to_string(platform::epoch_ms_now() / 1000);
    int64_t start_ns = platform::monotonic_ns_now();
    size_t idx = 0;

    for (const auto& cfg : config_.tx_streams) {
        if (!cfg.enabled) continue;
        ++idx;
        auto rt = std::make_unique<TxRuntime>();
        rt->cfg = cfg;
        rt->sequence_number = static_cast<uint16_t>((idx * 173 + 11) & 0xffff);
        rt->ssrc = (static_cast<uint32_t>(aes67::hash_string_to_msg_id(cfg.id)) << 16) | 0xae67u;
        rt->next_send_ns = start_ns;
        rt->interval_ns = static_cast<int64_t>(std::llround(cfg.packet_time_ms * 1'000'000.0));
        rt->samples_per_ch = aes67::samples_per_rtp_packet(cfg.sample_rate, cfg.packet_time_ms);
        rt->session_id = now_sec + std::to_string(idx);
        aes67::Aes67SdpSession sdp;
        sdp.session_name = config_.device_name + "-" + cfg.name;
        sdp.origin_ip = config_.bind_ip;
        sdp.session_id = rt->session_id;
        sdp.session_version = "1";
        sdp.address = cfg.address;
        sdp.ttl = 32;
        sdp.port = cfg.port;
        sdp.payload_type = cfg.payload_type;
        sdp.encoding = cfg.encoding;
        sdp.sample_rate = cfg.sample_rate;
        sdp.channels = cfg.channels;
        sdp.packet_time_ms = cfg.packet_time_ms;
        sdp.ptp_domain = cfg.ptp_domain;
        sdp.grandmaster_id = "02-42-AC-FF-FE-00-67-01";
        sdp.direction = "sendonly";
        rt->sdp = aes67::generate_aes67_session_sdp(sdp);
        rt->msg_id_hash = aes67::hash_string_to_msg_id(config_.device_name + ":" + cfg.id);
        rt->gen_state.seed = static_cast<uint32_t>(1337 + idx * 97);
        rt->bitrate_window_start_ms = platform::epoch_ms_now();
        rt->bitrate_mbps = aes67::estimated_aes67_bitrate_mbps(cfg.sample_rate, cfg.channels, cfg.encoding, cfg.packet_time_ms);
        rt->levels = silent_meters(cfg.channels);

        int ip_bytes = aes67::rtp_packet_ip_size_bytes(cfg.sample_rate, cfg.channels, cfg.encoding, cfg.packet_time_ms);
        if (ip_bytes > 1500) {
            push_warning_unlocked("Tx \"" + cfg.name + "\": " + std::to_string(ip_bytes) + " B/pacchetto supera MTU 1500 B.");
        }

        if (!rt->socket.open(true)) {
            rt->last_error = "Errore creazione socket UDP Tx";
        } else if (wire::is_allowed_multicast_ipv4(cfg.address)) {
            std::string bind_host = config_.bind_ip == "127.0.0.1" ? "0.0.0.0" : config_.bind_ip;
            rt->socket.bind_ipv4(bind_host, 0);
            rt->socket.set_multicast_ttl(32);
            rt->socket.set_multicast_loopback(true);
            if (config_.bind_ip != "127.0.0.1") rt->socket.set_multicast_interface(config_.bind_ip);
        }

        send_sap_unlocked(*rt, false);
        tx_runtimes_.push_back(std::move(rt));
    }

    if (!tx_runtimes_.empty()) {
        rtp_tx_thread_ = std::thread(&VirtualSoundcardManager::rtp_tx_loop, this);
    }
}

void VirtualSoundcardManager::start_rx_unlocked() {
    for (const auto& cfg : config_.rx_streams) {
        if (!cfg.enabled) continue;
        auto rt = std::make_unique<RxRuntime>();
        rt->cfg = cfg;
        rt->bitrate_window_start_ms = platform::epoch_ms_now();
        rt->levels = silent_meters(cfg.channels);
        if (rt->socket.open(true)) {
            std::string bind_host = wire::is_allowed_multicast_ipv4(cfg.address) ? "0.0.0.0" : cfg.address;
            std::string err;
            if (rt->socket.bind_ipv4(bind_host, static_cast<uint16_t>(cfg.port), &err)) {
                rt->active = true;
                if (wire::is_allowed_multicast_ipv4(cfg.address)) {
                    if (!rt->socket.join_multicast(cfg.address, config_.bind_ip, &err)) {
                        rt->last_error = "Multicast join: " + err;
                        push_warning_unlocked("Rx \"" + cfg.name + "\" join " + cfg.address + ": " + err);
                    }
                }
            } else {
                rt->last_error = err;
                push_warning_unlocked("Rx \"" + cfg.name + "\": " + err);
            }
        }
        rx_runtimes_.push_back(std::move(rt));
    }
    for (auto& rt : rx_runtimes_) {
        if (rt->active) {
            rt->worker = std::thread(&VirtualSoundcardManager::rx_stream_loop, this, rt.get());
        }
    }
}

void VirtualSoundcardManager::start_dante_bridge_unlocked() {
    std::string err;
    if (arc_socket_.open(true) && arc_socket_.bind_ipv4(config_.bind_ip, static_cast<uint16_t>(config_.dante_arc_port), &err)) {
        arc_active_ = true;
        arc_thread_ = std::thread(&VirtualSoundcardManager::arc_bridge_loop, this);
    } else {
        push_warning_unlocked("Bridge Dante ARC (" + config_.bind_ip + ":" + std::to_string(config_.dante_arc_port) + "): " + err);
        arc_socket_.close();
    }

    err.clear();
    if (conmon_socket_.open(true) && conmon_socket_.bind_ipv4(config_.bind_ip, static_cast<uint16_t>(config_.dante_conmon_port), &err)) {
        conmon_active_ = true;
        conmon_thread_ = std::thread(&VirtualSoundcardManager::conmon_bridge_loop, this);
    } else {
        push_warning_unlocked("Bridge ConMon (" + config_.bind_ip + ":" + std::to_string(config_.dante_conmon_port) + "): " + err);
        conmon_socket_.close();
    }
}

void VirtualSoundcardManager::rtp_tx_loop() {
    int64_t next_sap_ns = platform::monotonic_ns_now() + static_cast<int64_t>(config_.sap_announce_interval_sec) * 1'000'000'000LL;
    while (!stop_flag_.load()) {
        int64_t now_ns = platform::monotonic_ns_now();
        int64_t now_ms = platform::epoch_ms_now();
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (now_ns >= next_sap_ns) {
                for (const auto& rt : tx_runtimes_) send_sap_unlocked(*rt, false);
                next_sap_ns = now_ns + static_cast<int64_t>(config_.sap_announce_interval_sec) * 1'000'000'000LL;
            }
            for (auto& rt : tx_runtimes_) {
                int sent = 0;
                std::vector<uint8_t> last_pkt;
                while (now_ns >= rt->next_send_ns && sent < 16) {
                    auto pcm = aes67::generate_pcm_frame_samples(
                        rt->samples_per_ch, rt->cfg.channels, rt->cfg.sample_rate, rt->cfg.signal_source, rt->gen_state
                    );
                    auto pkt = aes67::encode_rtp_audio_packet(
                        static_cast<uint8_t>(rt->cfg.payload_type),
                        rt->sequence_number,
                        rt->timestamp,
                        rt->ssrc,
                        rt->cfg.encoding,
                        pcm
                    );
                    rt->sequence_number = static_cast<uint16_t>(rt->sequence_number + 1);
                    rt->timestamp += static_cast<uint32_t>(rt->samples_per_ch);
                    rt->next_send_ns += rt->interval_ns;
                    ++sent;

                    std::string err;
                    if (!rt->socket.send_to(rt->cfg.address, static_cast<uint16_t>(rt->cfg.port), pkt, &err)) {
                        rt->last_error = err;
                    } else {
                        rt->last_error.clear();
                    }
                    rt->packets++;
                    rt->bytes += pkt.size();
                    rt->bitrate_window_bytes += pkt.size();
                    rt->last_packet_ms = now_ms;
                    last_pkt = std::move(pkt);
                }
                if (!last_pkt.empty() && last_pkt.size() > 12 &&
                    (rt->last_meter_ms == 0 || now_ms - rt->last_meter_ms >= kMeterRefreshMs)) {
                    rt->levels = aes67::measure_pcm_payload_levels(
                        last_pkt.data() + 12, last_pkt.size() - 12, rt->cfg.channels, rt->cfg.encoding
                    );
                    rt->last_meter_ms = now_ms;
                }
                if (now_ns - rt->next_send_ns > rt->interval_ns * 16) {
                    rt->next_send_ns = now_ns;
                }
                int64_t elapsed = now_ms - rt->bitrate_window_start_ms;
                if (elapsed >= 1000) {
                    rt->bitrate_mbps = std::round((((static_cast<double>(rt->bitrate_window_bytes) * 8.0) / elapsed) / 1000.0) * 1000.0) / 1000.0;
                    rt->bitrate_window_bytes = 0;
                    rt->bitrate_window_start_ms = now_ms;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void VirtualSoundcardManager::sap_rx_loop() {
    while (!stop_flag_.load()) {
        auto r = sap_socket_.recv_from(100, 4096);
        if (r.status != net::UdpSocket::RecvResult::Status::Ok) continue;
        auto decoded = aes67::decode_sap_announcement_packet(r.data);
        if (!decoded || !decoded->sdp) continue;
        std::lock_guard<std::mutex> lk(state_mu_);
        std::string key = decoded->origin_ip + ":" + decoded->sdp->address + ":" + std::to_string(decoded->sdp->port);
        if (decoded->is_delete) {
            discovered_.erase(key);
            continue;
        }
        aes67::DiscoveredAes67Stream entry;
        entry.key = key;
        entry.origin_ip = decoded->origin_ip.empty() ? r.from_ip : decoded->origin_ip;
        entry.session_name = decoded->sdp->session_name;
        entry.address = decoded->sdp->address;
        entry.port = decoded->sdp->port;
        entry.channels = decoded->sdp->channels;
        entry.encoding = decoded->sdp->encoding;
        entry.sample_rate = decoded->sdp->sample_rate;
        entry.packet_time_ms = decoded->sdp->packet_time_ms;
        entry.payload_type = decoded->sdp->payload_type;
        entry.ptp_domain = decoded->sdp->ptp_domain;
        entry.last_seen_ms = platform::epoch_ms_now();
        entry.last_seen_at = platform::iso_timestamp_now();
        entry.sdp_raw = decoded->sdp_raw;
        discovered_[key] = std::move(entry);
    }
}

void VirtualSoundcardManager::rx_stream_loop(RxRuntime* rt_ptr) {
    while (!stop_flag_.load()) {
        auto r = rt_ptr->socket.recv_from(100, 4096);
        if (r.status != net::UdpSocket::RecvResult::Status::Ok) continue;
        auto decoded = aes67::decode_rtp_audio_packet(r.data);
        if (!decoded) continue;

        double now_perf_ms = static_cast<double>(platform::monotonic_ns_now()) / 1'000'000.0;
        int64_t now_wall_ms = platform::epoch_ms_now();

        std::lock_guard<std::mutex> lk(state_mu_);
        auto& rt = *rt_ptr;
        if (decoded->header.payload_type != rt.cfg.payload_type) continue;

        if (rt.has_ssrc && decoded->header.ssrc != rt.last_ssrc) {
            rt.has_seq = false;
            rt.has_ts = false;
            rt.jitter = {};
        }
        rt.has_ssrc = true;
        rt.last_ssrc = decoded->header.ssrc;
        rt.packets++;
        rt.bytes += r.data.size();
        rt.bitrate_window_bytes += r.data.size();
        rt.last_packet_ms = now_wall_ms;

        bool is_dup = false;
        if (rt.has_seq) {
            int32_t delta = aes67::rtp_sequence_delta(decoded->header.sequence_number, rt.last_seq);
            if (delta > 1) {
                rt.lost_packets += static_cast<uint64_t>(delta - 1);
                rt.last_seq = decoded->header.sequence_number;
            } else if (delta == 1) {
                rt.last_seq = decoded->header.sequence_number;
            } else {
                rt.out_of_order_packets++;
                if (delta == 0) is_dup = true;
            }
        } else {
            rt.has_seq = true;
            rt.last_seq = decoded->header.sequence_number;
        }

        if (!is_dup) {
            rt.jitter = aes67::update_rfc3550_jitter_us(
                rt.jitter,
                now_perf_ms,
                decoded->header.timestamp,
                rt.cfg.sample_rate,
                rt.has_ts ? std::optional<uint32_t>(rt.last_ts) : std::nullopt
            );
            rt.has_ts = true;
            rt.last_ts = decoded->header.timestamp;
        }

        if (rt.last_meter_ms == 0 || now_wall_ms - rt.last_meter_ms >= kMeterRefreshMs) {
            size_t min_bytes = static_cast<size_t>(rt.cfg.channels * aes67::bytes_per_sample(rt.cfg.encoding));
            if (decoded->payload.size() >= min_bytes) {
                rt.levels = aes67::measure_pcm_payload_levels(
                    decoded->payload.data(), decoded->payload.size(), rt.cfg.channels, rt.cfg.encoding
                );
                rt.last_meter_ms = now_wall_ms;
            }
        }

        int64_t elapsed = now_wall_ms - rt.bitrate_window_start_ms;
        if (elapsed >= 1000) {
            rt.bitrate_mbps = std::round((((static_cast<double>(rt.bitrate_window_bytes) * 8.0) / elapsed) / 1000.0) * 1000.0) / 1000.0;
            rt.bitrate_window_bytes = 0;
            rt.bitrate_window_start_ms = now_wall_ms;
        }
    }
}

void VirtualSoundcardManager::arc_bridge_loop() {
    while (!stop_flag_.load()) {
        auto r = arc_socket_.recv_from(100, 4096);
        if (r.status != net::UdpSocket::RecvResult::Status::Ok) continue;
        auto hdr = wire::decode_arc_header(r.data);
        if (!hdr.valid) continue;

        std::vector<uint8_t> reply;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            switch (hdr.opcode) {
                case wire::arc_opcode::GET_DEVICE_NAME: {
                    std::vector<uint8_t> p(arc_device_name_.begin(), arc_device_name_.end());
                    p.push_back(0);
                    reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001, p);
                    break;
                }
                case wire::arc_opcode::SET_DEVICE_NAME: {
                    std::string next = wire::read_null_terminated(r.data.data(), r.data.size(), 10);
                    if (wire::is_valid_dante_label(next)) {
                        arc_device_name_ = next;
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    } else {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                    }
                    break;
                }
                case wire::arc_opcode::GET_CHANNEL_COUNT: {
                    std::vector<uint8_t> p(4, 0);
                    write_u16_be(p, 0, static_cast<uint16_t>(arc_tx_labels_.size()));
                    write_u16_be(p, 2, static_cast<uint16_t>(arc_rx_labels_.size()));
                    reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001, p);
                    break;
                }
                case wire::arc_opcode::GET_TX_CHANNELS: {
                    uint16_t start = std::max<uint16_t>(1, r.data.size() >= 14 ? read_u16_be(r.data, 12) : 1);
                    std::vector<uint16_t> ids;
                    for (uint16_t i = start; i <= std::min<size_t>(arc_tx_labels_.size(), start + 15); ++i) ids.push_back(i);
                    size_t header_len = 12 + ids.size() * 4;
                    std::vector<uint8_t> out(header_len, 0);
                    std::vector<uint8_t> str_pool;
                    for (size_t idx = 0; idx < ids.size(); ++idx) {
                        uint16_t id = ids[idx];
                        uint16_t off = static_cast<uint16_t>(header_len + str_pool.size());
                        write_u16_be(out, 12 + idx * 4, id);
                        write_u16_be(out, 14 + idx * 4, off);
                        const auto& lbl = arc_tx_labels_[id - 1];
                        str_pool.insert(str_pool.end(), lbl.begin(), lbl.end());
                        str_pool.push_back(0);
                    }
                    out.insert(out.end(), str_pool.begin(), str_pool.end());
                    out[0] = 0x27; out[1] = 0xff;
                    write_u16_be(out, 2, static_cast<uint16_t>(out.size()));
                    write_u16_be(out, 4, hdr.sequence_id);
                    write_u16_be(out, 6, hdr.opcode);
                    write_u16_be(out, 8, 0x0001);
                    write_u16_be(out, 10, static_cast<uint16_t>(ids.size()));
                    reply = std::move(out);
                    break;
                }
                case wire::arc_opcode::GET_RX_CHANNELS: {
                    uint16_t start = std::max<uint16_t>(1, r.data.size() >= 14 ? read_u16_be(r.data, 12) : 1);
                    std::vector<uint16_t> ids;
                    for (uint16_t i = start; i <= std::min<size_t>(arc_rx_labels_.size(), start + 15); ++i) ids.push_back(i);
                    size_t header_len = 12 + ids.size() * 8;
                    std::vector<uint8_t> out(header_len, 0);
                    std::vector<uint8_t> str_pool;
                    for (size_t idx = 0; idx < ids.size(); ++idx) {
                        uint16_t id = ids[idx];
                        uint16_t lbl_off = static_cast<uint16_t>(header_len + str_pool.size());
                        const auto& lbl = arc_rx_labels_[id - 1];
                        str_pool.insert(str_pool.end(), lbl.begin(), lbl.end());
                        str_pool.push_back(0);

                        uint16_t tx_ch_off = 0, tx_dev_off = 0;
                        auto sit = arc_subscriptions_.find(id);
                        if (sit != arc_subscriptions_.end()) {
                            tx_ch_off = static_cast<uint16_t>(header_len + str_pool.size());
                            str_pool.insert(str_pool.end(), sit->second.first.begin(), sit->second.first.end());
                            str_pool.push_back(0);
                            tx_dev_off = static_cast<uint16_t>(header_len + str_pool.size());
                            str_pool.insert(str_pool.end(), sit->second.second.begin(), sit->second.second.end());
                            str_pool.push_back(0);
                        }
                        size_t base = 12 + idx * 8;
                        write_u16_be(out, base, id);
                        write_u16_be(out, base + 2, lbl_off);
                        write_u16_be(out, base + 4, tx_ch_off);
                        write_u16_be(out, base + 6, tx_dev_off);
                    }
                    out.insert(out.end(), str_pool.begin(), str_pool.end());
                    out[0] = 0x27; out[1] = 0xff;
                    write_u16_be(out, 2, static_cast<uint16_t>(out.size()));
                    write_u16_be(out, 4, hdr.sequence_id);
                    write_u16_be(out, 6, hdr.opcode);
                    write_u16_be(out, 8, 0x0001);
                    write_u16_be(out, 10, static_cast<uint16_t>(ids.size()));
                    reply = std::move(out);
                    break;
                }
                case wire::arc_opcode::ADD_SUBSCRIPTION: {
                    if (r.data.size() < 16) {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                        break;
                    }
                    uint16_t rx_id = read_u16_be(r.data, 10);
                    uint16_t ch_off = read_u16_be(r.data, 12);
                    uint16_t dev_off = read_u16_be(r.data, 14);
                    if (ch_off < 16 || ch_off >= r.data.size() || dev_off < 16 || dev_off >= r.data.size()) {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                        break;
                    }
                    std::string ch = wire::read_null_terminated(r.data.data(), r.data.size(), ch_off);
                    std::string dev = wire::read_null_terminated(r.data.data(), r.data.size(), dev_off);
                    if (rx_id >= 1 && rx_id <= arc_rx_labels_.size() && wire::is_valid_dante_label(ch) && wire::is_valid_dante_label(dev)) {
                        arc_subscriptions_[rx_id] = {ch, dev};
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    } else {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                    }
                    break;
                }
                case wire::arc_opcode::CLEAR_SUBSCRIPTION: {
                    uint16_t rx_id = r.data.size() >= 12 ? read_u16_be(r.data, 10) : 0;
                    if (rx_id >= 1 && rx_id <= arc_rx_labels_.size()) {
                        arc_subscriptions_.erase(rx_id);
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    } else {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                    }
                    break;
                }
                case wire::arc_opcode::SET_TX_CHANNEL_NAME: {
                    uint16_t ch_id = r.data.size() >= 12 ? read_u16_be(r.data, 10) : 0;
                    std::string lbl = r.data.size() >= 13 ? wire::read_null_terminated(r.data.data(), r.data.size(), 12) : "";
                    if (ch_id >= 1 && ch_id <= arc_tx_labels_.size() && wire::is_valid_dante_label(lbl)) {
                        arc_tx_labels_[ch_id - 1] = lbl;
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    } else {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                    }
                    break;
                }
                case wire::arc_opcode::SET_RX_CHANNEL_NAME: {
                    uint16_t ch_id = r.data.size() >= 12 ? read_u16_be(r.data, 10) : 0;
                    std::string lbl = r.data.size() >= 13 ? wire::read_null_terminated(r.data.data(), r.data.size(), 12) : "";
                    if (ch_id >= 1 && ch_id <= arc_rx_labels_.size() && wire::is_valid_dante_label(lbl)) {
                        arc_rx_labels_[ch_id - 1] = lbl;
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    } else {
                        reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0002);
                    }
                    break;
                }
                default:
                    reply = wire::make_arc_reply(hdr.sequence_id, hdr.opcode, 0x0001);
                    break;
            }
        }
        if (!reply.empty()) {
            arc_socket_.send_to(r.from_ip, r.from_port, reply);
        }
    }
}

void VirtualSoundcardManager::conmon_bridge_loop() {
    while (!stop_flag_.load()) {
        auto r = conmon_socket_.recv_from(100, 1024);
        if (r.status != net::UdpSocket::RecvResult::Status::Ok) continue;
        if (r.data.size() < 8) continue;
        uint16_t head = read_u16_be(r.data, 0);
        uint16_t seq = read_u16_be(r.data, 4);
        uint16_t op = read_u16_be(r.data, 6);
        if (!wire::resolve_conmon_layout(head) || op != wire::CONMON_TELEMETRY_OPCODE) continue;

        wire::ConMonTelemetryData t;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            t.temperature_c = 35.0;
            t.uptime_hours = static_cast<double>(platform::epoch_ms_now() - arc_uptime_start_ms_) / 3'600'000.0;
            t.primary_link_up = true;
            t.primary_speed_mbps = 1000;
            t.latency_histogram = {92, 6, 2, 0, 0, 0};
            for (const auto& rt : tx_runtimes_) {
                for (const auto& m : rt->levels) t.tx_levels_db.push_back(static_cast<int>(std::lround(m.peak_dbfs)));
            }
            while (t.tx_levels_db.size() < arc_tx_labels_.size()) t.tx_levels_db.push_back(-96);
            t.tx_levels_db.resize(arc_tx_labels_.size());

            double max_j = 0.0;
            uint32_t drops = 0;
            for (const auto& rt : rx_runtimes_) {
                max_j = std::max(max_j, rt->jitter.jitter_us);
                drops += static_cast<uint32_t>(rt->lost_packets);
                for (const auto& m : rt->levels) t.rx_levels_db.push_back(static_cast<int>(std::lround(m.peak_dbfs)));
            }
            while (t.rx_levels_db.size() < arc_rx_labels_.size()) t.rx_levels_db.push_back(-96);
            t.rx_levels_db.resize(arc_rx_labels_.size());
            t.jitter_us = max_j;
            t.dropped_packets = drops;
        }
        auto reply = wire::encode_conmon_telemetry_reply(seq, t);
        conmon_socket_.send_to(r.from_ip, r.from_port, reply);
    }
}

} // namespace dante::vsoundcard
