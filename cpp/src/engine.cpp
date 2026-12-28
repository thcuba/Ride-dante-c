#include "dante/engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

#include "dante/platform.hpp"
#include "dante/subnet_scanner.hpp"
#include "dante/wire.hpp"

namespace dante::engine {

namespace {

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

void replace_all(std::string& str, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
    }
}

std::string escape_xml(const std::string& s) {
    std::string out = s;
    replace_all(out, "&", "&amp;");
    replace_all(out, "<", "&lt;");
    replace_all(out, ">", "&gt;");
    replace_all(out, "\"", "&quot;");
    replace_all(out, "'", "&apos;");
    return out;
}

std::string unescape_xml(const std::string& s) {
    std::string out = s;
    replace_all(out, "&apos;", "'");
    replace_all(out, "&quot;", "\"");
    replace_all(out, "&gt;", ">");
    replace_all(out, "&lt;", "<");
    replace_all(out, "&amp;", "&");
    return out;
}

std::optional<std::string> extract_xml_tag(const std::string& block, const std::string& tag) {
    std::string open_prefix = "<" + tag;
    size_t pos = block.find(open_prefix);
    while (pos != std::string::npos) {
        size_t after = pos + open_prefix.size();
        if (after < block.size() && (block[after] == '>' || std::isspace(static_cast<unsigned char>(block[after])))) {
            size_t gt = block.find('>', after);
            if (gt == std::string::npos) return std::nullopt;
            std::string close_tag = "</" + tag + ">";
            size_t end = block.find(close_tag, gt + 1);
            if (end == std::string::npos) return std::nullopt;
            return unescape_xml(trim(block.substr(gt + 1, end - (gt + 1))));
        }
        pos = block.find(open_prefix, after);
    }
    return std::nullopt;
}

std::string extract_xml_attr(const std::string& attrs, const std::string& name) {
    std::string needle = name + "=\"";
    size_t pos = attrs.find(needle);
    if (pos == std::string::npos) return "";
    size_t start = pos + needle.size();
    size_t end = attrs.find('"', start);
    if (end == std::string::npos) return "";
    return unescape_xml(attrs.substr(start, end - start));
}

double round2(double v) {
    return std::round(v * 100.0) / 100.0;
}

} // namespace

ValidationResult validate_device_name(
    const std::string& name,
    const std::vector<std::string>& existing_names,
    const std::string& current_name
) {
    std::string t = trim(name);
    if (t.empty()) return {false, "Il nome dispositivo non puo essere vuoto."};
    if (t.size() > 31) return {false, "Massimo 31 caratteri consentiti."};
    if (t.front() == '-' || t.back() == '-') {
        return {false, "Usa solo lettere, numeri e trattini (non all'inizio o alla fine)."};
    }
    for (unsigned char c : t) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-';
        if (!ok) {
            return {false, "Usa solo lettere, numeri e trattini (non all'inizio o alla fine)."};
        }
    }
    std::string low = to_lower(t);
    std::string cur_low = to_lower(current_name);
    for (const auto& existing : existing_names) {
        std::string el = to_lower(existing);
        if (el == low && el != cur_low) {
            return {false, "Esiste gia un dispositivo chiamato \"" + t + "\"."};
        }
    }
    return {true, ""};
}

ValidationResult validate_channel_label(
    const std::string& label,
    const std::vector<std::string>& existing_labels,
    const std::string& current_label
) {
    std::string t = trim(label);
    if (t.empty()) return {false, "L'etichetta canale non puo essere vuota."};
    if (t.size() > 31) return {false, "Massimo 31 caratteri per etichetta canale."};
    for (unsigned char c : t) {
        if (c == '@' || c == '\r' || c == '\n' || c == '\t' || c == '<' || c == '>' || c == '"') {
            return {false, "Caratteri non ammessi: @, virgolette o < >."};
        }
    }
    std::string low = to_lower(t);
    std::string cur_low = to_lower(current_label);
    for (const auto& existing : existing_labels) {
        std::string el = to_lower(existing);
        if (el == low && el != cur_low) {
            return {false, "Etichetta \"" + t + "\" gia usata su questo dispositivo."};
        }
    }
    return {true, ""};
}

bool are_in_same_subnet(const std::string& ip_a, const std::string& ip_b, const std::string& mask) {
    if (!wire::is_strict_ipv4(ip_a) || !wire::is_strict_ipv4(ip_b) || !wire::is_strict_ipv4(mask)) return false;
    uint32_t m = scanner::ipv4_to_uint32(mask);
    return (scanner::ipv4_to_uint32(ip_a) & m) == (scanner::ipv4_to_uint32(ip_b) & m);
}

std::vector<std::string> detect_subnet_mismatches(const std::vector<DanteDevice>& devices) {
    std::vector<const DanteDevice*> online;
    for (const auto& d : devices) {
        if (d.primary_net.link_up && wire::is_strict_ipv4(d.primary_net.ip)) {
            online.push_back(&d);
        }
    }
    if (online.size() < 2) return {};

    std::map<uint32_t, int> counts;
    for (const auto* d : online) {
        uint32_t net = scanner::ipv4_to_uint32(d->primary_net.ip) & scanner::ipv4_to_uint32(d->primary_net.subnet_mask);
        counts[net]++;
    }

    uint32_t dominant = 0;
    int max_count = -1;
    for (const auto& [net, c] : counts) {
        if (c > max_count) {
            dominant = net;
            max_count = c;
        }
    }

    std::vector<std::string> mismatches;
    for (const auto* d : online) {
        uint32_t net = scanner::ipv4_to_uint32(d->primary_net.ip) & scanner::ipv4_to_uint32(d->primary_net.subnet_mask);
        if (net != dominant) mismatches.push_back(d->id);
    }
    return mismatches;
}

std::map<std::string, ComputedClockState> compute_clock_states(const std::vector<DanteDevice>& devices) {
    std::map<std::string, ComputedClockState> result;
    std::map<int, std::vector<const DanteDevice*>> by_domain;
    for (const auto& d : devices) {
        by_domain[d.clock.domain].push_back(&d);
    }

    auto score = [](const DanteDevice& d) -> int {
        if (d.clock.preferred_leader && d.clock.sync_to_external) return 0;
        if (d.clock.preferred_leader) return 1;
        if (d.clock.sync_to_external) return 2;
        return 3;
    };

    for (auto& [_, dom_devices] : by_domain) {
        std::vector<const DanteDevice*> candidates;
        for (const auto* d : dom_devices) {
            if (d->primary_net.link_up) candidates.push_back(d);
        }

        if (candidates.empty()) {
            for (const auto* d : dom_devices) {
                ComputedClockState st;
                st.device_id = d->id;
                st.role = ClockRole::SyncError;
                st.leader_device_name = "Nessuno";
                st.leader_mac = "00:00:00:00:00:00";
                st.muted = true;
                st.reason = "Collegamento primario assente";
                result[d->id] = std::move(st);
            }
            continue;
        }

        std::sort(candidates.begin(), candidates.end(), [&](const DanteDevice* a, const DanteDevice* b) {
            int sa = score(*a), sb = score(*b);
            if (sa != sb) return sa < sb;
            if (a->clock.priority1 != b->clock.priority1) return a->clock.priority1 < b->clock.priority1;
            if (a->clock.priority2 != b->clock.priority2) return a->clock.priority2 < b->clock.priority2;
            return to_upper(a->primary_net.mac) < to_upper(b->primary_net.mac);
        });

        const DanteDevice* leader = candidates[0];
        for (const auto* d : dom_devices) {
            ComputedClockState st;
            st.device_id = d->id;
            st.leader_device_name = leader->name;
            st.leader_mac = leader->primary_net.mac;
            if (!d->primary_net.link_up) {
                st.role = ClockRole::SyncError;
                st.muted = true;
                st.reason = "Porta primaria disconnessa";
            } else if (d->id == leader->id) {
                st.role = d->clock.sync_to_external ? ClockRole::External : ClockRole::Leader;
                st.muted = false;
            } else {
                st.role = ClockRole::Follower;
                st.muted = false;
            }
            result[d->id] = std::move(st);
        }
    }

    return result;
}

const MulticastFlow* find_multicast_flow_for_channel(const DanteDevice& device, int tx_channel_id) {
    for (const auto& f : device.multicast_flows) {
        if (std::find(f.channel_ids.begin(), f.channel_ids.end(), tx_channel_id) != f.channel_ids.end()) {
            return &f;
        }
    }
    return nullptr;
}

double calculate_stream_bandwidth_mbps(int channel_count, int sample_rate, AudioEncoding encoding) {
    if (channel_count <= 0) return 0.0;
    int bits = encoding == AudioEncoding::PCM16 ? 16 : (encoding == AudioEncoding::PCM32 ? 32 : 24);
    double payload = (static_cast<double>(channel_count) * sample_rate * bits) / 1'000'000.0;
    return round2(payload * 1.18);
}

std::map<std::string, FlowUsage> calculate_flow_usage(const std::vector<DanteDevice>& devices) {
    std::map<std::string, FlowUsage> usage;
    std::map<std::string, const DanteDevice*> by_name;
    std::map<std::string, const DanteDevice*> by_id;
    for (const auto& d : devices) {
        by_name[d.name] = &d;
        by_id[d.id] = &d;
        FlowUsage u;
        u.tx_flows_used = static_cast<int>(d.multicast_flows.size());
        for (const auto& f : d.multicast_flows) {
            u.tx_bandwidth_mbps += calculate_stream_bandwidth_mbps(static_cast<int>(f.channel_ids.size()), d.sample_rate, d.encoding);
        }
        usage[d.id] = u;
    }

    for (const auto& rx_dev : devices) {
        std::map<std::string, int> rx_groups;
        std::map<std::string, int> tx_unicast_pairs;
        for (const auto& sub : rx_dev.subscriptions) {
            auto tit = by_name.find(sub.tx_device_name);
            if (tit == by_name.end()) continue;
            const DanteDevice* tx_dev = tit->second;
            const DanteChannel* tx_ch = nullptr;
            for (const auto& ch : tx_dev->tx_channels) {
                if (ch.label == sub.tx_channel_label) {
                    tx_ch = &ch;
                    break;
                }
            }
            if (!tx_ch) continue;

            const auto* mcast = find_multicast_flow_for_channel(*tx_dev, tx_ch->id);
            if (mcast) {
                rx_groups["mcast:" + tx_dev->id + ":" + mcast->id]++;
            } else {
                rx_groups["uni:" + tx_dev->id]++;
                tx_unicast_pairs[tx_dev->id]++;
            }
            usage[rx_dev.id].rx_bandwidth_mbps = round2(
                usage[rx_dev.id].rx_bandwidth_mbps + calculate_stream_bandwidth_mbps(1, tx_dev->sample_rate, tx_dev->encoding)
            );
        }
        for (const auto& [key, ch_count] : rx_groups) {
            int div = key.rfind("mcast:", 0) == 0 ? 8 : 4;
            usage[rx_dev.id].rx_flows_used += (ch_count + div - 1) / div;
        }
        for (const auto& [tx_id, ch_count] : tx_unicast_pairs) {
            usage[tx_id].tx_flows_used += (ch_count + 3) / 4;
            auto dit = by_id.find(tx_id);
            if (dit != by_id.end()) {
                usage[tx_id].tx_bandwidth_mbps = round2(
                    usage[tx_id].tx_bandwidth_mbps + calculate_stream_bandwidth_mbps(ch_count, dit->second->sample_rate, dit->second->encoding)
                );
            }
        }
    }

    return usage;
}

std::vector<ResolvedSubscription> resolve_all_subscriptions(const std::vector<DanteDevice>& devices) {
    std::map<std::string, const DanteDevice*> by_name;
    for (const auto& d : devices) by_name[d.name] = &d;
    auto usage = calculate_flow_usage(devices);
    std::vector<ResolvedSubscription> out;

    for (const auto& rx_dev : devices) {
        bool rx_over = usage[rx_dev.id].rx_flows_used > rx_dev.max_rx_flows;
        for (const auto& sub : rx_dev.subscriptions) {
            ResolvedSubscription r;
            r.rx_device_id = rx_dev.id;
            r.rx_channel_id = sub.rx_channel_id;
            r.tx_device_name = sub.tx_device_name;
            r.tx_channel_label = sub.tx_channel_label;

            auto tit = by_name.find(sub.tx_device_name);
            if (tit == by_name.end()) {
                r.status = SubscriptionStatus::Unresolved;
                r.detail = "Dispositivo sorgente \"" + sub.tx_device_name + "\" non trovato sulla rete";
                out.push_back(std::move(r));
                continue;
            }
            const DanteDevice* tx_dev = tit->second;
            r.tx_device_id = tx_dev->id;
            r.tx_device_name = tx_dev->name;

            const DanteChannel* tx_ch = nullptr;
            for (const auto& ch : tx_dev->tx_channels) {
                if (ch.label == sub.tx_channel_label) {
                    tx_ch = &ch;
                    break;
                }
            }
            if (!tx_ch) {
                r.status = SubscriptionStatus::Unresolved;
                r.detail = "Canale \"" + sub.tx_channel_label + "\" assente o rinominato su " + tx_dev->name;
                out.push_back(std::move(r));
                continue;
            }
            r.tx_channel_id = tx_ch->id;

            if (tx_dev->sample_rate != rx_dev.sample_rate) {
                r.status = SubscriptionStatus::SampleRateMismatch;
                std::ostringstream oss;
                oss << "Sample rate non compatibile: " << (tx_dev->sample_rate / 1000.0)
                    << " kHz -> " << (rx_dev.sample_rate / 1000.0) << " kHz";
                r.detail = oss.str();
                out.push_back(std::move(r));
                continue;
            }

            bool tx_over = usage[tx_dev->id].tx_flows_used > tx_dev->max_tx_flows;
            if (rx_over || tx_over) {
                r.status = SubscriptionStatus::FlowLimitExceeded;
                r.detail = rx_over
                    ? "Limite flussi Rx superato su " + rx_dev.name
                    : "Limite flussi Tx superato su " + tx_dev->name;
                out.push_back(std::move(r));
                continue;
            }

            if (const auto* mcast = find_multicast_flow_for_channel(*tx_dev, tx_ch->id)) {
                r.status = SubscriptionStatus::Multicast;
                r.detail = "Flusso Multicast " + mcast->address + ":" + std::to_string(mcast->port);
                out.push_back(std::move(r));
                continue;
            }

            r.status = SubscriptionStatus::Connected;
            r.detail = "Unicast attivo (" + sub.tx_channel_label + "@" + tx_dev->name + ")";
            out.push_back(std::move(r));
        }
    }

    return out;
}

std::string generate_next_multicast_address(const std::vector<std::string>& existing_addresses, const std::string& prefix) {
    std::set<std::string> used(existing_addresses.begin(), existing_addresses.end());
    for (int third = 0; third <= 254; ++third) {
        for (int fourth = 1; fourth <= 254; ++fourth) {
            std::string candidate = prefix + "." + std::to_string(third) + "." + std::to_string(fourth);
            if (!used.count(candidate)) return candidate;
        }
    }
    return prefix + ".1.1";
}

std::string export_preset_xml(const std::vector<DanteDevice>& devices, const std::string& preset_name) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
    oss << "<preset version=\"2.2.0\" name=\"" << escape_xml(preset_name)
        << "\" exportedAt=\"" << platform::iso_timestamp_now() << "\">\n";

    for (const auto& d : devices) {
        oss << "  <device>\n";
        oss << "    <name>" << escape_xml(d.name) << "</name>\n";
        oss << "    <manufacturer>" << escape_xml(d.manufacturer) << "</manufacturer>\n";
        oss << "    <model>" << escape_xml(d.model) << "</model>\n";
        oss << "    <samplerate>" << d.sample_rate << "</samplerate>\n";
        oss << "    <encoding>" << to_string(d.encoding) << "</encoding>\n";
        oss << "    <latency_ms>" << d.latency_ms << "</latency_ms>\n";
        oss << "    <switch_mode>" << to_string(d.switch_mode) << "</switch_mode>\n";
        oss << "    <preferred_master>" << (d.clock.preferred_leader ? "true" : "false") << "</preferred_master>\n";
        oss << "    <external_word_clock>" << (d.clock.sync_to_external ? "true" : "false") << "</external_word_clock>\n";
        oss << "    <aes67_enabled>" << (d.aes67.enabled ? "true" : "false") << "</aes67_enabled>\n";
        oss << "    <primary_ip mode=\"" << to_string(d.primary_net.mode)
            << "\" mask=\"" << escape_xml(d.primary_net.subnet_mask)
            << "\" gw=\"" << escape_xml(d.primary_net.gateway) << "\">"
            << escape_xml(d.primary_net.ip) << "</primary_ip>\n";
        oss << "    <txchannels>\n";
        for (const auto& ch : d.tx_channels) {
            oss << "      <txchannel danteId=\"" << ch.id << "\"><label>" << escape_xml(ch.label) << "</label></txchannel>\n";
        }
        oss << "    </txchannels>\n";
        oss << "    <rxchannels>\n";
        for (const auto& ch : d.rx_channels) {
            const DanteSubscription* sub = nullptr;
            for (const auto& s : d.subscriptions) {
                if (s.rx_channel_id == ch.id) {
                    sub = &s;
                    break;
                }
            }
            if (sub) {
                oss << "      <rxchannel danteId=\"" << ch.id << "\"><name>" << escape_xml(ch.label)
                    << "</name><subscribed_channel>" << escape_xml(sub->tx_channel_label)
                    << "</subscribed_channel><subscribed_device>" << escape_xml(sub->tx_device_name)
                    << "</subscribed_device></rxchannel>\n";
            } else {
                oss << "      <rxchannel danteId=\"" << ch.id << "\"><name>" << escape_xml(ch.label) << "</name></rxchannel>\n";
            }
        }
        oss << "    </rxchannels>\n";
        oss << "    <multicast_flows>\n";
        for (const auto& f : d.multicast_flows) {
            oss << "      <flow id=\"" << escape_xml(f.id) << "\" address=\"" << escape_xml(f.address)
                << "\" port=\"" << f.port << "\" aes67=\"" << (f.is_aes67 ? "true" : "false") << "\">";
            for (size_t i = 0; i < f.channel_ids.size(); ++i) {
                if (i > 0) oss << ',';
                oss << f.channel_ids[i];
            }
            oss << "</flow>\n";
        }
        oss << "    </multicast_flows>\n";
        oss << "  </device>\n";
    }
    oss << "</preset>";
    return oss.str();
}

ParsedPreset parse_preset_xml(const std::string& xml_text) {
    ParsedPreset out;
    size_t preset_pos = xml_text.find("<preset");
    if (preset_pos == std::string::npos || xml_text.find("</preset>") == std::string::npos) {
        out.error = "File XML non valido: tag radice <preset> mancante.";
        return out;
    }
    size_t preset_gt = xml_text.find('>', preset_pos);
    std::string preset_attrs = preset_gt != std::string::npos ? xml_text.substr(preset_pos, preset_gt - preset_pos) : "";
    std::string name_attr = extract_xml_attr(preset_attrs, "name");
    out.preset_name = name_attr.empty() ? "Preset Importato" : name_attr;

    size_t pos = 0;
    while (true) {
        size_t dstart = xml_text.find("<device>", pos);
        if (dstart == std::string::npos) break;
        size_t dend = xml_text.find("</device>", dstart + 8);
        if (dend == std::string::npos) break;
        std::string block = xml_text.substr(dstart + 8, dend - (dstart + 8));
        pos = dend + 9;

        ParsedPresetDevicePatch patch;
        patch.name = extract_xml_tag(block, "name").value_or("");
        if (auto sr = extract_xml_tag(block, "samplerate")) {
            int sr_val = std::atoi(sr->c_str());
            if (wire::is_allowed_sample_rate(sr_val)) patch.sample_rate = sr_val;
        }
        if (auto enc = extract_xml_tag(block, "encoding")) {
            if (*enc == "PCM16") patch.encoding = AudioEncoding::PCM16;
            else if (*enc == "PCM24") patch.encoding = AudioEncoding::PCM24;
            else if (*enc == "PCM32") patch.encoding = AudioEncoding::PCM32;
        }
        if (auto lat = extract_xml_tag(block, "latency_ms")) {
            double lat_val = std::atof(lat->c_str());
            if (wire::is_allowed_latency_ms(lat_val)) patch.latency_ms = lat_val;
        }
        patch.preferred_leader = extract_xml_tag(block, "preferred_master").value_or("false") == "true";
        patch.sync_to_external = extract_xml_tag(block, "external_word_clock").value_or("false") == "true";
        patch.aes67_enabled = extract_xml_tag(block, "aes67_enabled").value_or("false") == "true";

        // Parse txchannels
        size_t tpos = 0;
        while (true) {
            size_t ts = block.find("<txchannel", tpos);
            if (ts == std::string::npos) break;
            size_t tgt = block.find('>', ts);
            size_t te = block.find("</txchannel>", ts);
            if (tgt == std::string::npos || te == std::string::npos) break;
            std::string attrs = block.substr(ts, tgt - ts);
            std::string body = block.substr(tgt + 1, te - (tgt + 1));
            int id = std::atoi(extract_xml_attr(attrs, "danteId").c_str());
            auto lbl = extract_xml_tag(body, "label");
            if (id > 0 && lbl && !lbl->empty()) patch.tx_labels[id] = *lbl;
            tpos = te + 12;
        }

        // Parse rxchannels & subscriptions
        size_t rpos = 0;
        while (true) {
            size_t rs = block.find("<rxchannel", rpos);
            if (rs == std::string::npos) break;
            size_t rgt = block.find('>', rs);
            size_t re = block.find("</rxchannel>", rs);
            if (rgt == std::string::npos || re == std::string::npos) break;
            std::string attrs = block.substr(rs, rgt - rs);
            std::string body = block.substr(rgt + 1, re - (rgt + 1));
            int id = std::atoi(extract_xml_attr(attrs, "danteId").c_str());
            auto lbl = extract_xml_tag(body, "name");
            if (id > 0 && lbl && !lbl->empty()) patch.rx_labels[id] = *lbl;
            auto sub_ch = extract_xml_tag(body, "subscribed_channel");
            auto sub_dev = extract_xml_tag(body, "subscribed_device");
            if (id > 0 && sub_ch && sub_dev && !sub_ch->empty() && !sub_dev->empty()) {
                patch.subscriptions.push_back({id, *sub_dev, *sub_ch, platform::iso_timestamp_now()});
            }
            rpos = re + 12;
        }

        // Parse multicast flows
        size_t fpos = 0;
        while (true) {
            size_t fs = block.find("<flow ", fpos);
            if (fs == std::string::npos) break;
            size_t fgt = block.find('>', fs);
            size_t fe = block.find("</flow>", fs);
            if (fgt == std::string::npos || fe == std::string::npos) break;
            std::string attrs = block.substr(fs, fgt - fs);
            std::string body = trim(block.substr(fgt + 1, fe - (fgt + 1)));
            MulticastFlow flow;
            std::string fid = extract_xml_attr(attrs, "id");
            flow.id = fid.empty() ? ("mcast-" + std::to_string(patch.multicast_flows.size() + 1)) : fid;
            std::string addr = extract_xml_attr(attrs, "address");
            flow.address = addr.empty() ? "239.69.0.1" : addr;
            int port = std::atoi(extract_xml_attr(attrs, "port").c_str());
            flow.port = (port > 0 && port <= 65535) ? port : 4321;
            flow.is_aes67 = extract_xml_attr(attrs, "aes67") == "true";
            std::istringstream css(body);
            std::string tok;
            while (std::getline(css, tok, ',')) {
                int cid = std::atoi(trim(tok).c_str());
                if (cid > 0) flow.channel_ids.push_back(cid);
            }
            if (!flow.channel_ids.empty()) patch.multicast_flows.push_back(std::move(flow));
            fpos = fe + 7;
        }

        out.devices.push_back(std::move(patch));
    }

    if (out.devices.empty()) {
        out.error = "Nessun blocco <device> trovato nel file XML.";
        return out;
    }

    out.ok = true;
    return out;
}

LinuxCommandSnippets generate_linux_commands(const std::string& iface_name, const std::string& aes67_prefix) {
    bool safe_if = !iface_name.empty() && iface_name.size() <= 20;
    for (unsigned char c : iface_name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':' || c == '-')) {
            safe_if = false;
            break;
        }
    }
    std::string iface = safe_if ? iface_name : "eth0";
    std::string prefix = wire::is_allowed_aes67_prefix(aes67_prefix) ? aes67_prefix : "239.69";

    LinuxCommandSnippets s;
    s.discovery = "# Scoperta dispositivi Dante via mDNSResponder embedded (in-process) sull'interfaccia " + iface + "\n"
                  "make -C cpp deps && make -C cpp\n"
                  "./cpp/build/dante_control_linux --discover\n"
                  "# Nessun avahi-daemon o avahi-browse richiesto: il core mDNSResponder 379.27.1 e' linkato staticamente.";
    s.firewall = "# Regole UFW per traffico Dante, PTPv2 e AES67 su " + iface + "\n"
                 "sudo ufw allow in on " + iface + " to any port 5353 proto udp comment \"mDNS Dante\"\n"
                 "sudo ufw allow in on " + iface + " to any port 4440 proto udp comment \"Dante ARC\"\n"
                 "sudo ufw allow in on " + iface + " to any port 4455 proto udp comment \"Dante Control\"\n"
                 "sudo ufw allow in on " + iface + " to any port 8700:8800 proto udp comment \"Dante Monitoring\"\n"
                 "sudo ufw allow in on " + iface + " to any port 319:320 proto udp comment \"PTPv2 Clock\"\n"
                 "sudo ufw allow in on " + iface + " to any port 4321 proto udp comment \"Dante Audio\"\n"
                 "sudo ufw allow in on " + iface + " to any port 9875 proto udp comment \"AES67 SAP\"";
    s.ptp = "# Verifica supporto Hardware Timestamping PTP e avvio linuxptp\n"
            "sudo ethtool -T " + iface + "\n"
            "sudo ptp4l -i " + iface + " -m -S --priority1=128 --domainNumber=0\n"
            "sudo phc2sys -s " + iface + " -c CLOCK_REALTIME -w -m";
    s.pipewire_aes67 = "# Configurazione PipeWire / AES67 (~/.config/pipewire/pipewire.conf.d/60-aes67.conf)\n"
                       "# Range multicast consigliato per flussi AES67: " + prefix + ".x.x/16\n"
                       "context.modules = [ { name = libpipewire-module-rtp-sap args = { local.ifname = " + iface + " sap.ip = 239.255.255.255 sap.port = 9875 } } ]";
    s.qos = "# Verifica link Gigabit e abilitazione EEE off\n"
            "sudo ethtool " + iface + " | grep -E \"Speed|Duplex|Link\"\n"
            "sudo ethtool --set-eee " + iface + " eee off\n"
            "sudo ip route add 239.69.0.0/16 dev " + iface + " metric 100";
    return s;
}

std::vector<DiagonalPatchPair> compute_diagonal_patch_targets(
    const DanteDevice& tx_device,
    int tx_channel_id,
    const DanteDevice& rx_device,
    int rx_channel_id,
    bool diagonal_mode,
    int max_span
) {
    if (tx_device.id == rx_device.id) return {};
    int tx_idx = -1, rx_idx = -1;
    for (size_t i = 0; i < tx_device.tx_channels.size(); ++i) {
        if (tx_device.tx_channels[i].id == tx_channel_id) {
            tx_idx = static_cast<int>(i);
            break;
        }
    }
    for (size_t i = 0; i < rx_device.rx_channels.size(); ++i) {
        if (rx_device.rx_channels[i].id == rx_channel_id) {
            rx_idx = static_cast<int>(i);
            break;
        }
    }
    if (tx_idx < 0 || rx_idx < 0) return {};

    int span = 1;
    if (diagonal_mode) {
        int tx_rem = static_cast<int>(tx_device.tx_channels.size()) - tx_idx;
        int rx_rem = static_cast<int>(rx_device.rx_channels.size()) - rx_idx;
        span = std::max(1, std::min({max_span, tx_rem, rx_rem}));
    }

    std::vector<DiagonalPatchPair> pairs;
    for (int off = 0; off < span; ++off) {
        const auto& t = tx_device.tx_channels[tx_idx + off];
        const auto& r = rx_device.rx_channels[rx_idx + off];
        pairs.push_back({t.id, t.label, r.id, r.label});
    }
    return pairs;
}

std::string classify_signal_dot(std::optional<double> signal_db, bool is_connected) {
    if (signal_db.has_value() && std::isfinite(*signal_db)) {
        if (*signal_db >= -3.0) return "clip";
        if (*signal_db >= -12.0) return "hot";
        if (*signal_db > -60.0) return "signal";
        return is_connected ? "idle" : "off";
    }
    return is_connected ? "idle" : "off";
}

} // namespace dante::engine
