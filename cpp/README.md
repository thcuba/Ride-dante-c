# Dante Control Linux & AES67 Virtual Soundcard (C++20)

Backend **C++20** costruito sui **10 moduli open source** del profilo ufficiale Audinate "CLI Dante Activator (Linux x86_64)" (<https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>). Tutti i moduli sono scaricati da sorgenti upstream pinned, verificati con SHA-256 e linkati staticamente: nessun `dlopen`, nessun auto-rilevamento di header di sistema, nessun fallback integrato.

## Moduli open source adottati

| Modulo | Versione | Licenza | Uso reale nel backend |
| --- | --- | --- | --- |
| asio | 1.18.1 | BSL-1.0 | `asio_udp_exchange` asincrono (con `ASIO_ENABLE_BOOST`) |
| Boost | 1.83.0 | BSL-1.0 | `boost::system::error_code` per Asio, `boost_backend_info()` |
| cURL | 8.8.0 | curl | `https_get()` HTTPS statico con validazione URL |
| jansson | 2.13.1 | MIT | Parsing/validazione JSON rigoroso (stadio 1) |
| jsoncpp | 1.9.5 | MIT | Parsing/round-trip JSON rigoroso (stadio 2) |
| libsodium | 1.0.19 | ISC | CSPRNG (`randombytes_buf`) per nonce e sequence number |
| mDNSResponder | 379.27.1 | Apache-2.0 | Core DNS-SD embedded (`mDNSCore` + `mDNSPosix`): browse `_netaudio-arc._udp` |
| OpenSSL | 3.3.1 | Apache-2.0 | SHA-256 (`EVP_Digest`) e TLS per cURL statico |
| WebSocket++ | 0.8.2 | BSD-3-Clause | `sha1` + `base64` per `Sec-WebSocket-Accept` |
| zlib | 1.2.11 | Zlib | HTTP `gzip`/`deflate` e helper compressione/decompressione |

Dettagli di versione, URL upstream e SHA-256: `THIRD_PARTY_NOTICES.md`. Lo script `scripts/build-activator-deps.sh` (con `--check` e `--force`) materializza tutto in `cpp/build/.deps/prefix`. Il file `src/activator_modules.cpp` impone a compile-time `#error` la presenza di tutti i moduli.

## Binari compilati

- `build/dante_control_linux` - Backend HTTP/REST, motore protocolli Dante (ARC, ConMon, mDNS/DNS-SD tramite mDNSResponder embedded), scanner subnet, gestione preset XML/JSON e modalita' CLI. Default: porta `3000`.
- `build/aes67_vsoundcard` - Motore standalone AES67 RTP (L16/L24), SAP/SDP, metering PCM peak/RMS dBFS, calcolo jitter RFC-3550, generatori config PipeWire/aes67-daemon/ptp4l/WineASIO/FlexASIO e bridge opzionale ARC/ConMon. Default: porta `3001`.
- `build/dante_tests` - Suite di unit test e test live loopback (ARC + ConMon + RTP TX->RX, negoziazione HTTP gzip/deflate, Asio UDP, mDNSResponder embedded, moduli pinned).

I due server servono automaticamente anche i frontend statici compilati (`dist/` e `packages/virtual-soundcard/dist/`).

## Compilazione e test (Linux x86_64)

Prerequisiti: Linux x86_64 con `gcc`/`g++` C++20, `make`, `cmake` >= 3.16, `ninja-build`, `perl`, `tar`, `sha256sum` e `curl` o `wget`. Su Debian/Ubuntu: `sudo apt-get install build-essential cmake ninja-build perl tar curl ca-certificates` (oppure `sudo ./scripts/install-deps-debian.sh`).

### Con Make
```bash
make -C cpp deps        # scarica, verifica SHA-256 e compila i 10 moduli pinned
make -C cpp             # compila controller, virtual soundcard e test
make -C cpp test        # esegue ./cpp/build/dante_tests
make -C cpp deps-check  # verifica solo la cache dei tarball pinned
```

### Con CMake
```bash
cmake -S cpp -B cpp/build
cmake --build cpp/build
ctest --test-dir cpp/build --output-on-failure
```
Lo script di dipendenze viene invocato automaticamente in configurazione (disabilitabile con `-DDANTE_BUILD_DEPS=OFF` solo se `libssl.a`, `libcrypto.a`, `libz.a`, `libcurl.a`, `libjansson.a`, `libjsoncpp.a`, `libsodium.a`, `libmdnsresponder_embedded.a` e gli header sono gia' presenti in `DANTE_DEPS_PREFIX`).

### Script npm dalla root
```bash
npm run build:cpp
npm run test:cpp
npm run start:cpp
```

## Avvio rapido

```bash
# Controller principale (porta 3000)
./cpp/build/dante_control_linux --port 3000

# Scheda audio virtuale AES67 standalone (porta 3001)
./cpp/build/aes67_vsoundcard --port 3001

# Comandi CLI diretti
./cpp/build/dante_control_linux --interfaces
./cpp/build/dante_control_linux --scan 192.168.1.0/24
./cpp/build/dante_control_linux --probe 127.0.0.1 14440
./cpp/build/dante_control_linux --sync 127.0.0.1 14440
./cpp/build/dante_control_linux --telemetry 127.0.0.1 18700
./cpp/build/dante_control_linux --discover
./cpp/build/dante_control_linux --modules
```

## Discovery DNS-SD / mDNS

La discovery del controller C++ e' eseguita **in-process** dal core Apple mDNSResponder 379.27.1 compilato staticamente (`mDNSCore` + `mDNSPosix`) tramite il bridge `include/dante/mdns_embedded_bridge.h` / `src/mdns_embedded_bridge.c`. Non servono `avahi-daemon`, `avahi-utils`, D-Bus o `libavahi-compat-libdnssd-dev`.

- `POST /api/dante/mdns-browse` e `--discover` riportano `backend: "mdnsresponder-embedded"` e `dnssdBackend: "mdnsresponder-embedded"`.
- `GET /api/activator/modules` (e `--modules`) espone lo stato reale dei 10 moduli: `availability: "compiled-in"`, versione rilevata a runtime, versione di riferimento, SHA-256 pinned e URL upstream.

## Endpoint principali

- **Controller**: `GET /api/health`, `GET /api/activator/modules`, `GET /api/network/interfaces`, `POST /api/network/scan`, `GET|POST /api/presets`, `DELETE /api/presets/:id`, `POST /api/dante/probe`, `POST /api/dante/mdns-browse`, `POST /api/dante/discover`, `POST /api/dante/subnet-scan`, `POST /api/dante/sync-device`, `POST /api/dante/telemetry`, `POST /api/dante/arc-send`
- **Virtual Soundcard**: `GET /api/vsoundcard/status`, `POST /api/vsoundcard/config`, `POST /api/vsoundcard/start`, `POST /api/vsoundcard/stop`, `POST /api/vsoundcard/sap-announce`, `DELETE /api/vsoundcard/discovered`
- **Update**: `GET /api/update/status`, `GET /api/update/check`, `POST /api/update/install` (solo loopback)
