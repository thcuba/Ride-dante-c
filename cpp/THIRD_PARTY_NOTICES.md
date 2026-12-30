# Avvisi e Licenze Open Source (Profilo CLI Dante Activator - Linux x86_64)

Il backend C++20 (`cpp/`) adotta i **10 moduli open source** documentati da Audinate per "CLI Dante Activator (Linux x86_64)":

<https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>

Ogni modulo viene scaricato da sorgenti upstream pinned, verificato con SHA-256 e compilato staticamente da `cpp/scripts/build-activator-deps.sh` (nessun pacchetto `-dev` di sistema, nessun `dlopen`, nessun fallback integrato: `cpp/src/activator_modules.cpp` fallisce in compilazione con `#error` se uno dei moduli non e' presente).

| Modulo | Versione di riferimento | Licenza (SPDX) | Upstream (tarball pinned) | SHA-256 tarball | Ruolo effettivo nel progetto |
| --- | --- | --- | --- | --- | --- |
| **asio** | `1.18.1` | `BSL-1.0` | <https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-18-1.tar.gz> | `39c721b987b7a0d2fea2ee64310bd128cd8cc10f43481604d18cb2d8b342fd40` | I/O asincrono e timer in `asio_udp_exchange` (`include/dante/activator_modules.hpp`) |
| **Boost** | `1.83.0` | `BSL-1.0` | <https://archives.boost.io/release/1.83.0/source/boost_1_83_0.tar.gz> | `c0685b68dd44cc46574cce86c4e17c0f611b15e195be9848dfd0769a0a207628` | `boost::system::error_code`/`errc` usati da Asio con `ASIO_ENABLE_BOOST`, `BOOST_VERSION` in `boost_backend_info()` |
| **cURL** | `8.8.0` | `curl` | <https://github.com/curl/curl/releases/download/curl-8_8_0/curl-8.8.0.tar.gz> | `77c0e1cd35ab5b45b659645a93b46d660224d0024f1185e8a95cdb27ae3d787d` | Client HTTPS statico in `https_get()` (backend `libcurl-static`, `CURLOPT_PROTOCOLS_STR "https"`) |
| **jansson** | `2.13.1` | `MIT` | <https://github.com/akheron/jansson/releases/download/v2.13.1/jansson-2.13.1.tar.gz> | `f4f377da17b10201a60c1108613e78ee15df6b12016b116b6de42209f47a474f` | Primo stadio di validazione/round-trip JSON rigoroso (`json_loadb` con `JSON_REJECT_DUPLICATES`) in `json.cpp` e `jansson_validate_json()` |
| **jsoncpp** | `1.9.5` | `MIT` | <https://github.com/open-source-parsers/jsoncpp/archive/refs/tags/1.9.5.tar.gz> | `f409856e5920c18d0c2fb85276e24ee607d2a09b5e7d5f0a371368903c275da2` | Secondo stadio di validazione/round-trip JSON rigoroso (`CharReaderBuilder`/`StreamWriterBuilder`) in `json.cpp` e `jsoncpp_roundtrip_json()` |
| **libsodium** | `1.0.19` | `ISC` | <https://github.com/jedisct1/libsodium/releases/download/1.0.19-RELEASE/libsodium-1.0.19.tar.gz> | `018d79fe0a045cca07331d37bd0cb57b2e838c51bc48fd837a1472e50068bbea` | CSPRNG (`sodium_init` + `randombytes_buf`) in `csprng_bytes()` e per i sequence number ARC/ConMon |
| **mDNSResponder** | `379.27.1` | `Apache-2.0` | <https://github.com/apple-oss-distributions/mDNSResponder/archive/refs/tags/mDNSResponder-379.27.1.tar.gz> | `b2abe11a181c565fa3af57853cd5b054e3bf9ea5b1df528cee674ce65e80cd32` | Core DNS-SD embedded in-process (`mDNSCore` + `mDNSPosix` + bridge `src/mdns_embedded_bridge.c`): browse `_netaudio-arc._udp`, risoluzione servizi, decoding TXT |
| **OpenSSL** | `3.3.1` | `Apache-2.0` | <https://github.com/openssl/openssl/releases/download/openssl-3.3.1/openssl-3.3.1.tar.gz> | `777cd596284c883375a2a7a11bf5d2786fc5413255efab20c50d6ffe6d020b7e` | SHA-256 via `EVP_Digest` (`sha256_hex`) e provider TLS per cURL statico |
| **WebSocket++** | `0.8.2` | `BSD-3-Clause` | <https://github.com/zaphoyd/websocketpp/archive/refs/tags/0.8.2.tar.gz> | `6ce889d85ecdc2d8fa07408d6787e7352510750daa66b5ad44aacb47bea76755` | `websocketpp::sha1` + `websocketpp::base64` in `websocket_accept_key()` (handshake RFC-6455) |
| **zlib** | `1.2.11` | `Zlib` | <https://github.com/madler/zlib/archive/refs/tags/v1.2.11.tar.gz> | `629380c90a77b964d896ed37163f5c3a34f6e6d897311f1df2a7016355c45eff` | `compress2`/`deflateInit2`/`inflateInit2` per negoziazione HTTP `gzip`/`deflate`, `zlib_compress`, `zlib_gzip_compress`, `zlib_deflate_compress`, `zlib_decompress` |

## Modalita' di compilazione

1. **Acquisizione e build delle dipendenze pinned** (una tantum, richiede rete o `DEPS_TARBALL_DIR` con i tarball):
   ```bash
   make -C cpp deps
   ```
   oppure `bash cpp/scripts/build-activator-deps.sh`. Gli artefatti finiscono in `cpp/build/.deps/prefix` (`libssl.a`, `libcrypto.a`, `libz.a`, `libcurl.a`, `libjansson.a`, `libjsoncpp.a`, `libsodium.a`, `libmdnsresponder_embedded.a`, header in `include/`).
   `make -C cpp deps-check` verifica solo presenza e SHA-256 dei tarball in cache.
2. **Compilazione e test del controller**:
   ```bash
   make -C cpp
   make -C cpp test
   ./cpp/build/dante_control_linux --modules
   ```
3. **CMake** (esegue automaticamente lo script di dipendenze):
   ```bash
   cmake -S cpp -B cpp/build
   cmake --build cpp/build
   ctest --test-dir cpp/build --output-on-failure
   ```
4. **Tool di build su Debian/Ubuntu**: `sudo ./cpp/scripts/install-deps-debian.sh` installa solo i tool necessari a compilare i 10 moduli dai sorgenti (`build-essential`, `cmake`, `ninja-build`, `perl`, `curl`, `ca-certificates`, `pkg-config`).

> Nota: il controller C++ non richiede `avahi-daemon`, `avahi-utils` o `libavahi-compat-libdnssd-dev`; il server Node legacy (`server.ts`) mantiene il proprio percorso `avahi-browse`/mDNS raw per compatibilita'.

## Riferimenti di interoperabilita' e crediti (ARC / ConMon layout table)

Vedere `docs/PROTOCOL_LAYOUTS.md` per la tabella completa delle versioni, convenzioni offset e porte.

- **NetAudio / `chris-ritsen/network-audio-controller`** (autore: Chris Ritsen) — <https://github.com/chris-ritsen/network-audio-controller> — Licenza **Unlicense** (pubblico dominio). Riferimento per la strategia di fallback al layout di versione nota piu' vicino (`<=` versione annunciata) e per la separazione tra domini ARC e ConMon.
- **OpenVirtualSoundcard (`docs/PROTOCOL.md`)** — <https://github.com/armio/OpenVirtualSoundcard> — Licenza del repository upstream **GPL-3.0-or-later**. Consultato esclusivamente come **riferimento informativo documentale** (nessun codice GPL copiato) per le convenzioni offset (`p`, `c = p - 10`, `r = p - 24`, puntatori `u16` assoluti), le versioni header ARC da 10 byte (`0x2729`, `0x27FF`, `0x2809`) e le porte UDP di servizio (`8700`, `8702`, `8800`).

