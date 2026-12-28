#include "dante/wire.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace dante::wire {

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

void write_u16_be(std::vector<uint8_t>& buf, size_t off, uint16_t val) {
    buf[off] = static_cast<uint8_t>((val >> 8) & 0xff);
    buf[off + 1] = static_cast<uint8_t>(val & 0xff);
}

void write_u32_be(std::vector<uint8_t>& buf, size_t off, uint32_t val) {
    buf[off] = static_cast<uint8_t>((val >> 24) & 0xff);
    buf[off + 1] = static_cast<uint8_t>((val >> 16) & 0xff);
    buf[off + 2] = static_cast<uint8_t>((val >> 8) & 0xff);
    buf[off + 3] = static_cast<uint8_t>(val & 0xff);
}

void write_i32_be(std::vector<uint8_t>& buf, size_t off, int32_t val) {
    write_u32_be(buf, off, static_cast<uint32_t>(val));
}

uint16_t read_u16_be(const uint8_t* data, size_t off) {
    return static_cast<uint16_t>((static_cast<uint16_t>(data[off]) << 8) | data[off + 1]);
}

uint32_t read_u32_be(const uint8_t* data, size_t off) {
    return (static_cast<uint32_t>(data[off]) << 24) |
           (static_cast<uint32_t>(data[off + 1]) << 16) |
           (static_cast<uint32_t>(data[off + 2]) << 8) |
           static_cast<uint32_t>(data[off + 3]);
}

int32_t read_i32_be(const uint8_t* data, size_t off) {
    return static_cast<int32_t>(read_u32_be(data, off));
}

bool parse_ipv4_octets(const std::string& ip, std::array<int, 4>& octets) {
    std::string t = trim(ip);
    size_t start = 0;
    for (int i = 0; i < 4; ++i) {
        size_t dot = (i < 3) ? t.find('.', start) : std::string::npos;
        if (i < 3 && dot == std::string::npos) return false;
        std::string part = (i < 3) ? t.substr(start, dot - start) : t.substr(start);
        if (part.empty() || part.size() > 3) return false;
        int val = 0;
        for (unsigned char c : part) {
            if (!std::isdigit(c)) return false;
            val = val * 10 + (c - '0');
        }
        if (val < 0 || val > 255) return false;
        octets[i] = val;
        start = dot + 1;
    }
    return true;
}

std::vector<uint8_t> build_arc_frame(uint16_t opcode, uint16_t seq, const std::vector<uint8_t>& payload = {}) {
    uint16_t total = static_cast<uint16_t>(8 + payload.size());
    std::vector<uint8_t> buf(total, 0);
    buf[0] = 0x27;
    buf[1] = 0xff;
    write_u16_be(buf, 2, total);
    write_u16_be(buf, 4, seq);
    write_u16_be(buf, 6, opcode);
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(), buf.begin() + 8);
    }
    return buf;
}

uint8_t encode_speed_code(int speed) {
    if (speed == 10000) return 3;
    if (speed == 1000) return 2;
    if (speed == 100) return 1;
    return 0;
}

int decode_speed_code(uint8_t code) {
    if (code == 3) return 10000;
    if (code == 2) return 1000;
    if (code == 1) return 100;
    return 0;
}

std::pair<std::string, size_t> read_dns_name(const std::vector<uint8_t>& bytes, size_t start_offset) {
    std::vector<std::string> labels;
    size_t offset = start_offset;
    size_t next_offset = start_offset;
    bool jumped = false;
    int guard = 0;

    while (offset < bytes.size() && guard++ < 64) {
        uint8_t len = bytes[offset];
        if (len == 0) {
            if (!jumped) next_offset = offset + 1;
            break;
        }
        if ((len & 0xc0) == 0xc0) {
            if (offset + 1 >= bytes.size()) break;
            size_t ptr = (static_cast<size_t>(len & 0x3f) << 8) | bytes[offset + 1];
            if (!jumped) next_offset = offset + 2;
            offset = ptr;
            jumped = true;
            continue;
        }
        size_t end = offset + 1 + len;
        if (end > bytes.size()) break;
        labels.emplace_back(reinterpret_cast<const char*>(bytes.data() + offset + 1), len);
        offset = end;
        if (!jumped) next_offset = offset;
    }

    std::string joined;
    for (size_t i = 0; i < labels.size(); ++i) {
        if (i > 0) joined.push_back('.');
        joined += labels[i];
    }
    return {joined, next_offset};
}

std::string unescape_avahi_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 3 < raw.size() &&
            std::isdigit(static_cast<unsigned char>(raw[i + 1])) &&
            std::isdigit(static_cast<unsigned char>(raw[i + 2])) &&
            std::isdigit(static_cast<unsigned char>(raw[i + 3]))) {
            int code = (raw[i + 1] - '0') * 100 + (raw[i + 2] - '0') * 10 + (raw[i + 3] - '0');
            if (code >= 32 && code <= 126) out.push_back(static_cast<char>(code));
            i += 3;
        } else {
            out.push_back(raw[i]);
        }
    }
    return trim(out);
}

std::map<std::string, std::string> parse_txt_record(const std::string& txt_raw) {
    std::map<std::string, std::string> out;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < txt_raw.size()) {
        while (i < txt_raw.size() && std::isspace(static_cast<unsigned char>(txt_raw[i]))) ++i;
        if (i >= txt_raw.size()) break;
        if (txt_raw[i] == '"') {
            size_t end = txt_raw.find('"', i + 1);
            if (end == std::string::npos) break;
            parts.push_back(txt_raw.substr(i + 1, end - i - 1));
            i = end + 1;
        } else {
            size_t end = i;
            while (end < txt_raw.size() && !std::isspace(static_cast<unsigned char>(txt_raw[end]))) ++end;
            parts.push_back(txt_raw.substr(i, end - i));
            i = end;
        }
    }
    for (const auto& p : parts) {
        size_t eq = p.find('=');
        if (eq != std::string::npos && eq > 0) {
            std::string k = trim(p.substr(0, eq));
            std::string v = trim(p.substr(eq + 1));
            if (!k.empty()) out[k] = v;
        }
    }
    return out;
}

} // namespace

bool is_strict_ipv4(const std::string& value) {
    std::array<int, 4> octets {};
    return parse_ipv4_octets(value, octets);
}

bool is_allowed_dante_target_ip(const std::string& value) {
    std::array<int, 4> o {};
    if (!parse_ipv4_octets(value, o)) return false;
    int a = o[0], b = o[1], c = o[2], d = o[3];
    if (a == 0 || a >= 224) return false;
    if (a == 169 && b == 254 && c == 169 && d == 254) return false;
    bool is_p10 = (a == 10);
    bool is_p172 = (a == 172 && b >= 16 && b <= 31);
    bool is_p192 = (a == 192 && b == 168);
    bool is_ll = (a == 169 && b == 254);
    bool is_lo = (a == 127 && b == 0 && c == 0 && d == 1);
    return is_p10 || is_p172 || is_p192 || is_ll || is_lo;
}

bool is_valid_dante_label(const std::string& value) {
    std::string t = trim(value);
    if (t.empty() || t.size() > 31) return false;
    for (unsigned char c : t) {
        if (c == '@' || c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool is_allowed_multicast_ipv4(const std::string& value) {
    std::array<int, 4> o {};
    if (!parse_ipv4_octets(value, o)) return false;
    return o[0] == 239;
}

bool is_allowed_aes67_prefix(const std::string& value) {
    std::string t = trim(value);
    if (t.rfind("239.", 0) != 0) return false;
    std::string second = t.substr(4);
    if (second.empty() || second.size() > 3) return false;
    int val = 0;
    for (unsigned char c : second) {
        if (!std::isdigit(c)) return false;
        val = val * 10 + (c - '0');
    }
    return val >= 0 && val <= 255;
}

bool is_valid_pin(const std::string& value) {
    if (value.size() != 4) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool is_allowed_sample_rate(int rate) {
    return std::find(ALLOWED_SAMPLE_RATES.begin(), ALLOWED_SAMPLE_RATES.end(), rate) != ALLOWED_SAMPLE_RATES.end();
}

bool is_allowed_latency_ms(double lat) {
    for (double v : ALLOWED_LATENCIES_MS) {
        if (std::fabs(v - lat) < 1e-6) return true;
    }
    return false;
}

bool is_allowed_encoding(const std::string& enc) {
    return enc == "PCM16" || enc == "PCM24" || enc == "PCM32";
}

std::string format_wire_hex_dump(const uint8_t* data, size_t len, size_t max_bytes) {
    size_t limit = std::min(len, max_bytes);
    std::ostringstream oss;
    for (size_t i = 0; i < limit; i += 16) {
        if (i > 0) oss << '\n';
        char off_buf[24];
        std::snprintf(off_buf, sizeof(off_buf), "%04zx  ", i);
        oss << off_buf;
        size_t chunk = std::min<size_t>(16, limit - i);
        for (size_t j = 0; j < 16; ++j) {
            if (j < chunk) {
                char hb[4];
                std::snprintf(hb, sizeof(hb), "%02x", data[i + j]);
                oss << hb;
            } else {
                oss << "  ";
            }
            if (j < 15) oss << ' ';
            if (j == 7) oss << ' ';
        }
        oss << "  |";
        for (size_t j = 0; j < chunk; ++j) {
            unsigned char b = data[i + j];
            oss << (b >= 32 && b <= 126 ? static_cast<char>(b) : '.');
        }
        oss << '|';
    }
    return oss.str();
}

std::string format_wire_hex_dump(const std::vector<uint8_t>& bytes, size_t max_bytes) {
    return format_wire_hex_dump(bytes.data(), bytes.size(), max_bytes);
}

std::string read_null_terminated(const uint8_t* data, size_t len, size_t offset) {
    if (offset >= len) return "";
    size_t end = offset;
    while (end < len && data[end] != 0) ++end;
    std::string raw;
    raw.reserve(end - offset);
    for (size_t i = offset; i < end; ++i) {
        unsigned char b = data[i];
        if (b >= 0x20 && b != 0x7f) raw.push_back(static_cast<char>(b));
    }
    return trim(raw);
}

std::vector<uint8_t> encode_arc_get_channel_count(uint16_t seq) {
    return build_arc_frame(arc_opcode::GET_CHANNEL_COUNT, seq, {0x00, 0x00});
}

std::vector<uint8_t> encode_arc_get_device_name(uint16_t seq) {
    return build_arc_frame(arc_opcode::GET_DEVICE_NAME, seq, {0x00, 0x00});
}

std::vector<uint8_t> encode_arc_set_device_name(uint16_t seq, const std::string& new_name) {
    std::vector<uint8_t> p(new_name.size() + 3, 0);
    std::copy(new_name.begin(), new_name.end(), p.begin() + 2);
    return build_arc_frame(arc_opcode::SET_DEVICE_NAME, seq, p);
}

std::vector<uint8_t> encode_arc_set_sample_rate(uint16_t seq, int sample_rate) {
    std::vector<uint8_t> p(8, 0);
    write_u16_be(p, 2, 0x0001);
    write_u32_be(p, 4, static_cast<uint32_t>(sample_rate));
    return build_arc_frame(arc_opcode::SET_SAMPLE_RATE, seq, p);
}

std::vector<uint8_t> encode_arc_get_tx_channels(uint16_t seq, uint16_t start_channel) {
    std::vector<uint8_t> p(6, 0);
    write_u16_be(p, 2, 0x0001);
    write_u16_be(p, 4, std::max<uint16_t>(1, start_channel));
    return build_arc_frame(arc_opcode::GET_TX_CHANNELS, seq, p);
}

std::vector<uint8_t> encode_arc_set_tx_channel_name(uint16_t seq, uint16_t channel_id, const std::string& new_label) {
    std::vector<uint8_t> p(4 + new_label.size() + 1, 0);
    write_u16_be(p, 0, 0x0001);
    write_u16_be(p, 2, channel_id);
    std::copy(new_label.begin(), new_label.end(), p.begin() + 4);
    return build_arc_frame(arc_opcode::SET_TX_CHANNEL_NAME, seq, p);
}

std::vector<uint8_t> encode_arc_get_rx_channels(uint16_t seq, uint16_t start_channel) {
    std::vector<uint8_t> p(6, 0);
    write_u16_be(p, 2, 0x0001);
    write_u16_be(p, 4, std::max<uint16_t>(1, start_channel));
    return build_arc_frame(arc_opcode::GET_RX_CHANNELS, seq, p);
}

std::vector<uint8_t> encode_arc_set_rx_channel_name(uint16_t seq, uint16_t channel_id, const std::string& new_label) {
    std::vector<uint8_t> p(4 + new_label.size() + 1, 0);
    write_u16_be(p, 0, 0x0001);
    write_u16_be(p, 2, channel_id);
    std::copy(new_label.begin(), new_label.end(), p.begin() + 4);
    return build_arc_frame(arc_opcode::SET_RX_CHANNEL_NAME, seq, p);
}

std::vector<uint8_t> encode_arc_add_subscription(uint16_t seq, uint16_t rx_channel_id, const std::string& tx_channel_label, const std::string& tx_device_name) {
    uint16_t ch_off = 16;
    uint16_t dev_off = static_cast<uint16_t>(ch_off + tx_channel_label.size() + 1);
    std::vector<uint8_t> p(8 + tx_channel_label.size() + 1 + tx_device_name.size() + 1, 0);
    write_u16_be(p, 0, 0x0001);
    write_u16_be(p, 2, rx_channel_id);
    write_u16_be(p, 4, ch_off);
    write_u16_be(p, 6, dev_off);
    std::copy(tx_channel_label.begin(), tx_channel_label.end(), p.begin() + 8);
    std::copy(tx_device_name.begin(), tx_device_name.end(), p.begin() + 8 + tx_channel_label.size() + 1);
    return build_arc_frame(arc_opcode::ADD_SUBSCRIPTION, seq, p);
}

std::vector<uint8_t> encode_arc_clear_subscription(uint16_t seq, uint16_t rx_channel_id) {
    std::vector<uint8_t> p(4, 0);
    write_u16_be(p, 0, 0x0001);
    write_u16_be(p, 2, rx_channel_id);
    return build_arc_frame(arc_opcode::CLEAR_SUBSCRIPTION, seq, p);
}

std::vector<uint8_t> encode_arc_set_encoding(uint16_t seq, const std::string& encoding) {
    uint32_t bits = encoding == "PCM16" ? 16 : (encoding == "PCM32" ? 32 : 24);
    std::vector<uint8_t> p(8, 0);
    write_u16_be(p, 2, 0x0001);
    write_u32_be(p, 4, bits);
    return build_arc_frame(arc_opcode::SET_ENCODING, seq, p);
}

std::vector<uint8_t> encode_arc_set_latency(uint16_t seq, double latency_ms) {
    uint32_t us = static_cast<uint32_t>(std::llround(latency_ms * 1000.0));
    std::vector<uint8_t> p(8, 0);
    write_u16_be(p, 2, 0x0001);
    write_u32_be(p, 4, us);
    return build_arc_frame(arc_opcode::SET_LATENCY, seq, p);
}

std::vector<uint8_t> encode_arc_set_clock_config(uint16_t seq, bool preferred_leader, bool sync_to_external, int domain, int priority1) {
    std::vector<uint8_t> p(6, 0);
    p[2] = static_cast<uint8_t>((preferred_leader ? 0x01 : 0x00) | (sync_to_external ? 0x02 : 0x00));
    p[3] = static_cast<uint8_t>(domain & 0x7f);
    p[4] = static_cast<uint8_t>(priority1 & 0xff);
    return build_arc_frame(arc_opcode::SET_CLOCK_CONFIG, seq, p);
}

std::vector<uint8_t> encode_arc_set_aes67_config(uint16_t seq, bool enabled, const std::string& prefix) {
    int second = 69;
    size_t dot = prefix.find('.');
    if (dot != std::string::npos) {
        second = std::clamp(std::atoi(prefix.substr(dot + 1).c_str()), 0, 255);
    }
    std::vector<uint8_t> p(6, 0);
    p[2] = enabled ? 0x01 : 0x00;
    p[3] = 239;
    p[4] = static_cast<uint8_t>(second);
    return build_arc_frame(arc_opcode::SET_AES67_CONFIG, seq, p);
}

std::vector<uint8_t> encode_arc_add_multicast_flow(uint16_t seq, const std::string& address, uint16_t port, const std::vector<int>& channel_ids, bool is_aes67) {
    size_t count = std::min<size_t>(8, channel_ids.size());
    std::vector<uint8_t> p(10 + count * 2, 0);
    std::array<int, 4> o {};
    parse_ipv4_octets(address, o);
    p[2] = static_cast<uint8_t>(o[0]);
    p[3] = static_cast<uint8_t>(o[1]);
    p[4] = static_cast<uint8_t>(o[2]);
    p[5] = static_cast<uint8_t>(o[3]);
    write_u16_be(p, 6, port);
    p[8] = is_aes67 ? 0x01 : 0x00;
    p[9] = static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; ++i) {
        write_u16_be(p, 10 + i * 2, static_cast<uint16_t>(channel_ids[i]));
    }
    return build_arc_frame(arc_opcode::ADD_MULTICAST_FLOW, seq, p);
}

std::vector<uint8_t> encode_arc_delete_multicast_flow(uint16_t seq, const std::string& address) {
    std::vector<uint8_t> p(6, 0);
    std::array<int, 4> o {};
    parse_ipv4_octets(address, o);
    p[2] = static_cast<uint8_t>(o[0]);
    p[3] = static_cast<uint8_t>(o[1]);
    p[4] = static_cast<uint8_t>(o[2]);
    p[5] = static_cast<uint8_t>(o[3]);
    return build_arc_frame(arc_opcode::DELETE_MULTICAST_FLOW, seq, p);
}

std::vector<uint8_t> encode_arc_set_network_config(uint16_t seq, const std::string& iface, bool dhcp, const std::string& ip, const std::string& netmask, const std::string& gateway) {
    std::vector<uint8_t> p(16, 0);
    p[2] = iface == "secondary" ? 0x01 : 0x00;
    p[3] = dhcp ? 0x01 : 0x00;
    if (!dhcp) {
        std::array<int, 4> ipb {}, maskb {}, gwb {};
        parse_ipv4_octets(ip, ipb);
        parse_ipv4_octets(netmask, maskb);
        if (!gateway.empty()) parse_ipv4_octets(gateway, gwb);
        for (int i = 0; i < 4; ++i) {
            p[4 + i] = static_cast<uint8_t>(ipb[i]);
            p[8 + i] = static_cast<uint8_t>(maskb[i]);
            p[12 + i] = static_cast<uint8_t>(gwb[i]);
        }
    }
    return build_arc_frame(arc_opcode::SET_NETWORK_CONFIG, seq, p);
}

std::vector<uint8_t> encode_arc_set_switch_mode(uint16_t seq, const std::string& mode) {
    std::vector<uint8_t> p(4, 0);
    p[2] = mode == "Redundant" ? 0x01 : 0x00;
    return build_arc_frame(arc_opcode::SET_SWITCH_MODE, seq, p);
}

std::vector<uint8_t> encode_arc_set_identify(uint16_t seq, bool enabled) {
    std::vector<uint8_t> p(4, 0);
    p[2] = enabled ? 0x01 : 0x00;
    return build_arc_frame(arc_opcode::SET_IDENTIFY, seq, p);
}

std::vector<uint8_t> encode_arc_set_device_lock(uint16_t seq, bool locked, const std::string& pin) {
    std::vector<uint8_t> p(8, 0);
    p[2] = locked ? 0x01 : 0x00;
    std::string padded = pin.substr(0, 4);
    while (padded.size() < 4) padded.push_back('0');
    std::copy(padded.begin(), padded.end(), p.begin() + 4);
    return build_arc_frame(arc_opcode::SET_DEVICE_LOCK, seq, p);
}

std::vector<uint8_t> make_arc_reply(uint16_t seq, uint16_t opcode, uint16_t status, const std::vector<uint8_t>& payload) {
    uint16_t len = static_cast<uint16_t>(10 + payload.size());
    std::vector<uint8_t> buf(len, 0);
    buf[0] = 0x27;
    buf[1] = 0xff;
    write_u16_be(buf, 2, len);
    write_u16_be(buf, 4, seq);
    write_u16_be(buf, 6, opcode);
    write_u16_be(buf, 8, status);
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(), buf.begin() + 10);
    }
    return buf;
}

ArcHeader decode_arc_header(const uint8_t* data, size_t len) {
    ArcHeader h;
    if (len < 10) {
        h.length = static_cast<uint16_t>(len);
        return h;
    }
    h.valid = (data[0] == 0x27 && data[1] == 0xff);
    h.length = read_u16_be(data, 2);
    h.sequence_id = read_u16_be(data, 4);
    h.opcode = read_u16_be(data, 6);
    h.status_code = read_u16_be(data, 8);
    return h;
}

ArcHeader decode_arc_header(const std::vector<uint8_t>& bytes) {
    return decode_arc_header(bytes.data(), bytes.size());
}

std::optional<std::string> decode_arc_device_name_reply(const std::vector<uint8_t>& bytes) {
    if (bytes.size() <= 10 || bytes[0] != 0x27 || bytes[1] != 0xff) return std::nullopt;
    std::string text = read_null_terminated(bytes.data(), bytes.size(), 10);
    if (text.empty()) return std::nullopt;
    return text;
}

std::optional<std::pair<int, int>> decode_arc_channel_count_reply(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 14 || bytes[0] != 0x27 || bytes[1] != 0xff) return std::nullopt;
    uint16_t status = read_u16_be(bytes.data(), 8);
    if (status != 0x0000 && status != 0x0001) return std::nullopt;
    int tx_count = std::clamp<int>(read_u16_be(bytes.data(), 10), 0, 256);
    int rx_count = std::clamp<int>(read_u16_be(bytes.data(), 12), 0, 256);
    return std::make_pair(tx_count, rx_count);
}

std::vector<DecodedChannelEntry> decode_arc_tx_channels_reply(const std::vector<uint8_t>& bytes) {
    std::vector<DecodedChannelEntry> out;
    if (bytes.size() < 12 || bytes[0] != 0x27 || bytes[1] != 0xff) return out;
    uint16_t count = std::min<uint16_t>(64, read_u16_be(bytes.data(), 10));
    for (uint16_t i = 0; i < count; ++i) {
        size_t off = 12 + i * 4;
        if (off + 4 > bytes.size()) break;
        uint16_t id = read_u16_be(bytes.data(), off);
        uint16_t lbl_off = read_u16_be(bytes.data(), off + 2);
        if (id == 0 || id > 512) continue;
        std::string label = (lbl_off > 0 && lbl_off < bytes.size())
            ? read_null_terminated(bytes.data(), bytes.size(), lbl_off)
            : "";
        if (label.empty()) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02u", id);
            label = buf;
        }
        out.push_back({id, std::move(label)});
    }
    return out;
}

std::vector<DecodedRxChannelEntry> decode_arc_rx_channels_reply(const std::vector<uint8_t>& bytes) {
    std::vector<DecodedRxChannelEntry> out;
    if (bytes.size() < 12 || bytes[0] != 0x27 || bytes[1] != 0xff) return out;
    uint16_t count = std::min<uint16_t>(64, read_u16_be(bytes.data(), 10));
    for (uint16_t i = 0; i < count; ++i) {
        size_t off = 12 + i * 8;
        if (off + 8 > bytes.size()) break;
        uint16_t id = read_u16_be(bytes.data(), off);
        uint16_t lbl_off = read_u16_be(bytes.data(), off + 2);
        uint16_t tx_ch_off = read_u16_be(bytes.data(), off + 4);
        uint16_t tx_dev_off = read_u16_be(bytes.data(), off + 6);
        if (id == 0 || id > 512) continue;
        std::string label = (lbl_off > 0 && lbl_off < bytes.size())
            ? read_null_terminated(bytes.data(), bytes.size(), lbl_off)
            : "";
        if (label.empty()) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%02u", id);
            label = buf;
        }
        DecodedRxChannelEntry entry;
        entry.id = id;
        entry.label = std::move(label);
        if (tx_ch_off > 0 && tx_ch_off < bytes.size()) {
            std::string c = read_null_terminated(bytes.data(), bytes.size(), tx_ch_off);
            if (!c.empty()) entry.tx_channel_label = std::move(c);
        }
        if (tx_dev_off > 0 && tx_dev_off < bytes.size()) {
            std::string d = read_null_terminated(bytes.data(), bytes.size(), tx_dev_off);
            if (!d.empty()) entry.tx_device_name = std::move(d);
        }
        out.push_back(std::move(entry));
    }
    return out;
}

std::vector<uint8_t> encode_conmon_telemetry_request(uint16_t seq) {
    std::vector<uint8_t> buf(8, 0);
    write_u16_be(buf, 0, CONMON_HEADER);
    write_u16_be(buf, 2, 8);
    write_u16_be(buf, 4, seq);
    write_u16_be(buf, 6, CONMON_TELEMETRY_OPCODE);
    return buf;
}

std::vector<uint8_t> encode_conmon_telemetry_reply(uint16_t seq, const ConMonTelemetryData& data) {
    size_t tx_count = std::min<size_t>(64, data.tx_levels_db.size());
    size_t rx_count = std::min<size_t>(64, data.rx_levels_db.size());
    size_t total = 68 + tx_count + rx_count;
    std::vector<uint8_t> buf(total, 0);
    write_u16_be(buf, 0, CONMON_HEADER);
    write_u16_be(buf, 2, static_cast<uint16_t>(total));
    write_u16_be(buf, 4, seq);
    write_u16_be(buf, 6, CONMON_TELEMETRY_OPCODE);
    write_u16_be(buf, 8, 0x0000);
    write_u16_be(buf, 10, static_cast<uint16_t>(std::max(0L, std::lround(data.temperature_c * 10.0))));
    write_u32_be(buf, 12, static_cast<uint32_t>(std::max(0L, std::lround(data.uptime_hours * 10.0))));
    write_i32_be(buf, 16, static_cast<int32_t>(std::lround(data.offset_us * 1000.0)));
    write_u32_be(buf, 20, static_cast<uint32_t>(std::max(0L, std::lround(data.jitter_us * 1000.0))));
    write_i32_be(buf, 24, static_cast<int32_t>(std::lround(data.frequency_offset_ppm * 1000.0)));
    buf[28] = static_cast<uint8_t>((data.primary_link_up ? 0x01 : 0x00) | (data.secondary_link_up ? 0x02 : 0x00));
    buf[29] = encode_speed_code(data.primary_speed_mbps);
    buf[30] = encode_speed_code(data.secondary_speed_mbps);
    write_u32_be(buf, 32, data.rx_errors);
    write_u32_be(buf, 36, data.tx_errors);
    write_u32_be(buf, 40, data.crc_errors);
    write_u32_be(buf, 44, data.dropped_packets);
    for (size_t i = 0; i < 6; ++i) {
        write_u16_be(buf, 54 + i * 2, static_cast<uint16_t>(std::clamp(data.latency_histogram[i], 0, 100)));
    }
    buf[66] = static_cast<uint8_t>(tx_count);
    buf[67] = static_cast<uint8_t>(rx_count);
    for (size_t i = 0; i < tx_count; ++i) {
        int8_t db = static_cast<int8_t>(std::clamp(data.tx_levels_db[i], -96, 0));
        buf[68 + i] = static_cast<uint8_t>(db);
    }
    for (size_t i = 0; i < rx_count; ++i) {
        int8_t db = static_cast<int8_t>(std::clamp(data.rx_levels_db[i], -96, 0));
        buf[68 + tx_count + i] = static_cast<uint8_t>(db);
    }
    return buf;
}

std::optional<ConMonTelemetryData> decode_conmon_telemetry_reply(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 68) return std::nullopt;
    if (read_u16_be(bytes.data(), 0) != CONMON_HEADER) return std::nullopt;
    if (read_u16_be(bytes.data(), 6) != CONMON_TELEMETRY_OPCODE) return std::nullopt;
    if (read_u16_be(bytes.data(), 8) != 0x0000) return std::nullopt;

    size_t tx_count = std::min<size_t>(64, bytes[66]);
    size_t rx_count = std::min<size_t>(64, bytes[67]);
    if (68 + tx_count + rx_count > bytes.size()) return std::nullopt;

    ConMonTelemetryData d;
    d.temperature_c = read_u16_be(bytes.data(), 10) / 10.0;
    d.uptime_hours = read_u32_be(bytes.data(), 12) / 10.0;
    d.offset_us = read_i32_be(bytes.data(), 16) / 1000.0;
    d.jitter_us = read_u32_be(bytes.data(), 20) / 1000.0;
    d.frequency_offset_ppm = read_i32_be(bytes.data(), 24) / 1000.0;
    d.primary_link_up = (bytes[28] & 0x01) != 0;
    d.secondary_link_up = (bytes[28] & 0x02) != 0;
    d.primary_speed_mbps = decode_speed_code(bytes[29]);
    d.secondary_speed_mbps = decode_speed_code(bytes[30]);
    d.rx_errors = read_u32_be(bytes.data(), 32);
    d.tx_errors = read_u32_be(bytes.data(), 36);
    d.crc_errors = read_u32_be(bytes.data(), 40);
    d.dropped_packets = read_u32_be(bytes.data(), 44);
    for (size_t i = 0; i < 6; ++i) {
        d.latency_histogram[i] = read_u16_be(bytes.data(), 54 + i * 2);
    }
    d.tx_levels_db.reserve(tx_count);
    for (size_t i = 0; i < tx_count; ++i) {
        d.tx_levels_db.push_back(static_cast<int8_t>(bytes[68 + i]));
    }
    d.rx_levels_db.reserve(rx_count);
    for (size_t i = 0; i < rx_count; ++i) {
        d.rx_levels_db.push_back(static_cast<int8_t>(bytes[68 + tx_count + i]));
    }
    return d;
}

std::vector<uint8_t> build_mdns_ptr_query_bytes(const std::string& service_name) {
    std::vector<std::string> labels;
    size_t start = 0;
    while (start <= service_name.size()) {
        size_t dot = service_name.find('.', start);
        std::string part = service_name.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!part.empty()) labels.push_back(part);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    std::vector<uint8_t> buf(12, 0);
    write_u16_be(buf, 4, 1); // QDCOUNT = 1
    for (const auto& l : labels) {
        buf.push_back(static_cast<uint8_t>(l.size()));
        buf.insert(buf.end(), l.begin(), l.end());
    }
    buf.push_back(0x00);
    buf.push_back(0x00);
    buf.push_back(0x0c); // QTYPE = PTR
    buf.push_back(0x00);
    buf.push_back(0x01); // QCLASS = IN
    return buf;
}

std::vector<DiscoveredMdnsService> parse_avahi_browse_output(const std::string& stdout_text) {
    std::vector<DiscoveredMdnsService> services;
    std::map<std::string, bool> seen;
    std::istringstream iss(stdout_text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] != '=') continue;
        std::vector<std::string> cols;
        size_t start = 0;
        while (start <= line.size()) {
            size_t pos = line.find(';', start);
            cols.push_back(line.substr(start, pos == std::string::npos ? std::string::npos : pos - start));
            if (pos == std::string::npos) break;
            start = pos + 1;
        }
        if (cols.size() < 9) continue;
        if (cols[2] != "IPv4" || !is_strict_ipv4(cols[7])) continue;
        std::string inst = unescape_avahi_text(cols[3]);
        std::string key = cols[7] + ":" + inst;
        if (seen.count(key)) continue;
        seen[key] = true;

        DiscoveredMdnsService svc;
        svc.interface_name = cols[1];
        svc.instance_name = inst;
        svc.service = cols[4];
        svc.host = cols[6];
        if (!svc.host.empty() && svc.host.back() == '.') svc.host.pop_back();
        svc.ip = cols[7];
        int p = std::atoi(cols[8].c_str());
        svc.port = (p > 0 && p <= 65535) ? p : 4440;
        std::string txt_all;
        for (size_t i = 9; i < cols.size(); ++i) {
            if (i > 9) txt_all.push_back(';');
            txt_all += cols[i];
        }
        svc.txt = parse_txt_record(txt_all);
        services.push_back(std::move(svc));
    }
    return services;
}

std::vector<DiscoveredMdnsService> parse_mdns_response_bytes(const std::vector<uint8_t>& bytes) {
    std::vector<DiscoveredMdnsService> results;
    if (bytes.size() < 12) return results;
    uint16_t qd_count = read_u16_be(bytes.data(), 4);
    uint16_t an_count = read_u16_be(bytes.data(), 6);
    uint16_t ns_count = read_u16_be(bytes.data(), 8);
    uint16_t ar_count = read_u16_be(bytes.data(), 10);
    int total_rr = std::min<int>(64, an_count + ns_count + ar_count);

    size_t offset = 12;
    for (int i = 0; i < std::min<int>(16, qd_count); ++i) {
        auto [_, next] = read_dns_name(bytes, offset);
        offset = next + 4;
        if (offset > bytes.size()) return results;
    }

    std::map<std::string, std::string> ptr_map;
    std::map<std::string, std::pair<std::string, int>> srv_map;
    std::map<std::string, std::map<std::string, std::string>> txt_map;
    std::map<std::string, std::string> a_map;

    for (int i = 0; i < total_rr; ++i) {
        if (offset >= bytes.size()) break;
        auto [rr_name, next] = read_dns_name(bytes, offset);
        offset = next;
        if (offset + 10 > bytes.size()) break;
        uint16_t type = read_u16_be(bytes.data(), offset);
        uint16_t rd_len = read_u16_be(bytes.data(), offset + 8);
        offset += 10;
        if (offset + rd_len > bytes.size()) break;
        size_t rdata_start = offset;
        size_t rdata_end = offset + rd_len;
        std::string name_key = to_lower(rr_name);

        if (type == 12) {
            auto [target, _] = read_dns_name(bytes, rdata_start);
            if (!target.empty()) ptr_map[target] = rr_name;
        } else if (type == 33 && rd_len >= 7) {
            int port = read_u16_be(bytes.data(), rdata_start + 4);
            auto [host, _] = read_dns_name(bytes, rdata_start + 6);
            srv_map[name_key] = {to_lower(host), port};
        } else if (type == 16) {
            std::map<std::string, std::string> txt;
            size_t t_off = rdata_start;
            while (t_off < rdata_end) {
                uint8_t sl = bytes[t_off++];
                if (t_off + sl > rdata_end) break;
                std::string kv(reinterpret_cast<const char*>(bytes.data() + t_off), sl);
                t_off += sl;
                size_t eq = kv.find('=');
                if (eq != std::string::npos && eq > 0) {
                    txt[trim(kv.substr(0, eq))] = trim(kv.substr(eq + 1));
                }
            }
            txt_map[name_key] = std::move(txt);
        } else if (type == 1 && rd_len == 4) {
            char ipbuf[32];
            std::snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u",
                bytes[rdata_start], bytes[rdata_start + 1], bytes[rdata_start + 2], bytes[rdata_start + 3]);
            if (is_strict_ipv4(ipbuf)) a_map[name_key] = ipbuf;
        }
        offset = rdata_end;
    }

    std::vector<std::string> inst_keys;
    for (const auto& [k, _] : ptr_map) inst_keys.push_back(k);
    for (const auto& [k, _] : srv_map) {
        bool exists = false;
        for (const auto& e : inst_keys) {
            if (to_lower(e) == k) {
                exists = true;
                break;
            }
        }
        if (!exists) inst_keys.push_back(k);
    }

    std::map<std::string, bool> seen;
    for (const auto& inst_raw : inst_keys) {
        std::string key = to_lower(inst_raw);
        auto srv_it = srv_map.find(key);
        auto txt_it = txt_map.find(key);
        std::string ip;
        std::string host;
        int port = 4440;
        if (srv_it != srv_map.end()) {
            host = srv_it->second.first;
            port = srv_it->second.second;
            auto ait = a_map.find(host);
            if (ait != a_map.end()) ip = ait->second;
        }
        auto pit = ptr_map.find(inst_raw);
        std::string service = (pit != ptr_map.end()) ? pit->second : "_netaudio-arc._udp.local";
        size_t dot_idx = inst_raw.find("._netaudio-");
        std::string inst_name = trim(dot_idx != std::string::npos ? inst_raw.substr(0, dot_idx) : inst_raw);
        if (inst_name.empty()) continue;
        std::string dedupe = (ip.empty() ? host : ip) + ":" + to_lower(inst_name);
        if (seen.count(dedupe)) continue;
        seen[dedupe] = true;

        DiscoveredMdnsService s;
        s.instance_name = std::move(inst_name);
        s.service = std::move(service);
        s.host = std::move(host);
        s.ip = std::move(ip);
        s.port = port;
        if (txt_it != txt_map.end()) s.txt = txt_it->second;
        results.push_back(std::move(s));
    }

    return results;
}

} // namespace dante::wire
