#include "dante/activator_modules.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#ifndef _WIN32
#  include <dlfcn.h>
#endif

#include "dante/udp_socket.hpp"
#include "dante/update.hpp"
#include "dante/wire.hpp"

// Optional compile-time native headers auto-detected by Makefile / CMakeLists.txt
#ifdef DANTE_HAVE_OPENSSL
#  include <openssl/crypto.h>
#  include <openssl/evp.h>
#  include <openssl/opensslv.h>
#endif

#ifdef DANTE_HAVE_CURL
#  include <curl/curl.h>
#endif

#ifdef DANTE_HAVE_LIBSODIUM
#  include <sodium.h>
#endif

#ifdef DANTE_HAVE_JANSSON
#  include <jansson.h>
#endif

#ifdef DANTE_HAVE_JSONCPP
#  include <json/json.h>
#endif

#ifdef DANTE_HAVE_ZLIB
#  include <zlib.h>
#endif

#ifdef DANTE_HAVE_BOOST
#  include <boost/version.hpp>
#endif

#ifdef DANTE_HAVE_ASIO
#  ifndef ASIO_STANDALONE
#    define ASIO_STANDALONE
#  endif
#  include <asio.hpp>
#  include <asio/version.hpp>
#endif

#ifdef DANTE_HAVE_WEBSOCKETPP
#  include <websocketpp/version.hpp>
#endif

#ifdef DANTE_HAVE_DNSSD
#  include <dns_sd.h>
#endif

namespace dante::activator {
namespace {

std::string availability_to_string(ModuleAvailability av) {
    switch (av) {
        case ModuleAvailability::CompiledIn: return "compiled-in";
        case ModuleAvailability::RuntimeSoPresent: return "runtime-so-present";
        case ModuleAvailability::BuiltinFallback: return "builtin-fallback";
    }
    return "builtin-fallback";
}

std::string to_lower_copy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        hex.push_back(kHex[(data[i] >> 4) & 0xf]);
        hex.push_back(kHex[data[i] & 0xf]);
    }
    return hex;
}

#ifndef _WIN32
// Thread-safe (C++11 magic static) cached runtime .so loaders for Linux x86_64
struct OpenSslRuntime {
    using DigestFn = int (*)(const void*, size_t, unsigned char*, unsigned int*, const void*, void*);
    using MdFn = const void* (*)();
    using VersionFn = const char* (*)(int);

    void* handle = nullptr;
    const char* path = nullptr;
    DigestFn evp_digest = nullptr;
    MdFn evp_sha256 = nullptr;
    MdFn evp_sha1 = nullptr;
    VersionFn openssl_version = nullptr;

    bool ok() const { return evp_digest && evp_sha256 && evp_sha1; }

    OpenSslRuntime() {
        for (const char* name : {"libcrypto.so.3", "libcrypto.so.1.1", "libcrypto.so"}) {
            handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) continue;
            auto d = reinterpret_cast<DigestFn>(::dlsym(handle, "EVP_Digest"));
            auto s256 = reinterpret_cast<MdFn>(::dlsym(handle, "EVP_sha256"));
            auto s1 = reinterpret_cast<MdFn>(::dlsym(handle, "EVP_sha1"));
            auto ver = reinterpret_cast<VersionFn>(::dlsym(handle, "OpenSSL_version"));
            if (d && s256 && s1) {
                path = name;
                evp_digest = d;
                evp_sha256 = s256;
                evp_sha1 = s1;
                openssl_version = ver;
                break;
            }
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

const OpenSslRuntime& openssl_rt() {
    static const OpenSslRuntime kRt;
    return kRt;
}

struct LibsodiumRuntime {
    using InitFn = int (*)();
    using RandBufFn = void (*)(void*, size_t);
    using VerFn = const char* (*)();

    void* handle = nullptr;
    const char* path = nullptr;
    InitFn init = nullptr;
    RandBufFn randombytes_buf = nullptr;
    VerFn version_string = nullptr;
    bool initialized = false;

    bool ok() const { return initialized && randombytes_buf != nullptr; }

    LibsodiumRuntime() {
        for (const char* name : {"libsodium.so.23", "libsodium.so.26", "libsodium.so"}) {
            handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) continue;
            auto i = reinterpret_cast<InitFn>(::dlsym(handle, "sodium_init"));
            auto r = reinterpret_cast<RandBufFn>(::dlsym(handle, "randombytes_buf"));
            auto v = reinterpret_cast<VerFn>(::dlsym(handle, "sodium_version_string"));
            if (i && r) {
                path = name;
                init = i;
                randombytes_buf = r;
                version_string = v;
                initialized = (init() >= 0);
                break;
            }
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

const LibsodiumRuntime& sodium_rt() {
    static const LibsodiumRuntime kRt;
    return kRt;
}

struct ZlibRuntime {
    using VerFn = const char* (*)();
    using BoundFn = unsigned long (*)(unsigned long);
    using CompressFn = int (*)(unsigned char*, unsigned long*, const unsigned char*, unsigned long, int);
    using UncompressFn = int (*)(unsigned char*, unsigned long*, const unsigned char*, unsigned long);

    void* handle = nullptr;
    const char* path = nullptr;
    VerFn version = nullptr;
    BoundFn compress_bound = nullptr;
    CompressFn compress2 = nullptr;
    UncompressFn uncompress = nullptr;

    bool ok() const { return compress_bound && compress2 && uncompress; }

    ZlibRuntime() {
        for (const char* name : {"libz.so.1", "libz.so"}) {
            handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) continue;
            auto v = reinterpret_cast<VerFn>(::dlsym(handle, "zlibVersion"));
            auto b = reinterpret_cast<BoundFn>(::dlsym(handle, "compressBound"));
            auto c = reinterpret_cast<CompressFn>(::dlsym(handle, "compress2"));
            auto u = reinterpret_cast<UncompressFn>(::dlsym(handle, "uncompress"));
            if (b && c && u) {
                path = name;
                version = v;
                compress_bound = b;
                compress2 = c;
                uncompress = u;
                break;
            }
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

const ZlibRuntime& zlib_rt() {
    static const ZlibRuntime kRt;
    return kRt;
}

struct JanssonErrorAbi {
    int line;
    int column;
    int position;
    char source[80];
    char text[160];
};

struct JanssonRuntime {
    using LoadbFn = void* (*)(const char*, size_t, size_t, JanssonErrorAbi*);
    using DumpsFn = char* (*)(const void*, size_t);
    using DeleteFn = void (*)(void*);
    using VerFn = const char* (*)();

    void* handle = nullptr;
    const char* path = nullptr;
    LoadbFn loadb = nullptr;
    DumpsFn dumps = nullptr;
    DeleteFn del = nullptr;
    VerFn version_str = nullptr;

    bool ok() const { return loadb && dumps && del; }

    JanssonRuntime() {
        for (const char* name : {"libjansson.so.4", "libjansson.so"}) {
            handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) continue;
            auto l = reinterpret_cast<LoadbFn>(::dlsym(handle, "json_loadb"));
            auto d = reinterpret_cast<DumpsFn>(::dlsym(handle, "json_dumps"));
            auto f = reinterpret_cast<DeleteFn>(::dlsym(handle, "json_delete"));
            auto v = reinterpret_cast<VerFn>(::dlsym(handle, "jansson_version_str"));
            if (l && d && f) {
                path = name;
                loadb = l;
                dumps = d;
                del = f;
                version_str = v;
                break;
            }
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

const JanssonRuntime& jansson_rt() {
    static const JanssonRuntime kRt;
    return kRt;
}

struct CurlRuntime {
    using InitFn = void* (*)();
    using SetoptFn = int (*)(void*, int, ...);
    using PerformFn = int (*)(void*);
    using GetinfoFn = int (*)(void*, int, ...);
    using CleanupFn = void (*)(void*);
    using StrerrorFn = const char* (*)(int);
    using VerFn = const char* (*)();

    void* handle = nullptr;
    const char* path = nullptr;
    InitFn easy_init = nullptr;
    SetoptFn easy_setopt = nullptr;
    PerformFn easy_perform = nullptr;
    GetinfoFn easy_getinfo = nullptr;
    CleanupFn easy_cleanup = nullptr;
    StrerrorFn easy_strerror = nullptr;
    VerFn version = nullptr;

    bool ok() const { return easy_init && easy_setopt && easy_perform && easy_getinfo && easy_cleanup && easy_strerror; }

    CurlRuntime() {
        for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4"}) {
            handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
            if (!handle) continue;
            auto init = reinterpret_cast<InitFn>(::dlsym(handle, "curl_easy_init"));
            auto setopt = reinterpret_cast<SetoptFn>(::dlsym(handle, "curl_easy_setopt"));
            auto perf = reinterpret_cast<PerformFn>(::dlsym(handle, "curl_easy_perform"));
            auto info = reinterpret_cast<GetinfoFn>(::dlsym(handle, "curl_easy_getinfo"));
            auto clean = reinterpret_cast<CleanupFn>(::dlsym(handle, "curl_easy_cleanup"));
            auto err = reinterpret_cast<StrerrorFn>(::dlsym(handle, "curl_easy_strerror"));
            auto ver = reinterpret_cast<VerFn>(::dlsym(handle, "curl_version"));
            if (init && setopt && perf && info && clean && err) {
                path = name;
                easy_init = init;
                easy_setopt = setopt;
                easy_perform = perf;
                easy_getinfo = info;
                easy_cleanup = clean;
                easy_strerror = err;
                version = ver;
                break;
            }
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

const CurlRuntime& curl_rt() {
    static const CurlRuntime kRt;
    return kRt;
}

std::string probe_so_only(const std::vector<const char*>& candidates) {
    for (const char* name : candidates) {
        void* h = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            ::dlclose(h);
            return name;
        }
    }
    return {};
}
#endif

// Pure C++20 SHA-1 fallback strictly for RFC-6455 Sec-WebSocket-Accept key derivation
std::array<uint8_t, 20> sha1_digest_builtin(const uint8_t* data, size_t len) {
    auto rotl = [](uint32_t x, uint32_t n) -> uint32_t { return (x << n) | (x >> (32 - n)); };
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;

    std::vector<uint8_t> msg(data, data + len);
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0x00);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xff));

    for (size_t offset = 0; offset < msg.size(); offset += 64) {
        uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[offset + i * 4]) << 24) |
                   (static_cast<uint32_t>(msg[offset + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[offset + i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(msg[offset + i * 4 + 3]));
        }
        for (int i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            uint32_t temp = rotl(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    std::array<uint8_t, 20> out{};
    const uint32_t words[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((words[i] >> 24) & 0xff);
        out[i * 4 + 1] = static_cast<uint8_t>((words[i] >> 16) & 0xff);
        out[i * 4 + 2] = static_cast<uint8_t>((words[i] >> 8) & 0xff);
        out[i * 4 + 3] = static_cast<uint8_t>(words[i] & 0xff);
    }
    return out;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3f]);
        out.push_back(kTbl[(v >> 12) & 0x3f]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 0x3f] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 0x3f] : '=');
    }
    return out;
}

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* body = static_cast<std::string*>(userdata);
    if (body->size() + total > 4 * 1024 * 1024) return 0; // 4 MB cap
    body->append(ptr, total);
    return total;
}

} // namespace

std::vector<ActivatorModuleStatus> inspect_modules() {
    std::vector<ActivatorModuleStatus> mods;

    auto finish_status = [](ActivatorModuleStatus& m, const std::string& runtime_backend, const std::string& fallback_label) {
        if (m.headers_compiled) {
            m.availability = ModuleAvailability::CompiledIn;
            m.active_backend = "native-" + m.id;
        } else if (m.runtime_so_found && !runtime_backend.empty()) {
            m.availability = ModuleAvailability::RuntimeSoPresent;
            m.active_backend = runtime_backend;
        } else if (m.runtime_so_found) {
            m.availability = ModuleAvailability::RuntimeSoPresent;
            m.active_backend = fallback_label;
        } else {
            m.availability = ModuleAvailability::BuiltinFallback;
            m.active_backend = fallback_label;
        }
    };

    // 1. asio
    {
        ActivatorModuleStatus m;
        m.id = "asio";
        m.name = "Asio";
        m.reference_version = "1.18.1";
        m.license = "BSL-1.0";
        m.role = "Networking asincrono UDP/TCP";
        m.debian_package = "libasio-dev";
#ifdef DANTE_HAVE_ASIO
        m.headers_compiled = true;
        m.detected_version = std::to_string(ASIO_VERSION / 100000) + "." +
                             std::to_string((ASIO_VERSION / 100) % 1000) + "." +
                             std::to_string(ASIO_VERSION % 100);
#endif
        finish_status(m, "", "builtin-posix-udp");
        mods.push_back(std::move(m));
    }

    // 2. Boost
    {
        ActivatorModuleStatus m;
        m.id = "boost";
        m.name = "Boost";
        m.reference_version = "1.83.0";
        m.license = "BSL-1.0";
        m.role = "Librerie C++ di sistema e utilita asincrone";
        m.debian_package = "libboost-system-dev";
#ifdef DANTE_HAVE_BOOST
        m.headers_compiled = true;
        m.detected_version = std::to_string(BOOST_VERSION / 100000) + "." +
                             std::to_string((BOOST_VERSION / 100) % 1000) + "." +
                             std::to_string(BOOST_VERSION % 100);
#endif
        finish_status(m, "", "builtin-cpp20-std");
        mods.push_back(std::move(m));
    }

    // 3. cURL
    {
        ActivatorModuleStatus m;
        m.id = "curl";
        m.name = "cURL";
        m.reference_version = "8.8.0";
        m.license = "curl";
        m.role = "Client HTTP/HTTPS per attivazioni e check aggiornamenti";
        m.debian_package = "libcurl4-openssl-dev";
#ifdef DANTE_HAVE_CURL
        m.headers_compiled = true;
        m.detected_version = curl_version();
#elif !defined(_WIN32)
        const auto& rt = curl_rt();
        if (rt.ok()) {
            m.runtime_so_found = true;
            m.runtime_so_path = rt.path;
            if (rt.version) m.detected_version = rt.version();
        }
#endif
        finish_status(m, "libcurl-dlopen", "unavailable");
        mods.push_back(std::move(m));
    }

    // 4. jansson
    {
        ActivatorModuleStatus m;
        m.id = "jansson";
        m.name = "jansson";
        m.reference_version = "2.13.1";
        m.license = "MIT";
        m.role = "Parser e validatore JSON primario";
        m.debian_package = "libjansson-dev";
#ifdef DANTE_HAVE_JANSSON
        m.headers_compiled = true;
        m.detected_version = JANSSON_VERSION;
#elif !defined(_WIN32)
        const auto& rt = jansson_rt();
        if (rt.ok()) {
            m.runtime_so_found = true;
            m.runtime_so_path = rt.path;
            if (rt.version_str) m.detected_version = rt.version_str();
        }
#endif
        finish_status(m, "jansson-dlopen", "builtin-rfc8259-json");
        mods.push_back(std::move(m));
    }

    // 5. jsoncpp
    {
        ActivatorModuleStatus m;
        m.id = "jsoncpp";
        m.name = "jsoncpp";
        m.reference_version = "1.9.5";
        m.license = "MIT";
        m.role = "Parser/serializzatore JSON C++";
        m.debian_package = "libjsoncpp-dev";
#ifdef DANTE_HAVE_JSONCPP
        m.headers_compiled = true;
        m.detected_version = JSONCPP_VERSION_STRING;
#elif !defined(_WIN32)
        m.runtime_so_path = probe_so_only({"libjsoncpp.so.25", "libjsoncpp.so.24", "libjsoncpp.so"});
        m.runtime_so_found = !m.runtime_so_path.empty();
#endif
        finish_status(m, "", "delegates-to-jansson-or-builtin");
        mods.push_back(std::move(m));
    }

    // 6. libsodium
    {
        ActivatorModuleStatus m;
        m.id = "libsodium";
        m.name = "libsodium";
        m.reference_version = "1.0.19";
        m.license = "ISC";
        m.role = "CSPRNG primario per sequence ID e token";
        m.debian_package = "libsodium-dev";
#ifdef DANTE_HAVE_LIBSODIUM
        m.headers_compiled = true;
        m.detected_version = sodium_version_string();
#elif !defined(_WIN32)
        const auto& rt = sodium_rt();
        if (rt.ok()) {
            m.runtime_so_found = true;
            m.runtime_so_path = rt.path;
            if (rt.version_string) m.detected_version = rt.version_string();
        }
#endif
        finish_status(m, "libsodium-dlopen", "builtin-dev-urandom");
        mods.push_back(std::move(m));
    }

    // 7. mDNSResponder
    {
        ActivatorModuleStatus m;
        m.id = "mdnsresponder";
        m.name = "mDNSResponder";
        m.reference_version = "379.27.1";
        m.license = "Apache-2.0";
        m.role = "Discovery Bonjour/DNS-SD rete locale";
        m.debian_package = "libavahi-compat-libdnssd-dev";
#ifdef DANTE_HAVE_DNSSD
        m.headers_compiled = true;
        m.detected_version = "dns_sd";
#elif !defined(_WIN32)
        m.runtime_so_path = probe_so_only({"libdns_sd.so.1", "libavahi-client.so.3"});
        m.runtime_so_found = !m.runtime_so_path.empty();
        if (m.runtime_so_path == "libavahi-client.so.3") m.detected_version = "avahi-compat";
#endif
        finish_status(m, "", "avahi-browse-and-raw-mdns");
        mods.push_back(std::move(m));
    }

    // 8. OpenSSL
    {
        ActivatorModuleStatus m;
        m.id = "openssl";
        m.name = "OpenSSL";
        m.reference_version = "3.3.1";
        m.license = "Apache-2.0";
        m.role = "TLS 1.3 e digest crittografici SHA-256 / SHA-1";
        m.debian_package = "libssl-dev";
#ifdef DANTE_HAVE_OPENSSL
        m.headers_compiled = true;
        m.detected_version = OpenSSL_version(OPENSSL_VERSION);
#elif !defined(_WIN32)
        const auto& rt = openssl_rt();
        if (rt.ok()) {
            m.runtime_so_found = true;
            m.runtime_so_path = rt.path;
            if (rt.openssl_version) m.detected_version = rt.openssl_version(0);
        }
#endif
        finish_status(m, "openssl-dlopen", "builtin-fips-sha256");
        mods.push_back(std::move(m));
    }

    // 9. WebSocket++
    {
        ActivatorModuleStatus m;
        m.id = "websocketpp";
        m.name = "WebSocket++";
        m.reference_version = "0.8.2";
        m.license = "BSD-3-Clause";
        m.role = "Handshake/protocollo WebSocket RFC-6455 (SHA-1 via OpenSSL)";
        m.debian_package = "libwebsocketpp-dev";
#ifdef DANTE_HAVE_WEBSOCKETPP
        m.headers_compiled = true;
        m.detected_version = std::to_string(websocketpp::major_version) + "." +
                             std::to_string(websocketpp::minor_version) + "." +
                             std::to_string(websocketpp::patch_version);
#endif
#if !defined(_WIN32)
        const bool has_ssl = openssl_rt().ok();
#else
        const bool has_ssl = false;
#endif
        finish_status(m, "", has_ssl ? "rfc6455-with-openssl-dlopen" : "builtin-rfc6455-handshake");
        mods.push_back(std::move(m));
    }

    // 10. zlib
    {
        ActivatorModuleStatus m;
        m.id = "zlib";
        m.name = "zlib";
        m.reference_version = "1.2.11";
        m.license = "Zlib";
        m.role = "Compressione e decompressione DEFLATE reale";
        m.debian_package = "zlib1g-dev";
#ifdef DANTE_HAVE_ZLIB
        m.headers_compiled = true;
        m.detected_version = zlibVersion();
#elif !defined(_WIN32)
        const auto& rt = zlib_rt();
        if (rt.ok()) {
            m.runtime_so_found = true;
            m.runtime_so_path = rt.path;
            if (rt.version) m.detected_version = rt.version();
        }
#endif
        finish_status(m, "zlib-dlopen", "builtin-uncompressed-envelope");
        mods.push_back(std::move(m));
    }

    return mods;
}

json::Value modules_summary_json() {
    auto mods = inspect_modules();
    int compiled = 0;
    int runtime_so = 0;
    int active_native_or_dlopen = 0;
    for (const auto& m : mods) {
        if (m.headers_compiled) {
            ++compiled;
            ++active_native_or_dlopen;
        } else if (m.active_backend.find("dlopen") != std::string::npos) {
            ++runtime_so;
            ++active_native_or_dlopen;
        } else if (m.runtime_so_found) {
            ++runtime_so;
        }
    }
    json::Value out = json::Value::object();
    out["total"] = static_cast<int>(mods.size());
    out["compiledIn"] = compiled;
    out["runtimeSoPresent"] = runtime_so;
    out["activeExternalBackends"] = active_native_or_dlopen;
    out["builtinFallback"] = static_cast<int>(mods.size()) - active_native_or_dlopen;
    return out;
}

json::Value modules_report_json() {
    auto mods = inspect_modules();
    json::Value arr = json::Value::array();
    int compiled = 0;
    int runtime_so = 0;
    int active_external = 0;
    for (const auto& m : mods) {
        if (m.headers_compiled) {
            ++compiled;
            ++active_external;
        } else if (m.active_backend.find("dlopen") != std::string::npos) {
            ++runtime_so;
            ++active_external;
        } else if (m.runtime_so_found) {
            ++runtime_so;
        }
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
        arr.push_back(std::move(o));
    }

    json::Value out = json::Value::object();
    out["profile"] = "CLI Dante Activator (Linux x86_64)";
    out["sourceUrl"] = AUDINATE_LICENSES_URL;
    out["totalCount"] = static_cast<int>(mods.size());
    out["compiledInCount"] = compiled;
    out["runtimeSoCount"] = runtime_so;
    out["activeExternalBackends"] = active_external;
    out["modules"] = std::move(arr);
    return out;
}

std::string sha256_hex(const uint8_t* data, size_t len, std::string* backend_out) {
#ifdef DANTE_HAVE_OPENSSL
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int dlen = 0;
    if (EVP_Digest(data, len, digest, &dlen, EVP_sha256(), nullptr) == 1 && dlen == 32) {
        if (backend_out) *backend_out = "openssl";
        return bytes_to_hex(digest, dlen);
    }
#elif !defined(_WIN32)
    const auto& rt = openssl_rt();
    if (rt.ok()) {
        unsigned char digest[64]{};
        unsigned int dlen = 0;
        if (rt.evp_digest(data, len, digest, &dlen, rt.evp_sha256(), nullptr) == 1 && dlen == 32) {
            if (backend_out) *backend_out = "openssl-dlopen";
            return bytes_to_hex(digest, dlen);
        }
    }
#endif
    if (backend_out) *backend_out = "builtin-fips-sha256";
    return update::sha256_hex_builtin(data, len);
}

std::string sha256_hex(const std::string& input, std::string* backend_out) {
    return sha256_hex(reinterpret_cast<const uint8_t*>(input.data()), input.size(), backend_out);
}

bool csprng_bytes(uint8_t* out, size_t len, std::string* backend_out) {
    if (!out || len == 0) return false;
#ifdef DANTE_HAVE_LIBSODIUM
    if (sodium_init() >= 0) {
        randombytes_buf(out, len);
        if (backend_out) *backend_out = "libsodium";
        return true;
    }
#elif !defined(_WIN32)
    const auto& rt = sodium_rt();
    if (rt.ok()) {
        rt.randombytes_buf(out, len);
        if (backend_out) *backend_out = "libsodium-dlopen";
        return true;
    }
#endif
    std::ifstream urandom("/dev/urandom", std::ios::binary);
    if (urandom) {
        urandom.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(len));
        if (urandom.gcount() == static_cast<std::streamsize>(len)) {
            if (backend_out) *backend_out = "dev-urandom";
            return true;
        }
    }
    return false;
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
    std::string val_err;
    if (!validate_https_url(url, &val_err)) {
        res.error = val_err;
        res.backend = "validator";
        return res;
    }
    long tout = static_cast<long>(std::clamp(timeout_sec, 1, 60));
#ifdef DANTE_HAVE_CURL
    res.backend = "libcurl";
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
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    CURLcode rc = curl_easy_perform(curl);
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
#elif !defined(_WIN32)
    const auto& rt = curl_rt();
    if (!rt.ok()) {
        res.backend = "unavailable";
        res.error = "libcurl non disponibile.";
        return res;
    }
    res.backend = "libcurl-dlopen";
    void* curl = rt.easy_init();
    if (!curl) {
        res.error = "Impossibile inizializzare libcurl.";
        return res;
    }
    static constexpr int kOptWriteData = 10001;
    static constexpr int kOptUrl = 10002;
    static constexpr int kOptUserAgent = 10018;
    static constexpr int kOptWriteFn = 20011;
    static constexpr int kOptTimeout = 13;
    static constexpr int kOptFollowLoc = 52;
    static constexpr int kOptMaxRedirs = 68;
    static constexpr int kOptSslVerifyPeer = 64;
    static constexpr int kOptSslVerifyHost = 81;
    static constexpr int kOptProtocols = 181;
    static constexpr long kProtoHttps = 2L;
    static constexpr int kInfoResponseCode = 0x200002;

    rt.easy_setopt(curl, kOptUrl, url.c_str());
    rt.easy_setopt(curl, kOptUserAgent, "dante-control-linux-cpp/1.0");
    rt.easy_setopt(curl, kOptWriteFn, curl_write_cb);
    rt.easy_setopt(curl, kOptWriteData, &res.body);
    rt.easy_setopt(curl, kOptTimeout, tout);
    rt.easy_setopt(curl, kOptFollowLoc, 1L);
    rt.easy_setopt(curl, kOptMaxRedirs, 3L);
    rt.easy_setopt(curl, kOptSslVerifyPeer, 1L);
    rt.easy_setopt(curl, kOptSslVerifyHost, 2L);
    rt.easy_setopt(curl, kOptProtocols, kProtoHttps);
    int rc = rt.easy_perform(curl);
    if (rc == 0) {
        long code = 0;
        rt.easy_getinfo(curl, kInfoResponseCode, &code);
        res.status_code = static_cast<int>(code);
        res.ok = (code >= 200 && code < 300);
    } else {
        res.error = rt.easy_strerror(rc);
    }
    rt.easy_cleanup(curl);
    return res;
#else
    (void)tout;
    res.backend = "unavailable";
    res.error = "libcurl non disponibile.";
    return res;
#endif
}

JsonCheckResult jansson_validate_json(const std::string& raw_json) {
    JsonCheckResult res;
#ifdef DANTE_HAVE_JANSSON
    res.backend = "jansson";
    json_error_t err{};
    json_t* root = json_loadb(raw_json.data(), raw_json.size(), JSON_DECODE_ANY, &err);
    if (!root) {
        res.error = err.text;
        return res;
    }
    char* dumped = json_dumps(root, JSON_COMPACT | JSON_SORT_KEYS);
    if (dumped) {
        res.normalized = dumped;
        std::free(dumped);
    }
    json_decref(root);
    res.ok = true;
    return res;
#elif !defined(_WIN32)
    const auto& rt = jansson_rt();
    if (rt.ok()) {
        res.backend = "jansson-dlopen";
        JanssonErrorAbi err{};
        static constexpr size_t kDecodeAny = 0x4;
        static constexpr size_t kCompact = 0x20;
        static constexpr size_t kSortKeys = 0x80;
        void* root = rt.loadb(raw_json.data(), raw_json.size(), kDecodeAny, &err);
        if (!root) {
            res.error = err.text;
            return res;
        }
        char* dumped = rt.dumps(root, kCompact | kSortKeys);
        if (dumped) {
            res.normalized = dumped;
            std::free(dumped);
        }
        rt.del(root);
        res.ok = true;
        return res;
    }
#endif
    res.backend = "builtin-rfc8259-json";
    auto p = json::parse_builtin(raw_json);
    res.ok = p.ok;
    if (p.ok) res.normalized = p.value.dump(false);
    else res.error = p.error;
    return res;
}

JsonCheckResult jsoncpp_roundtrip_json(const std::string& raw_json) {
    JsonCheckResult res;
#ifdef DANTE_HAVE_JSONCPP
    res.backend = "jsoncpp";
    Json::CharReaderBuilder rb;
    Json::Value root;
    std::string errs;
    std::istringstream iss(raw_json);
    if (!Json::parseFromStream(rb, iss, &root, &errs)) {
        res.error = errs;
        return res;
    }
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    res.normalized = Json::writeString(wb, root);
    res.ok = true;
    return res;
#else
    return jansson_validate_json(raw_json);
#endif
}

BinaryResult zlib_compress(const std::vector<uint8_t>& input) {
    BinaryResult res;
#ifdef DANTE_HAVE_ZLIB
    res.backend = "zlib";
    uLongf bound = compressBound(static_cast<uLong>(input.size()));
    res.data.resize(bound);
    int rc = compress2(res.data.data(), &bound, input.data(), static_cast<uLong>(input.size()), Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        res.error = "zlib compress2 failed (" + std::to_string(rc) + ")";
        res.data.clear();
        return res;
    }
    res.data.resize(bound);
    res.ok = true;
    return res;
#elif !defined(_WIN32)
    const auto& rt = zlib_rt();
    if (rt.ok()) {
        res.backend = "zlib-dlopen";
        unsigned long bound = rt.compress_bound(static_cast<unsigned long>(input.size()));
        res.data.resize(bound);
        int rc = rt.compress2(res.data.data(), &bound, input.data(), static_cast<unsigned long>(input.size()), -1);
        if (rc != 0) {
            res.error = "zlib compress2 failed (" + std::to_string(rc) + ")";
            res.data.clear();
            return res;
        }
        res.data.resize(bound);
        res.ok = true;
        return res;
    }
#endif
    res.backend = "builtin-uncompressed-envelope";
    res.data = input;
    res.ok = true;
    return res;
}

BinaryResult zlib_decompress(const std::vector<uint8_t>& compressed, size_t max_output_bytes) {
    BinaryResult res;
#ifdef DANTE_HAVE_ZLIB
    res.backend = "zlib";
    size_t cap = std::min(max_output_bytes, std::max<size_t>(1024, compressed.size() * 8));
    for (int attempt = 0; attempt < 6; ++attempt) {
        res.data.resize(cap);
        uLongf out_len = static_cast<uLongf>(cap);
        int rc = uncompress(res.data.data(), &out_len, compressed.data(), static_cast<uLong>(compressed.size()));
        if (rc == Z_OK) {
            res.data.resize(out_len);
            res.ok = true;
            return res;
        }
        if (rc != Z_BUF_ERROR || cap >= max_output_bytes) {
            res.error = "zlib uncompress failed (" + std::to_string(rc) + ")";
            res.data.clear();
            return res;
        }
        cap = std::min(max_output_bytes, cap * 2);
    }
    return res;
#elif !defined(_WIN32)
    const auto& rt = zlib_rt();
    if (rt.ok()) {
        res.backend = "zlib-dlopen";
        size_t cap = std::min(max_output_bytes, std::max<size_t>(1024, compressed.size() * 8));
        for (int attempt = 0; attempt < 6; ++attempt) {
            res.data.resize(cap);
            unsigned long out_len = static_cast<unsigned long>(cap);
            int rc = rt.uncompress(res.data.data(), &out_len, compressed.data(), static_cast<unsigned long>(compressed.size()));
            if (rc == 0) {
                res.data.resize(out_len);
                res.ok = true;
                return res;
            }
            if (rc != -5 /* Z_BUF_ERROR */ || cap >= max_output_bytes) {
                res.error = "zlib uncompress failed (" + std::to_string(rc) + ")";
                res.data.clear();
                return res;
            }
            cap = std::min(max_output_bytes, cap * 2);
        }
        return res;
    }
#endif
    (void)max_output_bytes;
    res.backend = "builtin-uncompressed-envelope";
    res.data = compressed;
    res.ok = true;
    return res;
}

std::string websocket_accept_key(const std::string& client_key) {
    static constexpr const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = client_key + kGuid;
#ifdef DANTE_HAVE_OPENSSL
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int dlen = 0;
    if (EVP_Digest(combined.data(), combined.size(), digest, &dlen, EVP_sha1(), nullptr) == 1 && dlen == 20) {
        return base64_encode(digest, dlen);
    }
#elif !defined(_WIN32)
    const auto& rt = openssl_rt();
    if (rt.ok()) {
        unsigned char digest[64]{};
        unsigned int dlen = 0;
        if (rt.evp_digest(combined.data(), combined.size(), digest, &dlen, rt.evp_sha1(), nullptr) == 1 && dlen == 20) {
            return base64_encode(digest, dlen);
        }
    }
#endif
    auto digest = sha1_digest_builtin(reinterpret_cast<const uint8_t*>(combined.data()), combined.size());
    return base64_encode(digest.data(), digest.size());
}

AsioProbeResult asio_udp_exchange(const std::string& ip, uint16_t port, const std::vector<uint8_t>& tx, int timeout_ms) {
    AsioProbeResult res;
    if (!wire::is_allowed_dante_target_ip(ip)) {
        res.error = "Indirizzo IPv4 destinazione non consentito.";
        return res;
    }
#ifdef DANTE_HAVE_ASIO
    res.backend = "asio";
    try {
        auto t0 = std::chrono::steady_clock::now();
        asio::io_context io;
        asio::ip::udp::socket sock(io, asio::ip::udp::v4());
        asio::ip::udp::endpoint target(asio::ip::make_address_v4(ip), port);
        asio::steady_timer timer(io, std::chrono::milliseconds(std::clamp(timeout_ms, 50, 5000)));
        bool done = false;
        std::vector<uint8_t> buf(2048);
        asio::ip::udp::endpoint sender;

        sock.send_to(asio::buffer(tx), target);
        sock.async_receive_from(asio::buffer(buf), sender, [&](std::error_code ec, std::size_t n) {
            if (!ec && !done) {
                done = true;
                timer.cancel();
                buf.resize(n);
                res.rx_bytes = std::move(buf);
                res.ok = true;
                res.rtt_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            } else if (ec && !done && ec != asio::error::operation_aborted) {
                done = true;
                timer.cancel();
                res.error = ec.message();
            }
        });
        timer.async_wait([&](std::error_code ec) {
            if (!ec && !done) {
                done = true;
                res.timed_out = true;
                sock.cancel();
                res.error = "timeout";
            }
        });
        io.run();
        return res;
    } catch (const std::exception& e) {
        res.error = e.what();
        return res;
    }
#else
    res.backend = "builtin-posix-udp";
    auto ex = net::udp_exchange(ip, port, tx, timeout_ms);
    res.rtt_ms = ex.rtt_ms;
    if (ex.status == net::ExchangeResult::Status::Reply) {
        res.ok = true;
        res.rx_bytes = std::move(ex.rx_bytes);
    } else if (ex.status == net::ExchangeResult::Status::Timeout) {
        res.timed_out = true;
        res.error = "timeout";
    } else {
        res.error = ex.error_message;
    }
    return res;
#endif
}

std::string boost_backend_info() {
#ifdef DANTE_HAVE_BOOST
    return "boost-" + std::to_string(BOOST_VERSION / 100000) + "." +
           std::to_string((BOOST_VERSION / 100) % 1000) + "." +
           std::to_string(BOOST_VERSION % 100);
#else
    return "builtin-cpp20-std";
#endif
}

DnssdBrowseResult dnssd_browse_services(const std::string& regtype, int timeout_ms) {
    DnssdBrowseResult res;
#ifdef DANTE_HAVE_DNSSD
    (void)timeout_ms;
    DNSServiceRef ref = nullptr;
    auto cb = [](DNSServiceRef, DNSServiceFlags, uint32_t, DNSServiceErrorType err,
                 const char* name, const char* type, const char*, void* ctx) {
        if (err != kDNSServiceErr_NoError || !name || !ctx) return;
        auto* list = static_cast<std::vector<wire::DiscoveredMdnsService>*>(ctx);
        wire::DiscoveredMdnsService svc;
        svc.instance_name = name;
        svc.service = type ? type : "";
        list->push_back(std::move(svc));
    };
    if (DNSServiceBrowse(&ref, 0, 0, regtype.c_str(), nullptr, cb, &res.services) == kDNSServiceErr_NoError && ref) {
        res.supported = true;
        DNSServiceRefDeallocate(ref);
        res.note = "DNS-SD browse inizializzato via mDNSResponder/dns_sd.";
    } else {
        res.note = "mDNSResponder/Avahi daemon non raggiungibile via dns_sd.";
    }
    return res;
#else
    (void)regtype;
    (void)timeout_ms;
    res.supported = false;
    res.note = "Header dns_sd.h non presenti in build: uso avahi-browse e mDNS UDP raw.";
    return res;
#endif
}

} // namespace dante::activator
