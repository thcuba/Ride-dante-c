# Open-Source Notices and Licenses (CLI Dante Activator Profile - Linux x86_64)

The C++20 backend (`cpp/`) adopts the **10 open-source modules** documented by Audinate for "CLI Dante Activator (Linux x86_64)":

<https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>

Each module is downloaded from pinned upstream sources, verified with SHA-256, and statically compiled by `cpp/scripts/build-activator-deps.sh` (no system `-dev` packages, no `dlopen`, no built-in fallbacks: `cpp/src/activator_modules.cpp` fails to compile with `#error` if any module is missing).

| Module | Reference Version | License (SPDX) | Upstream (pinned tarball) | Tarball SHA-256 | Actual Role in the Project |
| --- | --- | --- | --- | --- | --- |
| **asio** | `1.18.1` | `BSL-1.0` | <https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-18-1.tar.gz> | `39c721b987b7a0d2fea2ee64310bd128cd8cc10f43481604d18cb2d8b342fd40` | Asynchronous I/O and timers in `asio_udp_exchange` (`include/dante/activator_modules.hpp`) |
| **Boost** | `1.83.0` | `BSL-1.0` | <https://archives.boost.io/release/1.83.0/source/boost_1_83_0.tar.gz> | `c0685b68dd44cc46574cce86c4e17c0f611b15e195be9848dfd0769a0a207628` | `boost::system::error_code`/`errc` used by Asio with `ASIO_ENABLE_BOOST`, `BOOST_VERSION` in `boost_backend_info()` |
| **cURL** | `8.8.0` | `curl` | <https://github.com/curl/curl/releases/download/curl-8_8_0/curl-8.8.0.tar.gz> | `77c0e1cd35ab5b45b659645a93b46d660224d0024f1185e8a95cdb27ae3d787d` | Static HTTPS client in `https_get()` (`libcurl-static` backend, `CURLOPT_PROTOCOLS_STR "https"`) |
| **jansson** | `2.13.1` | `MIT` | <https://github.com/akheron/jansson/releases/download/v2.13.1/jansson-2.13.1.tar.gz> | `f4f377da17b10201a60c1108613e78ee15df6b12016b116b6de42209f47a474f` | First stage of strict JSON validation/round-trip (`json_loadb` with `JSON_REJECT_DUPLICATES`) in `json.cpp` and `jansson_validate_json()` |
| **jsoncpp** | `1.9.5` | `MIT` | <https://github.com/open-source-parsers/jsoncpp/archive/refs/tags/1.9.5.tar.gz> | `f409856e5920c18d0c2fb85276e24ee607d2a09b5e7d5f0a371368903c275da2` | Second stage of strict JSON validation/round-trip (`CharReaderBuilder`/`StreamWriterBuilder`) in `json.cpp` and `jsoncpp_roundtrip_json()` |
| **libsodium** | `1.0.19` | `ISC` | <https://github.com/jedisct1/libsodium/releases/download/1.0.19-RELEASE/libsodium-1.0.19.tar.gz> | `018d79fe0a045cca07331d37bd0cb57b2e838c51bc48fd837a1472e50068bbea` | CSPRNG (`sodium_init` + `randombytes_buf`) in `csprng_bytes()` and for ARC/ConMon sequence numbers |
| **mDNSResponder** | `379.27.1` | `Apache-2.0` | <https://github.com/apple-oss-distributions/mDNSResponder/archive/refs/tags/mDNSResponder-379.27.1.tar.gz> | `b2abe11a181c565fa3af57853cd5b054e3bf9ea5b1df528cee674ce65e80cd32` | In-process embedded DNS-SD core (`mDNSCore` + `mDNSPosix` + bridge `src/mdns_embedded_bridge.c`): `_netaudio-arc._udp` browse, service resolution, TXT decoding |
| **OpenSSL** | `3.3.1` | `Apache-2.0` | <https://github.com/openssl/openssl/releases/download/openssl-3.3.1/openssl-3.3.1.tar.gz> | `777cd596284c883375a2a7a11bf5d2786fc5413255efab20c50d6ffe6d020b7e` | SHA-256 via `EVP_Digest` (`sha256_hex`) and TLS provider for static cURL |
| **WebSocket++** | `0.8.2` | `BSD-3-Clause` | <https://github.com/zaphoyd/websocketpp/archive/refs/tags/0.8.2.tar.gz> | `6ce889d85ecdc2d8fa07408d6787e7352510750daa66b5ad44aacb47bea76755` | `websocketpp::sha1` + `websocketpp::base64` in `websocket_accept_key()` (RFC-6455 handshake) |
| **zlib** | `1.2.11` | `Zlib` | <https://github.com/madler/zlib/archive/refs/tags/v1.2.11.tar.gz> | `629380c90a77b964d896ed37163f5c3a34f6e6d897311f1df2a7016355c45eff` | `compress2`/`deflateInit2`/`inflateInit2` for HTTP `gzip`/`deflate` negotiation, `zlib_compress`, `zlib_gzip_compress`, `zlib_deflate_compress`, `zlib_decompress` |

## Build Modes

1. **Fetch and build pinned dependencies** (one-time, requires network or `DEPS_TARBALL_DIR` containing the tarballs):
   ```bash
   make -C cpp deps
   ```
   or `bash cpp/scripts/build-activator-deps.sh`. Artifacts are placed in `cpp/build/.deps/prefix` (`libssl.a`, `libcrypto.a`, `libz.a`, `libcurl.a`, `libjansson.a`, `libjsoncpp.a`, `libsodium.a`, `libmdnsresponder_embedded.a`, headers under `include/`).
   `make -C cpp deps-check` verifies only the presence and SHA-256 of the cached tarballs.
2. **Build and test the controller**:
   ```bash
   make -C cpp
   make -C cpp test
   ./cpp/build/dante_control_linux --modules
   ```
3. **CMake** (runs the dependency script automatically):
   ```bash
   cmake -S cpp -B cpp/build
   cmake --build cpp/build
   ctest --test-dir cpp/build --output-on-failure
   ```
4. **Build tools on Debian/Ubuntu**: `sudo ./cpp/scripts/install-deps-debian.sh` installs only the tools needed to compile the 10 modules from source (`build-essential`, `cmake`, `ninja-build`, `perl`, `curl`, `ca-certificates`, `pkg-config`).

> Note: the C++ controller does not require `avahi-daemon`, `avahi-utils`, or `libavahi-compat-libdnssd-dev`; the legacy Node server (`server.ts`) retains its `avahi-browse`/raw mDNS path for compatibility.

## Interoperability References and Credits (ARC / ConMon Layout Table)

See `docs/PROTOCOL_LAYOUTS.md` for the full version table, offset conventions, and ports.

- **NetAudio / `chris-ritsen/network-audio-controller`** (author: Chris Ritsen) — <https://github.com/chris-ritsen/network-audio-controller> — **Unlicense** (public domain). Reference for the fallback strategy to the nearest known layout version (`<=` advertised version) and the separation between ARC and ConMon domains.
- **OpenVirtualSoundcard (`docs/PROTOCOL.md`)** — <https://github.com/armio/OpenVirtualSoundcard> — upstream repository license **GPL-3.0-or-later**. Consulted exclusively as a **documentary informational reference** (no GPL code copied) for offset conventions (`p`, `c = p - 10`, `r = p - 24`, absolute `u16` pointers), 10-byte ARC header versions (`0x2729`, `0x27FF`, `0x2809`), and service UDP ports (`8700`, `8702`, `8800`).
