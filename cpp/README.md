# Dante Control Linux & AES67 Virtual Soundcard (C++20)

Riscrittura completa in **C++20 puro** senza dipendenze esterne (solo libreria standard, POSIX/Winsock2 e `-pthread`).

## Binari compilati

- `build/dante_control_linux` — Backend HTTP/REST, motore protocolli Dante (ARC, ConMon, mDNS/Avahi), scanner subnet, gestione preset XML/JSON e modalità CLI. Default: porta `3000`.
- `build/aes67_vsoundcard` — Motore standalone AES67 RTP (L16/L24), SAP/SDP, metering PCM peak/RMS dBFS, calcolo jitter RFC-3550, generatori config PipeWire/aes67-daemon/ptp4l/WineASIO/FlexASIO e bridge opzionale ARC/ConMon. Default: porta `3001`.
- `build/dante_tests` — Suite di unit test e test live UDP loopback (ARC + ConMon + RTP TX→RX).

I due server servono automaticamente anche i frontend statici compilati (`dist/` e `packages/virtual-soundcard/dist/`).

## Compilazione e test

### Con Make (Linux)
```bash
make -C cpp
make -C cpp test
```

### Con CMake (Linux / Windows)
```bash
cmake -S cpp -B cpp/build
cmake --build cpp/build
ctest --test-dir cpp/build --output-on-failure
```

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

## Moduli CLI Dante Activator (Linux x86_64)

Auto-rilevati in build da `Makefile` e `CMakeLists.txt` (con fallback C++20 integrato se gli header `-dev` non sono presenti). Vedi `THIRD_PARTY_NOTICES.md` per le versioni di riferimento e le licenze, e `scripts/install-deps-debian.sh` per installare tutti i pacchetti `-dev` su Debian/Ubuntu.

## Endpoint principali

- **Controller**: `GET /api/health`, `GET /api/activator/modules`, `GET /api/network/interfaces`, `POST /api/network/scan`, `GET|POST /api/presets`, `DELETE /api/presets/:id`, `POST /api/dante/probe`, `POST /api/dante/mdns-browse`, `POST /api/dante/discover`, `POST /api/dante/subnet-scan`, `POST /api/dante/sync-device`, `POST /api/dante/telemetry`, `POST /api/dante/arc-send`
- **Virtual Soundcard**: `GET /api/vsoundcard/status`, `POST /api/vsoundcard/config`, `POST /api/vsoundcard/start`, `POST /api/vsoundcard/stop`, `POST /api/vsoundcard/sap-announce`, `DELETE /api/vsoundcard/discovered`
- **Update**: `GET /api/update/status`, `GET /api/update/check`, `POST /api/update/install` (solo loopback)
