#include "dante/subnet_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

#include "dante/wire.hpp"

namespace dante::scanner {

namespace {

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

int status_rank(const std::string& status) {
    if (status == "online") return 0;
    if (status == "mdns_only") return 1;
    if (status == "nack") return 2;
    if (status == "timeout") return 3;
    return 4;
}

} // namespace

uint32_t ipv4_to_uint32(const std::string& ip) {
    std::string t = trim(ip);
    uint32_t parts[4] = {0, 0, 0, 0};
    size_t start = 0;
    for (int i = 0; i < 4; ++i) {
        size_t dot = (i < 3) ? t.find('.', start) : std::string::npos;
        std::string p = (i < 3 && dot != std::string::npos) ? t.substr(start, dot - start) : t.substr(start);
        parts[i] = static_cast<uint32_t>(std::atoi(p.c_str()) & 0xff);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

std::string uint32_to_ipv4(uint32_t value) {
    char buf[32];
    std::snprintf(
        buf,
        sizeof(buf),
        "%u.%u.%u.%u",
        (value >> 24) & 0xff,
        (value >> 16) & 0xff,
        (value >> 8) & 0xff,
        value & 0xff
    );
    return std::string(buf);
}

int netmask_to_prefix_length(const std::string& netmask) {
    if (!wire::is_strict_ipv4(netmask)) return 24;
    uint32_t mask = ipv4_to_uint32(netmask);
    int bits = 0;
    bool seen_zero = false;
    for (int i = 31; i >= 0; --i) {
        uint32_t bit = (mask >> i) & 1u;
        if (bit == 1) {
            if (seen_zero) return 24;
            ++bits;
        } else {
            seen_zero = true;
        }
    }
    return bits;
}

std::optional<std::string> derive_local_subnet_cidr(const std::string& ip, const std::string& netmask) {
    std::string trimmed = trim(ip);
    if (!wire::is_strict_ipv4(trimmed)) return std::nullopt;
    if (trimmed == "127.0.0.1") return "127.0.0.1/32";
    if (!wire::is_allowed_dante_target_ip(trimmed)) return std::nullopt;

    int raw_prefix = netmask.empty() ? 24 : netmask_to_prefix_length(netmask);
    int prefix = std::clamp(raw_prefix, MIN_ALLOWED_CIDR_PREFIX, 32);
    uint32_t host_int = ipv4_to_uint32(trimmed);
    uint32_t mask = prefix == 0 ? 0u : (0xffffffffu << (32 - prefix));
    uint32_t network = host_int & mask;
    return uint32_to_ipv4(network) + "/" + std::to_string(prefix);
}

ParsedCidr parse_subnet_cidr(const std::string& cidr_raw) {
    ParsedCidr out;
    std::string trimmed = trim(cidr_raw);
    if (trimmed.empty()) {
        out.error = "Subnet CIDR mancante.";
        return out;
    }

    size_t slash = trimmed.find('/');
    if (slash == std::string::npos) {
        if (wire::is_strict_ipv4(trimmed)) {
            if (!wire::is_allowed_dante_target_ip(trimmed)) {
                out.error = "Indirizzo IP non consentito (usare LAN privata, link-local Dante o 127.0.0.1).";
                return out;
            }
            out.ok = true;
            out.network_ip = trimmed;
            out.prefix = 32;
            out.normalized_cidr = trimmed + "/32";
            return out;
        }
        out.error = "Formato CIDR non valido (esempio: 192.168.10.0/24 o 127.0.0.1/32).";
        return out;
    }

    std::string ip = trimmed.substr(0, slash);
    std::string prefix_str = trimmed.substr(slash + 1);
    if (!wire::is_strict_ipv4(ip)) {
        out.error = "Indirizzo IPv4 nella subnet non valido.";
        return out;
    }
    if (prefix_str.empty() || prefix_str.size() > 2 ||
        !std::all_of(prefix_str.begin(), prefix_str.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
        out.error = "Formato CIDR non valido (esempio: 192.168.10.0/24 o 127.0.0.1/32).";
        return out;
    }

    int prefix = std::atoi(prefix_str.c_str());
    if (prefix < MIN_ALLOWED_CIDR_PREFIX || prefix > 32) {
        out.error = "Prefisso subnet /" + std::to_string(prefix) + " non consentito: massimo /" +
                    std::to_string(MIN_ALLOWED_CIDR_PREFIX) + " (" + std::to_string(MAX_SUBNET_SCAN_HOSTS) + " host).";
        return out;
    }

    uint32_t mask = (prefix == 0) ? 0u : (0xffffffffu << (32 - prefix));
    uint32_t network = ipv4_to_uint32(ip) & mask;
    out.ok = true;
    out.network_ip = uint32_to_ipv4(network);
    out.prefix = prefix;
    out.normalized_cidr = out.network_ip + "/" + std::to_string(prefix);
    return out;
}

ExpandedSubnet expand_allowed_subnet_targets(const std::string& cidr_raw) {
    ExpandedSubnet out;
    auto parsed = parse_subnet_cidr(cidr_raw);
    if (!parsed.ok) {
        out.error = parsed.error;
        return out;
    }

    uint32_t network_int = ipv4_to_uint32(parsed.network_ip);
    uint32_t total = 1u << (32 - parsed.prefix);
    uint32_t start = parsed.prefix <= 30 ? 1u : 0u;
    uint32_t end = parsed.prefix <= 30 ? total - 2u : total - 1u;

    for (uint32_t off = start; off <= end && static_cast<int>(out.targets.size()) < MAX_SUBNET_SCAN_HOSTS; ++off) {
        std::string candidate = uint32_to_ipv4(network_int + off);
        if (wire::is_allowed_dante_target_ip(candidate)) {
            out.targets.push_back(std::move(candidate));
        }
    }

    if (out.targets.empty()) {
        out.error = "Nessun host consentito in questa subnet (ammessi solo RFC1918 privati, link-local 169.254.x.x escluso 169.254.169.254, o 127.0.0.1).";
        return out;
    }

    out.ok = true;
    out.cidr = parsed.normalized_cidr;
    return out;
}

std::vector<SubnetDiscoveryRecord> sort_discovery_results(std::vector<SubnetDiscoveryRecord> records) {
    std::sort(records.begin(), records.end(), [](const SubnetDiscoveryRecord& a, const SubnetDiscoveryRecord& b) {
        int ra = status_rank(a.status);
        int rb = status_rank(b.status);
        if (ra != rb) return ra < rb;
        if (wire::is_strict_ipv4(a.ip) && wire::is_strict_ipv4(b.ip)) {
            return ipv4_to_uint32(a.ip) < ipv4_to_uint32(b.ip);
        }
        return a.ip < b.ip;
    });
    return records;
}

} // namespace dante::scanner
