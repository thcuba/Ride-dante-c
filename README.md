# Dante Control Linux

Web interface and Node.js/Linux backend inspired by **Dante Controller**, designed to configure and diagnose **Dante** audio networks (ARC `UDP 4440`, ConMon `UDP 8700`, mDNS/DNS-SD `UDP 5353`). The repository also ships a **C++20 backend** (`cpp/`) built on the same 10 open-source modules listed by Audinate for **CLI Dante Activator (Linux x86_64)** (see [C++20 Activator Backend](#c20-activator-backend-cpp)). The repository also hosts an independent, standalone **AES67 Virtual Soundcard** module (`packages/virtual-soundcard/`, port `3001`) that interoperates with the controller over real UDP (`ARC` / `ConMon`) when its bridge is enabled.

---

## Key Features

### 1. Dante Network Control
- **Routing (`Routing`):** Tx → Rx crosspoint matrix with diagonal patch, Tx/Rx filters, status indicators (`Connected`, `Multicast`, `Sample rate mismatch`, `Flow limit`, `Device Lock`), live dBFS levels, and automatic self-routing loopback protection.
- **Clock Status (`Clock Status`):** IEEE 1588 PTPv2 election (automatic BMCA), `Preferred Leader` and `Enable Sync to External` toggles, `Offset (µs)`, `Jitter (µs)`, `Freq. (ppm)` monitoring, and `GM Changes` counter.
- **Device Info (`Device Info` & `Device View`):** device search, manual sync (`Sync`), `Identify`, `UDP ACK/NACK/TIMEOUT` status, and full management of:
  - device name and Tx/Rx channel labels
  - sample rate (`44.1` – `192 kHz`), encoding (`PCM16`/`PCM24`/`PCM32`), latency (`0.15` – `5.0 ms`)
  - clock settings, AES67 (`239.x`), multicast flows
  - primary/secondary networking, switch mode (`Switched`/`Redundant`), and `Device Lock` (4-digit PIN)
- **Network Status (`Network Status`):** estimated Tx/Rx bandwidth, primary subnet verification, link state and speed (`100M` / `1G` / `10G`), and Rx/CRC/Drop error counters from ConMon telemetry.
- **Events (`Events`):** chronological log of routing, clock, network, multicast, AES67, preset, and security events.
- **Linux Host (`Linux Host`):**
  - **Interfaces & CLI:** host interface detection and ready-to-use commands for `dante_control_linux --discover` (embedded mDNSResponder), `ptp4l`, and PipeWire.
  - **Packet Inspector:** direct ARC probe (`GET_DEVICE_NAME`), `Connect Node IP` (full ARC + ConMon sync), raw mDNS query (`_netaudio-arc._udp.local`), and hex dumps of TX/RX binary frames (`ARC`, `ConMon`, `mDNS`, `SAP/SDP`).
  - **XML Presets:** persistent storage in `.data/presets.json`, plus import and export of XML snapshots compatible with routing and multicast configurations.

### Reliability and NetAudio protocol reference
Ideas adapted from [NetAudio / network-audio-controller](https://github.com/chris-ritsen/network-audio-controller) (Unlicense):

- **Per-device request scheduler:** ARC exchanges are queued per `ip:port` (up to 4 in flight and 64 pending), with high-priority user commands overtaking low-priority background discovery and telemetry while preserving FIFO order per priority.
- **Hardened `/ws/live` hub:** WebSocket ping heartbeat for silent clients, removal of unresponsive sockets, and a single-flight guard on telemetry polling.
- **Telemetry vs. events:** periodic telemetry refreshes a compact status summary while significant diagnostics remain in the capped event log.
- **Protocol reference helpers (`src/utils/netaudioProtocol.ts`):** the six known ARC profiles (`0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`) and nearest-lower fallback are mirrored in the TypeScript, virtual-soundcard and C++ wire tables; firmware mapping, capability planning, native ARC/ConMon envelope validation, flow authoring and PCM bitmap helpers are available for validation and planning only. They do not send native commands to hardware and do not replace the local loopback dialect. See [`docs/PROTOCOL_LAYOUTS.md`](docs/PROTOCOL_LAYOUTS.md).

### 2. Standalone AES67 Virtual Soundcard (`packages/virtual-soundcard/`)
The Virtual Soundcard is shipped as a completely decoupled standalone package with zero imports from the main app, its own Express server (port `3001`), its own web console, its own archive build, and its own CI workflow (`vsoundcard-ci.yml`).

- **Real RFC-3550 RTP engine (`UDP`):** transmits and receives big-endian PCM packets (`L24` / `L16`, `48 kHz` / `96 kHz`, `ptime` `1 ms` / `0.25 ms`).
  - **Tx Streams:** selectable signal source between silence (`0 PCM`), `1 kHz (-20 dBFS)` reference sine tone, or `Pink Noise (-20 dBFS)`, with RFC-4566 SDP copy support.
  - **Rx Streams:** received/lost/out-of-order packet counters, RFC-3550 jitter (`µs`), measured bandwidth (`Mbps`), and **Peak/RMS dBFS levels computed from real PCM bytes**.
- **SAP/SDP Announcements & Discovery (`UDP 9875`, `239.255.255.255`):** periodic RFC-2974 announcements, deletion packet (`T=1`) sent on stop, network stream decoding, and quick subscription via `Receive Stream`.
- **Optional Dante ARC/ConMon Bridge (`:4440` / `:8700`):** exposes the virtual soundcard as an external Dante node that `Dante Control Linux` can discover and route via real UDP (`Subnet Discovery` or `Connect Node IP` in `Linux Host`).
- **Linux Integration:** automatic host detection for `pipewire`, `pw-cli`, `pactl`, `jackd`, `aplay`, `arecord`, `ptp4l`, and the `snd_aloop` and `ravenna_lkm` kernel modules, with export and download for:
  - `50-aes67-vsoundcard.conf` (`PipeWire` `module-rtp-sink` / `module-rtp-source`)
  - `aes67-daemon.json` (`aes67-linux-daemon` / RAVENNA ALSA kernel driver)
  - `aes67-ptp4l.cfg` (PTPv2 IEEE 1588-2008)

---

## Requirements

- **Node.js** `>= 22.18.0` (native erasable TypeScript execution in production)
- **Linux** recommended for LAN multicast sockets (`mDNS`/`DNS-SD` UDP 5353, also without Avahi), `ptp4l`, and PipeWire/ALSA integration
- **C++20 backend (optional):** Linux x86_64 with `gcc`/`g++`, `make`, `cmake`, `ninja-build`, `perl` for the 10 pinned modules (built from source by `make -C cpp deps`)
- Local HTTP port: `3000` (configurable via the `PORT` environment variable)

---

## Running & Building

```bash
# Install dependencies
npm install

# Start in development (Express + Vite middleware at http://localhost:3000)
npm run dev

# TypeScript check
npm run lint

# Build frontend for production and start the server
npm run build
npm run start

# Optional: run the independent Virtual Soundcard module on http://localhost:3001
npm run build:vsoundcard
npm run start:vsoundcard
```

---

## C++20 Activator Backend (`cpp/`)

The `cpp/` directory contains the C++20 controller (`dante_control_linux`), the standalone AES67 Virtual Soundcard engine (`aes67_vsoundcard`) and the test suite (`dante_tests`). It adopts and actually links the **10 open-source modules** listed by Audinate for the reference profile *CLI Dante Activator (Linux x86_64)* ? <https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/>:

| Module | Pinned version | License | Real usage in `cpp/` |
| --- | --- | --- | --- |
| asio | 1.18.1 | BSL-1.0 | Asynchronous UDP exchange over Boost.System (`ASIO_ENABLE_BOOST`) |
| Boost | 1.83.0 | BSL-1.0 | `boost::system::error_code`/`errc` used by Asio |
| cURL | 8.8.0 | curl | Static HTTPS client (`https_get`) with HTTPS-only protocol lock |
| jansson | 2.13.1 | MIT | Strict JSON validation (stage 1, duplicate keys rejected) |
| jsoncpp | 1.9.5 | MIT | Strict JSON round-trip (stage 2) |
| libsodium | 1.0.19 | ISC | CSPRNG (`randombytes_buf`) for nonces and sequence numbers |
| mDNSResponder | 379.27.1 | Apache-2.0 | Embedded `mDNSCore` + `mDNSPosix` DNS-SD browse/resolve (`_netaudio-arc._udp`) ? replaces Avahi |
| OpenSSL | 3.3.1 | Apache-2.0 | SHA-256 via `EVP_Digest` and TLS for static cURL |
| WebSocket++ | 0.8.2 | BSD-3-Clause | `sha1` + `base64` for the RFC-6455 `Sec-WebSocket-Accept` value |
| zlib | 1.2.11 | Zlib | HTTP `gzip`/`deflate` content negotiation + compress/inflate helpers |

`make -C cpp deps` downloads each pinned upstream tarball, verifies its SHA-256 and builds static libraries/headers into `cpp/build/.deps/prefix`. There is **no `dlopen`**, **no system `-dev` auto-detection** and **no built-in fallback**: `cpp/src/activator_modules.cpp` fails at compile time (`#error`) if any module is missing, and `dante_control_linux --modules` (or `GET /api/activator/modules`) reports each module as `compiled-in` with its detected runtime version, reference version, pinned SHA-256 and upstream URL.

```bash
# Linux x86_64: compilers + make/cmake/ninja/perl (no -dev packages of the 10 modules)
sudo bash cpp/scripts/install-deps-debian.sh
make -C cpp deps      # download + SHA-256 + static build of the 10 pinned modules
make -C cpp           # dante_control_linux, aes67_vsoundcard, dante_tests
make -C cpp test      # module checks, HTTP zlib negotiation, Asio UDP, embedded mDNSResponder
./cpp/build/dante_control_linux --modules
./cpp/build/dante_control_linux --discover
```

Full build documentation, API and CMake instructions: [`cpp/README.md`](cpp/README.md); licenses, upstream URLs and SHA-256 digests: [`cpp/THIRD_PARTY_NOTICES.md`](cpp/THIRD_PARTY_NOTICES.md).

---

## Automated Linux Installation (External Dependencies)

`scripts/install-linux-deps.sh` supports **Debian/Ubuntu/Mint/Pop!_OS** (`apt`), **Fedora/RHEL/Rocky/Alma** (`dnf`), and **Arch/Manjaro/EndeavourOS** (`pacman`). It installs system packages (`linuxptp`, `pipewire`, `wireplumber`, `alsa-utils`, `iproute2`; no Avahi packages are required), configures `/etc/linuxptp/aes67.cfg`, verifies Node.js `>= 22`, and runs `npm install && npm run build`.

```bash
# Dry run without modifying the system
bash scripts/install-linux-deps.sh --dry-run

# Full setup with PipeWire AES67 profile, UFW rules, and systemd service
bash scripts/install-linux-deps.sh \
  --iface eth0 \
  --with-pipewire-config \
  --configure-ufw \
  --with-systemd
```

Additional options:
- `--ptp-domain <0-127>` to set the PTPv2 domain in `/etc/linuxptp/aes67.cfg`
- `--port <1024-65535>` to change the local HTTP port (default `3000`)
- `--with-ravenna-alsa` to also install build dependencies and kernel headers for `MergingTechnologies/ravenna-alsa-lkm` (compiling and loading the `.ko` module remains a manual `root` step)
- `--skip-npm` to install system packages only

### Running with Docker (Linux LAN)

The `Dockerfile` runs as the unprivileged `node` user and installs only `ca-certificates` (no `avahi-daemon`/`avahi-utils`: mDNS uses raw UDP 5353 in the Node server, while the C++ controller embeds mDNSResponder 379.27.1), while `docker-compose.yml` uses `network_mode: host` so AES67 multicast, mDNS, and ARC work on the local network:

```bash
docker compose up --build -d
```

> Note: `ptp4l`, PipeWire, WirePlumber, ALSA (`snd-aloop`), `ravenna-alsa-lkm`, and `iproute2` are intended to run directly on the Linux host OS rather than inside the unprivileged container. No D-Bus/Avahi socket mount is needed: the Node server queries `224.0.0.251:5353` directly with raw multicast mDNS, and the C++ controller runs the mDNSResponder embedded core in-process.

---

## Windows Graphical Installer (`.exe` with Inno Setup 6)

A complete package for **Windows 10/11** is available, scoped to the local server and native UDP protocols (ARC, ConMon, raw mDNS, AES67 RTP, SAP/SDP), with no external kernel drivers and no changes to Linux configuration:

- **Graphical setup wizard (`deploy/windows/dante-control.iss`):** installs the built application bundled with a SHA-256-verified portable **Node.js 22** runtime, creates Desktop/Start Menu shortcuts with a silent launcher (`launcher.ps1` + `start-dante-control.vbs`), offers optional autostart, and configures reversible **Windows Firewall** rules for the private LAN (`UDP 4440, 8700, 5353, 9875, 5004–5020` and `TCP 3000` on `LocalSubnet`).
- **User presets:** on Windows, presets are stored in `%LOCALAPPDATA%\DanteControlLinux` to avoid permission issues inside `Program Files` and can be kept or removed on uninstall.

### Local Build on Windows

Requirements: **PowerShell 7+** (or Windows PowerShell), **Node.js >= 22**, and **Inno Setup 6** (`ISCC.exe`).

```powershell
# Build frontend, bundle portable Node.js 22 (SHA-256 verified), and generate the .exe installer
pwsh -File scripts/build-windows-installer.ps1 -Version 1.0.0

# Optional: reuse an existing local node.exe and/or apply Authenticode signing
pwsh -File scripts/build-windows-installer.ps1 `
  -Version 1.0.0 `
  -NodeExePath "C:\Program Files\nodejs\node.exe" `
  -SignCertPath "C:\certs\codesign.pfx" `
  -SignCertPassword "<password>"
```

The final executable is written to `build-win/out/DanteControlLinux-Setup-<version>-x64.exe`.

### Automated Builds on GitHub Actions (Linux & Windows)

| Workflow | Trigger | Output |
| --- | --- | --- |
| `.github/workflows/ci.yml` | Push to `main`/`master` and PRs | TypeScript lint, production build, and script validation for Dante Control Linux on Linux and Windows, plus the C++20 build/test of the 10 pinned CLI Dante Activator modules on Linux x86_64 |
| `.github/workflows/vsoundcard-ci.yml` | Changes to `packages/virtual-soundcard/**`, manual, or `workflow_call` | Independent Virtual Soundcard build, isolation verification, and `aes67-virtual-soundcard-<v>.tar.gz` + `.sha256` |
| `.github/workflows/e2e-integration.yml` | Push to `main`/`master`, PRs, or manual | Live HTTP + UDP loopback E2E verification between Dante Control Linux and standalone Virtual Soundcard |
| `.github/workflows/validate-workflows.yml` | Changes to `.github/workflows/**`, `.github/dependabot.yml`, PRs, or manual | Static linting of workflow files (`actionlint`) and YAML validation for Dependabot |
| `.github/workflows/build-linux.yml` | Manual (`workflow_dispatch`) or `workflow_call` | `dante-control-linux-<v>-linux-x64.tar.gz` archive + `.sha256` |
| `.github/workflows/build-windows-installer.yml` | Manual (`workflow_dispatch`) or `workflow_call` | `DanteControlLinux-Setup-<v>-x64.exe` installer + `.sha256` |
| `.github/workflows/build-vsoundcard-windows.yml` | Manual (`workflow_dispatch`) or `workflow_call` | `AES67VirtualSoundcard-Setup-<v>-x64.exe` installer + `.sha256` |
| `.github/workflows/release.yml` | GitHub Release published (any numeric tag, e.g., `1.2`, `v1.2.0`) or manual dispatch | Runs Linux and Windows builds for both Dante Control Linux and standalone Virtual Soundcard and attaches artifacts and checksums to the GitHub Release |
| `.github/dependabot.yml` | Weekly (Monday) | Automated update PRs for GitHub Actions and npm dependencies in both modules |

> SmartScreen note: if the `.exe` installer is not signed with an Authenticode certificate, Windows Defender SmartScreen may show a warning on first launch.

---

## In-App Updates (Update button)

The header of the web console shows an **Aggiorna** button that compares the installed version with the latest GitHub Release of this repository (`thcuba/Ride-dante`) and, when a newer version exists, downloads and installs the matching package for the current platform:

- **Linux:** installs the release archive (`dante-control-linux-<v>-linux-x64.tar.gz`) over the installation directory (the directory must be writable by the user running the service). Under systemd the process exits with code `1` so the service restarts (`Restart=on-failure`); portable/manual runs spawn the new process and exit with code `0`.
- **Windows:** launches the Inno Setup installer (`DanteControlLinux-Setup-<v>-x64.exe`) in silent mode (`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS`), asking for administrator rights through UAC, then restarts the app through the installed silent launcher (`start-dante-control.vbs`).

Details:

- The package carries the release version in `version.json` (written by the Linux/Windows packaging steps); `GET /api/health` returns it as `version`. Resolution order: `DANTE_APP_VERSION` env var, `version.json`, bundled `package.json`.
- Downloads are limited to official `https://github.com/thcuba/Ride-dante/releases/download/<tag>/<asset>` URLs and must match the SHA-256 digest in the release metadata and `.sha256` sidecar. Archives are rejected if they contain absolute paths, `..`, links or unsafe entries.
- `POST /api/update/install` only accepts loopback requests (`127.0.0.1` / `::1`).
- Development builds (`0.0.0-dev`, e.g. `npm run dev` without `version.json`) still check for updates but cannot self-update. Docker containers (`DANTE_NO_SELF_UPDATE=1`), non-x64 hosts and non-writable installs report a manual update.
- Activity is logged to `<DATA_DIR>/update.log` (`%LOCALAPPDATA%\DanteControlLinux\update.log` on Windows).
- Installations packaged before `version.json` was added report the bundled `package.json` version (e.g. `1.0.0`) and may require one manual update to the first release that includes the button.

The standalone **AES67 Virtual Soundcard** provides the same button and endpoints independently (see `packages/virtual-soundcard/README.md`).

---

## Backend API (`server.ts`)

| Method | Endpoint | Description |
| --- | --- | --- |
| `GET` | `/api/health` | Local server status |
| `GET` | `/api/network/interfaces` | List of host IPv4 interfaces |
| `POST` | `/api/network/scan` | Linux host diagnostics and scan |
| `GET` / `POST` / `DELETE` | `/api/presets` / `/api/presets/:id` | Local XML preset persistence |
| `POST` | `/api/dante/discover` | mDNS discovery (legacy `avahi-browse` when available + raw `UDP 5353` in the Node server; embedded mDNSResponder DNS-SD in the C++ controller) and node sync |
| `POST` | `/api/dante/probe` | Direct ARC `GET_DEVICE_NAME` probe (`UDP 4440`) |
| `POST` | `/api/dante/mdns-browse` | Raw PTR query for `_netaudio-arc._udp.local` |
| `POST` | `/api/dante/sync-device` | Full single-IP sync (ARC + ConMon) |
| `POST` | `/api/dante/telemetry` | ConMon telemetry polling (`UDP 8700`) |
| `POST` | `/api/dante/arc-send` | Send allowlist-validated binary ARC commands |
| `GET` | `/api/update/check` | Compare installed version with the latest GitHub Release (`?force=1` bypasses cache) |
| `GET` | `/api/update/status` | Current update phase, progress and last error |
| `POST` | `/api/update/install` | Download, verify (SHA-256) and install the latest release (loopback only) |

> The Virtual Soundcard HTTP API (`/api/vsoundcard/*`) is served exclusively by the standalone module (`packages/virtual-soundcard/src/standaloneServer.ts`, default port `3001`). See `packages/virtual-soundcard/README.md` for details.

---

## Project Structure

```text
server.ts                              # Express server, Dante routes, UDP sockets, and Vite middleware
Dockerfile                             # Node 22 image with Linux audio/network userspace tools
docker-compose.yml                     # Quick start with network_mode: host
deploy/                                # systemd, PipeWire AES67, and ptp4l templates
deploy/windows/                        # Inno Setup (.iss) script, PowerShell launcher, and silent wrapper
.github/workflows/                     # Automated Linux & Windows builds and releases
scripts/
  install-linux-deps.sh                # Multi-distro Linux dependency installer + build script
  build-windows-installer.ps1          # Packaging + Inno Setup compilation for Windows
packages/
  virtual-soundcard/                   # Self-contained AES67 Virtual Soundcard package (zero external imports)
    package.json                       # Standalone manifest and scripts (build, start, pack:archive)
    vite.config.ts                     # Standalone web console Vite config
    scripts/
      check-isolation.mjs              # Verifies zero imports escape the package
      package-archive.sh               # Produces standalone .tar.gz + .sha256 archive
    src/
      index.ts                         # Backend/engine public barrel export
      routes.ts                        # Reusable Express router (/api/vsoundcard)
      service.ts                       # Node.js AES67 RTP/SAP engine and ARC/ConMon bridge
      standaloneServer.ts              # Standalone server serving API and built UI (port 3001)
      StandaloneApp.tsx                # Independent 3-zone studio shell with dual theme
      update.ts                        # Self-contained in-app update service for the soundcard
      UpdateButton.tsx                 # Header Update button calling /api/update/*
      update.test.ts                   # Unit tests for the update service and helpers
      aes67Engine.ts                   # RTP/SAP/SDP codecs, PCM metering, jitter, ASIO & config generators
      VirtualSoundcardView.tsx         # Exportable UI view (supports optional apiBaseUrl)
      types.ts                         # Internal HostNetworkInterface definition
      internal/                        # Duplicated minimal wire and platform helpers
src/
  App.tsx                              # Network state, ConMon polling, ARC dispatch, toasts, and navigation
  types/dante.ts                       # Shared types
  server/
    platform.ts                        # Host platform helpers
    update.ts                          # In-app update service (GitHub Releases, SHA-256, install/restart)
  components/
    TopBar.tsx                         # Main navigation bar
    UpdateButton.tsx                   # Header Update button calling /api/update/*
    RoutingMatrix.tsx                  # Tx/Rx crosspoint matrix
    ClockStatusView.tsx                # PTPv2 / BMCA status view
    DeviceInfoView.tsx                 # Device table and quick actions
    DeviceViewModal.tsx                # Detailed per-device configuration
    NetworkStatusView.tsx              # Network diagnostics, link status, and errors
    EventsView.tsx                     # Event log
    LinuxHostView.tsx                  # Interfaces, Packet Inspector, and XML Presets
    AddDeviceModal.tsx                 # Manual device addition modal
  utils/
    danteWire.ts                       # Shared ARC/ConMon/mDNS binary codecs and validators
    danteProtocol.ts                   # Packet Inspector wrappers and logging
    danteEngine.ts                     # Routing resolution, BMCA, bandwidth, XML, and Linux commands
```

---

## Security & Validation

- No arbitrary UDP forwarding: the server enforces a strict ARC opcode allowlist and validates every parameter (RFC device names, channel labels without `@`, sample rates, encodings, latencies, 4-digit PINs, ports `1024–65535`).
- Allowed network destinations:
  - **Dante ARC / ConMon Unicast:** private RFC1918 LAN (`10.x`, `172.16–31.x`, `192.168.x`), Dante link-local (`169.254.x.x` excluding `169.254.169.254`), and loopback (`127.0.0.1`).
  - **AES67 / Dante Multicast:** `239.x.x.x` only.
  - Public IPs, `0.0.0.0`, broadcast addresses, and cloud metadata endpoints are rejected with `HTTP 400`.
- No shell-string command execution: system tools are invoked only via `execFile` with fixed, sanitized arguments.

---

## Notes on Real Linux Hardware Usage

- **Linux DAWs (Reaper, Ardour, Carla):** the built-in engine handles AES67 RTP/SAP transport in userspace; to expose a real system audio device, install the generated **PipeWire** config (`~/.config/pipewire/pipewire.conf.d/50-aes67-vsoundcard.conf`) locally or use the **RAVENNA/AES67 ALSA** kernel driver (`aes67-linux-daemon`).
- **Dante Hardware Compatibility:** because the Dante ARC/ConMon protocol is not officially public, initial integration with physical hardware from specific manufacturers may require minor opcode adjustments depending on firmware version.

Pull requests are welcome. One fix or one feature per PR.
