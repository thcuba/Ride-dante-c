#include "dante/update.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>

#include "dante/activator_modules.hpp"
#include "dante/json.hpp"
#include "dante/platform.hpp"

namespace dante::update {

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

bool is_all_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool is_hex_64(const std::string& s) {
    if (s.size() != 64) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

} // namespace

std::string normalize_version(const std::string& raw) {
    std::string t = trim(raw);
    if (!t.empty() && (t[0] == 'v' || t[0] == 'V')) t = t.substr(1);
    if (t.empty()) return "";
    size_t plus = t.find('+');
    if (plus != std::string::npos) t = t.substr(0, plus);
    size_t dash = t.find('-');
    std::string core = (dash == std::string::npos) ? t : t.substr(0, dash);
    std::string pre = (dash == std::string::npos) ? "" : t.substr(dash + 1);

    std::vector<std::string> nums;
    size_t start = 0;
    while (start <= core.size()) {
        size_t dot = core.find('.', start);
        nums.push_back(core.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    if (nums.size() < 2 || nums.size() > 3) return "";
    for (const auto& n : nums) {
        if (!is_all_digits(n)) return "";
    }
    int64_t maj = std::stoll(nums[0]);
    int64_t min = std::stoll(nums[1]);
    int64_t pat = nums.size() == 3 ? std::stoll(nums[2]) : 0;
    std::string out = std::to_string(maj) + "." + std::to_string(min) + "." + std::to_string(pat);
    if (!pre.empty()) {
        for (unsigned char c : pre) {
            bool ok = std::isalnum(c) || c == '.' || c == '-';
            if (!ok) return "";
        }
        out += "-" + pre;
    }
    return out;
}

std::optional<Semver> parse_semver(const std::string& version) {
    std::string norm = normalize_version(version);
    if (norm.empty()) return std::nullopt;
    size_t dash = norm.find('-');
    std::string core = (dash == std::string::npos) ? norm : norm.substr(0, dash);
    std::string pre = (dash == std::string::npos) ? "" : norm.substr(dash + 1);

    Semver s;
    std::istringstream iss(core);
    std::string tok;
    int idx = 0;
    while (std::getline(iss, tok, '.')) {
        if (idx == 0) s.major = std::stoll(tok);
        else if (idx == 1) s.minor = std::stoll(tok);
        else if (idx == 2) s.patch = std::stoll(tok);
        ++idx;
    }
    if (!pre.empty()) {
        std::istringstream pss(pre);
        while (std::getline(pss, tok, '.')) s.prerelease.push_back(tok);
    }
    return s;
}

int compare_semver(const std::string& a, const std::string& b) {
    auto l = parse_semver(a);
    auto r = parse_semver(b);
    if (!l || !r) return 0;
    if (l->major != r->major) return l->major < r->major ? -1 : 1;
    if (l->minor != r->minor) return l->minor < r->minor ? -1 : 1;
    if (l->patch != r->patch) return l->patch < r->patch ? -1 : 1;
    if (l->prerelease.empty() && r->prerelease.empty()) return 0;
    if (l->prerelease.empty()) return 1;
    if (r->prerelease.empty()) return -1;
    size_t m = std::max(l->prerelease.size(), r->prerelease.size());
    for (size_t i = 0; i < m; ++i) {
        if (i >= l->prerelease.size()) return -1;
        if (i >= r->prerelease.size()) return 1;
        const auto& li = l->prerelease[i];
        const auto& ri = r->prerelease[i];
        bool ln = is_all_digits(li);
        bool rn = is_all_digits(ri);
        if (ln && rn) {
            int64_t lv = std::stoll(li), rv = std::stoll(ri);
            if (lv != rv) return lv < rv ? -1 : 1;
        } else if (ln) {
            return -1;
        } else if (rn) {
            return 1;
        } else if (li != ri) {
            return li < ri ? -1 : 1;
        }
    }
    return 0;
}

bool is_newer_version(const std::string& latest, const std::string& current) {
    std::string l = normalize_version(latest);
    std::string c = normalize_version(current);
    if (l.empty() || c.empty()) return false;
    return compare_semver(l, c) > 0;
}

bool is_dev_version(const std::string& version) {
    return version.find("-dev") != std::string::npos;
}

std::string read_installed_version(const std::string& app_dir, const std::string& env_var) {
    std::string from_env = normalize_version(platform::read_env(env_var.c_str()));
    if (!from_env.empty()) return from_env;

    bool ok = false;
    std::string vf = platform::read_text_file((std::filesystem::path(app_dir) / "version.json").string(), &ok);
    if (ok) {
        auto parsed = json::parse(vf);
        if (parsed.ok) {
            std::string v = normalize_version(parsed.value.at_or_null("version").as_string());
            if (!v.empty()) return v;
        }
    }

    std::string pkg = platform::read_text_file((std::filesystem::path(app_dir) / "package.json").string(), &ok);
    if (ok) {
        auto parsed = json::parse(pkg);
        if (parsed.ok) {
            std::string pv = trim(parsed.value.at_or_null("version").as_string());
            if (!pv.empty() && pv != "0.0.0") {
                std::string v = normalize_version(pv);
                if (!v.empty()) return v;
            }
        }
    }
    return DEV_VERSION;
}

std::string parse_github_digest(const std::string& digest) {
    std::string t = trim(digest);
    if (t.rfind("sha256:", 0) != 0) return "";
    std::string hex = t.substr(7);
    if (!is_hex_64(hex)) return "";
    return to_lower(hex);
}

std::optional<Sha256Sidecar> parse_sha256_sidecar(const std::string& text, const std::string& expected_filename) {
    std::istringstream iss(text);
    std::string first_line;
    if (!std::getline(iss, first_line)) return std::nullopt;
    first_line = trim(first_line);
    if (first_line.size() < 64) return std::nullopt;
    std::string hex = first_line.substr(0, 64);
    if (!is_hex_64(hex)) return std::nullopt;
    std::string rest = trim(first_line.substr(64));
    std::string filename;
    if (!rest.empty()) {
        if (rest[0] == '*') rest = rest.substr(1);
        filename = rest;
    }
    if (!expected_filename.empty() && !filename.empty() && filename != expected_filename) {
        return std::nullopt;
    }
    return Sha256Sidecar{to_lower(hex), filename};
}

bool is_trusted_download_url(const std::string& url, const std::string& tag, const std::string& asset_name) {
    const std::string expected_prefix = "https://github.com/thcuba/Ride-dante/releases/download/";
    if (url.rfind(expected_prefix, 0) != 0) return false;
    if (url.find('?') != std::string::npos || url.find('#') != std::string::npos) return false;
    std::string expected = expected_prefix + tag + "/" + asset_name;
    return url == expected;
}

bool is_loopback_address(const std::string& address) {
    std::string n = to_lower(trim(address));
    if (n.empty()) return false;
    if (n == "::1" || n == "0:0:0:0:0:0:0:1" || n == "::ffff:7f00:1") return true;
    return n.rfind("127.", 0) == 0 || n.rfind("::ffff:127.", 0) == 0;
}

bool is_docker_environment() {
    if (platform::read_env("DANTE_NO_SELF_UPDATE") == "1") return true;
    if (platform::file_exists("/.dockerenv") || platform::file_exists("/run/.containerenv")) return true;
    bool ok = false;
    std::string cg = to_lower(platform::read_text_file("/proc/1/cgroup", &ok));
    if (ok && (cg.find("docker") != std::string::npos || cg.find("kubepods") != std::string::npos || cg.find("containerd") != std::string::npos)) {
        return true;
    }
    return false;
}

bool is_unsafe_tar_entry_name(const std::string& name) {
    std::string t = name;
    if (!t.empty() && t.back() == '\r') t.pop_back();
    if (t.empty() || trim(t) != t) return true;
    if (t[0] == '/' || t[0] == '\\') return true;
    if (t.find('\\') != std::string::npos) return true;
    if (t.size() >= 2 && std::isalpha(static_cast<unsigned char>(t[0])) && t[1] == ':') return true;
    for (unsigned char c : t) {
        if (c < 0x20) return true;
    }
    // Reject any ".." path traversal segment
    size_t pos = 0;
    while (pos <= t.size()) {
        size_t slash = t.find('/', pos);
        if (slash == std::string::npos) slash = t.size();
        if (t.substr(pos, slash - pos) == "..") return true;
        if (slash == t.size()) break;
        pos = slash + 1;
    }
    return false;
}

TarValidationResult validate_tar_entries(const std::string& listing) {
    TarValidationResult out;
    std::istringstream iss(listing);
    std::string line;
    std::vector<std::string> raw_entries;
    while (std::getline(iss, line)) {
        line = trim(line);
        if (!line.empty()) raw_entries.push_back(line);
    }
    if (raw_entries.empty()) {
        out.error = "Archivio di aggiornamento vuoto.";
        return out;
    }
    if (raw_entries.size() > MAX_TAR_ENTRIES) {
        out.error = "Archivio di aggiornamento con troppi file.";
        return out;
    }
    for (const auto& raw : raw_entries) {
        if (is_unsafe_tar_entry_name(raw)) {
            out.error = "Archivio di aggiornamento non valido: voce \"" + raw + "\" non consentita.";
            return out;
        }
        std::string stripped = raw;
        while (!stripped.empty() && stripped.back() == '/') stripped.pop_back();
        std::vector<std::string> segs;
        size_t start = 0;
        while (start <= stripped.size()) {
            size_t slash = stripped.find('/', start);
            std::string seg = stripped.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (seg.empty() || seg == "." || seg == "..") {
                out.error = "Archivio di aggiornamento non valido: percorso \"" + raw + "\" non consentito.";
                return out;
            }
            segs.push_back(std::move(seg));
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
        if (out.top_dir.empty()) out.top_dir = segs[0];
        if (segs[0] != out.top_dir) {
            out.error = "Archivio di aggiornamento non valido: directory radice multipla.";
            return out;
        }
        out.entries.push_back(std::move(stripped));
    }
    out.ok = !out.top_dir.empty();
    return out;
}

std::string sha256_hex_builtin(const uint8_t* data, size_t len) {
    static constexpr std::array<uint32_t, 64> K = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };

    std::array<uint32_t, 8> h = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0x00);
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xff));
    }

    std::array<uint32_t, 64> w {};
    for (size_t off = 0; off < msg.size(); off += 64) {
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[off + i * 4]) << 24) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 3]));
        }
        for (size_t i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    char hex[65];
    for (size_t i = 0; i < 8; ++i) {
        std::snprintf(hex + i * 8, 9, "%08x", h[i]);
    }
    hex[64] = '\0';
    return std::string(hex);
}

std::string sha256_hex(const uint8_t* data, size_t len) {
    return activator::sha256_hex(data, len);
}

std::string sha256_hex(const std::string& s) {
    return activator::sha256_hex(s);
}

} // namespace dante::update
