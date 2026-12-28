#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dante::scanner {

constexpr int MAX_SUBNET_SCAN_HOSTS = 254;
constexpr int MIN_ALLOWED_CIDR_PREFIX = 24;

struct SubnetDiscoveryRecord {
    std::string ip;
    std::string device_name;
    std::string status;         // online, mdns_only, nack, timeout, error
    std::string discovered_via; // subnet-arc, mdns-raw (discovery DNS-SD via mDNSResponder embedded)
    std::optional<double> rtt_ms;
    int arc_port = 4440;
    std::optional<bool> conmon_online;
    std::optional<int> tx_count;
    std::optional<int> rx_count;
    std::string manufacturer;
    std::string model;
    std::string last_seen_at;
    std::string detail;
};

struct ParsedCidr {
    bool ok = false;
    std::string network_ip;
    int prefix = 24;
    std::string normalized_cidr;
    std::string error;
};

struct ExpandedSubnet {
    bool ok = false;
    std::string cidr;
    std::vector<std::string> targets;
    std::string error;
};

uint32_t ipv4_to_uint32(const std::string& ip);
std::string uint32_to_ipv4(uint32_t value);
int netmask_to_prefix_length(const std::string& netmask);
std::optional<std::string> derive_local_subnet_cidr(const std::string& ip, const std::string& netmask = "");
ParsedCidr parse_subnet_cidr(const std::string& cidr_raw);
ExpandedSubnet expand_allowed_subnet_targets(const std::string& cidr_raw);
std::vector<SubnetDiscoveryRecord> sort_discovery_results(std::vector<SubnetDiscoveryRecord> records);

} // namespace dante::scanner
