#include "dante/activator_modules.hpp"
#include "dante/dante_service.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <future>
#include <map>
#include <random>
#include <set>
#include <thread>

#include "dante/mdns_embedded_bridge.h"
#include "dante/platform.hpp"
#include "dante/subnet_scanner.hpp"
#include "dante/udp_socket.hpp"

namespace dante::service {

namespace {

uint16_t clamp_port(const json::Value& v, uint16_t fallback) {
    if (!v.is_number()) return fallback;
    int64_t n = v.as_int(fallback);
    if (n < 1024 || n > 65535) return fallback;
    return static_cast<uint16_t>(n);
}

int clamp_timeout(const json::Value& v, int fallback = 900) {
    if (!v.is_number()) return fallback;
    return std::clamp(static_cast<int>(std::llround(v.as_double(fallback))), 200, 2500);
}

std::string sanitize_iface(const std::string& raw) {
    if (raw.empty() || raw.size() > 20) return "eth0";
    for (unsigned char c : raw) {
        bool ok = std::isalnum(c) || c == '_' || c == '.' || c == ':' || c == '-';
        if (!ok) return "eth0";
    }
    return raw;
}

uint16_t random_seq(std::string* error_out = nullptr) {
    uint16_t val = 0;
    if (activator::csprng_bytes(reinterpret_cast<uint8_t*>(&val), sizeof(val))) {
        return val == 0 ? 1 : val;
    }
    if (error_out) *error_out = "Generatore casuale crittografico libsodium non disponibile (sodium_init/randombytes_buf).";
    return 0;
}

net::ExchangeResult activator_udp_exchange(
    const std::string& ip,
    uint16_t port,
    const std::vector<uint8_t>& frame,
    int timeout_ms
) {
    net::ExchangeResult out;
    out.tx_hex = wire::format_wire_hex_dump(frame);
    auto ar = activator::asio_udp_exchange(ip, port, frame, timeout_ms);
    out.rtt_ms = ar.rtt_ms;
    if (ar.ok) {
        out.status = net::ExchangeResult::Status::Reply;
        out.rx_bytes = std::move(ar.rx_bytes);
        out.rx_hex = wire::format_wire_hex_dump(out.rx_bytes);
    } else if (ar.timed_out) {
        out.status = net::ExchangeResult::Status::Timeout;
        out.error_message = ar.error;
    } else {
        out.status = net::ExchangeResult::Status::Error;
        out.error_message = ar.error;
    }
    return out;
}

std::string hex4(uint16_t val) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%04x", val);
    return std::string(buf);
}

json::Value telemetry_to_json(const wire::ConMonTelemetryData& t) {
    json::Value o = json::Value::object();
    o["temperatureC"] = t.temperature_c;
    o["uptimeHours"] = t.uptime_hours;
    o["offsetUs"] = t.offset_us;
    o["jitterUs"] = t.jitter_us;
    o["frequencyOffsetPpm"] = t.frequency_offset_ppm;
    o["primaryLinkUp"] = t.primary_link_up;
    o["secondaryLinkUp"] = t.secondary_link_up;
    o["primarySpeedMbps"] = t.primary_speed_mbps;
    o["secondarySpeedMbps"] = t.secondary_speed_mbps;
    o["rxErrors"] = static_cast<uint64_t>(t.rx_errors);
    o["txErrors"] = static_cast<uint64_t>(t.tx_errors);
    o["crcErrors"] = static_cast<uint64_t>(t.crc_errors);
    o["droppedPackets"] = static_cast<uint64_t>(t.dropped_packets);
    json::Value h = json::Value::array();
    for (int b : t.latency_histogram) h.push_back(b);
    o["latencyHistogram"] = std::move(h);
    json::Value tx = json::Value::array();
    for (int v : t.tx_levels_db) tx.push_back(v);
    o["txLevelsDb"] = std::move(tx);
    json::Value rx = json::Value::array();
    for (int v : t.rx_levels_db) rx.push_back(v);
    o["rxLevelsDb"] = std::move(rx);
    return o;
}

} // namespace

json::Value packet_trace_to_json(const PacketTrace& p) {
    json::Value o = json::Value::object();
    o["id"] = p.id;
    o["timestamp"] = p.timestamp;
    o["direction"] = p.direction;
    o["protocol"] = p.protocol;
    o["port"] = p.port;
    o["target"] = p.target;
    o["opcodeName"] = p.opcode_name;
    o["length"] = static_cast<uint64_t>(p.length);
    o["summary"] = p.summary;
    o["hexDump"] = p.hex_dump;
    return o;
}

PacketTrace DanteService::make_packet_trace(
    const std::string& direction,
    const std::string& protocol,
    int port,
    const std::string& target,
    const std::string& opcode_name,
    const std::vector<uint8_t>& bytes,
    const std::string& summary
) {
    static std::atomic<uint64_t> seq {1};
    PacketTrace t;
    t.id = "pkt-" + std::to_string(platform::epoch_ms_now()) + "-" + std::to_string(seq.fetch_add(1));
    t.timestamp = platform::iso_timestamp_now();
    t.direction = direction;
    t.protocol = protocol;
    t.port = port;
    t.target = target;
    t.opcode_name = opcode_name;
    t.length = bytes.size();
    t.summary = summary;
    t.hex_dump = wire::format_wire_hex_dump(bytes);
    return t;
}

DanteService::DanteService(std::string data_dir, std::string app_version)
    : data_dir_(std::move(data_dir)),
      presets_file_((std::filesystem::path(data_dir_) / "presets.json").string()),
      app_version_(std::move(app_version)) {}

json::Value DanteService::get_health_json() const {
    json::Value o = json::Value::object();
    o["ok"] = true;
    o["module"] = "dante-control-linux-cpp";
    o["version"] = app_version_;
    o["platform"] = platform::platform_name();
    o["arch"] = platform::arch_name();
    o["hostname"] = platform::hostname();
    o["release"] = platform::os_release();
    o["activatorModules"] = activator::modules_summary_json();
    return o;
}

json::Value DanteService::get_network_interfaces_json() const {
    auto ifaces = platform::list_ipv4_interfaces();
    json::Value arr = json::Value::array();
    for (const auto& i : ifaces) {
        json::Value o = json::Value::object();
        o["name"] = i.name;
        o["address"] = i.address;
        o["netmask"] = i.netmask;
        o["mac"] = i.mac;
        o["cidr"] = i.cidr.empty() ? json::Value(nullptr) : json::Value(i.cidr);
        o["family"] = i.family;
        o["internal"] = i.internal;
        arr.push_back(std::move(o));
    }
    json::Value out = json::Value::object();
    out["hostname"] = platform::hostname();
    out["platform"] = platform::platform_name() + " " + platform::os_release();
    out["interfaces"] = std::move(arr);
    return out;
}

json::Value DanteService::post_network_scan_json(const json::Value& body) const {
    std::string iface = sanitize_iface(body.at_or_null("interfaceName").as_string_or("eth0"));
    bool ptp4l = platform::command_exists("ptp4l");
    bool pw = platform::command_exists("pw-cli");

    json::Value notes = json::Value::array();
    std::string mode = "sandbox";
    int discovered = 0;

    // DNS-SD browse is performed in-process by the embedded mDNSResponder core (379.27.1).
    const auto dnssd = activator::dnssd_browse_services("_netaudio-arc._udp", 1000);
    if (dnssd.supported) {
        mode = "live";
        discovered = static_cast<int>(dnssd.services.size());
        notes.push_back(discovered > 0
            ? "Trovati " + std::to_string(discovered) + " annunci mDNS _netaudio-arc._udp tramite mDNSResponder embedded."
            : "Scansione mDNSResponder embedded completata: nessun dispositivo hardware Dante rilevato su questo segmento LAN.");
    } else {
        notes.push_back(dnssd.note);
    }

    notes.push_back(ptp4l
        ? "linuxptp (ptp4l) disponibile per clock sync PTPv2 su Linux."
        : platform::format_missing_host_tool_note("ptp4l"));
    notes.push_back(pw
        ? "PipeWire rilevato: pronto per bridge AES67 / SAP."
        : platform::format_missing_host_tool_note("pipewire"));

    json::Value out = json::Value::object();
    out["mode"] = mode;
    out["timestamp"] = platform::iso_timestamp_now();
    out["interfaceUsed"] = iface;
    // Legacy key kept for frontend compatibility: now reflects the embedded mDNSResponder backend.
    out["avahiAvailable"] = dnssd.supported;
    out["dnssdBackend"] = "mdnsresponder-embedded";
    out["ptp4lAvailable"] = ptp4l;
    out["pipewireAvailable"] = pw;
    out["discoveredCount"] = discovered;
    out["notes"] = std::move(notes);
    return out;
}

std::vector<PresetRecord> DanteService::read_presets_unlocked() const {
    std::vector<PresetRecord> out;
    bool ok = false;
    std::string raw = platform::read_text_file(presets_file_, &ok);
    if (!ok) return out;
    auto parsed = json::parse(raw);
    if (!parsed.ok || !parsed.value.is_array()) return out;
    for (const auto& item : parsed.value.as_array()) {
        if (!item.is_object()) continue;
        PresetRecord p;
        p.id = item.at_or_null("id").as_string();
        p.name = item.at_or_null("name").as_string();
        p.updated_at = item.at_or_null("updatedAt").as_string();
        p.device_count = static_cast<int>(item.at_or_null("deviceCount").as_int(0));
        p.subscription_count = static_cast<int>(item.at_or_null("subscriptionCount").as_int(0));
        p.xml = item.at_or_null("xml").as_string();
        if (!p.id.empty()) out.push_back(std::move(p));
    }
    return out;
}

void DanteService::write_presets_unlocked(const std::vector<PresetRecord>& presets) const {
    platform::ensure_directory(data_dir_);
    json::Value arr = json::Value::array();
    for (const auto& p : presets) {
        json::Value o = json::Value::object();
        o["id"] = p.id;
        o["name"] = p.name;
        o["updatedAt"] = p.updated_at;
        o["deviceCount"] = p.device_count;
        o["subscriptionCount"] = p.subscription_count;
        o["xml"] = p.xml;
        arr.push_back(std::move(o));
    }
    platform::write_text_file(presets_file_, arr.dump(true));
}

json::Value DanteService::list_presets_json() {
    std::lock_guard<std::mutex> lk(presets_mu_);
    auto presets = read_presets_unlocked();
    json::Value arr = json::Value::array();
    for (const auto& p : presets) {
        json::Value o = json::Value::object();
        o["id"] = p.id;
        o["name"] = p.name;
        o["updatedAt"] = p.updated_at;
        o["deviceCount"] = p.device_count;
        o["subscriptionCount"] = p.subscription_count;
        o["xml"] = p.xml;
        arr.push_back(std::move(o));
    }
    json::Value out = json::Value::object();
    out["presets"] = std::move(arr);
    return out;
}

std::pair<int, json::Value> DanteService::create_preset(const json::Value& body) {
    std::string name = body.at_or_null("name").as_string();
    std::string xml = body.at_or_null("xml").as_string();
    if (name.empty() || name.size() > 64) {
        json::Value e = json::Value::object();
        e["error"] = "Nome preset non valido (1-64 caratteri).";
        return {400, std::move(e)};
    }
    if (xml.find("<preset") == std::string::npos) {
        json::Value e = json::Value::object();
        e["error"] = "Contenuto XML preset non valido.";
        return {400, std::move(e)};
    }

    PresetRecord rec;
    rec.id = "preset-" + std::to_string(platform::epoch_ms_now());
    rec.name = name;
    rec.updated_at = platform::iso_timestamp_now();
    rec.device_count = static_cast<int>(body.at_or_null("deviceCount").as_int(0));
    rec.subscription_count = static_cast<int>(body.at_or_null("subscriptionCount").as_int(0));
    rec.xml = xml;

    {
        std::lock_guard<std::mutex> lk(presets_mu_);
        auto list = read_presets_unlocked();
        list.insert(list.begin(), rec);
        if (list.size() > 30) list.resize(30);
        write_presets_unlocked(list);
    }

    json::Value po = json::Value::object();
    po["id"] = rec.id;
    po["name"] = rec.name;
    po["updatedAt"] = rec.updated_at;
    po["deviceCount"] = rec.device_count;
    po["subscriptionCount"] = rec.subscription_count;
    po["xml"] = rec.xml;
    json::Value out = json::Value::object();
    out["preset"] = std::move(po);
    return {201, std::move(out)};
}

std::pair<int, json::Value> DanteService::delete_preset(const std::string& id) {
    std::lock_guard<std::mutex> lk(presets_mu_);
    auto list = read_presets_unlocked();
    size_t before = list.size();
    list.erase(std::remove_if(list.begin(), list.end(), [&](const PresetRecord& p) { return p.id == id; }), list.end());
    if (list.size() == before) {
        json::Value e = json::Value::object();
        e["error"] = "Preset non trovato.";
        return {404, std::move(e)};
    }
    write_presets_unlocked(list);
    json::Value ok = json::Value::object();
    ok["ok"] = true;
    return {200, std::move(ok)};
}

MdnsBrowseResult DanteService::browse_mdns_raw(const std::string& service_name, int listen_ms) {
    MdnsBrowseResult res;
    std::string regtype = service_name;
    if (!regtype.empty() && regtype.back() == '.') regtype.pop_back();
    const std::string local_suffix = ".local";
    if (regtype.size() > local_suffix.size() &&
        regtype.compare(regtype.size() - local_suffix.size(), local_suffix.size(), local_suffix) == 0) {
        regtype.resize(regtype.size() - local_suffix.size());
    }
    res.query_bytes = wire::build_mdns_ptr_query_bytes(service_name);
    res.query_hex = wire::format_wire_hex_dump(res.query_bytes);

    // DNS-SD browse/resolve is executed in-process by mDNSResponder 379.27.1 (no Avahi, no raw socket fallback).
    const auto dnssd = activator::dnssd_browse_services(regtype, listen_ms);
    res.status = dnssd.supported ? "ok" : "sandbox";
    res.services = dnssd.services;
    for (const auto& s : dnssd.services) {
        json::Value ro = json::Value::object();
        ro["fromIp"] = s.ip;
        ro["size"] = static_cast<uint64_t>(s.instance_name.size());
        ro["textPreview"] = s.instance_name + " (" + s.host + ":" + std::to_string(s.port) + ")";
        res.responses.push_back(std::move(ro));
    }
    res.note = dnssd.note;
    return res;
}

SyncDeviceResult DanteService::interrogate_device(
    const std::string& ip,
    uint16_t port,
    const wire::DiscoveredMdnsService* meta,
    const std::string& discovered_via,
    uint16_t conmon_port
) {
    SyncDeviceResult out;
    std::string target = ip + ":" + std::to_string(port);
    std::string seq_error;
    const uint16_t seq = random_seq(&seq_error);
    if (seq == 0) {
        out.ok = false;
        out.status = "error";
        out.note = seq_error;
        return out;
    }

    auto name_frame = wire::encode_arc_get_device_name(seq);
    out.packets.push_back(make_packet_trace("TX", "ARC", port, target, "GET_DEVICE_NAME", name_frame, "GET_DEVICE_NAME -> " + target));
    auto name_res = activator_udp_exchange(ip, port, name_frame, 750);
    if (name_res.status != net::ExchangeResult::Status::Reply) {
        out.ok = false;
        out.status = name_res.status == net::ExchangeResult::Status::Timeout ? "timeout" : "error";
        out.note = out.status == "timeout"
            ? "Nessuna risposta ARC da " + target + " entro 750 ms."
            : "Errore UDP verso " + target + ": " + name_res.error_message;
        return out;
    }

    std::string resolved_name = wire::decode_arc_device_name_reply(name_res.rx_bytes).value_or(
        meta && !meta->instance_name.empty() ? meta->instance_name : ("Dante-" + ip.substr(ip.rfind('.') + 1))
    );
    out.rtt_ms = name_res.rtt_ms;
    out.packets.push_back(make_packet_trace(
        "RX", "ARC", port, target, "GET_DEVICE_NAME_REPLY", name_res.rx_bytes,
        "DEVICE_NAME \"" + resolved_name + "\""
    ));

    auto cnt_frame = wire::encode_arc_get_channel_count(static_cast<uint16_t>(seq + 1));
    auto cnt_res = activator_udp_exchange(ip, port, cnt_frame, 600);
    int tx_count = 0, rx_count = 0;
    if (cnt_res.status == net::ExchangeResult::Status::Reply) {
        if (auto c = wire::decode_arc_channel_count_reply(cnt_res.rx_bytes)) {
            tx_count = c->first;
            rx_count = c->second;
        }
    }

    std::vector<wire::DecodedChannelEntry> tx_channels;
    int tx_limit = std::min(64, tx_count > 0 ? tx_count : 16);
    for (int start = 1; start <= tx_limit; start += 16) {
        auto f = wire::encode_arc_get_tx_channels(static_cast<uint16_t>(seq + 2 + static_cast<uint16_t>(start)), static_cast<uint16_t>(start));
        auto r = activator_udp_exchange(ip, port, f, 550);
        if (r.status != net::ExchangeResult::Status::Reply) break;
        auto batch = wire::decode_arc_tx_channels_reply(r.rx_bytes);
        if (batch.empty()) break;
        for (auto& ch : batch) {
            bool dup = std::any_of(tx_channels.begin(), tx_channels.end(), [&](const auto& e) { return e.id == ch.id; });
            if (!dup) tx_channels.push_back(std::move(ch));
        }
        if (batch.size() < 16) break;
    }

    std::vector<wire::DecodedRxChannelEntry> rx_channels;
    json::Value subs = json::Value::array();
    std::string now_iso = platform::iso_timestamp_now();
    int rx_limit = std::min(64, rx_count > 0 ? rx_count : 16);
    for (int start = 1; start <= rx_limit; start += 16) {
        auto f = wire::encode_arc_get_rx_channels(static_cast<uint16_t>(seq + 130 + static_cast<uint16_t>(start)), static_cast<uint16_t>(start));
        auto r = activator_udp_exchange(ip, port, f, 550);
        if (r.status != net::ExchangeResult::Status::Reply) break;
        auto batch = wire::decode_arc_rx_channels_reply(r.rx_bytes);
        if (batch.empty()) break;
        for (auto& ch : batch) {
            bool dup = std::any_of(rx_channels.begin(), rx_channels.end(), [&](const auto& e) { return e.id == ch.id; });
            if (!dup) {
                if (ch.tx_channel_label && ch.tx_device_name) {
                    json::Value sub = json::Value::object();
                    sub["rxChannelId"] = ch.id;
                    sub["txDeviceName"] = *ch.tx_device_name;
                    sub["txChannelLabel"] = *ch.tx_channel_label;
                    sub["createdAt"] = now_iso;
                    subs.push_back(std::move(sub));
                }
                rx_channels.push_back(std::move(ch));
            }
        }
        if (batch.size() < 16) break;
    }

    // Best-effort ConMon telemetry poll
    auto cm_frame = wire::encode_conmon_telemetry_request(static_cast<uint16_t>(seq + 300));
    auto cm_res = activator_udp_exchange(ip, conmon_port, cm_frame, 450);
    std::optional<wire::ConMonTelemetryData> telem;
    if (cm_res.status == net::ExchangeResult::Status::Reply) {
        telem = wire::decode_conmon_telemetry_reply(cm_res.rx_bytes);
        if (telem) {
            out.packets.push_back(make_packet_trace(
                "RX", "ConMon", conmon_port, ip + ":" + std::to_string(conmon_port), "TELEMETRY_REPLY",
                cm_res.rx_bytes, "Temp " + std::to_string(telem->temperature_c) + "C"
            ));
        }
    }

    if (tx_channels.empty() && tx_count > 0) {
        int synth = std::min(64, tx_count);
        for (int id = 1; id <= synth; ++id) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02d", id);
            tx_channels.push_back({static_cast<uint16_t>(id), buf});
        }
    }
    if (rx_channels.empty() && rx_count > 0) {
        int synth = std::min(64, rx_count);
        for (int id = 1; id <= synth; ++id) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02d", id);
            rx_channels.push_back({static_cast<uint16_t>(id), buf, std::nullopt, std::nullopt});
        }
    }

    if (tx_channels.empty() && tx_count > 0) {
        int synth = std::min(64, tx_count);
        for (int id = 1; id <= synth; ++id) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02d", id);
            tx_channels.push_back({static_cast<uint16_t>(id), buf});
        }
    }
    if (rx_channels.empty() && rx_count > 0) {
        int synth = std::min(64, rx_count);
        for (int id = 1; id <= synth; ++id) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02d", id);
            rx_channels.push_back({static_cast<uint16_t>(id), buf, std::nullopt, std::nullopt});
        }
    }

    std::sort(tx_channels.begin(), tx_channels.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(rx_channels.begin(), rx_channels.end(), [](const auto& a, const auto& b) { return a.id < b.id; });

    json::Value tx_arr = json::Value::array();
    for (size_t i = 0; i < tx_channels.size(); ++i) {
        json::Value c = json::Value::object();
        c["id"] = tx_channels[i].id;
        c["label"] = tx_channels[i].label;
        if (telem && i < telem->tx_levels_db.size()) c["signalDb"] = telem->tx_levels_db[i];
        tx_arr.push_back(std::move(c));
    }
    json::Value rx_arr = json::Value::array();
    for (size_t i = 0; i < rx_channels.size(); ++i) {
        json::Value c = json::Value::object();
        c["id"] = rx_channels[i].id;
        c["label"] = rx_channels[i].label;
        if (telem && i < telem->rx_levels_db.size()) c["signalDb"] = telem->rx_levels_db[i];
        rx_arr.push_back(std::move(c));
    }

    std::string dev_id = "lan-" + ip;
    std::replace(dev_id.begin(), dev_id.end(), '.', '-');

    json::Value d = json::Value::object();
    d["id"] = dev_id;
    d["name"] = resolved_name;
    d["manufacturer"] = meta && meta->txt.count("mf") ? meta->txt.at("mf") : "Dante Hardware";
    d["model"] = meta && meta->txt.count("model") ? meta->txt.at("model") : "ARC Device";
    d["productVersion"] = "N/D";
    d["danteVersion"] = "ARC";
    d["firmwareVersion"] = "N/D";
    d["switchMode"] = (telem && telem->secondary_link_up) ? "Redundant" : "Switched";
    d["sampleRate"] = 48000;
    d["encoding"] = "PCM24";
    d["latencyMs"] = 1.0;
    d["maxTxFlows"] = std::max(8, static_cast<int>((std::max<size_t>(tx_channels.size(), 4) + 1) / 2));
    d["maxRxFlows"] = std::max(8, static_cast<int>((std::max<size_t>(rx_channels.size(), 4) + 1) / 2));
    d["txChannels"] = std::move(tx_arr);
    d["rxChannels"] = std::move(rx_arr);
    d["subscriptions"] = std::move(subs);
    d["multicastFlows"] = json::Value::array();

    json::Value pnet = json::Value::object();
    pnet["mode"] = ip.rfind("169.254.", 0) == 0 ? "DHCP" : "Static";
    pnet["ip"] = ip;
    pnet["subnetMask"] = ip.rfind("169.254.", 0) == 0 ? "255.255.0.0" : "255.255.255.0";
    pnet["gateway"] = "";
    pnet["mac"] = "00:00:00:00:00:00";
    pnet["linkUp"] = telem ? telem->primary_link_up : true;
    pnet["linkSpeedMbps"] = telem ? telem->primary_speed_mbps : 1000;
    pnet["duplex"] = (telem && !telem->primary_link_up) ? "None" : "Full";
    pnet["rxErrors"] = telem ? static_cast<uint64_t>(telem->rx_errors) : 0;
    pnet["txErrors"] = telem ? static_cast<uint64_t>(telem->tx_errors) : 0;
    pnet["crcErrors"] = telem ? static_cast<uint64_t>(telem->crc_errors) : 0;
    pnet["droppedPackets"] = telem ? static_cast<uint64_t>(telem->dropped_packets) : 0;
    d["primaryNet"] = std::move(pnet);

    json::Value snet = json::Value::object();
    snet["mode"] = "DHCP";
    snet["ip"] = "";
    snet["subnetMask"] = "";
    snet["gateway"] = "";
    snet["mac"] = "00:00:00:00:00:00";
    snet["linkUp"] = telem ? telem->secondary_link_up : false;
    snet["linkSpeedMbps"] = telem ? telem->secondary_speed_mbps : 0;
    snet["duplex"] = (telem && telem->secondary_link_up) ? "Full" : "None";
    snet["rxErrors"] = 0; snet["txErrors"] = 0; snet["crcErrors"] = 0; snet["droppedPackets"] = 0;
    d["secondaryNet"] = std::move(snet);

    json::Value clk = json::Value::object();
    clk["preferredLeader"] = false;
    clk["syncToExternal"] = false;
    clk["domain"] = 0;
    clk["ptpVersion"] = "PTPv2";
    clk["priority1"] = 128;
    clk["priority2"] = 128;
    clk["offsetUs"] = telem ? telem->offset_us : 0.0;
    clk["jitterUs"] = telem ? telem->jitter_us : 0.0;
    clk["frequencyOffsetPpm"] = telem ? telem->frequency_offset_ppm : 0.0;
    clk["grandmasterChanges"] = 0;
    d["clock"] = std::move(clk);

    json::Value aes = json::Value::object();
    aes["supported"] = true; aes["enabled"] = false; aes["prefix"] = "239.69"; aes["sapIntervalSec"] = 30;
    d["aes67"] = std::move(aes);

    json::Value sec = json::Value::object();
    sec["locked"] = false; sec["pin"] = "0000";
    d["security"] = std::move(sec);

    d["identifying"] = false;
    d["uptimeHours"] = telem ? telem->uptime_hours : 0.0;
    d["temperatureC"] = telem ? telem->temperature_c : 0.0;
    json::Value hist = json::Value::array();
    if (telem) { for (int b : telem->latency_histogram) hist.push_back(b); }
    else { for (int i = 0; i < 6; ++i) hist.push_back(0); }
    d["latencyHistogram"] = std::move(hist);
    d["arcPort"] = port;
    d["conmonPort"] = conmon_port;
    d["lastSyncAt"] = now_iso;
    d["lastSyncStatus"] = "ack";
    d["discoveredVia"] = discovered_via;

    out.ok = true;
    out.status = "reply";
    out.device = std::move(d);
    out.note = "Sincronizzato \"" + resolved_name + "\" (" + ip + ") — " +
               std::to_string(tx_channels.size()) + " Tx / " + std::to_string(rx_channels.size()) + " Rx" +
               (telem ? ", ConMon OK." : ".");
    return out;
}

std::pair<int, json::Value> DanteService::probe(const json::Value& body) {
    std::string ip = body.at_or_null("ip").as_string();
    if (!wire::is_allowed_dante_target_ip(ip)) {
        json::Value e = json::Value::object();
        e["error"] = "Indirizzo IPv4 non valido o non consentito.";
        return {400, std::move(e)};
    }
    int timeout_ms = clamp_timeout(body.at_or_null("timeoutMs"), 900);
    uint16_t port = clamp_port(body.at_or_null("port"), 4440);
    std::string seq_error;
    const uint16_t seq = random_seq(&seq_error);
    if (seq == 0) {
        json::Value e = json::Value::object();
        e["error"] = seq_error;
        return {503, std::move(e)};
    }
    auto frame = wire::encode_arc_get_device_name(seq);
    auto res = activator_udp_exchange(ip, port, frame, timeout_ms);

    json::Value out = json::Value::object();
    out["targetIp"] = ip;
    out["port"] = port;
    out["txHex"] = res.tx_hex;
    if (res.status == net::ExchangeResult::Status::Reply) {
        auto name = wire::decode_arc_device_name_reply(res.rx_bytes);
        out["status"] = "reply";
        out["rttMs"] = res.rtt_ms;
        out["rxHex"] = res.rx_hex;
        if (name) out["decodedName"] = *name;
        out["note"] = name
            ? "Risposta ARC ricevuta da \"" + *name + "\"."
            : "Risposta UDP ricevuta (" + std::to_string(res.rx_bytes.size()) + " byte).";
    } else if (res.status == net::ExchangeResult::Status::Timeout) {
        out["status"] = "timeout";
        out["note"] = "Nessuna risposta ARC su UDP " + ip + ":" + std::to_string(port) + " entro " + std::to_string(timeout_ms) + " ms.";
    } else {
        out["status"] = "error";
        out["note"] = "Errore socket UDP verso " + ip + ":" + std::to_string(port) + " (" + res.error_message + ").";
    }
    return {200, std::move(out)};
}

json::Value DanteService::mdns_browse() {
    auto r = browse_mdns_raw("_netaudio-arc._udp.local", 1100);
    json::Value out = json::Value::object();
    out["status"] = r.status;
    out["service"] = "_netaudio-arc._udp.local";
    out["multicastAddress"] = "224.0.0.251:5353";
    out["backend"] = "mdnsresponder-embedded";
    out["bridgeInfo"] = dante_mdns_bridge_info();
    out["queryHex"] = r.query_hex;
    out["responses"] = r.responses;
    json::Value svcs = json::Value::array();
    for (const auto& s : r.services) {
        json::Value o = json::Value::object();
        o["instanceName"] = s.instance_name;
        o["service"] = s.service;
        o["host"] = s.host;
        o["ip"] = s.ip;
        o["port"] = s.port;
        o["interfaceName"] = s.interface_name;
        json::Value txt = json::Value::object();
        for (const auto& [k, v] : s.txt) txt[k] = v;
        o["txt"] = std::move(txt);
        svcs.push_back(std::move(o));
    }
    out["discoveredServices"] = std::move(svcs);
    out["note"] = r.note;
    return out;
}

json::Value DanteService::discover(const json::Value& body) {
    std::string iface = sanitize_iface(body.at_or_null("interfaceName").as_string_or("eth0"));
    bool ptp4l = platform::command_exists("ptp4l");
    bool pw = platform::command_exists("pw-cli");

    json::Value notes = json::Value::array();
    json::Value packets = json::Value::array();
    std::map<std::string, std::pair<wire::DiscoveredMdnsService, std::string>> candidates;
    std::string mode = "sandbox";

    // Unico backend DNS-SD: core mDNSResponder 379.27.1 embedded in-process.
    const auto dnssd = activator::dnssd_browse_services("_netaudio-arc._udp", 1000);
    if (dnssd.supported) {
        mode = "live";
        for (const auto& s : dnssd.services) {
            if (wire::is_allowed_dante_target_ip(s.ip)) {
                candidates[s.ip] = {s, "mdns-dnssd"};
            }
        }
    }
    notes.push_back(dnssd.note);

    json::Value devs = json::Value::array();
    for (const auto& [ip, entry] : candidates) {
        if (devs.as_array().size() >= 24) break;
        auto sync = interrogate_device(ip, static_cast<uint16_t>(entry.first.port), &entry.first, entry.second);
        for (const auto& p : sync.packets) packets.push_back(packet_trace_to_json(p));
        if (sync.ok) devs.push_back(sync.device);
        notes.push_back(sync.note);
    }

    json::Value out = json::Value::object();
    out["mode"] = mode;
    out["timestamp"] = platform::iso_timestamp_now();
    out["interfaceUsed"] = iface;
    // Legacy key kept for frontend compatibility: embedded mDNSResponder substitutes host Avahi.
    out["avahiAvailable"] = dnssd.supported;
    out["dnssdBackend"] = "mdnsresponder-embedded";
    out["ptp4lAvailable"] = ptp4l;
    out["pipewireAvailable"] = pw;
    out["discoveredCount"] = static_cast<int>(devs.as_array().size());
    out["devices"] = std::move(devs);
    out["packets"] = std::move(packets);
    out["notes"] = std::move(notes);
    return out;
}

std::pair<int, json::Value> DanteService::subnet_scan(const json::Value& body) {
    std::string cidr_raw = body.at_or_null("cidr").as_string();
    auto expanded = scanner::expand_allowed_subnet_targets(cidr_raw);
    if (!expanded.ok) {
        json::Value e = json::Value::object();
        e["error"] = expanded.error;
        return {400, std::move(e)};
    }

    uint16_t port = clamp_port(body.at_or_null("port"), 4440);
    uint16_t conmon_port = clamp_port(body.at_or_null("conmonPort"), 8700);
    int timeout_ms = std::clamp(static_cast<int>(body.at_or_null("timeoutMs").as_int(220)), 80, 1000);
    bool include_unresponsive = body.at_or_null("includeUnresponsive").as_bool(false);
    std::string seq_error;
    const uint16_t base_seq = random_seq(&seq_error);
    if (base_seq == 0) {
        json::Value e = json::Value::object();
        e["error"] = seq_error;
        return {503, std::move(e)};
    }

    int64_t started_ms = platform::epoch_ms_now();
    std::vector<scanner::SubnetDiscoveryRecord> results;
    std::mutex res_mu;
    std::atomic<size_t> next_idx {0};

    size_t workers_count = std::min<size_t>(24, expanded.targets.size());
    std::vector<std::thread> workers;
    workers.reserve(workers_count);
    for (size_t w = 0; w < workers_count; ++w) {
        workers.emplace_back([&, w]() {
            uint16_t worker_seq = random_seq();
            if (worker_seq == 0) worker_seq = static_cast<uint16_t>(base_seq + w);
            if (worker_seq == 0) worker_seq = 1;
            while (true) {
                size_t idx = next_idx.fetch_add(1);
                if (idx >= expanded.targets.size()) break;
                const std::string& ip = expanded.targets[idx];
                auto frame = wire::encode_arc_get_device_name(worker_seq);
                auto ex = activator_udp_exchange(ip, port, frame, timeout_ms);
                std::string now_iso = platform::iso_timestamp_now();

                if (ex.status == net::ExchangeResult::Status::Reply) {
                    auto hdr = wire::decode_arc_header(ex.rx_bytes);
                    if (hdr.valid) {
                        bool is_ack = (hdr.status_code == 0x0000 || hdr.status_code == 0x0001);
                        scanner::SubnetDiscoveryRecord rec;
                        rec.ip = ip;
                        rec.device_name = wire::decode_arc_device_name_reply(ex.rx_bytes).value_or("Dante-" + ip.substr(ip.rfind('.') + 1));
                        rec.status = is_ack ? "online" : "nack";
                        rec.discovered_via = "subnet-arc";
                        rec.rtt_ms = ex.rtt_ms;
                        rec.arc_port = port;
                        rec.last_seen_at = now_iso;
                        if (is_ack) {
                            auto cnt = activator_udp_exchange(ip, port, wire::encode_arc_get_channel_count(static_cast<uint16_t>(worker_seq + 1)), std::min(350, timeout_ms));
                            if (cnt.status == net::ExchangeResult::Status::Reply) {
                                if (auto c = wire::decode_arc_channel_count_reply(cnt.rx_bytes)) {
                                    rec.tx_count = c->first;
                                    rec.rx_count = c->second;
                                }
                            }
                            auto cm = activator_udp_exchange(ip, conmon_port, wire::encode_conmon_telemetry_request(static_cast<uint16_t>(worker_seq + 2)), 200);
                            rec.conmon_online = (cm.status == net::ExchangeResult::Status::Reply &&
                                                 wire::decode_conmon_telemetry_reply(cm.rx_bytes).has_value());
                            rec.detail = rec.conmon_online.value_or(false) ? "Risposta ARC ACK · ConMon attivo" : "Risposta ARC ACK";
                        } else {
                            rec.detail = "Risposta ARC non-ACK (0x" + hex4(hdr.status_code) + ")";
                        }
                        std::lock_guard<std::mutex> lk(res_mu);
                        results.push_back(std::move(rec));
                        continue;
                    }
                }
                if (include_unresponsive) {
                    scanner::SubnetDiscoveryRecord rec;
                    rec.ip = ip;
                    rec.device_name = "-";
                    rec.status = ex.status == net::ExchangeResult::Status::Error ? "error" : "timeout";
                    rec.discovered_via = "subnet-arc";
                    rec.arc_port = port;
                    rec.last_seen_at = now_iso;
                    rec.detail = ex.status == net::ExchangeResult::Status::Error ? ex.error_message : "Timeout ARC";
                    std::lock_guard<std::mutex> lk(res_mu);
                    results.push_back(std::move(rec));
                }
            }
        });
    }
    for (auto& t : workers) t.join();

    auto sorted = scanner::sort_discovery_results(std::move(results));
    int online_count = 0, mdns_count = 0;
    json::Value res_arr = json::Value::array();
    for (const auto& r : sorted) {
        if (r.status == "online") ++online_count;
        if (r.status == "mdns_only") ++mdns_count;
        json::Value o = json::Value::object();
        o["ip"] = r.ip;
        o["deviceName"] = r.device_name;
        o["status"] = r.status;
        o["discoveredVia"] = r.discovered_via;
        if (r.rtt_ms) o["rttMs"] = *r.rtt_ms;
        o["arcPort"] = r.arc_port;
        if (r.conmon_online) o["conmonOnline"] = *r.conmon_online;
        if (r.tx_count) o["txCount"] = *r.tx_count;
        if (r.rx_count) o["rxCount"] = *r.rx_count;
        o["lastSeenAt"] = r.last_seen_at;
        o["detail"] = r.detail;
        res_arr.push_back(std::move(o));
    }

    int64_t duration_ms = platform::epoch_ms_now() - started_ms;
    json::Value notes = json::Value::array();
    notes.push_back("Scansionati " + std::to_string(expanded.targets.size()) + " host in " + expanded.cidr +
                    " (UDP " + std::to_string(port) + ") in " + std::to_string(duration_ms) + " ms: " +
                    std::to_string(online_count) + " online.");

    json::Value out = json::Value::object();
    out["cidr"] = expanded.cidr;
    out["scannedHosts"] = static_cast<int>(expanded.targets.size());
    out["onlineCount"] = online_count;
    out["mdnsCount"] = mdns_count;
    out["durationMs"] = static_cast<int64_t>(duration_ms);
    out["timestamp"] = platform::iso_timestamp_now();
    out["results"] = std::move(res_arr);
    out["packets"] = json::Value::array();
    out["notes"] = std::move(notes);
    return {200, std::move(out)};
}

std::pair<int, json::Value> DanteService::sync_device(const json::Value& body) {
    std::string ip = body.at_or_null("ip").as_string();
    if (!wire::is_allowed_dante_target_ip(ip)) {
        json::Value e = json::Value::object();
        e["error"] = "Indirizzo IPv4 non valido o non consentito.";
        return {400, std::move(e)};
    }
    uint16_t port = clamp_port(body.at_or_null("port"), 4440);
    uint16_t conmon_port = clamp_port(body.at_or_null("conmonPort"), 8700);
    auto r = interrogate_device(ip, port, nullptr, "udp-ip", conmon_port);

    json::Value out = json::Value::object();
    out["ok"] = r.ok;
    out["status"] = r.status;
    out["rttMs"] = r.rtt_ms;
    if (r.ok) out["device"] = r.device;
    json::Value pkts = json::Value::array();
    for (const auto& p : r.packets) pkts.push_back(packet_trace_to_json(p));
    out["packets"] = std::move(pkts);
    out["note"] = r.note;
    return {200, std::move(out)};
}

std::pair<int, json::Value> DanteService::telemetry(const json::Value& body) {
    std::string ip = body.at_or_null("ip").as_string();
    if (!wire::is_allowed_dante_target_ip(ip)) {
        json::Value e = json::Value::object();
        e["error"] = "Indirizzo IPv4 non valido o non consentito per telemetria ConMon.";
        return {400, std::move(e)};
    }
    const auto& port_val = body.contains("port") ? body.at_or_null("port") : body.at_or_null("conmonPort");
    uint16_t port = clamp_port(port_val, 8700);
    int timeout_ms = clamp_timeout(body.at_or_null("timeoutMs"), 550);
    std::string seq_error;
    const uint16_t seq = random_seq(&seq_error);
    if (seq == 0) {
        json::Value e = json::Value::object();
        e["error"] = seq_error;
        return {503, std::move(e)};
    }
    auto frame = wire::encode_conmon_telemetry_request(seq);
    auto res = activator_udp_exchange(ip, port, frame, timeout_ms);

    json::Value out = json::Value::object();
    out["targetIp"] = ip;
    out["port"] = port;
    if (res.status == net::ExchangeResult::Status::Reply) {
        auto t = wire::decode_conmon_telemetry_reply(res.rx_bytes);
        if (!t) {
            out["status"] = "invalid";
            out["rttMs"] = res.rtt_ms;
            out["rxHex"] = res.rx_hex;
            out["note"] = "Formato ConMon non riconosciuto.";
            return {200, std::move(out)};
        }
        out["status"] = "ok";
        out["rttMs"] = res.rtt_ms;
        out["telemetry"] = telemetry_to_json(*t);
        out["rxHex"] = res.rx_hex;
        out["note"] = "Telemetria ConMon ricevuta da " + ip + ":" + std::to_string(port) + ".";
        return {200, std::move(out)};
    }
    out["status"] = res.status == net::ExchangeResult::Status::Timeout ? "timeout" : "error";
    out["note"] = "Nessuna risposta ConMon su " + ip + ":" + std::to_string(port) + ".";
    return {200, std::move(out)};
}

std::pair<int, json::Value> DanteService::arc_send(const json::Value& body) {
    std::string ip = body.at_or_null("targetIp").as_string();
    if (!wire::is_allowed_dante_target_ip(ip)) {
        json::Value e = json::Value::object();
        e["error"] = "Indirizzo IPv4 destinazione non valido o non consentito.";
        return {400, std::move(e)};
    }
    uint16_t port = clamp_port(body.at_or_null("port"), 4440);
    int timeout_ms = clamp_timeout(body.at_or_null("timeoutMs"), 800);
    uint16_t seq = 0;
    if (body.contains("sequenceId")) {
        seq = static_cast<uint16_t>(body.at_or_null("sequenceId").as_int(1) & 0xffff);
    } else {
        std::string seq_error;
        seq = random_seq(&seq_error);
        if (seq == 0) {
            json::Value e = json::Value::object();
            e["error"] = seq_error;
            return {503, std::move(e)};
        }
    }

    const auto* cmd = body.find("command");
    if (!cmd || !cmd->is_object()) {
        json::Value e = json::Value::object();
        e["error"] = "Comando ARC mancante o non valido.";
        return {400, std::move(e)};
    }
    std::string type = cmd->at_or_null("type").as_string();
    std::vector<uint8_t> frame;
    std::string opcode_name;
    std::string summary;

    auto bad = [](const std::string& msg) {
        json::Value e = json::Value::object();
        e["error"] = msg;
        return std::make_pair(400, std::move(e));
    };

    if (type == "add_subscription") {
        int rx = static_cast<int>(cmd->at_or_null("rxChannelId").as_int(0));
        std::string tx_lbl = cmd->at_or_null("txChannelLabel").as_string();
        std::string tx_dev = cmd->at_or_null("txDeviceName").as_string();
        if (rx < 1 || rx > 512) return bad("Canale Rx non valido (1-512).");
        if (!wire::is_valid_dante_label(tx_lbl) || !wire::is_valid_dante_label(tx_dev)) return bad("Etichetta canale o nome dispositivo non valido.");
        frame = wire::encode_arc_add_subscription(seq, static_cast<uint16_t>(rx), tx_lbl, tx_dev);
        opcode_name = "ADD_SUBSCRIPTION";
        summary = "ADD_SUBSCRIPTION Rx#" + std::to_string(rx) + " <- " + tx_lbl + "@" + tx_dev;
    } else if (type == "clear_subscription") {
        int rx = static_cast<int>(cmd->at_or_null("rxChannelId").as_int(0));
        if (rx < 1 || rx > 512) return bad("Canale Rx non valido (1-512).");
        frame = wire::encode_arc_clear_subscription(seq, static_cast<uint16_t>(rx));
        opcode_name = "CLEAR_SUBSCRIPTION";
        summary = "CLEAR_SUBSCRIPTION Rx#" + std::to_string(rx);
    } else if (type == "set_device_name") {
        std::string name = cmd->at_or_null("newName").as_string();
        if (!wire::is_valid_dante_label(name) || name.find('.') != std::string::npos) return bad("Nome dispositivo non valido.");
        frame = wire::encode_arc_set_device_name(seq, name);
        opcode_name = "SET_DEVICE_NAME";
        summary = "SET_DEVICE_NAME \"" + name + "\"";
    } else if (type == "set_tx_channel_name") {
        int ch = static_cast<int>(cmd->at_or_null("channelId").as_int(0));
        std::string lbl = cmd->at_or_null("newLabel").as_string();
        if (ch < 1 || ch > 512 || !wire::is_valid_dante_label(lbl)) return bad("Parametri rinomina canale Tx non validi.");
        frame = wire::encode_arc_set_tx_channel_name(seq, static_cast<uint16_t>(ch), lbl);
        opcode_name = "SET_TX_CHANNEL_NAME";
        summary = "SET_TX_CHANNEL_NAME Ch#" + std::to_string(ch) + " = \"" + lbl + "\"";
    } else if (type == "set_rx_channel_name") {
        int ch = static_cast<int>(cmd->at_or_null("channelId").as_int(0));
        std::string lbl = cmd->at_or_null("newLabel").as_string();
        if (ch < 1 || ch > 512 || !wire::is_valid_dante_label(lbl)) return bad("Parametri rinomina canale Rx non validi.");
        frame = wire::encode_arc_set_rx_channel_name(seq, static_cast<uint16_t>(ch), lbl);
        opcode_name = "SET_RX_CHANNEL_NAME";
        summary = "SET_RX_CHANNEL_NAME Ch#" + std::to_string(ch) + " = \"" + lbl + "\"";
    } else if (type == "set_sample_rate") {
        int sr = static_cast<int>(cmd->at_or_null("sampleRate").as_int(0));
        if (!wire::is_allowed_sample_rate(sr)) return bad("Sample rate non supportato.");
        frame = wire::encode_arc_set_sample_rate(seq, sr);
        opcode_name = "SET_SAMPLE_RATE";
        summary = "SET_SAMPLE_RATE " + std::to_string(sr) + " Hz";
    } else if (type == "set_encoding") {
        std::string enc = cmd->at_or_null("encoding").as_string();
        if (!wire::is_allowed_encoding(enc)) return bad("Encoding audio non supportato.");
        frame = wire::encode_arc_set_encoding(seq, enc);
        opcode_name = "SET_ENCODING";
        summary = "SET_ENCODING " + enc;
    } else if (type == "set_latency") {
        double lat = cmd->at_or_null("latencyMs").as_double(-1);
        if (!wire::is_allowed_latency_ms(lat)) return bad("Valore latenza non supportato.");
        frame = wire::encode_arc_set_latency(seq, lat);
        opcode_name = "SET_LATENCY";
        summary = "SET_LATENCY " + std::to_string(lat) + " ms";
    } else if (type == "set_clock_config") {
        bool pref = cmd->at_or_null("preferredLeader").as_bool(false);
        bool ext = cmd->at_or_null("syncToExternal").as_bool(false);
        int dom = std::clamp(static_cast<int>(cmd->at_or_null("domain").as_int(0)), 0, 127);
        int p1 = std::clamp(static_cast<int>(cmd->at_or_null("priority1").as_int(128)), 0, 255);
        frame = wire::encode_arc_set_clock_config(seq, pref, ext, dom, p1);
        opcode_name = "SET_CLOCK_CONFIG";
        summary = "SET_CLOCK_CONFIG D" + std::to_string(dom);
    } else if (type == "set_aes67") {
        bool en = cmd->at_or_null("enabled").as_bool(false);
        std::string pref = cmd->at_or_null("prefix").as_string_or("239.69");
        if (!wire::is_allowed_aes67_prefix(pref)) return bad("Prefisso AES67 non valido.");
        frame = wire::encode_arc_set_aes67_config(seq, en, pref);
        opcode_name = "SET_AES67_CONFIG";
        summary = "SET_AES67_CONFIG " + pref;
    } else if (type == "add_multicast_flow") {
        std::string addr = cmd->at_or_null("address").as_string();
        uint16_t fp = clamp_port(cmd->at_or_null("port"), 4321);
        std::vector<int> chs;
        if (const auto* arr = cmd->find("channelIds"); arr && arr->is_array()) {
            for (const auto& v : arr->as_array()) {
                int cid = static_cast<int>(v.as_int(0));
                if (cid >= 1 && cid <= 512) chs.push_back(cid);
            }
        }
        if (!wire::is_allowed_multicast_ipv4(addr) || chs.empty() || chs.size() > 8) return bad("Flusso multicast non valido.");
        frame = wire::encode_arc_add_multicast_flow(seq, addr, fp, chs, cmd->at_or_null("isAes67").as_bool(false));
        opcode_name = "ADD_MULTICAST_FLOW";
        summary = "ADD_MULTICAST_FLOW " + addr + ":" + std::to_string(fp);
    } else if (type == "delete_multicast_flow") {
        std::string addr = cmd->at_or_null("address").as_string();
        if (!wire::is_allowed_multicast_ipv4(addr)) return bad("Indirizzo multicast non valido.");
        frame = wire::encode_arc_delete_multicast_flow(seq, addr);
        opcode_name = "DELETE_MULTICAST_FLOW";
        summary = "DELETE_MULTICAST_FLOW " + addr;
    } else if (type == "set_network_config") {
        std::string iface = cmd->at_or_null("iface").as_string() == "secondary" ? "secondary" : "primary";
        bool dhcp = cmd->at_or_null("mode").as_string() != "Static";
        std::string ip_cfg = cmd->at_or_null("ip").as_string();
        std::string mask = cmd->at_or_null("subnetMask").as_string_or("255.255.255.0");
        std::string gw = cmd->at_or_null("gateway").as_string();
        if (!dhcp && (!wire::is_allowed_dante_target_ip(ip_cfg) || !wire::is_strict_ipv4(mask) || (!gw.empty() && !wire::is_strict_ipv4(gw)))) {
            return bad("Configurazione IPv4 statica non valida.");
        }
        frame = wire::encode_arc_set_network_config(seq, iface, dhcp, ip_cfg, mask, gw);
        opcode_name = "SET_NETWORK_CONFIG";
        summary = "SET_NETWORK_CONFIG " + iface;
    } else if (type == "set_switch_mode") {
        std::string mode = cmd->at_or_null("mode").as_string() == "Redundant" ? "Redundant" : "Switched";
        frame = wire::encode_arc_set_switch_mode(seq, mode);
        opcode_name = "SET_SWITCH_MODE";
        summary = "SET_SWITCH_MODE " + mode;
    } else if (type == "set_identify") {
        bool en = cmd->at_or_null("enabled").as_bool(false);
        frame = wire::encode_arc_set_identify(seq, en);
        opcode_name = "SET_IDENTIFY";
        summary = std::string("SET_IDENTIFY ") + (en ? "ON" : "OFF");
    } else if (type == "set_device_lock") {
        bool locked = cmd->at_or_null("locked").as_bool(false);
        std::string pin = cmd->at_or_null("pin").as_string_or("0000");
        if (!wire::is_valid_pin(pin)) return bad("PIN non valido (esattamente 4 cifre).");
        frame = wire::encode_arc_set_device_lock(seq, locked, pin);
        opcode_name = "SET_DEVICE_LOCK";
        summary = std::string("SET_DEVICE_LOCK ") + (locked ? "LOCKED" : "UNLOCKED");
    } else {
        return bad("Comando ARC non supportato: " + type);
    }

    auto res = activator_udp_exchange(ip, port, frame, timeout_ms);
    json::Value out = json::Value::object();
    out["targetIp"] = ip;
    out["port"] = port;
    out["opcodeName"] = opcode_name;
    out["txHex"] = res.tx_hex;
    out["summary"] = summary;

    if (res.status == net::ExchangeResult::Status::Reply) {
        auto hdr = wire::decode_arc_header(res.rx_bytes);
        bool ack = hdr.valid && (hdr.status_code == 0x0000 || hdr.status_code == 0x0001);
        out["status"] = ack ? "ack" : "nack";
        out["statusCode"] = hdr.status_code;
        out["rttMs"] = res.rtt_ms;
        out["rxHex"] = res.rx_hex;
        out["note"] = ack
            ? "ACK da " + ip + ":" + std::to_string(port) + " per " + opcode_name + "."
            : "Stato 0x" + hex4(hdr.status_code) + " da " + ip + ":" + std::to_string(port) + ".";
    } else if (res.status == net::ExchangeResult::Status::Timeout) {
        out["status"] = "timeout";
        out["note"] = "Timeout UDP da " + ip + ":" + std::to_string(port) + " per " + opcode_name + ".";
    } else {
        out["status"] = "error";
        out["note"] = "Errore invio UDP: " + res.error_message;
    }
    return {200, std::move(out)};
}

} // namespace dante::service
