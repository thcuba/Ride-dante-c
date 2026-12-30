#include "dante/audio_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <sstream>

#include "dante/aes67_engine.hpp"
#include "dante/platform.hpp"
#include "dante/wire.hpp"

namespace dante::audio_bridge {
namespace {

std::string to_lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool is_allowed_rate(int rate) {
    return rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
}

bool is_allowed_quantum(int q) {
    return q == 32 || q == 48 || q == 64 || q == 96 || q == 128 || q == 256 || q == 512 || q == 1024;
}

} // namespace

std::string backend_to_string(BridgeBackend b) {
    switch (b) {
        case BridgeBackend::PipeWire: return "pipewire";
        case BridgeBackend::Jack: return "jack";
        case BridgeBackend::WindowsAsioWasapi: return "windows_asio_wasapi";
    }
    return "pipewire";
}

BridgeBackend backend_from_string(const std::string& raw) {
    std::string low = to_lower_copy(raw);
    if (low == "jack") return BridgeBackend::Jack;
    if (low == "windows_asio_wasapi" || low == "asio" || low == "wasapi") return BridgeBackend::WindowsAsioWasapi;
    return BridgeBackend::PipeWire;
}

std::string validate_and_sanitize_name(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        }
        if (out.size() >= 31) break;
    }
    return out.empty() ? fallback : out;
}

std::string generate_pipewire_dropin_config(const BridgeConfig& cfg) {
    std::string safe_name = validate_and_sanitize_name(cfg.node_name, "DanteAES67VSC");
    std::string safe_iface = aes67::sanitize_linux_iface(cfg.interface_name);
    std::string tx_ip = aes67::is_allowed_aes67_stream_ip(cfg.tx_multicast_ip) ? cfg.tx_multicast_ip : "239.69.1.10";
    std::string rx_ip = aes67::is_allowed_aes67_stream_ip(cfg.rx_multicast_ip) ? cfg.rx_multicast_ip : "239.69.1.11";
    std::string fmt = (cfg.encoding == "L16") ? "S16BE" : "S24BE";

    std::ostringstream oss;
    oss << "# ~/.config/pipewire/pipewire.conf.d/50-dante-aes67-vsc.conf\n"
        << "# Bridge reale PipeWire <-> AES67 RTP/SAP (Linux x86_64)\n"
        << "context.properties = {\n"
        << "  default.clock.rate = " << cfg.sample_rate << "\n"
        << "  default.clock.quantum = " << cfg.quantum_samples << "\n"
        << "  default.clock.allowed-rates = [ 44100 48000 88200 96000 ]\n"
        << "}\n\n"
        << "context.modules = [\n"
        << "  {\n"
        << "    name = libpipewire-module-rtp-sink\n"
        << "    args = {\n"
        << "      local.ifname = \"" << safe_iface << "\"\n"
        << "      destination.ip = \"" << tx_ip << "\"\n"
        << "      destination.port = " << cfg.tx_port << "\n"
        << "      sess.name = \"" << safe_name << "-TX\"\n"
        << "      sess.min-ptime = " << cfg.packet_time_ms << "\n"
        << "      sess.max-ptime = " << cfg.packet_time_ms << "\n"
        << "      sess.sap.announce = true\n"
        << "      audio.format = \"" << fmt << "\"\n"
        << "      audio.rate = " << cfg.sample_rate << "\n"
        << "      audio.channels = " << cfg.tx_channels << "\n"
        << "      node.name = \"dante_aes67_tx\"\n"
        << "      node.description = \"" << safe_name << " AES67 TX\"\n"
        << "      stream.props = { media.class = \"Audio/Sink\" }\n"
        << "    }\n"
        << "  }\n"
        << "  {\n"
        << "    name = libpipewire-module-rtp-source\n"
        << "    args = {\n"
        << "      local.ifname = \"" << safe_iface << "\"\n"
        << "      source.ip = \"" << rx_ip << "\"\n"
        << "      source.port = " << cfg.rx_port << "\n"
        << "      sess.name = \"" << safe_name << "-RX\"\n"
        << "      sess.sap.listen = true\n"
        << "      audio.format = \"" << fmt << "\"\n"
        << "      audio.rate = " << cfg.sample_rate << "\n"
        << "      audio.channels = " << cfg.rx_channels << "\n"
        << "      node.name = \"dante_aes67_rx\"\n"
        << "      node.description = \"" << safe_name << " AES67 RX\"\n"
        << "      stream.props = { media.class = \"Audio/Source\" }\n"
        << "    }\n"
        << "  }\n"
        << "]\n";
    return oss.str();
}

std::string generate_jack_startup_command(const BridgeConfig& cfg) {
    std::string safe_name = validate_and_sanitize_name(cfg.node_name, "DanteAES67VSC");
    std::ostringstream oss;
    oss << "# Avvio server JACK (oppure wrapper pw-jack su host PipeWire)\n"
        << "pw-metadata -n settings 0 clock.force-rate " << cfg.sample_rate << "\n"
        << "pw-metadata -n settings 0 clock.force-quantum " << cfg.quantum_samples << "\n"
        << "jackd -d dummy -r " << cfg.sample_rate << " -p " << cfg.quantum_samples
        << " -C " << cfg.rx_channels << " -P " << cfg.tx_channels << " &\n"
        << "# Collegamento nodo AES67: " << safe_name << " (" << cfg.tx_channels << "x" << cfg.rx_channels << ")";
    return oss.str();
}

std::string generate_windows_bridge_notes(const BridgeConfig& cfg) {
    std::string safe_name = validate_and_sanitize_name(cfg.node_name, "DanteAES67VSC");
    std::ostringstream oss;
    oss << "# Profilo Windows x86_64 (WASAPI Exclusive / FlexASIO / Dante VSC)\n"
        << "backend = \"Windows WASAPI\"\n"
        << "driverName = \"" << safe_name << "-ASIO\"\n"
        << "sampleRate = " << cfg.sample_rate << "\n"
        << "bufferSizeSamples = " << cfg.quantum_samples << "\n"
        << "inputChannels = " << cfg.rx_channels << "\n"
        << "outputChannels = " << cfg.tx_channels << "\n"
        << "txMulticast = \"" << cfg.tx_multicast_ip << ":" << cfg.tx_port << "\"\n"
        << "rxMulticast = \"" << cfg.rx_multicast_ip << ":" << cfg.rx_port << "\"\n";
    return oss.str();
}

BridgeTools detect_audio_tools() {
    BridgeTools t;
#ifdef _WIN32
    t.windows_host = true;
#else
    t.pipewire = platform::command_exists("pipewire");
    t.pw_cli = platform::command_exists("pw-cli");
    t.pw_dump = platform::command_exists("pw-dump");
    t.pw_loopback = platform::command_exists("pw-loopback");
    t.pw_jack = platform::command_exists("pw-jack");
    t.pactl = platform::command_exists("pactl");
    t.jackd = platform::command_exists("jackd");
    t.jack_lsp = platform::command_exists("jack_lsp");
    t.ptp4l = platform::command_exists("ptp4l");

    if (t.pw_cli) {
        bool ok = false;
        std::string info = platform::run_command_capture("pw-cli", {"info", "0"}, 1200, &ok);
        t.pipewire_daemon_active = ok && !info.empty();
    }
    if (t.jack_lsp) {
        bool ok = false;
        std::string ports = platform::run_command_capture("jack_lsp", {}, 1200, &ok);
        t.jack_daemon_active = ok && !ports.empty();
    }
#endif
    return t;
}

AudioBridgeManager::AudioBridgeManager() {
#ifdef _WIN32
    cfg_.backend = BridgeBackend::WindowsAsioWasapi;
#else
    cfg_.backend = BridgeBackend::PipeWire;
#endif
    last_message_ = "Bridge pronto (nessun file di configurazione ancora applicato).";
    updated_at_ = platform::iso_timestamp_now();
}

BridgeConfig AudioBridgeManager::get_config() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
}

std::pair<bool, std::string> AudioBridgeManager::update_config(const json::Value& body) {
    std::lock_guard<std::mutex> lk(mu_);
    BridgeConfig next = cfg_;

    if (body.contains("backend")) {
        next.backend = backend_from_string(body.at_or_null("backend").as_string());
    }
    if (body.contains("nodeName")) {
        std::string n = body.at_or_null("nodeName").as_string();
        if (n.empty() || n.size() > 31) return {false, "Nome nodo non valido (1-31 caratteri)."};
        next.node_name = validate_and_sanitize_name(n, "DanteAES67VSC");
    }
    if (body.contains("interfaceName")) {
        next.interface_name = aes67::sanitize_linux_iface(body.at_or_null("interfaceName").as_string());
    }
    if (body.contains("txMulticastIp")) {
        std::string ip = body.at_or_null("txMulticastIp").as_string();
        if (!aes67::is_allowed_aes67_stream_ip(ip)) return {false, "IP TX multicast/loopback non consentito."};
        next.tx_multicast_ip = ip;
    }
    if (body.contains("rxMulticastIp")) {
        std::string ip = body.at_or_null("rxMulticastIp").as_string();
        if (!aes67::is_allowed_aes67_stream_ip(ip)) return {false, "IP RX multicast/loopback non consentito."};
        next.rx_multicast_ip = ip;
    }
    if (body.contains("txPort")) {
        const auto& v = body.at_or_null("txPort");
        if (!v.is_number()) return {false, "Porta RTP TX non valida."};
        int p = static_cast<int>(v.as_int(-1));
        if (!aes67::is_valid_rtp_port(p)) return {false, "Porta RTP TX non valida."};
        next.tx_port = p;
    }
    if (body.contains("rxPort")) {
        const auto& v = body.at_or_null("rxPort");
        if (!v.is_number()) return {false, "Porta RTP RX non valida."};
        int p = static_cast<int>(v.as_int(-1));
        if (!aes67::is_valid_rtp_port(p)) return {false, "Porta RTP RX non valida."};
        next.rx_port = p;
    }
    if (body.contains("sampleRate")) {
        const auto& v = body.at_or_null("sampleRate");
        if (!v.is_number()) return {false, "Sample rate non supportato (44100/48000/88200/96000)."};
        int sr = static_cast<int>(v.as_int(-1));
        if (!is_allowed_rate(sr)) return {false, "Sample rate non supportato (44100/48000/88200/96000)."};
        next.sample_rate = sr;
    }
    if (body.contains("quantumSamples")) {
        const auto& v = body.at_or_null("quantumSamples");
        if (!v.is_number()) return {false, "Buffer quantum non valido (32..1024)."};
        int q = static_cast<int>(v.as_int(-1));
        if (!is_allowed_quantum(q)) return {false, "Buffer quantum non valido (32..1024)."};
        next.quantum_samples = q;
    }
    if (body.contains("txChannels")) {
        const auto& v = body.at_or_null("txChannels");
        if (!v.is_number()) return {false, "Numero canali TX non valido (1-32)."};
        int ch = static_cast<int>(v.as_int(-1));
        if (ch < 1 || ch > 32) return {false, "Numero canali TX non valido (1-32)."};
        next.tx_channels = ch;
    }
    if (body.contains("rxChannels")) {
        const auto& v = body.at_or_null("rxChannels");
        if (!v.is_number()) return {false, "Numero canali RX non valido (1-32)."};
        int ch = static_cast<int>(v.as_int(-1));
        if (ch < 1 || ch > 32) return {false, "Numero canali RX non valido (1-32)."};
        next.rx_channels = ch;
    }
    if (body.contains("encoding")) {
        std::string e = body.at_or_null("encoding").as_string();
        if (e != "L16" && e != "L24") return {false, "Encoding AES67 deve essere L16 o L24."};
        next.encoding = e;
    }

    if (next.backend != cfg_.backend) {
        last_applied_path_.clear();
    }
    cfg_ = std::move(next);
    updated_at_ = platform::iso_timestamp_now();
    last_message_ = "Configurazione bridge aggiornata.";
    return {true, ""};
}

std::string AudioBridgeManager::resolve_config_path() const {
#ifdef _WIN32
    const char* local = std::getenv("LOCALAPPDATA");
    std::filesystem::path base = (local && *local) ? local : ".";
    return (base / "DanteControlLinux" / "flexasio-aes67.toml").string();
#else
    if (cfg_.backend == BridgeBackend::WindowsAsioWasapi) {
        return (std::filesystem::path("/tmp") / "flexasio-aes67.toml").string();
    }
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::filesystem::path base;
    if (xdg && *xdg) {
        base = xdg;
    } else {
        const char* home = std::getenv("HOME");
        base = (home && *home) ? (std::filesystem::path(home) / ".config") : std::filesystem::path("/tmp");
    }
    if (cfg_.backend == BridgeBackend::Jack) {
        return (base / "dante-control-linux" / "dante-aes67-jack.sh").string();
    }
    return (base / "pipewire" / "pipewire.conf.d" / "50-dante-aes67-vsc.conf").string();
#endif
}

std::vector<DetectedAudioNode> AudioBridgeManager::query_live_nodes() const {
    std::vector<DetectedAudioNode> nodes;
#ifndef _WIN32
    if (platform::command_exists("jack_lsp")) {
        bool ok = false;
        std::string out = platform::run_command_capture("jack_lsp", {}, 1000, &ok);
        if (ok) {
            std::istringstream iss(out);
            std::string line;
            int idx = 1;
            while (std::getline(iss, line) && nodes.size() < 24) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) {
                    nodes.push_back({"jack-" + std::to_string(idx++), line, "JACK Port"});
                }
            }
        }
    }
    if (nodes.empty() && platform::command_exists("pw-cli")) {
        bool ok = false;
        std::string out = platform::run_command_capture("pw-cli", {"list-objects", "Node"}, 1200, &ok);
        if (ok) {
            std::istringstream iss(out);
            std::string line;
            std::string cur_id;
            while (std::getline(iss, line) && nodes.size() < 24) {
                if (line.find("id ") != std::string::npos && line.find("type PipeWire:Interface:Node") != std::string::npos) {
                    cur_id = line.substr(0, std::min<size_t>(16, line.size()));
                } else if (line.find("node.name") != std::string::npos) {
                    size_t q1 = line.find('"');
                    size_t q2 = (q1 == std::string::npos) ? std::string::npos : line.find('"', q1 + 1);
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        nodes.push_back({cur_id.empty() ? "pw" : cur_id, line.substr(q1 + 1, q2 - q1 - 1), "PipeWire Node"});
                    }
                }
            }
        }
    }
#endif
    return nodes;
}

json::Value AudioBridgeManager::apply_bridge() {
    auto tools = detect_audio_tools();
    std::lock_guard<std::mutex> lk(mu_);
    std::string cfg_path = resolve_config_path();
    std::string content =
        (cfg_.backend == BridgeBackend::WindowsAsioWasapi)
            ? generate_windows_bridge_notes(cfg_)
            : (cfg_.backend == BridgeBackend::Jack)
                ? generate_jack_startup_command(cfg_)
                : generate_pipewire_dropin_config(cfg_);

    bool written = platform::write_text_file(cfg_path, content);
    updated_at_ = platform::iso_timestamp_now();
    if (written) {
        active_ = true;
        last_applied_path_ = cfg_path;
        if (cfg_.backend == BridgeBackend::PipeWire) {
            last_message_ = tools.pipewire_daemon_active
                ? "Configurazione PipeWire AES67 scritta. Riavvia PipeWire con: systemctl --user restart pipewire"
                : "Configurazione PipeWire AES67 generata su disco (daemon PipeWire non attivo in questo ambiente).";
        } else if (cfg_.backend == BridgeBackend::Jack) {
            last_message_ = tools.jack_daemon_active
                ? "Parametri bridge JACK pronti (server JACK rilevato)."
                : "Script e parametri JACK pronti (server jackd/pw-jack non attivo in questo ambiente).";
        } else {
            last_message_ = "Profilo Windows WASAPI/ASIO generato su disco.";
        }
    } else {
        active_ = false;
        last_message_ = "Impossibile scrivere il file di configurazione in " + cfg_path;
    }

    json::Value out = json::Value::object();
    out["ok"] = written;
    out["configPath"] = cfg_path;
    out["message"] = last_message_;
    out["configPreview"] = content;
    return out;
}

json::Value AudioBridgeManager::stop_bridge() {
    std::lock_guard<std::mutex> lk(mu_);
    active_ = false;
    updated_at_ = platform::iso_timestamp_now();
    last_message_ = "Bridge audio disattivato (configurazione mantenuta su disco).";
    json::Value out = json::Value::object();
    out["ok"] = true;
    out["active"] = false;
    out["message"] = last_message_;
    return out;
}

json::Value AudioBridgeManager::status_json() const {
    auto tools = detect_audio_tools();
    auto nodes = query_live_nodes();
    std::lock_guard<std::mutex> lk(mu_);

    json::Value cfg = json::Value::object();
    cfg["backend"] = backend_to_string(cfg_.backend);
    cfg["nodeName"] = cfg_.node_name;
    cfg["interfaceName"] = cfg_.interface_name;
    cfg["txMulticastIp"] = cfg_.tx_multicast_ip;
    cfg["txPort"] = cfg_.tx_port;
    cfg["rxMulticastIp"] = cfg_.rx_multicast_ip;
    cfg["rxPort"] = cfg_.rx_port;
    cfg["sampleRate"] = cfg_.sample_rate;
    cfg["quantumSamples"] = cfg_.quantum_samples;
    cfg["txChannels"] = cfg_.tx_channels;
    cfg["rxChannels"] = cfg_.rx_channels;
    cfg["packetTimeMs"] = cfg_.packet_time_ms;
    cfg["encoding"] = cfg_.encoding;

    json::Value tj = json::Value::object();
    tj["pipewire"] = tools.pipewire;
    tj["pwCli"] = tools.pw_cli;
    tj["pwDump"] = tools.pw_dump;
    tj["pwLoopback"] = tools.pw_loopback;
    tj["pwJack"] = tools.pw_jack;
    tj["pactl"] = tools.pactl;
    tj["jackd"] = tools.jackd;
    tj["jackLsp"] = tools.jack_lsp;
    tj["ptp4l"] = tools.ptp4l;
    tj["pipewireDaemonActive"] = tools.pipewire_daemon_active;
    tj["jackDaemonActive"] = tools.jack_daemon_active;
    tj["windowsHost"] = tools.windows_host;

    json::Value nj = json::Value::array();
    for (const auto& n : nodes) {
        json::Value o = json::Value::object();
        o["id"] = n.id;
        o["name"] = n.name;
        o["mediaClass"] = n.media_class;
        nj.push_back(std::move(o));
    }

    double one_way_ms = (static_cast<double>(cfg_.quantum_samples) / cfg_.sample_rate) * 1000.0;
    std::string preview = (cfg_.backend == BridgeBackend::Jack)
        ? generate_jack_startup_command(cfg_)
        : (cfg_.backend == BridgeBackend::WindowsAsioWasapi)
            ? generate_windows_bridge_notes(cfg_)
            : generate_pipewire_dropin_config(cfg_);

    json::Value out = json::Value::object();
    out["active"] = active_;
    out["platform"] = platform::platform_name();
    out["config"] = std::move(cfg);
    out["tools"] = std::move(tj);
    out["liveNodes"] = std::move(nj);
    out["estimatedLatencyMs"] = std::round((one_way_ms * 2.0 + cfg_.packet_time_ms) * 100.0) / 100.0;
    out["configPath"] = last_applied_path_.empty() ? resolve_config_path() : last_applied_path_;
    out["configPreview"] = preview;
    out["message"] = last_message_;
    out["updatedAt"] = updated_at_;
    return out;
}

} // namespace dante::audio_bridge
