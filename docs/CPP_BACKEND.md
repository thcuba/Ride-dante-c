# Backend C++20 Activator (`cpp/`)

La directory `cpp/` contiene il controller C++20 (`dante_control_linux`), l'engine standalone AES67 Virtual Soundcard (`aes67_vsoundcard`) e la suite di test (`dante_tests`). Adotta e collega realmente i **10 moduli open source** elencati da Audinate per il profilo di riferimento *CLI Dante Activator (Linux x86_64)*: <https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>.

| Modulo | Versione pinned | Licenza | Uso reale in `cpp/` |
| --- | --- | --- | --- |
| asio | 1.18.1 | BSL-1.0 | Scambio UDP asincrono su Boost.System (`ASIO_ENABLE_BOOST`) |
| Boost | 1.83.0 | BSL-1.0 | `boost::system::error_code`/`errc` usati da Asio |
| cURL | 8.8.0 | curl | Client HTTPS statico (`https_get`) con protocollo bloccato a HTTPS-only |
| jansson | 2.13.1 | MIT | Validazione JSON strict (stage 1, chiavi duplicate rifiutate) |
| jsoncpp | 1.9.5 | MIT | Round-trip JSON strict (stage 2) |
| libsodium | 1.0.19 | ISC | CSPRNG (`randombytes_buf`) per nonce e numeri di sequenza |
| mDNSResponder | 379.27.1 | Apache-2.0 | DNS-SD browse/resolve incorporato (`mDNSCore` + `mDNSPosix`) per `_netaudio-arc._udp`, sostituisce Avahi |
| OpenSSL | 3.3.1 | Apache-2.0 | SHA-256 via `EVP_Digest` e TLS per cURL statico |
| WebSocket++ | 0.8.2 | BSD-3-Clause | `sha1` + `base64` per il valore RFC-6455 `Sec-WebSocket-Accept` |
| zlib | 1.2.11 | Zlib | Negoziazione contenuto HTTP `gzip`/`deflate` + helper compress/inflate |

## Moduli pinned

`make -C cpp deps` scarica ogni tarball upstream pinned, ne verifica lo SHA-256 e compila librerie statiche/header in `cpp/build/.deps/prefix`. Non ci sono **`dlopen`**, **auto-detection di pacchetti `-dev` di sistema** ne **fallback integrati**: `cpp/src/activator_modules.cpp` fallisce a compile time (`#error`) se un modulo manca, e `dante_control_linux --modules` (o `GET /api/activator/modules`) riporta ogni modulo come `compiled-in` con versione runtime rilevata, versione di riferimento, SHA-256 pinned e URL upstream.

## Comandi

```bash
# Linux x86_64: compilatori + make/cmake/ninja/perl (nessun pacchetto -dev dei 10 moduli)
sudo bash cpp/scripts/install-deps-debian.sh
make -C cpp deps      # download + SHA-256 + build statica dei 10 moduli pinned
make -C cpp           # dante_control_linux, aes67_vsoundcard, dante_tests
make -C cpp test      # controlli moduli, negoziazione HTTP zlib, Asio UDP, mDNSResponder incorporato
./cpp/build/dante_control_linux --modules
./cpp/build/dante_control_linux --discover
```

Documentazione completa di build, API e CMake: [`cpp/README.md`](../cpp/README.md); licenze, URL upstream e digest SHA-256: [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md).
