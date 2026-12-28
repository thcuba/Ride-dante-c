# Avvisi e Licenze Open Source (Profilo CLI Dante Activator — Linux x86_64)

Questa implementazione C++20 integra gli adattatori e il rilevamento automatico di build/runtime per i **10 moduli open source** documentati nella pagina ufficiale di Audinate:
<https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>

| Modulo | Versione di riferimento | Licenza (SPDX) | Ruolo nel progetto | Pacchetto Debian/Ubuntu `-dev` |
| --- | --- | --- | --- | --- |
| **asio** | `1.18.1` | `BSL-1.0` | Networking asincrono UDP/TCP (`asio_udp_exchange`) | `libasio-dev` |
| **Boost** | `1.83.0` | `BSL-1.0` | Librerie C++ di sistema e utilità asincrone | `libboost-system-dev` |
| **cURL** | `8.8.0` | `curl` | Client HTTPS con verifica TLS stretta (`https_get`) | `libcurl4-openssl-dev` |
| **jansson** | `2.13.1` | `MIT` | Validazione e serializzazione JSON C | `libjansson-dev` |
| **jsoncpp** | `1.9.5` | `MIT` | Validazione e serializzazione JSON C++ | `libjsoncpp-dev` |
| **libsodium** | `1.0.19` | `ISC` | CSPRNG e primitive crittografiche | `libsodium-dev` |
| **mDNSResponder** | `379.27.1` | `Apache-2.0` | Discovery Bonjour / DNS-SD (`dns_sd.h`) | `libavahi-compat-libdnssd-dev` |
| **OpenSSL** | `3.3.1` | `Apache-2.0` | TLS 1.3 e digest crittografici (`EVP_sha256`) | `libssl-dev` |
| **WebSocket++** | `0.8.2` | `BSD-3-Clause` | Supporto WebSocket RFC-6455 | `libwebsocketpp-dev` |
| **zlib** | `1.2.11` | `Zlib` | Compressione/decompressione DEFLATE (`compress2`/`uncompress`) | `zlib1g-dev` |

## Modalità di compilazione

1. **Auto-rilevamento (default)**: `Makefile` e `CMakeLists.txt` abilitano automaticamente ogni libreria di cui trovano header e `.so` sulla macchina host (`-DDANTE_HAVE_*`), usando fallback C++20 integrati per eventuali librerie assenti.
2. **Installazione completa su Debian/Ubuntu Linux x86_64**:
   ```bash
   sudo ./cpp/scripts/install-deps-debian.sh
   make -C cpp clean && make -C cpp
   ./cpp/build/dante_control_linux --modules
   ```
3. **Solo fallback zero-dipendenze**:
   ```bash
   make -C cpp WITH_ACTIVATOR_MODULES=0
   ```
