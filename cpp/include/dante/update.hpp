#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dante::update {

constexpr const char* UPDATE_REPO = "thcuba/Ride-dante";
constexpr const char* DEV_VERSION = "0.0.0-dev";
constexpr size_t MAX_TAR_ENTRIES = 5000;

struct Semver {
    int64_t major = 0;
    int64_t minor = 0;
    int64_t patch = 0;
    std::vector<std::string> prerelease;
};

struct Sha256Sidecar {
    std::string sha256;
    std::string filename;
};

struct TarValidationResult {
    bool ok = false;
    std::string top_dir;
    std::vector<std::string> entries;
    std::string error;
};

std::string normalize_version(const std::string& raw);
std::optional<Semver> parse_semver(const std::string& version);
int compare_semver(const std::string& a, const std::string& b);
bool is_newer_version(const std::string& latest, const std::string& current);
bool is_dev_version(const std::string& version);

std::string read_installed_version(const std::string& app_dir, const std::string& env_var);
std::string parse_github_digest(const std::string& digest);
std::optional<Sha256Sidecar> parse_sha256_sidecar(const std::string& text, const std::string& expected_filename = "");
bool is_trusted_download_url(const std::string& url, const std::string& tag, const std::string& asset_name);
bool is_loopback_address(const std::string& address);
bool is_docker_environment();
bool is_unsafe_tar_entry_name(const std::string& name);
TarValidationResult validate_tar_entries(const std::string& listing);

// SHA-256 (delegates to OpenSSL via activator_modules when available; FIPS 180-4 fallback)
std::string sha256_hex_builtin(const uint8_t* data, size_t len);
std::string sha256_hex(const uint8_t* data, size_t len);
std::string sha256_hex(const std::string& s);

struct UpdateStatus {
    std::string phase = "idle";
    bool in_progress = false;
    std::optional<int> progress;
    uint64_t downloaded_bytes = 0;
    std::optional<uint64_t> total_bytes;
    std::string target_version;
    std::string current_version;
    std::string error;
};

} // namespace dante::update
