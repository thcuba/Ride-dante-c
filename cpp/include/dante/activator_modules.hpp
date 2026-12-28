#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "dante/json.hpp"
#include "dante/wire.hpp"

namespace dante::activator {

constexpr const char* AUDINATE_LICENSES_URL =
    "https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/";

enum class ModuleAvailability {
    CompiledIn,
    RuntimeSoPresent,
    BuiltinFallback
};

struct ActivatorModuleStatus {
    std::string id;
    std::string name;
    std::string reference_version;
    std::string detected_version;
    std::string license;
    std::string role;
    std::string debian_package;
    ModuleAvailability availability = ModuleAvailability::BuiltinFallback;
    bool headers_compiled = false;
    bool runtime_so_found = false;
    std::string runtime_so_path;
    std::string active_backend;
    bool version_match = false;
    bool used = false;
    std::string pinned_sha256;
    std::string upstream_url;
};

struct HttpResponseData {
    bool ok = false;
    int status_code = 0;
    std::string body;
    std::string error;
    std::string backend;
};

struct BinaryResult {
    bool ok = false;
    std::vector<uint8_t> data;
    std::string error;
    std::string backend;
};

struct JsonCheckResult {
    bool ok = false;
    std::string normalized;
    std::string error;
    std::string backend;
};

struct AsioProbeResult {
    bool ok = false;
    bool timed_out = false;
    double rtt_ms = 0.0;
    std::vector<uint8_t> rx_bytes;
    std::string error;
    std::string backend;
};

struct DnssdBrowseResult {
    bool supported = false;
    std::vector<wire::DiscoveredMdnsService> services;
    std::string note;
};

// Inspection & reporting for all 10 official CLI Dante Activator (Linux x86_64) modules
std::vector<ActivatorModuleStatus> inspect_modules();
json::Value modules_report_json();
json::Value modules_summary_json();

// 1. OpenSSL (3.3.1 ref) — SHA-256 hex digest (EVP_Digest)
std::string sha256_hex(const uint8_t* data, size_t len, std::string* backend_out = nullptr);
std::string sha256_hex(const std::string& input, std::string* backend_out = nullptr);

// 2. libsodium (1.0.19 ref) — CSPRNG bytes
bool csprng_bytes(uint8_t* out, size_t len, std::string* backend_out = nullptr);

// 3. cURL (8.8.0 ref) — strict HTTPS client with SSRF protections, static build linked to pinned OpenSSL/zlib
bool validate_https_url(const std::string& url, std::string* error_out = nullptr);
HttpResponseData https_get(const std::string& url, int timeout_sec = 10);

// 4. jansson (2.13.1 ref) — C JSON validation / normalization adapter
JsonCheckResult jansson_validate_json(const std::string& raw_json);

// 5. jsoncpp (1.9.5 ref) — C++ JSON roundtrip adapter
JsonCheckResult jsoncpp_roundtrip_json(const std::string& raw_json);

// 6. zlib (1.2.11 ref) — buffer compression / decompression (RFC 1950 zlib wrapper)
BinaryResult zlib_compress(const std::vector<uint8_t>& input);
BinaryResult zlib_decompress(const std::vector<uint8_t>& compressed, size_t max_output_bytes = 4 * 1024 * 1024);
// zlib — gzip (RFC 1952) / deflate (RFC 1950) encoders used by the HTTP server
BinaryResult zlib_gzip_compress(const std::vector<uint8_t>& input);
BinaryResult zlib_deflate_compress(const std::vector<uint8_t>& input);

// 7. WebSocket++ (0.8.2 ref) — RFC-6455 Sec-WebSocket-Accept key computation (websocketpp::sha1 + websocketpp::base64_encode)
std::string websocket_accept_key(const std::string& client_key);

// 8. asio (1.18.1 ref, ASIO_ENABLE_BOOST) — async UDP exchange adapter
AsioProbeResult asio_udp_exchange(const std::string& ip, uint16_t port, const std::vector<uint8_t>& tx, int timeout_ms = 500);

// 9. Boost (1.83.0 ref) — Boost.System error mapping / backend identifier
std::string boost_backend_info();

// 10. mDNSResponder (379.27.1 ref) — embedded in-process mDNSResponder core (browse + resolve SRV/TXT/A)
DnssdBrowseResult dnssd_browse_services(const std::string& regtype = "_netaudio-arc._udp", int timeout_ms = 1000);

} // namespace dante::activator
