# Installation, Startup, and Build

## Requirements

- **Node.js** `>= 22.18.0` (native execution of erasable TypeScript in production)
- **Linux** recommended for LAN multicast sockets (`mDNS`/`DNS-SD` UDP 5353, even without Avahi), `ptp4l`, and PipeWire/ALSA integration
- **C++20 backend (optional):** Linux x86_64 with `gcc`/`g++`, `make`, `cmake`, `ninja-build`, `perl` for the 10 pinned modules (compiled from source with `make -C cpp deps`)
- Local HTTP port: `3000` (configurable via the `PORT` environment variable)

## Quick Start and Build

```bash
# Install dependencies
npm install

# Start in development mode (Express + Vite middleware on http://localhost:3000)
npm run dev

# TypeScript check
npm run lint

# Build the frontend for production and start the server
npm run build
npm run start

# Optional: start the standalone Virtual Soundcard module on http://localhost:3001
npm run build:vsoundcard
npm run start:vsoundcard
```

## Automated Linux Setup (External Dependencies)

`scripts/install-linux-deps.sh` supports **Debian/Ubuntu/Mint/Pop!_OS** (`apt`), **Fedora/RHEL/Rocky/Alma** (`dnf`), and **Arch/Manjaro/EndeavourOS** (`pacman`). It installs system packages (`linuxptp`, `pipewire`, `wireplumber`, `alsa-utils`, `iproute2`; no Avahi package required), configures `/etc/linuxptp/aes67.cfg`, verifies Node.js `>= 22`, and runs `npm install && npm run build`.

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
- `--skip-npm` to install only system packages

## Running with Docker (Linux LAN)

The `Dockerfile` runs as the unprivileged `node` user and installs only `ca-certificates` (no `avahi-daemon`/`avahi-utils`: mDNS uses raw UDP 5353 in the Node server, while the C++ controller embeds mDNSResponder 379.27.1). `docker-compose.yml` uses `network_mode: host` so AES67 multicast, mDNS, and ARC work on the local network:

```bash
docker compose up --build -d
```

> Note: `ptp4l`, PipeWire, WirePlumber, ALSA (`snd-aloop`), `ravenna-alsa-lkm`, and `iproute2` must run directly on the Linux host, not inside the unprivileged container. No D-Bus/Avahi socket mount is needed: the Node server queries `224.0.0.251:5353` directly using raw multicast mDNS, and the C++ controller runs the embedded mDNSResponder core in-process.

## Windows Graphical Installer (`.exe` with Inno Setup 6)

A complete package is available for **Windows 10/11**, limited to the local server and native UDP protocols (ARC, ConMon, raw mDNS, AES67 RTP, SAP/SDP), with no kernel drivers and no changes to Linux configuration:

- **Graphical wizard (`deploy/windows/dante-control.iss`):** installs the built application together with a portable **Node.js 22** runtime verified via SHA-256, creates Desktop/Start Menu shortcuts with a silent launcher (`launcher.ps1` + `start-dante-control.vbs`), offers optional autostart, and configures reversible **Windows Firewall** rules for the private LAN (`UDP 4440, 8700, 5353, 9875, 5004-5020` and `TCP 3000` on `LocalSubnet`).
- **User presets:** on Windows, presets are saved in `%LOCALAPPDATA%\DanteControlLinux` to avoid permission issues under `Program Files` and can be kept or removed on uninstall.

### Local Build on Windows

Requirements: **PowerShell 7+** (or Windows PowerShell), **Node.js >= 22**, and **Inno Setup 6** (`ISCC.exe`).

```powershell
# Build frontend, bundle portable Node.js 22 (SHA-256 verified), and generate the .exe installer
pwsh -File scripts/build-windows-installer.ps1 -Version 1.0.0

# Optional: reuse a local node.exe and/or apply an Authenticode signature
pwsh -File scripts/build-windows-installer.ps1 `
  -Version 1.0.0 `
  -NodeExePath "C:\Program Files\nodejs\node.exe" `
  -SignCertPath "C:\certs\codesign.pfx" `
  -SignCertPassword "<password>"
```

The final executable is written to `build-win/out/DanteControlLinux-Setup-<version>-x64.exe`.

> SmartScreen note: if the `.exe` installer is not signed with an Authenticode certificate, Windows Defender SmartScreen may display a warning on first launch.

## Automated Builds on GitHub Actions

The full list of workflows (CI, Linux/Windows builds, releases, E2E, workflow validation, Dependabot) along with their triggers and outputs is described in [CI_WORKFLOWS.md](CI_WORKFLOWS.md).
