# Dante Control Linux & AES67 Virtual Soundcard (C++20)

**C++20** backend built on the **10 open-source modules** from Audinate's official "CLI Dante Activator (Linux x86_64)" profile (<https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>). Every module is downloaded from pinned upstream sources, verified with SHA-256, and statically linked: no `dlopen`, no auto-detection of system headers, and no built-in fallbacks.

## Adopted Open-Source Modules

| Module | Version | License | Actual Role in the Backend |
| --- | --- | --- | --- |
| asio | 1.18.1 | BSL-1.0 | Asynchronous `asio_udp_exchange` (with `ASIO_ENABLE_BOOST`) |
| Boost | 1.83.0 | BSL-1.0 | `boost::system::error_code` for Asio, `boost_backend_info()` |
| cURL | 8.8.0 | curl | Static HTTPS `https_get()` with URL validation |
| jansson | 2.13.1 | MIT | Strict JSON parsing/validation (stage 1) |
| jsoncpp | 1.9.5 | MIT | Strict JSON parsing/round-trip (stage 2) |
| libsodium | 1.0.19 | ISC | CSPRNG (`randombytes_buf`) for nonces and sequence numbers |
| mDNSResponder | 379.27.1 | Apache-2.0 | Embedded DNS-SD core (`mDNSCore` + `mDNSPosix`): `_netaudio-arc._udp` browse |
| OpenSSL | 3.3.1 | Apache-2.0 | SHA-256 (`EVP_Digest`) and TLS for static cURL |
| WebSocket++ | 0.8.2 | BSD-3-Clause | `sha1` + `base64` for `Sec-WebSocket-Accept` |
| zlib | 1.2.11 | Zlib | HTTP `gzip`/`deflate` and compression/decompression helpers |

Version details, upstream URLs, and SHA-256 digests: `THIRD_PARTY_NOTICES.md`. The `scripts/build-activator-deps.sh` script (supporting `--check` and `--force`) builds everything into `cpp/build/.deps/prefix`. `src/activator_modules.cpp` enforces at compile time via `#error` that all modules are present.

## Compiled Binaries

- `build/dante_control_linux` - HTTP/REST backend, Dante protocol engine (ARC, ConMon, mDNS/DNS-SD via embedded mDNSResponder), subnet scanner, XML/JSON preset management, and CLI mode. Default: port `3000`.
- `build/aes67_vsoundcard` - Standalone AES67 RTP engine (L16/L24), SAP/SDP, peak/RMS dBFS PCM metering, RFC-3550 jitter calculation, PipeWire/aes67-daemon/ptp4l/WineASIO/FlexASIO config generators, and optional ARC/ConMon bridge. Default: port `3001`.
- `build/dante_tests` - Unit tests and live loopback test suite (ARC + ConMon + RTP TX->RX, HTTP gzip/deflate negotiation, Asio UDP, embedded mDNSResponder, pinned modules).

Both servers also automatically serve the compiled static frontends (`dist/` and `packages/virtual-soundcard/dist/`).

## Build and Test (Linux x86_64)

Prerequisites: Linux x86_64 with C++20 `gcc`/`g++`, `make`, `cmake` >= 3.16, `ninja-build`, `perl`, `tar`, `sha256sum`, and `curl` or `wget`. On Debian/Ubuntu: `sudo apt-get install build-essential cmake ninja-build perl tar curl ca-certificates` (or `sudo ./scripts/install-deps-debian.sh`).

### With Make
```bash
make -C cpp deps        # download, SHA-256 verify, and build the 10 pinned modules
make -C cpp             # build controller, virtual soundcard, and tests
make -C cpp test        # run ./cpp/build/dante_tests
make -C cpp deps-check  # check only the cached pinned tarballs
```

### With CMake
```bash
cmake -S cpp -B cpp/build
cmake --build cpp/build
ctest --test-dir cpp/build --output-on-failure
```
The dependency script runs automatically during configuration (can be disabled with `-DDANTE_BUILD_DEPS=OFF` only if `libssl.a`, `libcrypto.a`, `libz.a`, `libcurl.a`, `libjansson.a`, `libjsoncpp.a`, `libsodium.a`, `libmdnsresponder_embedded.a`, and the headers are already present in `DANTE_DEPS_PREFIX`).

### Root npm Scripts
```bash
npm run build:cpp
npm run test:cpp
npm run start:cpp
```

## Quick Start

```bash
# Main controller (port 3000)
./cpp/build/dante_control_linux --port 3000

# Standalone AES67 virtual soundcard (port 3001)
./cpp/build/aes67_vsoundcard --port 3001

# Direct CLI commands
./cpp/build/dante_control_linux --interfaces
./cpp/build/dante_control_linux --scan 192.168.1.0/24
./cpp/build/dante_control_linux --probe 127.0.0.1 14440
./cpp/build/dante_control_linux --sync 127.0.0.1 14440
./cpp/build/dante_control_linux --telemetry 127.0.0.1 18700
./cpp/build/dante_control_linux --discover
./cpp/build/dante_control_linux --modules
```

## DNS-SD / mDNS Discovery

Discovery in the C++ controller runs **in-process** using the statically compiled Apple mDNSResponder 379.27.1 core (`mDNSCore` + `mDNSPosix`) via the `include/dante/mdns_embedded_bridge.h` / `src/mdns_embedded_bridge.c` bridge. No `avahi-daemon`, `avahi-utils`, D-Bus, or `libavahi-compat-libdnssd-dev` is required.

- `POST /api/dante/mdns-browse` and `--discover` report `backend: "mdnsresponder-embedded"` and `dnssdBackend: "mdnsresponder-embedded"`.
- `GET /api/activator/modules` (and `--modules`) exposes the real status of the 10 modules: `availability: "compiled-in"`, runtime-detected version, reference version, pinned SHA-256, and upstream URL.

## Main Endpoints

- **Controller**: `GET /api/health`, `GET /api/activator/modules`, `GET /api/network/interfaces`, `POST /api/network/scan`, `GET|POST /api/presets`, `DELETE /api/presets/:id`, `POST /api/dante/probe`, `POST /api/dante/mdns-browse`, `POST /api/dante/discover`, `POST /api/dante/subnet-scan`, `POST /api/dante/sync-device`, `POST /api/dante/telemetry`, `POST /api/dante/arc-send`
- **Virtual Soundcard**: `GET /api/vsoundcard/status`, `POST /api/vsoundcard/config`, `POST /api/vsoundcard/start`, `POST /api/vsoundcard/stop`, `POST /api/vsoundcard/sap-announce`, `DELETE /api/vsoundcard/discovered`
- **Update**: `GET /api/update/status`, `GET /api/update/check`, `POST /api/update/install` (loopback only)
