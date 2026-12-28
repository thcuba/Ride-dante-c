#include "dante/aes67_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>

#include "dante/json.hpp"
#include "dante/wire.hpp"

namespace dante::aes67 {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

bool is_all_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

uint16_t read_u16_be(const uint8_t* p, size_t off) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[off]) << 8) | p[off + 1]);
}

uint32_t read_u32_be(const uint8_t* p, size_t off) {
    return (static_cast<uint32_t>(p[off]) << 24) |
           (static_cast<uint32_t>(p[off + 1]) << 16) |
           (static_cast<uint32_t>(p[off + 2]) << 8) |
           static_cast<uint32_t>(p[off + 3]);
}

double round_to(double v, int decimals) {
    double f = std::pow(10.0, decimals);
    return std::round(v * f) / f;
}

} // namespace

bool is_valid_rtp_port(int port) {
    return port >= 1024 && port <= 65535;
}

bool is_allowed_aes67_stream_ip(const std::string& ip) {
    std::string t = trim(ip);
    if (!wire::is_strict_ipv4(t)) return false;
    return wire::is_allowed_multicast_ipv4(t) || wire::is_allowed_dante_target_ip(t);
}

bool is_valid_aes67_session_name(const std::string& name) {
    std::string t = trim(name);
    if (t.empty() || t.size() > 63) return false;
    for (unsigned char c : t) {
        bool ok = std::isalnum(c) || c == '.' || c == '_' || c == '-' || c == ' ' ||
                  c == ':' || c == '/' || c == '@' || c == '(' || c == ')';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_asio_driver_name(const std::string& name) {
    std::string t = trim(name);
    if (t.empty() || t.size() > 31) return false;
    for (unsigned char c : t) {
        bool ok = std::isalnum(c) || c == '.' || c == '_' || c == '-' || c == ' ';
        if (!ok) return false;
    }
    return true;
}

std::string sanitize_linux_iface(const std::string& iface) {
    std::string t = trim(iface.empty() ? "eth0" : iface);
    if (t.empty() || t.size() > 32) return "eth0";
    for (unsigned char c : t) {
        bool ok = std::isalnum(c) || c == '.' || c == '_' || c == '-';
        if (!ok) return "eth0";
    }
    return t;
}

int samples_per_rtp_packet(int sample_rate, double packet_time_ms) {
    return std::max(1, static_cast<int>(std::llround((sample_rate * packet_time_ms) / 1000.0)));
}

int bytes_per_sample(const std::string& encoding) {
    return encoding == "L24" ? 3 : 2;
}

double estimated_aes67_bitrate_mbps(int sample_rate, int channels, const std::string& encoding, double packet_time_ms) {
    int samples = samples_per_rtp_packet(sample_rate, packet_time_ms);
    double payload_bytes = static_cast<double>(samples * channels * bytes_per_sample(encoding));
    double wire_bytes = payload_bytes + 12.0 + 8.0 + 20.0 + 14.0;
    double pps = 1000.0 / packet_time_ms;
    return round_to((wire_bytes * 8.0 * pps) / 1'000'000.0, 3);
}

int rtp_packet_ip_size_bytes(int sample_rate, int channels, const std::string& encoding, double packet_time_ms) {
    int samples = samples_per_rtp_packet(sample_rate, packet_time_ms);
    return 20 + 8 + 12 + samples * channels * bytes_per_sample(encoding);
}

int32_t rtp_timestamp_delta(uint32_t next_ts, uint32_t prev_ts) {
    return static_cast<int32_t>(next_ts - prev_ts);
}

int32_t rtp_sequence_delta(uint16_t next_seq, uint16_t prev_seq) {
    int32_t delta = static_cast<int32_t>(next_seq - prev_seq) & 0xffff;
    if (delta >= 0x8000) delta -= 0x10000;
    return delta;
}

uint16_t hash_string_to_msg_id(const std::string& value) {
    uint32_t hash = 0x811c9dc5u;
    for (unsigned char c : value) {
        hash ^= c;
        hash *= 0x01000193u;
    }
    return static_cast<uint16_t>(hash & 0xffffu);
}

std::vector<float> generate_pcm_frame_samples(
    int samples_per_channel,
    int channels,
    int sample_rate,
    const std::string& signal_source,
    PcmGenState& state
) {
    std::vector<float> out(static_cast<size_t>(samples_per_channel) * static_cast<size_t>(channels), 0.0f);
    if (signal_source == "silence") return out;

    const double amp = 0.1; // -20 dBFS
    const double phase_inc = (2.0 * kPi * 1000.0) / static_cast<double>(sample_rate);

    for (int i = 0; i < samples_per_channel; ++i) {
        double mono = 0.0;
        if (signal_source == "sine_1khz_minus20") {
            mono = std::sin(state.phase) * amp;
            state.phase += phase_inc;
            if (state.phase >= 2.0 * kPi) state.phase -= 2.0 * kPi;
        } else {
            state.seed = state.seed * 1664525u + 1013904223u;
            double white = (static_cast<double>(state.seed) / 2147483647.0) - 1.0;
            state.b0 = 0.99765 * state.b0 + white * 0.099046;
            state.b1 = 0.96300 * state.b1 + white * 0.2965164;
            state.b2 = 0.57000 * state.b2 + white * 1.0526913;
            mono = std::clamp((state.b0 + state.b1 + state.b2 + white * 0.1848) * 0.045, -1.0, 1.0);
        }
        for (int ch = 0; ch < channels; ++ch) {
            double trim_gain = (signal_source == "sine_1khz_minus20") ? 1.0 : std::max(0.5, 1.0 - ch * 0.05);
            out[static_cast<size_t>(i * channels + ch)] = static_cast<float>(mono * trim_gain);
        }
    }
    return out;
}

std::vector<uint8_t> encode_rtp_audio_packet(
    uint8_t payload_type,
    uint16_t sequence_number,
    uint32_t timestamp,
    uint32_t ssrc,
    const std::string& encoding,
    const std::vector<float>& samples,
    bool marker
) {
    int bps = bytes_per_sample(encoding);
    std::vector<uint8_t> buf(12 + samples.size() * static_cast<size_t>(bps), 0);
    buf[0] = 0x80; // V=2
    buf[1] = static_cast<uint8_t>((marker ? 0x80 : 0x00) | (payload_type & 0x7f));
    buf[2] = static_cast<uint8_t>((sequence_number >> 8) & 0xff);
    buf[3] = static_cast<uint8_t>(sequence_number & 0xff);
    buf[4] = static_cast<uint8_t>((timestamp >> 24) & 0xff);
    buf[5] = static_cast<uint8_t>((timestamp >> 16) & 0xff);
    buf[6] = static_cast<uint8_t>((timestamp >> 8) & 0xff);
    buf[7] = static_cast<uint8_t>(timestamp & 0xff);
    buf[8] = static_cast<uint8_t>((ssrc >> 24) & 0xff);
    buf[9] = static_cast<uint8_t>((ssrc >> 16) & 0xff);
    buf[10] = static_cast<uint8_t>((ssrc >> 8) & 0xff);
    buf[11] = static_cast<uint8_t>(ssrc & 0xff);

    size_t off = 12;
    if (encoding == "L24") {
        for (float s : samples) {
            double clamped = std::clamp(static_cast<double>(s), -1.0, 0.99999988);
            int32_t i24 = static_cast<int32_t>(std::llround(clamped * 8388607.0));
            if (i24 < 0) i24 += 0x1000000;
            buf[off++] = static_cast<uint8_t>((i24 >> 16) & 0xff);
            buf[off++] = static_cast<uint8_t>((i24 >> 8) & 0xff);
            buf[off++] = static_cast<uint8_t>(i24 & 0xff);
        }
    } else {
        for (float s : samples) {
            double clamped = std::clamp(static_cast<double>(s), -1.0, 0.99996948);
            int16_t i16 = static_cast<int16_t>(std::llround(clamped * 32767.0));
            buf[off++] = static_cast<uint8_t>((static_cast<uint16_t>(i16) >> 8) & 0xff);
            buf[off++] = static_cast<uint8_t>(static_cast<uint16_t>(i16) & 0xff);
        }
    }
    return buf;
}

std::optional<DecodedRtpPacket> decode_rtp_audio_packet(const uint8_t* data, size_t len) {
    if (len < 12) return std::nullopt;
    uint8_t version = (data[0] >> 6) & 0x03;
    if (version != 2) return std::nullopt;
    bool padding = (data[0] & 0x20) != 0;
    bool extension = (data[0] & 0x10) != 0;
    uint8_t csrc_count = data[0] & 0x0f;

    size_t hdr_len = 12 + static_cast<size_t>(csrc_count) * 4;
    if (len < hdr_len) return std::nullopt;
    if (extension) {
        if (len < hdr_len + 4) return std::nullopt;
        uint16_t ext_words = read_u16_be(data, hdr_len + 2);
        hdr_len += 4 + static_cast<size_t>(ext_words) * 4;
        if (len < hdr_len) return std::nullopt;
    }

    size_t end = len;
    if (padding) {
        uint8_t pad_len = data[len - 1];
        if (pad_len == 0 || end - pad_len < hdr_len) return std::nullopt;
        end -= pad_len;
    }

    DecodedRtpPacket pkt;
    pkt.header.version = version;
    pkt.header.padding = padding;
    pkt.header.extension = extension;
    pkt.header.csrc_count = csrc_count;
    pkt.header.marker = (data[1] & 0x80) != 0;
    pkt.header.payload_type = data[1] & 0x7f;
    pkt.header.sequence_number = read_u16_be(data, 2);
    pkt.header.timestamp = read_u32_be(data, 4);
    pkt.header.ssrc = read_u32_be(data, 8);
    pkt.header.header_length = hdr_len;
    pkt.payload.assign(data + hdr_len, data + end);
    return pkt;
}

std::optional<DecodedRtpPacket> decode_rtp_audio_packet(const std::vector<uint8_t>& packet) {
    return decode_rtp_audio_packet(packet.data(), packet.size());
}

std::vector<ChannelLevelMeter> measure_pcm_payload_levels(
    const uint8_t* payload,
    size_t len,
    int channels,
    const std::string& encoding
) {
    int safe_ch = std::clamp(channels, 1, 64);
    int bps = bytes_per_sample(encoding);
    size_t frame_size = static_cast<size_t>(safe_ch * bps);
    size_t frames = len / frame_size;

    std::vector<ChannelLevelMeter> meters;
    meters.reserve(static_cast<size_t>(safe_ch));
    if (frames == 0) {
        for (int ch = 1; ch <= safe_ch; ++ch) {
            meters.push_back({ch, -96.0, -96.0});
        }
        return meters;
    }

    std::vector<double> peaks(static_cast<size_t>(safe_ch), 0.0);
    std::vector<double> sum_sq(static_cast<size_t>(safe_ch), 0.0);

    for (size_t f = 0; f < frames; ++f) {
        size_t fstart = f * frame_size;
        for (int ch = 0; ch < safe_ch; ++ch) {
            size_t pos = fstart + static_cast<size_t>(ch * bps);
            double norm = 0.0;
            if (encoding == "L24") {
                int32_t v = (static_cast<int32_t>(payload[pos]) << 16) |
                            (static_cast<int32_t>(payload[pos + 1]) << 8) |
                            static_cast<int32_t>(payload[pos + 2]);
                if (v & 0x800000) v -= 0x1000000;
                norm = static_cast<double>(v) / 8388608.0;
            } else {
                int32_t v = (static_cast<int32_t>(payload[pos]) << 8) |
                            static_cast<int32_t>(payload[pos + 1]);
                if (v & 0x8000) v -= 0x10000;
                norm = static_cast<double>(v) / 32768.0;
            }
            double a = std::fabs(norm);
            if (a > peaks[static_cast<size_t>(ch)]) peaks[static_cast<size_t>(ch)] = a;
            sum_sq[static_cast<size_t>(ch)] += norm * norm;
        }
    }

    for (int ch = 0; ch < safe_ch; ++ch) {
        double p = peaks[static_cast<size_t>(ch)];
        double rms = std::sqrt(sum_sq[static_cast<size_t>(ch)] / static_cast<double>(frames));
        double p_db = (p <= 0.0000158) ? -96.0 : std::clamp(20.0 * std::log10(p), -96.0, 0.0);
        double r_db = (rms <= 0.0000158) ? -96.0 : std::clamp(20.0 * std::log10(rms), -96.0, 0.0);
        meters.push_back({ch + 1, round_to(p_db, 1), round_to(r_db, 1)});
    }
    return meters;
}

JitterState update_rfc3550_jitter_us(
    const JitterState& prev,
    double arrival_time_ms,
    uint32_t rtp_timestamp,
    int sample_rate,
    std::optional<uint32_t> prev_rtp_timestamp
) {
    double arrival_samples = (arrival_time_ms * sample_rate) / 1000.0;
    if (!prev.has_transit) {
        return {0.0, arrival_samples - static_cast<double>(rtp_timestamp), true, 0.0};
    }
    double d = 0.0;
    double transit = arrival_samples - static_cast<double>(rtp_timestamp);
    if (prev_rtp_timestamp.has_value()) {
        int32_t ts_delta = rtp_timestamp_delta(rtp_timestamp, *prev_rtp_timestamp);
        double prev_arrival = prev.transit_samples + static_cast<double>(*prev_rtp_timestamp);
        double arrival_delta = arrival_samples - prev_arrival;
        d = std::fabs(arrival_delta - static_cast<double>(ts_delta));
    } else {
        d = std::fabs(transit - prev.transit_samples);
    }
    double next_j = prev.jitter_samples + (d - prev.jitter_samples) / 16.0;
    double j_us = round_to((next_j / sample_rate) * 1'000'000.0, 1);
    return {next_j, transit, true, j_us};
}

std::string generate_aes67_session_sdp(const Aes67SdpSession& session) {
    std::ostringstream oss;
    int fc = samples_per_rtp_packet(session.sample_rate, session.packet_time_ms);
    oss << "v=0\r\n"
        << "o=- " << session.session_id << " " << session.session_version << " IN IP4 " << session.origin_ip << "\r\n"
        << "s=" << session.session_name << "\r\n"
        << "c=IN IP4 " << session.address;
    if (wire::is_allowed_multicast_ipv4(session.address)) {
        oss << "/" << session.ttl;
    }
    oss << "\r\n"
        << "t=0 0\r\n"
        << "a=clock-domain:PTPv2 " << session.ptp_domain << "\r\n"
        << "m=audio " << session.port << " RTP/AVP " << session.payload_type << "\r\n"
        << "a=rtpmap:" << session.payload_type << " " << session.encoding << "/" << session.sample_rate << "/" << session.channels << "\r\n"
        << "a=ptime:" << session.packet_time_ms << "\r\n"
        << "a=framecount:" << fc << "\r\n"
        << "a=ts-refclk:ptp=IEEE1588-2008:" << session.grandmaster_id << ":" << session.ptp_domain << "\r\n"
        << "a=mediaclk:direct=0\r\n"
        << "a=" << (session.direction.empty() ? "sendonly" : session.direction) << "\r\n";
    return oss.str();
}

std::optional<Aes67SdpSession> parse_aes67_sdp(const std::string& sdp_raw) {
    if (sdp_raw.empty()) return std::nullopt;
    Aes67SdpSession s;
    s.direction.clear();
    bool has_explicit_ptime = false;
    int framecount = -1;

    std::istringstream iss(sdp_raw);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim(line);
        if (line.empty()) continue;
        if (line.rfind("o=", 0) == 0) {
            std::istringstream ls(line.substr(2));
            std::vector<std::string> parts;
            std::string tok;
            while (ls >> tok) parts.push_back(tok);
            if (parts.size() >= 6) {
                s.session_id = parts[1];
                s.session_version = parts[2];
                s.origin_ip = parts[5];
            }
        } else if (line.rfind("s=", 0) == 0) {
            s.session_name = trim(line.substr(2));
        } else if (line.rfind("c=IN IP4 ", 0) == 0) {
            std::string raw = trim(line.substr(9));
            size_t slash = raw.find('/');
            s.address = slash == std::string::npos ? raw : raw.substr(0, slash);
            if (slash != std::string::npos) {
                std::string ts = raw.substr(slash + 1);
                if (is_all_digits(ts)) s.ttl = std::clamp(std::atoi(ts.c_str()), 1, 255);
            }
        } else if (line.rfind("m=audio ", 0) == 0) {
            std::istringstream ls(line);
            std::vector<std::string> parts;
            std::string tok;
            while (ls >> tok) parts.push_back(tok);
            if (parts.size() >= 4 && is_all_digits(parts[1]) && is_all_digits(parts[3])) {
                s.port = std::atoi(parts[1].c_str());
                s.payload_type = std::atoi(parts[3].c_str());
            }
        } else if (line.rfind("a=rtpmap:", 0) == 0) {
            std::string rest = line.substr(9);
            size_t sp = rest.find(' ');
            if (sp != std::string::npos) {
                std::string pt_s = rest.substr(0, sp);
                std::string spec = trim(rest.substr(sp + 1));
                size_t s1 = spec.find('/');
                size_t s2 = s1 != std::string::npos ? spec.find('/', s1 + 1) : std::string::npos;
                if (is_all_digits(pt_s) && s1 != std::string::npos && s2 != std::string::npos) {
                    std::string enc = to_upper(spec.substr(0, s1));
                    std::string sr_s = spec.substr(s1 + 1, s2 - s1 - 1);
                    std::string ch_s = spec.substr(s2 + 1);
                    if ((enc == "L16" || enc == "L24") && is_all_digits(sr_s) && is_all_digits(ch_s)) {
                        s.payload_type = std::atoi(pt_s.c_str());
                        s.encoding = enc;
                        s.sample_rate = std::atoi(sr_s.c_str());
                        s.channels = std::atoi(ch_s.c_str());
                    }
                }
            }
        } else if (line.rfind("a=ptime:", 0) == 0) {
            double v = std::atof(trim(line.substr(8)).c_str());
            if (std::isfinite(v) && v > 0.0) {
                s.packet_time_ms = v;
                has_explicit_ptime = true;
            }
        } else if (line.rfind("a=framecount:", 0) == 0) {
            int fc = std::atoi(trim(line.substr(13)).c_str());
            if (fc > 0) framecount = fc;
        } else if (line.rfind("a=clock-domain:PTPv2 ", 0) == 0) {
            int d = std::atoi(trim(line.substr(21)).c_str());
            if (d >= 0 && d <= 127) s.ptp_domain = d;
        } else if (line.rfind("a=ts-refclk:ptp=IEEE1588-2008:", 0) == 0) {
            std::string rest = trim(line.substr(30));
            size_t colon = rest.rfind(':');
            if (colon != std::string::npos && colon > 0) {
                s.grandmaster_id = rest.substr(0, colon);
                std::string dom_s = rest.substr(colon + 1);
                if (is_all_digits(dom_s)) {
                    int dom = std::atoi(dom_s.c_str());
                    if (dom >= 0 && dom <= 127) s.ptp_domain = dom;
                }
            } else {
                s.grandmaster_id = rest;
            }
        } else if (line == "a=sendonly" || line == "a=recvonly" || line == "a=sendrecv") {
            s.direction = line.substr(2);
        }
    }

    if (!has_explicit_ptime && framecount > 0 && s.sample_rate > 0) {
        s.packet_time_ms = round_to((static_cast<double>(framecount) / s.sample_rate) * 1000.0, 4);
    }

    if (s.session_name.empty() || !wire::is_strict_ipv4(s.address) || !is_valid_rtp_port(s.port)) {
        return std::nullopt;
    }
    if (!wire::is_strict_ipv4(s.origin_ip)) s.origin_ip = s.address;
    s.channels = std::clamp(s.channels, 1, 64);
    return s;
}

std::vector<uint8_t> encode_sap_announcement_packet(
    const std::string& origin_ip,
    uint16_t msg_id_hash,
    const std::string& sdp,
    bool is_delete
) {
    const std::string mime = "application/sdp";
    std::vector<uint8_t> out;
    out.reserve(8 + mime.size() + 1 + sdp.size());
    out.push_back(is_delete ? 0x24 : 0x20);
    out.push_back(0x00);
    out.push_back(static_cast<uint8_t>((msg_id_hash >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(msg_id_hash & 0xff));

    int a = 127, b = 0, c = 0, d = 1;
    if (wire::is_strict_ipv4(origin_ip)) {
        std::sscanf(origin_ip.c_str(), "%d.%d.%d.%d", &a, &b, &c, &d);
    }
    out.push_back(static_cast<uint8_t>(a & 0xff));
    out.push_back(static_cast<uint8_t>(b & 0xff));
    out.push_back(static_cast<uint8_t>(c & 0xff));
    out.push_back(static_cast<uint8_t>(d & 0xff));
    out.insert(out.end(), mime.begin(), mime.end());
    out.push_back(0x00);
    out.insert(out.end(), sdp.begin(), sdp.end());
    return out;
}

std::optional<DecodedSapPacket> decode_sap_announcement_packet(const uint8_t* data, size_t len) {
    if (len < 10) return std::nullopt;
    int version = (data[0] >> 5) & 0x07;
    if (version != 1) return std::nullopt;
    if (data[0] & 0x10) return std::nullopt; // IPv6 unsupported
    if (data[0] & 0x03) return std::nullopt; // encrypted/compressed unsupported

    DecodedSapPacket p;
    p.version = version;
    p.is_delete = (data[0] & 0x04) != 0;
    size_t auth_len = static_cast<size_t>(data[1]) * 4;
    p.msg_id_hash = read_u16_be(data, 2);
    char ipbuf[32];
    std::snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", data[4], data[5], data[6], data[7]);
    p.origin_ip = ipbuf;

    size_t start = 8 + auth_len;
    if (start >= len) return std::nullopt;
    size_t nul = start;
    while (nul < len && data[nul] != 0) ++nul;
    if (nul < len && nul > start) {
        p.mime_type = trim(std::string(reinterpret_cast<const char*>(data + start), nul - start));
        p.sdp_raw = trim(std::string(reinterpret_cast<const char*>(data + nul + 1), len - (nul + 1)));
    } else {
        p.mime_type = "application/sdp";
        p.sdp_raw = trim(std::string(reinterpret_cast<const char*>(data + start), len - start));
    }
    p.sdp = parse_aes67_sdp(p.sdp_raw);
    return p;
}

std::optional<DecodedSapPacket> decode_sap_announcement_packet(const std::vector<uint8_t>& packet) {
    return decode_sap_announcement_packet(packet.data(), packet.size());
}

AsioConfig create_default_asio_config(int input_channels, int output_channels) {
    AsioConfig cfg;
    cfg.input_channels = std::clamp(input_channels, 2, 32);
    cfg.output_channels = std::clamp(output_channels, 2, 32);
    return cfg;
}

VirtualSoundcardConfig create_default_config(const std::string& bind_ip, const std::string& iface) {
    VirtualSoundcardConfig c;
    c.device_name = "Linux-AES67-VSC";
    c.bind_ip = wire::is_allowed_dante_target_ip(bind_ip) ? bind_ip : "127.0.0.1";
    c.interface_name = sanitize_linux_iface(iface);
    VirtualTxStreamConfig tx;
    tx.id = "tx-aes67-1";
    tx.name = "VSC-Out-1-8";
    tx.address = "239.69.1.10";
    tx.port = 5004;
    tx.channels = 8;
    tx.encoding = "L24";
    tx.sample_rate = 48000;
    tx.packet_time_ms = 1.0;
    tx.payload_type = 96;
    tx.ptp_domain = 0;
    tx.signal_source = "silence";
    tx.enabled = true;
    c.tx_streams.push_back(tx);
    c.asio = create_default_asio_config(8, 8);
    return c;
}

AsioLatencyEstimate calculate_asio_latency(int sample_rate, int buffer_size_samples, double packet_time_ms) {
    double one_way = (static_cast<double>(buffer_size_samples) / sample_rate) * 1000.0;
    double rt = one_way * 2.0;
    return {
        round_to(one_way, 2),
        round_to(rt, 2),
        round_to(packet_time_ms, 2),
        round_to(rt + packet_time_ms, 2)
    };
}

std::string generate_pipewire_aes67_config(const VirtualSoundcardConfig& config) {
    std::string safe_name = wire::is_valid_dante_label(config.device_name) ? trim(config.device_name) : "Linux-AES67-VSC";
    std::string safe_iface = sanitize_linux_iface(config.interface_name);
    std::string tx_ip = "239.69.1.1";
    int tx_port = AES67_DEFAULT_RTP_PORT;
    int tx_ch = std::min(16, config.tx_channels);
    if (!config.tx_streams.empty()) {
        const auto& tx = config.tx_streams[0];
        if (is_allowed_aes67_stream_ip(tx.address)) tx_ip = tx.address;
        if (is_valid_rtp_port(tx.port)) tx_port = tx.port;
        tx_ch = std::clamp(tx.channels, 1, 16);
    }
    std::string rx_ip = "239.69.1.2";
    int rx_port = tx_port + 2;
    int rx_ch = std::min(16, config.rx_channels);
    if (!config.rx_streams.empty()) {
        const auto& rx = config.rx_streams[0];
        if (is_allowed_aes67_stream_ip(rx.address)) rx_ip = rx.address;
        if (is_valid_rtp_port(rx.port)) rx_port = rx.port;
        rx_ch = std::clamp(rx.channels, 1, 16);
    }
    std::string fmt = config.encoding == "L16" ? "S16BE" : "S24BE";
    int ip_bytes = rtp_packet_ip_size_bytes(config.sample_rate, tx_ch, config.encoding, config.packet_time_ms);

    std::ostringstream oss;
    oss << "# ~/.config/pipewire/pipewire.conf.d/50-aes67-vsoundcard.conf\n"
        << "# Generato da Dante Control Linux (C++) — Virtual Soundcard AES67 (" << safe_name << ")\n";
    if (ip_bytes > 1500) {
        oss << "# ATTENZIONE MTU: " << ip_bytes << " byte/pacchetto supera 1500 B.\n";
    }
    oss << "context.modules = [\n"
        << "  {\n"
        << "    name = libpipewire-module-rtp-sink\n"
        << "    args = {\n"
        << "      local.ifname = \"" << safe_iface << "\"\n"
        << "      destination.ip = \"" << tx_ip << "\"\n"
        << "      destination.port = " << tx_port << "\n"
        << "      sess.min-ptime = " << config.packet_time_ms << "\n"
        << "      sess.max-ptime = " << config.packet_time_ms << "\n"
        << "      sess.name = \"" << safe_name << "-TX\"\n"
        << "      sess.sap.announce = true\n"
        << "      audio.format = \"" << fmt << "\"\n"
        << "      audio.rate = " << config.sample_rate << "\n"
        << "      audio.channels = " << tx_ch << "\n"
        << "      node.name = \"aes67_vsoundcard_out\"\n"
        << "    }\n"
        << "  }\n"
        << "  {\n"
        << "    name = libpipewire-module-rtp-source\n"
        << "    args = {\n"
        << "      local.ifname = \"" << safe_iface << "\"\n"
        << "      source.ip = \"" << rx_ip << "\"\n"
        << "      source.port = " << rx_port << "\n"
        << "      sess.name = \"" << safe_name << "-RX\"\n"
        << "      sess.sap.listen = true\n"
        << "      audio.format = \"" << fmt << "\"\n"
        << "      audio.rate = " << config.sample_rate << "\n"
        << "      audio.channels = " << rx_ch << "\n"
        << "      node.name = \"aes67_vsoundcard_in\"\n"
        << "    }\n"
        << "  }\n"
        << "]\n";
    return oss.str();
}

std::string generate_aes67_daemon_json(const VirtualSoundcardConfig& config) {
    std::string safe_name = wire::is_valid_dante_label(config.device_name) ? trim(config.device_name) : "Linux-AES67-VSC";
    std::string safe_iface = sanitize_linux_iface(config.interface_name);
    std::string mcast_base = "239.69.1.1";
    int rtp_port = AES67_DEFAULT_RTP_PORT;
    if (!config.tx_streams.empty()) {
        if (wire::is_allowed_multicast_ipv4(config.tx_streams[0].address)) {
            mcast_base = config.tx_streams[0].address;
        }
        rtp_port = config.tx_streams[0].port;
    }

    json::Value obj = json::Value::object();
    obj["http_port"] = 8080;
    obj["rtsp_port"] = 8854;
    obj["play_delay"] = std::max(48, static_cast<int>(std::llround((config.sample_rate * config.packet_time_ms) / 1000.0)) * 4);
    obj["tic_frame_size_at_1fs"] = std::max(12, static_cast<int>(std::llround((48000 * config.packet_time_ms) / 1000.0)));
    obj["sample_rate"] = config.sample_rate;
    obj["rtp_mcast_base"] = mcast_base;
    obj["rtp_port"] = rtp_port;
    obj["ptp_domain"] = config.ptp_domain;
    obj["sap_mcast_addr"] = AES67_SAP_MULTICAST_ADDR;
    obj["interface_name"] = safe_iface;
    obj["mdns_enabled"] = true;
    obj["node_id"] = safe_name;
    obj["custom_node_id"] = safe_name;
    return obj.dump(true);
}

std::string generate_aes67_ptp_commands(const VirtualSoundcardConfig& config) {
    std::string safe_iface = sanitize_linux_iface(config.interface_name);
    std::ostringstream oss;
    oss << "# /etc/linuxptp/aes67.cfg\n"
        << "[global]\n"
        << "domainNumber        " << config.ptp_domain << "\n"
        << "priority1           128\n"
        << "priority2           128\n"
        << "network_transport   UDPv4\n"
        << "time_stamping       software\n"
        << "dscp_event          46\n"
        << "dscp_general        34\n\n"
        << "sudo ptp4l -i " << safe_iface << " -f /etc/linuxptp/aes67.cfg -m\n";
    return oss.str();
}

std::string generate_wineasio_setup_script(const VirtualSoundcardConfig& config) {
    const auto& asio = config.asio;
    std::string safe_driver = is_valid_asio_driver_name(asio.driver_name) ? trim(asio.driver_name) : "DanteVSC-ASIO";
    std::string safe_node = wire::is_valid_dante_label(config.device_name) ? trim(config.device_name) : "Linux-AES67-VSC";
    std::ostringstream oss;
    oss << "#!/usr/bin/env bash\n"
        << "# Setup WineASIO + PipeWire-JACK per \"" << safe_node << "\" (" << safe_driver << ")\n"
        << "set -euo pipefail\n"
        << "pw-metadata -n settings 0 clock.force-rate " << config.sample_rate << "\n"
        << "pw-metadata -n settings 0 clock.force-quantum " << asio.buffer_size_samples << "\n"
        << "export WINEASIO_NUMBER_INPUTS=" << asio.input_channels << "\n"
        << "export WINEASIO_NUMBER_OUTPUTS=" << asio.output_channels << "\n"
        << "export WINEASIO_PREFERRED_BUFFERSIZE=" << asio.buffer_size_samples << "\n"
        << "export PIPEWIRE_LATENCY=\"" << asio.buffer_size_samples << "/" << config.sample_rate << "\"\n";
    return oss.str();
}

std::string generate_flexasio_toml_config(const VirtualSoundcardConfig& config) {
    const auto& asio = config.asio;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6)
        << "backend = \"Windows WASAPI\"\n"
        << "bufferSizeSamples = " << asio.buffer_size_samples << "\n\n"
        << "[input]\n"
        << "channels = " << asio.input_channels << "\n"
        << "suggestedLatencySeconds = " << (static_cast<double>(asio.buffer_size_samples) / config.sample_rate) << "\n"
        << "wasapiExclusiveMode = true\n"
        << "wasapiAutoConvert = false\n\n"
        << "[output]\n"
        << "channels = " << asio.output_channels << "\n"
        << "suggestedLatencySeconds = " << (static_cast<double>(asio.buffer_size_samples) / config.sample_rate) << "\n"
        << "wasapiExclusiveMode = true\n"
        << "wasapiAutoConvert = false\n";
    return oss.str();
}

std::string generate_asio_bridge_profile_json(const VirtualSoundcardConfig& config) {
    const auto& asio = config.asio;
    auto lat = calculate_asio_latency(config.sample_rate, asio.buffer_size_samples, config.packet_time_ms);
    json::Value root = json::Value::object();
    root["schemaVersion"] = 1;
    json::Value drv = json::Value::object();
    drv["name"] = is_valid_asio_driver_name(asio.driver_name) ? trim(asio.driver_name) : "DanteVSC-ASIO";
    drv["enabled"] = asio.enabled;
    drv["bridgeMode"] = asio.bridge_mode;
    drv["sampleRateHz"] = config.sample_rate;
    drv["bufferSizeSamples"] = asio.buffer_size_samples;
    drv["sampleFormat"] = asio.sample_format;
    drv["clockSource"] = asio.clock_source;
    drv["inputChannels"] = asio.input_channels;
    drv["outputChannels"] = asio.output_channels;
    json::Value est = json::Value::object();
    est["oneWayBufferMs"] = lat.one_way_buffer_ms;
    est["roundTripBufferMs"] = lat.round_trip_buffer_ms;
    est["aes67NetworkMs"] = lat.aes67_network_ms;
    est["totalRoundTripMs"] = lat.total_round_trip_ms;
    drv["latencyEstimateMs"] = est;
    root["asioDriver"] = drv;
    return root.dump(true);
}

} // namespace dante::aes67
