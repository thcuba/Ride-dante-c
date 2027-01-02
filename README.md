# Dante Control Linux

Web interface and Node.js/Linux backend for discovering, diagnosing, and configuring **Dante** audio networks over ARC (`UDP 4440`), ConMon (`UDP 8700`), and mDNS/DNS-SD (`UDP 5353`). The repository also includes a **C++20** backend (`cpp/`) built on the 10 open-source modules listed by Audinate for **CLI Dante Activator (Linux x86_64)** and a standalone **AES67 Virtual Soundcard** package (`packages/virtual-soundcard/`, port `3001`) with an RTP engine and optional ARC/ConMon bridge.

> **Scope and status:** the Node.js application and virtual soundcard are an experimental base, not an Audinate-certified controller or virtual soundcard. The `netaudioProtocol` library decodes and validates native streams and envelopes, but does not replace an official Dante API implementation. The Windows module in `drivers/windows-dante-vsc/` implements the project's native ASIO 2.3 driver (`dante_vsc_asio.dll`, `Dante Virtual Soundcard ASIO`), compiled and registered by the virtual soundcard installer and connected via RTP to its AES67 engine; the WDM/PortCls driver remains experimental and should not be considered operational until further verification.

## Quick Start

Main requirements: **Node.js >= 22.18.0**, Linux recommended for mDNS multicast, `ptp4l`, and PipeWire/ALSA; local HTTP port `3000` (configurable via `PORT`).

```bash
npm install
npm run dev          # development on http://localhost:3000
npm run lint         # TypeScript type-check
npm run build
npm run start        # production on http://localhost:3000
```

Automated Linux setup: `bash scripts/install-linux-deps.sh --dry-run` to preview. Details for Docker, packages, Windows installers, and GitHub Actions workflows are in [`docs/INSTALLATION.md`](docs/INSTALLATION.md) and [`docs/CI_WORKFLOWS.md`](docs/CI_WORKFLOWS.md).

## Key Features

- **Dante network control:** Tx -> Rx routing matrix, diagonal patch, filters, status indicators, self-routing protection, and Tx/Rx pair summaries; PTPv2/BMCA clock view with preferences and telemetry; configuration modals for device name, channel labels, sample rate, latency, and available Device/AES67 options; network status with estimated bandwidth and ConMon counters; event log; and XML preset management.
- **Reliability:** per-device priority scheduler (`src/server/deviceRequestQueue.ts`), `/ws/live` hub with heartbeat and single-flight telemetry polling, and separation between telemetry summaries and the event log.
- **Native protocol library (`src/utils/netaudioProtocol.ts`):** ARC profiles, capabilities, ARC/ConMon envelope validation, TX/RX flow parsers (including segmented video), heartbeat parsing, and the `FlowInventory` state machine. Decoding/validation/planning only: it does not send native commands to hardware and does not replace the local loopback dialect. See [`docs/PROTOCOL_LAYOUTS.md`](docs/PROTOCOL_LAYOUTS.md).
- **Standalone AES67 Virtual Soundcard:** RFC-3550 RTP engine (`L24`/`L16`, 48/96 kHz), SAP/SDP announcements (port 9875), optional ARC/ConMon bridge, Linux integration detection (`PipeWire`, RAVENNA ALSA, `ptp4l`) with configuration export.
- **In-app updates:** **Update** button via GitHub Releases with SHA-256 verification and per-platform installation.
- **Security:** ARC opcode allowlist, parameter validation, network destinations restricted to private LAN/link-local/loopback and `239.x.x.x` multicast, and no shell-string command execution.

## Feature Status

| Area | Status |
| --- | --- |
| Node.js/React web controller | Implemented as a local console with unit tests, lint, and production build |
| ARC/ConMon/mDNS discovery and telemetry | Implemented via local UDP and parsing; some devices may expose unsupported dialects or firmware |
| `netaudioProtocol` library | Implements decoding, validation, and planning; does not send native commands to external hardware |
| C++20 backend | Compiles the 10 pinned modules and exposes the CLI; hardware features depend on real host support |
| AES67 Virtual Soundcard | Real RTP/SAP engine, optional ARC/ConMon bridge, and native RTP-ASIO bridge (DAW render -> RTP Tx, RTP Rx -> DAW capture) via `dante_vsc_asio.dll`; FlexASIO export remains a legacy third-party alternative only |
| Windows ASIO DLL | Native ASIO 2.3 driver (`Dante Virtual Soundcard ASIO`) with loopback, unicast RTP, or native Dante backend; tested in a simulated host and via the RTP bridge, not in a commercial DAW |
| WDM/PortCls driver | Derived from Microsoft SysVAD (MS-PL) with kernel-mode RTP/UDP transport via WSK: builds with zero warnings, `infverif` OK, `Inf2Cat` 0 errors/0 warnings; unsigned, never loaded or tested at runtime |

## Documentation

All extended documentation lives in [`docs/`](docs/README.md):

| Document | Contents |
| --- | --- |
| [`docs/README.md`](docs/README.md) | Documentation index |
| [`docs/INSTALLATION.md`](docs/INSTALLATION.md) | Requirements, startup, automated Linux setup, Docker, Windows installer |
| [`docs/CI_WORKFLOWS.md`](docs/CI_WORKFLOWS.md) | CI, automated builds, releases, and Dependabot |
| [`docs/PROTOCOL_LAYOUTS.md`](docs/PROTOCOL_LAYOUTS.md) | ARC/ConMon layouts, profiles, native dialect and parsers, reliability |
| [`docs/UPDATES.md`](docs/UPDATES.md) | In-app updates |
| [`docs/API.md`](docs/API.md) | Backend HTTP API and live WebSocket feed |
| [`docs/SECURITY.md`](docs/SECURITY.md) | Validation and security |
| [`docs/PROJECT_STRUCTURE.md`](docs/PROJECT_STRUCTURE.md) | Repository map |
| [`docs/VIRTUAL_SOUNDCARD.md`](docs/VIRTUAL_SOUNDCARD.md) | Standalone AES67 virtual soundcard |
| [`docs/CPP_BACKEND.md`](docs/CPP_BACKEND.md) | C++20 Activator backend and 10 pinned modules |
| [`docs/CREDITS.md`](docs/CREDITS.md) | Credits, licenses, and provenance of external ideas |
| [`cpp/README.md`](cpp/README.md) | C++20 backend build and API |
| [`packages/virtual-soundcard/README.md`](packages/virtual-soundcard/README.md) | Virtual soundcard module documentation |
| [`drivers/windows-dante-vsc/README.md`](drivers/windows-dante-vsc/README.md) | External Windows ASIO 2.3 + WDM/PortCls WaveRT driver module (experimental) |

## Credits

Protocol ideas derived from [NetAudio / `chris-ritsen/network-audio-controller`](https://github.com/chris-ritsen/network-audio-controller) (author **Chris Ritsen**, **Unlicense**) were reimplemented in TypeScript; [`armio/OpenVirtualSoundcard`](https://github.com/armio/OpenVirtualSoundcard) (GPL-3.0-or-later) was used purely as a documentation reference without copying code; C++ module licenses are in [`cpp/THIRD_PARTY_NOTICES.md`](cpp/THIRD_PARTY_NOTICES.md). Full details and limits are in [`docs/CREDITS.md`](docs/CREDITS.md).

> *Dante is a registered trademark of Audinate Pty Ltd. This project is independent and not affiliated with Audinate.*

Pull requests are welcome. One fix or one feature per PR.

## Windows and AES67 Virtual Soundcard

On Windows 10/11, the controller and AES67 Virtual Soundcard run side by side: the controller discovers the soundcard over local HTTP (`127.0.0.1:3001`) and a real UDP ARC/ConMon bridge. Clocking is automatic network PTP with *Preferred Leader* / *Sync to External* preferences. The project's native ASIO driver (`Dante Virtual Soundcard ASIO`, `dante_vsc_asio.dll`) is bundled in the AES67 Virtual Soundcard installer, which registers it and enables the RTP-ASIO bridge: DAW playback is transmitted on AES67 Tx streams and incoming RTP packets arrive on capture. FlexASIO is no longer required (it remains only a legacy third-party alternative). Details in [docs/VIRTUAL_SOUNDCARD.md](docs/VIRTUAL_SOUNDCARD.md).

In addition, [`drivers/windows-dante-vsc/`](drivers/windows-dante-vsc/README.md) provides an **experimental external module** for Windows: a native user-mode ASIO 2.3 DLL (`dante_vsc_asio.dll`, backends `loopback`, `aes67` unicast L16/L24 RTP, or `dante` native unicast S16/S24/S32 media with keepalive, channels, and sample rates configurable via `DANTE_ASIO_*` variables) and a kernel-mode WDM/PortCls WaveRT driver derived from Microsoft SysVAD (MS-PL license, provenance in `drivers/windows-dante-vsc/src/wdm/THIRD_PARTY_NOTICES.md`) with kernel-mode RTP/UDP transport over WSK (`dante_transport.cpp`, L16/L24, registry-configured) for render/capture endpoints. The DLL connects to the virtual soundcard's TypeScript engine via `asio-bridge.json` (written by the soundcard when starting the bridge) and loopback RTP. The DLL is covered by automated tests; the WDM driver **compiles with zero warnings** with verified INF and catalog (unsigned), but has **not been loaded or tested at runtime** and is not claimed to be operational until signing, installation, and real audio testing on Windows are verified.
