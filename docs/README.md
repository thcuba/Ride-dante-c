# Dante Control Linux Documentation

This folder gathers all extended project documentation. The main [README](../README.md) stays intentionally concise: overview, quick start, and index.

## Document Index

| Document | Contents |
| --- | --- |
| [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md) | ARC/ConMon layouts, protocol profiles, fallbacks, native Audinate dialect, implemented parsers, and controller reliability |
| [INSTALLATION.md](INSTALLATION.md) | Requirements, startup and build, automated Linux setup, Docker, Windows installer, and GitHub Actions workflows |
| [CI_WORKFLOWS.md](CI_WORKFLOWS.md) | Details for CI, build, release, and Dependabot workflows |
| [UPDATES.md](UPDATES.md) | In-app updates (**Update** button), SHA-256 verification, installation, and logs |
| [API.md](API.md) | Backend HTTP API (`server.ts`) and virtual soundcard API references |
| [SECURITY.md](SECURITY.md) | Validation model, ARC opcode allowlist, allowed network destinations, and command execution |
| [PROJECT_STRUCTURE.md](PROJECT_STRUCTURE.md) | File-by-file repository map |
| [VIRTUAL_SOUNDCARD.md](VIRTUAL_SOUNDCARD.md) | Standalone AES67 virtual soundcard: RTP, SAP/SDP, ARC/ConMon bridge, Linux integration |
| [CPP_BACKEND.md](CPP_BACKEND.md) | C++20 Activator backend, 10 pinned native modules, build commands |
| [CREDITS.md](CREDITS.md) | Credits and provenance of external ideas, licenses, declared limits, and unported ideas |

## Module Documentation

In addition to this folder, individual modules maintain their own dedicated documentation:

- C++20 backend: [`cpp/README.md`](../cpp/README.md) and [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md)
- AES67 Virtual Soundcard: [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md)
- External Windows ASIO 2.3 + WDM/PortCls module (experimental): [`drivers/windows-dante-vsc/README.md`](../drivers/windows-dante-vsc/README.md) and [`ARCHITETTURA.md`](../drivers/windows-dante-vsc/docs/ARCHITETTURA.md)

## Notes on Topics

- Ideas and technical details derived from [NetAudio](CREDITS.md) are documented in [CREDITS.md](CREDITS.md) and [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md).
- The `src/utils/netaudioProtocol.ts` module is a pure decoding/validation/planning library: **it does not send native commands to hardware** and does not replace the local loopback dialect between the controller and the virtual soundcard.
