# C++20 Activator Backend (`cpp/`)

The `cpp/` directory contains the C++20 controller (`dante_control_linux`), the standalone AES67 Virtual Soundcard engine (`aes67_vsoundcard`), and the test suite (`dante_tests`). It genuinely adopts and links the **10 open-source modules** listed by Audinate for the *CLI Dante Activator (Linux x86_64)* reference profile: <https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>.

| Module | Pinned version | License | Actual usage in `cpp/` |
| --- | --- | --- | --- |
| asio | 1.18.1 | BSL-1.0 | Async UDP exchange over Boost.System (`ASIO_ENABLE_BOOST`) |
| Boost | 1.83.0 | BSL-1.0 | `boost::system::error_code`/`errc` used by Asio |
| cURL | 8.8.0 | curl | Static HTTPS client (`https_get`) restricted to HTTPS-only |
| jansson | 2.13.1 | MIT | Strict JSON validation (stage 1, duplicate keys rejected) |
| jsoncpp | 1.9.5 | MIT | Strict JSON round-trip (stage 2) |
| libsodium | 1.0.19 | ISC | CSPRNG (`randombytes_buf`) for nonces and sequence numbers |
| mDNSResponder | 379.27.1 | Apache-2.0 | Embedded DNS-SD browse/resolve (`mDNSCore` + `mDNSPosix`) for `_netaudio-arc._udp`, replacing Avahi |
| OpenSSL | 3.3.1 | Apache-2.0 | SHA-256 via `EVP_Digest` and TLS for static cURL |
| WebSocket++ | 0.8.2 | BSD-3-Clause | `sha1` + `base64` for RFC-6455 `Sec-WebSocket-Accept` |
| zlib | 1.2.11 | Zlib | HTTP `gzip`/`deflate` content negotiation + compress/inflate helpers |

## Pinned Modules

`make -C cpp deps` downloads each pinned upstream tarball, verifies its SHA-256 digest, and builds static libraries/headers into `cpp/build/.deps/prefix`. There is **no `dlopen`**, **no system `-dev` package auto-detection**, and **no built-in fallback**: `cpp/src/activator_modules.cpp` fails at compile time (`#error`) if any module is missing, and `dante_control_linux --modules` (or `GET /api/activator/modules`) reports every module as `compiled-in` with its detected runtime version, reference version, pinned SHA-256, and upstream URL.

## Commands

```bash
# Linux x86_64: compilers + make/cmake/ninja/perl (no -dev packages for the 10 modules)
sudo bash cpp/scripts/install-deps-debian.sh
make -C cpp deps      # download + SHA-256 verify + static build of the 10 pinned modules
make -C cpp           # dante_control_linux, aes67_vsoundcard, dante_tests
make -C cpp test      # module checks, zlib HTTP negotiation, Asio UDP, embedded mDNSResponder
./cpp/build/dante_control_linux --modules
./cpp/build/dante_control_linux --discover
```

Full build, API, and CMake documentation: [`cpp/README.md`](../cpp/README.md); licenses, upstream URLs, and SHA-256 digests: [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md).
