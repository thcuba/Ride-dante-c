#include "dante/activator_modules.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "dante/wire.hpp"

// Official profile "CLI Dante Activator (Linux x86_64)":
// every one of the 10 modules is compiled and linked against the pinned upstream
// source verified by scripts/build-activator-deps.sh. There is no dlopen, no
// system-header auto detection and no built-in fallback: a build that lacks any
// of these defines must fail here instead of silently degrading at runtime.
#if !defined(DANTE_HAVE_OPENSSL)
#error "OpenSSL 3.3.1 (DANTE_HAVE_OPENSSL) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_LIBSODIUM)
#error "libsodium 1.0.19 (DANTE_HAVE_LIBSODIUM) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_CURL)
#error "cURL 8.8.0 (DANTE_HAVE_CURL) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(CURL_STATICLIB)
#error "cURL 8.8.0 deve essere linkato staticamente (CURL_STATICLIB)"
#endif
#if !defined(DANTE_HAVE_JANSSON)
#error "jansson 2.13.1 (DANTE_HAVE_JANSSON) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_JSONCPP)
#error "jsoncpp 1.9.5 (DANTE_HAVE_JSONCPP) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_ZLIB)
#error "zlib 1.2.11 (DANTE_HAVE_ZLIB) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_WEBSOCKETPP)
#error "WebSocket++ 0.8.2 (DANTE_HAVE_WEBSOCKETPP) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_ASIO)
#error "Asio 1.18.1 (DANTE_HAVE_ASIO) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(ASIO_ENABLE_BOOST)
#error "Asio 1.18.1 deve usare Boost (ASIO_ENABLE_BOOST)"
#endif
#if defined(ASIO_STANDALONE)
#error "ASIO_STANDALONE non e' ammesso nel profilo CLI Dante Activator"
#endif
#if !defined(DANTE_HAVE_BOOST)
#error "Boost 1.83.0 (DANTE_HAVE_BOOST) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_HAVE_DNSSD)
#error "mDNSResponder 379.27.1 (DANTE_HAVE_DNSSD) e' obbligatorio: eseguire scripts/build-activator-deps.sh"
#endif
#if !defined(DANTE_MDNSRESPONDER_VERSION)
#error "DANTE_MDNSRESPONDER_VERSION deve indicare la release mDNSResponder pinned (379.27.1)"
#endif

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>

#include <curl/curl.h>

#include <sodium.h>

#include <jansson.h>

#include <json/json.h>

#include <zlib.h>

#include <boost/version.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/generic_category.hpp>

#include <asio.hpp>
#include <asio/version.hpp>

#include <websocketpp/version.hpp>
#include <websocketpp/sha1/sha1.hpp>
#include <websocketpp/base64/base64.hpp>

#include "dante/mdns_embedded_bridge.h"

namespace dante::activator {
namespace {

const char* availability_to_string(ModuleAvailability a) {
    switch (a) {
        case ModuleAvailability::CompiledIn: return "compiled-in";
        case ModuleAvailability::RuntimeSoPresent: return "runtime-so-present";
        case ModuleAvailability::BuiltinFallback: return "builtin-fallback";
    }
    return "builtin-fallback";
}

std::string to_lower_copy(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string bytes_to_hex(const unsigned char* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

std::string trim_copy(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string version_string(int major, int minor, int patch) {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* body = static_cast<std::string*>(userdata);
    if (body->size() + total > 4 * 1024 * 1024) return 0; // 4 MB cap
    body->append(ptr, total);
    return total;
}

int sha256_evp(const uint8_t* data, size_t len, unsigned char out[32]) {
    static const uint8_t kEmpty = 0;
    unsigned int dlen = 0;
    if (EVP_Digest((data == nullptr || len == 0) ? &kEmpty : data, len, out, &dlen, EVP_sha256(), nullptr) != 1) return 0;
    if (dlen != 32) return 0;
    return 1;
}

int zlib_deflate_with_wrapper(const std::vector<uint8_t>& input, int window_bits, BinaryResult& res) {
    res.backend = "zlib";
    static const uint8_t kEmpty = 0;
    if (input.size() > static_cast<size_t>(0x7FFFFFFFUL)) {
        res.error = "zlib input troppo grande.";
        return 0;
    }
    z_stream strm{};
    const int init_rc = deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY);
    if (init_rc != Z_OK) {
        res.error = "zlib deflateInit2 failed (" + std::to_string(init_rc) + ")";
        return 0;
    }
    const uLong in_len = static_cast<uLong>(input.size());
    strm.next_in = const_cast<Bytef*>(input.empty() ? &kEmpty : input.data());
    strm.avail_in = static_cast<uInt>(in_len);
    uLong bound = deflateBound(&strm, in_len);
    if (bound < 64) bound = 64;
    res.data.resize(static_cast<size_t>(bound));
    strm.next_out = res.data.data();
    strm.avail_out = static_cast<uInt>(std::min<uLong>(static_cast<uLong>(res.data.size()), static_cast<uLong>(0x7FFFFFFFUL)));
    int rc = Z_OK;
    while (true) {
        rc = deflate(&strm, Z_FINISH);
        if (rc == Z_STREAM_END) break;
        if (rc == Z_OK || rc == Z_BUF_ERROR) {
            const size_t produced = strm.total_out;
            if (res.data.size() > static_cast<size_t>(0x3FFFFFFFUL)) {
                res.error = "zlib deflate output oltre il limite supportato.";
                res.data.clear();
                deflateEnd(&strm);
                return 0;
            }
            res.data.resize(res.data.size() * 2);
            strm.next_out = res.data.data() + produced;
            strm.avail_out = static_cast<uInt>(std::min<size_t>(res.data.size() - produced, 0x7FFFFFFFUL));
            continue;
        }
        res.error = "zlib deflate failed (" + std::to_string(rc) + ")";
        res.data.clear();
        deflateEnd(&strm);
        return 0;
    }
    res.data.resize(static_cast<size_t>(strm.total_out));
    deflateEnd(&strm);
    res.ok = true;
    return 1;
}

} // namespace

std::vector<ActivatorModuleStatus> inspect_modules() {
    std::vector<ActivatorModuleStatus> mods;
    auto add = [&mods](const char* id, const char* name, const char* reference_version, const char* license,
                       const char* role, const char* debian_package, const std::string& detected,
                       const char* active_backend, const char* pinned_sha256, const char* upstream_url) {
        ActivatorModuleStatus m;
        m.id = id;
        m.name = name;
        m.reference_version = reference_version;
        m.license = license;
        m.role = role;
        m.debian_package = debian_package;
        m.detected_version = detected;
        m.active_backend = active_backend;
        m.pinned_sha256 = pinned_sha256;
        m.upstream_url = upstream_url;
        m.headers_compiled = true;
        m.availability = ModuleAvailability::CompiledIn;
        m.runtime_so_found = false;
        m.runtime_so_path.clear();
        m.version_match = (trim_copy(m.detected_version) == m.reference_version);
        m.used = true;
        mods.push_back(std::move(m));
    };

    // 1. Asio (asynchronous UDP/TCP adapter: asio_udp_exchange)
    add("asio", "Asio", "1.18.1", "BSL-1.0", "Networking asincrono UDP/TCP", "libasio-dev",
        version_string(ASIO_VERSION / 100000, (ASIO_VERSION / 100) % 1000, ASIO_VERSION % 100),
        "asio+boost-system",
        "39c721b987b7a0d2fe2aee64310bd128cd8cc10f43481604d18cb2d8b342fd40",
        "https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-18-1.tar.gz");

    // 2. Boost (Boost.System error mapping)
    add("boost", "Boost", "1.83.0", "BSL-1.0", "Librerie C++ di sistema e utilita asincrone", "libboost-system-dev",
        version_string(BOOST_VERSION / 100000, (BOOST_VERSION / 100) % 1000, BOOST_VERSION % 100),
        "boost-system",
        "c0685b68dd44cc46574cce86c4e17c0f611b15e195be9848dfd0769a0a207628",
        "https://archives.boost.io/release/1.83.0/source/boost_1_83_0.tar.gz");

    // 3. cURL (strict HTTPS client, statically linked to pinned OpenSSL + zlib)
    // curl_version() is the full banner ("libcurl/8.8.0 OpenSSL/... zlib/...");
    // the module version is the bare release reported by curl_version_info().
    const curl_version_info_data* curl_info = curl_version_info(CURLVERSION_NOW);
    const std::string curl_detected = (curl_info && curl_info->version) ? trim_copy(curl_info->version) : std::string();
    add("curl", "cURL", "8.8.0", "curl", "Client HTTP/HTTPS per attivazioni e check aggiornamenti", "libcurl4-openssl-dev",
        curl_detected,
        "libcurl-static",
        "77c0e1cd35ab5b45b659645a93b46d660224d0024f1185e8a95cdb27ae3d787d",
        "https://github.com/curl/curl/releases/download/curl-8_8_0/curl-8.8.0.tar.gz");

    // 4. jansson (C JSON validation/normalization)
    add("jansson", "jansson", "2.13.1", "MIT", "Parser e validatore JSON primario", "libjansson-dev",
        trim_copy(JANSSON_VERSION),
        "jansson",
        "f4f377da17b10201a60c1108613e78ee15df6b12016b116b6de42209f47a474f",
        "https://github.com/akheron/jansson/releases/download/v2.13.1/jansson-2.13.1.tar.gz");

    // 5. jsoncpp (C++ JSON roundtrip)
    add("jsoncpp", "jsoncpp", "1.9.5", "MIT", "Parser/serializzatore JSON C++", "libjsoncpp-dev",
        trim_copy(JSONCPP_VERSION_STRING),
        "jsoncpp",
        "f409856e5920c18d0c2fb85276e24ee607d2a09b5e7d5f0a371368903c275da2",
        "https://github.com/open-source-parsers/jsoncpp/archive/refs/tags/1.9.5.tar.gz");

    // 6. libsodium (CSPRNG)
    add("libsodium", "libsodium", "1.0.19", "ISC", "CSPRNG primario per sequence ID e token", "libsodium-dev",
        trim_copy(sodium_version_string()),
        "libsodium",
        "018d79fe0a045cca07331d37bd0cb57b2e838c51bc48fd837a1472e50068bbea",
        "https://github.com/jedisct1/libsodium/releases/download/1.0.19-RELEASE/libsodium-1.0.19.tar.gz");

    // 7. mDNSResponder (embedded core, browse + resolve)
    add("mdnsresponder", "mDNSResponder", "379.27.1", "Apache-2.0", "Discovery Bonjour/DNS-SD rete locale", "mdnsresponder-embedded (built from source)",
        trim_copy(DANTE_MDNSRESPONDER_VERSION),
        "mdnsresponder-embedded",
        "b2abe11a181c565fa3af57853cd5b054e3bf9ea5b1df528cee674ce65e80cd32",
        "https://github.com/apple-oss-distributions/mDNSResponder/archive/refs/tags/mDNSResponder-379.27.1.tar.gz");

    // 8. OpenSSL (TLS via libcurl + EVP_Digest SHA-256 / SHA-1)
    std::string openssl_detected = OPENSSL_VERSION_STR;
    const size_t openssl_space = openssl_detected.find(' ');
    if (openssl_space != std::string::npos) openssl_detected = openssl_detected.substr(0, openssl_space);
    add("openssl", "OpenSSL", "3.3.1", "Apache-2.0", "TLS 1.3 e digest crittografici SHA-256 / SHA-1", "libssl-dev",
        trim_copy(openssl_detected),
        "openssl",
        "777cd596284c883375a2a7a11bf5d2786fc5413255efab20c50d6ffe6d020b7e",
        "https://github.com/openssl/openssl/releases/download/openssl-3.3.1/openssl-3.3.1.tar.gz");

    // 9. WebSocket++ (RFC-6455 handshake key: sha1 + base64)
    add("websocketpp", "WebSocket++", "0.8.2", "BSD-3-Clause", "Handshake/protocollo WebSocket RFC-6455 (SHA-1 + Base64)", "libwebsocketpp-dev",
        version_string(websocketpp::major_version, websocketpp::minor_version, websocketpp::patch_version),
        "websocketpp-sha1-base64",
        "6ce889d85ecdc2d8fa07408d6787e7352510750daa66b5ad44aacb47bea76755",
        "https://github.com/zaphoyd/websocketpp/archive/refs/tags/0.8.2.tar.gz");

    // 10. zlib (DEFLATE: buffer compression + HTTP gzip/deflate)
    add("zlib", "zlib", "1.2.11", "Zlib", "Compressione e decompressione DEFLATE reale", "zlib1g-dev",
        trim_copy(zlibVersion() ? zlibVersion() : ""),
        "zlib",
        "629380c90a77b964d896ed37163f5c3a34f6e6d897311f1df2a7016355c45eff",
        "https://github.com/madler/zlib/archive/refs/tags/v1.2.11.tar.gz");

    return mods;
}

json::Value modules_summary_json() {
    auto mods = inspect_modules();
    int compiled = 0;
    int used = 0;
    int version_matches = 0;
    for (const auto& m : mods) {
        if (m.headers_compiled && m.availability == ModuleAvailability::CompiledIn) ++compiled;
        if (m.used) ++used;
        if (m.version_match) ++version_matches;
    }
    json::Value out = json::Value::object();
    out["total"] = static_cast<int>(mods.size());
    out["compiledIn"] = compiled;
    out["runtimeSoPresent"] = 0;
    out["activeExternalBackends"] = compiled;
    out["builtinFallback"] = static_cast<int>(mods.size()) - compiled;
    out["usedModules"] = used;
    out["versionMatched"] = version_matches;
    out["profile"] = "CLI Dante Activator (Linux x86_64)";
    return out;
}

json::Value modules_report_json() {
    auto mods = inspect_modules();
    json::Value arr = json::Value::array();
    int compiled = 0;
    int used = 0;
    int version_matches = 0;
    for (const auto& m : mods) {
        if (m.headers_compiled) ++compiled;
        if (m.used) ++used;
        if (m.version_match) ++version_matches;
        json::Value o = json::Value::object();
        o["id"] = m.id;
        o["name"] = m.name;
        o["referenceVersion"] = m.reference_version;
        o["detectedVersion"] = m.detected_version.empty() ? json::Value(nullptr) : json::Value(m.detected_version);
        o["license"] = m.license;
        o["role"] = m.role;
        o["debianPackage"] = m.debian_package;
        o["availability"] = availability_to_string(m.availability);
        o["headersCompiled"] = m.headers_compiled;
        o["runtimeSoFound"] = m.runtime_so_found;
        o["runtimeSoPath"] = m.runtime_so_path.empty() ? json::Value(nullptr) : json::Value(m.runtime_so_path);
        o["activeBackend"] = m.active_backend;
        o["versionMatch"] = m.version_match;
        o["used"] = m.used;
        o["pinnedSha256"] = m.pinned_sha256;
        o["upstreamUrl"] = m.upstream_url;
        arr.push_back(std::move(o));
    }
    json::Value out = json::Value::object();
    out["profile"] = "CLI Dante Activator (Linux x86_64)";
    out["sourceUrl"] = AUDINATE_LICENSES_URL;
    out["totalCount"] = static_cast<int>(mods.size());
    out["compiledInCount"] = compiled;
    out["runtimeSoCount"] = 0;
    out["activeExternalBackends"] = compiled;
    out["usedModules"] = used;
    out["versionMatched"] = version_matches;
    out["modules"] = std::move(arr);
    return out;
}

std::string sha256_hex(const uint8_t* data, size_t len, std::string* backend_out) {
    unsigned char digest[32]{};
    if (sha256_evp(data, len, digest)) {
        if (backend_out) *backend_out = "openssl";
        return bytes_to_hex(digest, sizeof(digest));
    }
    if (backend_out) *backend_out = "openssl-error";
    return {};
}

std::string sha256_hex(const std::string& input, std::string* backend_out) {
    return sha256_hex(reinterpret_cast<const uint8_t*>(input.data()), input.size(), backend_out);
}

bool csprng_bytes(uint8_t* out, size_t len, std::string* backend_out) {
    if (!out || len == 0) return false;
    static const int init_rc = sodium_init();
    if (init_rc < 0) {
        if (backend_out) *backend_out = "libsodium-init-error";
        return false;
    }
    randombytes_buf(out, len);
    if (backend_out) *backend_out = "libsodium";
    return true;
}

bool validate_https_url(const std::string& url, std::string* error_out) {
    auto fail = [&](const std::string& msg) {
        if (error_out) *error_out = msg;
        return false;
    };
    if (url.size() < 9 || url.size() > 2048) return fail("URL non valido.");
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f) return fail("URL contiene caratteri non validi.");
    }
    if (to_lower_copy(url.substr(0, 8)) != "https://") {
        return fail("Sono consentiti solo URL HTTPS.");
    }
    size_t host_start = 8;
    size_t host_end = url.find_first_of("/?#", host_start);
    if (host_end == std::string::npos) host_end = url.size();
    std::string authority = url.substr(host_start, host_end - host_start);
    if (authority.empty() || authority.find('@') != std::string::npos) {
        return fail("Credenziali embedded o authority non valida nell'URL.");
    }
    std::string host = authority;
    size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    host = to_lower_copy(host);
    if (host.empty() || host == "localhost" || host == "localhost.localdomain") {
        return fail("Destinazione locale non consentita per richieste esterne.");
    }
    if (wire::is_strict_ipv4(host)) {
        if (wire::is_allowed_dante_target_ip(host) || host == "169.254.169.254" || host.rfind("0.", 0) == 0) {
            return fail("IP privato, loopback o metadata bloccato.");
        }
    }
    return true;
}

HttpResponseData https_get(const std::string& url, int timeout_sec) {
    HttpResponseData res;
    if (!validate_https_url(url, &res.error)) {
        res.backend = "validator";
        return res;
    }
    const long tout = static_cast<long>(std::clamp(timeout_sec, 1, 60));
    res.backend = "libcurl-static";
    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "Impossibile inizializzare libcurl.";
        return res;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "dante-control-linux-cpp/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, tout);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    const CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK) {
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        res.status_code = static_cast<int>(code);
        res.ok = (code >= 200 && code < 300);
    } else {
        res.error = curl_easy_strerror(rc);
    }
    curl_easy_cleanup(curl);
    return res;
}

JsonCheckResult jansson_validate_json(const std::string& raw_json) {
    JsonCheckResult res;
    res.backend = "jansson";
    json_error_t err{};
    json_t* root = json_loadb(raw_json.data(), raw_json.size(), JSON_DECODE_ANY | JSON_REJECT_DUPLICATES, &err);
    if (!root) {
        res.error = err.text;
        return res;
    }
    // JSON_ENCODE_ANY is required because jansson only dumps arrays/objects by default.
    char* dumped = json_dumps(root, JSON_COMPACT | JSON_SORT_KEYS | JSON_ENSURE_ASCII | JSON_ENCODE_ANY);
    json_decref(root);
    if (!dumped) {
        res.error = "jansson: serializzazione JSON fallita.";
        return res;
    }
    res.normalized = dumped;
    std::free(dumped);
    res.ok = true;
    return res;
}

bool contains_json_comment(const std::string& raw_json) {
    bool in_string = false;
    bool escaped = false;
    for (size_t i = 0; i < raw_json.size(); ++i) {
        const char c = raw_json[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '/' && i + 1 < raw_json.size() && (raw_json[i + 1] == '/' || raw_json[i + 1] == '*')) {
            return true;
        }
    }
    return false;
}

JsonCheckResult jsoncpp_roundtrip_json(const std::string& raw_json) {
    JsonCheckResult res;
    res.backend = "jsoncpp";
    // JsonCpp 1.9.5 always tokenizes // and /* */ comments and skips them in
    // several places even with allowComments=false, so strictness is enforced here.
    if (contains_json_comment(raw_json)) {
        res.error = "commenti non ammessi in JSON strict";
        return res;
    }
    Json::CharReaderBuilder rb;
    rb["allowComments"] = false;
    rb["allowTrailingCommas"] = false;
    rb["rejectDupKeys"] = true;
    rb["failIfExtra"] = true;
    rb["allowSpecialFloats"] = false;
    rb["allowNumericKeys"] = false;
    rb["allowSingleQuotes"] = false;
    rb["allowDroppedNullPlaceholders"] = false;
    rb["skipBom"] = false;
    rb["stackLimit"] = 1000;
    Json::Value root;
    std::string errs;
    std::istringstream iss(raw_json);
    if (!Json::parseFromStream(rb, iss, &root, &errs)) {
        res.error = trim_copy(errs);
        return res;
    }
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    wb["commentStyle"] = "None";
    wb["enableYAMLCompatibility"] = false;
    wb["dropNullPlaceholders"] = false;
    res.normalized = Json::writeString(wb, root);
    res.ok = true;
    return res;
}

BinaryResult zlib_compress(const std::vector<uint8_t>& input) {
    BinaryResult res;
    res.backend = "zlib";
    static const uint8_t kEmpty = 0;
    if (input.size() > static_cast<size_t>(static_cast<uLong>(-1))) {
        res.error = "zlib input troppo grande.";
        return res;
    }
    uLongf bound = compressBound(static_cast<uLong>(input.size()));
    res.data.resize(static_cast<size_t>(bound));
    const int rc = compress2(res.data.data(), &bound, input.empty() ? &kEmpty : input.data(),
                             static_cast<uLong>(input.size()), Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        res.error = "zlib compress2 failed (" + std::to_string(rc) + ")";
        res.data.clear();
        return res;
    }
    res.data.resize(static_cast<size_t>(bound));
    res.ok = true;
    return res;
}

BinaryResult zlib_decompress(const std::vector<uint8_t>& compressed, size_t max_output_bytes) {
    BinaryResult res;
    res.backend = "zlib";
    if (compressed.empty() || max_output_bytes == 0) {
        res.error = "zlib: input compresso o limite di output non valido.";
        return res;
    }
    if (compressed.size() > static_cast<size_t>(0x7FFFFFFFUL)) {
        res.error = "zlib: input compresso troppo grande.";
        return res;
    }
    const size_t max_cap = std::min(max_output_bytes, static_cast<size_t>(0x3FFFFFFFUL));
    if (max_cap == 0) {
        res.error = "zlib: limite di output non valido.";
        return res;
    }
    z_stream strm{};
    // windowBits 15 + 32 auto-detects both the zlib (RFC 1950) and gzip (RFC 1952) wrappers.
    const int init_rc = inflateInit2(&strm, 15 + 32);
    if (init_rc != Z_OK) {
        res.error = "zlib inflateInit2 failed (" + std::to_string(init_rc) + ")";
        return res;
    }
    strm.next_in = const_cast<Bytef*>(compressed.data());
    strm.avail_in = static_cast<uInt>(compressed.size());
    size_t cap = std::min(max_cap, std::max<size_t>(1024, compressed.size() * 8));
    res.data.resize(cap);
    strm.next_out = res.data.data();
    strm.avail_out = static_cast<uInt>(std::min<size_t>(cap, 0x7FFFFFFFUL));
    while (true) {
        const int rc = inflate(&strm, Z_NO_FLUSH);
        if (rc == Z_STREAM_END) {
            res.data.resize(static_cast<size_t>(strm.total_out));
            inflateEnd(&strm);
            res.ok = true;
            return res;
        }
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            res.error = "zlib inflate failed (" + std::to_string(rc) + ")";
            inflateEnd(&strm);
            res.data.clear();
            return res;
        }
        if (strm.avail_out == 0) {
            const size_t produced = res.data.size();
            if (produced >= max_cap) {
                res.error = "zlib: output oltre il limite consentito.";
                inflateEnd(&strm);
                res.data.clear();
                return res;
            }
            const size_t next = std::min(max_cap, produced * 2);
            res.data.resize(next);
            strm.next_out = res.data.data() + produced;
            strm.avail_out = static_cast<uInt>(std::min<size_t>(next - produced, 0x7FFFFFFFUL));
            continue;
        }
        // No output space exhausted yet the stream cannot progress: truncated or corrupted input.
        res.error = "zlib inflate failed (dati compressi troncati o corrotti)";
        inflateEnd(&strm);
        res.data.clear();
        return res;
    }
}

BinaryResult zlib_gzip_compress(const std::vector<uint8_t>& input) {
    BinaryResult res;
    zlib_deflate_with_wrapper(input, 15 + 16, res);
    return res;
}

BinaryResult zlib_deflate_compress(const std::vector<uint8_t>& input) {
    BinaryResult res;
    zlib_deflate_with_wrapper(input, 15, res);
    return res;
}

std::string websocket_accept_key(const std::string& client_key) {
    static constexpr const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const std::string combined = client_key + kGuid;
    unsigned char hash[20]{};
    websocketpp::sha1::calc(combined.data(), combined.size(), hash);
    return websocketpp::base64_encode(hash, sizeof(hash));
}

AsioProbeResult asio_udp_exchange(const std::string& ip, uint16_t port, const std::vector<uint8_t>& tx, int timeout_ms) {
    AsioProbeResult res;
    if (!wire::is_allowed_dante_target_ip(ip)) {
        res.error = "Indirizzo IPv4 destinazione non consentito.";
        return res;
    }
    res.backend = "asio+boost-system";
    try {
        const auto t0 = std::chrono::steady_clock::now();
        asio::io_context io;
        asio::ip::udp::socket sock(io, asio::ip::udp::v4());
        const asio::ip::udp::endpoint target(asio::ip::make_address_v4(ip), port);
        asio::steady_timer timer(io, std::chrono::milliseconds(std::clamp(timeout_ms, 50, 5000)));
        std::vector<uint8_t> buf(2048);
        asio::ip::udp::endpoint sender;
        bool timed_out = false;
        std::error_code send_ec;
        sock.send_to(asio::buffer(tx), target, 0, send_ec);
        if (send_ec) {
            res.error = boost::system::error_code(send_ec).message();
            return res;
        }
        sock.async_receive_from(asio::buffer(buf), sender, [&](std::error_code ec, std::size_t n) {
            if (ec == asio::error::operation_aborted) return;
            timed_out = false;
            timer.cancel();
            if (ec) {
                res.error = boost::system::error_code(ec).message();
                return;
            }
            buf.resize(n);
            res.rx_bytes = std::move(buf);
            res.ok = true;
            res.rtt_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        });
        timer.async_wait([&](std::error_code ec) {
            if (ec == asio::error::operation_aborted) return;
            if (!ec) {
                timed_out = true;
                sock.cancel();
            }
        });
        io.run();
        if (timed_out) {
            res.ok = false;
            res.timed_out = true;
            res.error = "timeout";
            res.rx_bytes.clear();
        }
        return res;
    } catch (const std::exception& e) {
        res.error = e.what();
        return res;
    }
}

std::string boost_backend_info() {
    const boost::system::error_code ec = boost::system::errc::make_error_code(boost::system::errc::timed_out);
    if (ec.value() != static_cast<int>(boost::system::errc::timed_out)) return "boost-system-error";
    if (ec.message().empty()) return "boost-system-error";
    const char* cat_name = ec.category().name();
    if (!cat_name || *cat_name == '\0') return "boost-system-error";
    const std::error_code sec = ec;
    if (sec.value() != ec.value()) return "boost-system-error";
    if (sec.message().empty()) return "boost-system-error";
    return "boost-system-" + version_string(BOOST_VERSION / 100000, (BOOST_VERSION / 100) % 1000, BOOST_VERSION % 100);
}

DnssdBrowseResult dnssd_browse_services(const std::string& regtype, int timeout_ms) {
    DnssdBrowseResult res;
    dante_mdns_browse_result raw{};
    const int rc = dante_mdns_browse(regtype.c_str(), timeout_ms, &raw);
    if (rc != 0) {
        res.supported = false;
        res.note = std::string("mDNSResponder embedded: ") + (raw.error[0] ? raw.error : "errore sconosciuto");
        return res;
    }
    res.supported = raw.supported != 0;
    const unsigned int n = std::min<unsigned int>(raw.count, static_cast<unsigned int>(DANTE_MDNS_MAX_SERVICES));
    for (unsigned int i = 0; i < n; ++i) {
        const dante_mdns_service& r = raw.services[i];
        wire::DiscoveredMdnsService svc;
        svc.instance_name = r.instance_name;
        svc.service = r.service;
        svc.host = r.host;
        svc.ip = r.ipv4;
        svc.port = static_cast<int>(r.port);
        svc.interface_name = r.interface_name;
        // TXT rdata is the raw RFC 6763 sequence of <length><bytes> entries.
        const unsigned int txt_len = std::min<unsigned int>(r.txt_len, static_cast<unsigned int>(DANTE_MDNS_MAX_TXT_BYTES));
        unsigned int pos = 0;
        while (pos < txt_len) {
            const unsigned int len = r.txt[pos++];
            if (len == 0) continue;
            if (pos + len > txt_len) break;
            const std::string entry(reinterpret_cast<const char*>(r.txt + pos), len);
            pos += len;
            const size_t eq = entry.find('=');
            const std::string key = (eq == std::string::npos) ? entry : entry.substr(0, eq);
            const std::string val = (eq == std::string::npos) ? std::string() : entry.substr(eq + 1);
            if (!key.empty()) svc.txt[key] = val;
        }
        res.services.push_back(std::move(svc));
    }
    res.note = std::to_string(res.services.size()) + " servizi DNS-SD risolti via " + dante_mdns_bridge_info();
    return res;
}

} // namespace dante::activator
