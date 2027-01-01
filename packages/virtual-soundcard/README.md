# AES67 Virtual Soundcard (Standalone Package)

Self-contained **AES67 RTP/SAP Virtual Soundcard** package with an independent web console, Express server, optional Dante ARC/ConMon bridge, Linux audio host diagnostics, and ASIO bridge configuration console.

It has **zero imports outside this directory**, so it can be built, packaged, and deployed separately from **Dante Control Linux**.

> Note: This package provides real UDP/AES67 RTP transport, SAP/SDP announcements, ARC/ConMon compatibility bridging, and the native RTP-ASIO bridge: the Windows installer bundles and registers the project's own ASIO 2.3 driver (`dante_vsc_asio.dll`, "Dante Virtual Soundcard ASIO", built from `drivers/windows-dante-vsc/`), so DAW render is transmitted on AES67 Tx streams and received RTP is delivered to DAW capture. FlexASIO is no longer required (legacy optional export only). The experimental WDM/PortCls kernel driver is not part of this package.

## Requirements

- **Node.js** `>= 22.18.0`
- Default HTTP port: `3001` (override with `VSOUNDCARD_PORT` or `PORT`)
- Default bind host: `127.0.0.1` (override with `VSOUNDCARD_HOST`)

## Commands

```bash
# Install standalone dependencies
npm install

# Verify zero external relative imports
npm run check:isolation

# Type-check frontend and backend
npm run lint

# Build the standalone web console into dist/
npm run build

# Start server + built UI at http://127.0.0.1:3001
npm run start

# Create release tarball (.tar.gz) + SHA-256 checksum
npm run pack:archive
```

## API Endpoints

| Method | Endpoint | Description |
| --- | --- | --- |
| `GET` | `/api/health` | Service status, version, host platform, and UI availability |
| `GET` | `/api/network/interfaces` | Available IPv4 network interfaces |
| `GET` | `/api/vsoundcard/status` | Live AES67 engine status, Tx/Rx stats, SAP streams, and host tools |
| `POST` | `/api/vsoundcard/config` | Validate and save configuration |
| `POST` | `/api/vsoundcard/start` | Start RTP/SAP engine and optional ARC/ConMon bridge |
| `POST` | `/api/vsoundcard/stop` | Send SAP delete packet and stop sockets |
| `POST` | `/api/vsoundcard/sap-announce` | Send a manual SAP/SDP announcement |
| `DELETE` | `/api/vsoundcard/discovered` | Clear discovered SAP streams |
| `GET` | `/api/update/check` | Compare installed version with the latest GitHub Release of `thcuba/Ride-dante` (`?force=1` bypasses cache) |
| `GET` | `/api/update/status` | Current update phase, progress and last error |
| `POST` | `/api/update/install` | Download, verify (SHA-256) and install the latest release (loopback only) |

## In-App Updates (Update button)

The console header includes an **Aggiorna** button that checks the latest GitHub Release of `thcuba/Ride-dante` and upgrades the installed soundcard in place:

- **Linux:** installs `aes67-virtual-soundcard-<v>.tar.gz` over the installation directory (must be writable by the service user). With systemd the process exits with code `1` so the unit restarts (`Restart=on-failure`); manual runs spawn a new process and exit with code `0`.
- **Windows:** launches `AES67VirtualSoundcard-Setup-<v>-x64.exe` silently (`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS`) with UAC elevation, then restarts through `start-vsoundcard.vbs`.
- The installed version comes from `version.json` (written by `scripts/package-archive.sh` and `scripts/build-windows-installer.ps1`), with `VSOUNDCARD_APP_VERSION` and the bundled `package.json` as fallbacks; `GET /api/health` exposes it as `version`.
- Downloads are restricted to official `https://github.com/thcuba/Ride-dante/releases/download/<tag>/<asset>` URLs and verified against the SHA-256 digest from the release metadata and `.sha256` sidecar before installation.
- Self-update is disabled (manual instructions are shown) for development builds (`0.0.0-dev`), Docker/container environments (`VSOUNDCARD_NO_SELF_UPDATE=1`, `DANTE_NO_SELF_UPDATE=1`), non-x64 hosts and non-writable install directories.
- Logs are written to `%LOCALAPPDATA%\AES67VirtualSoundcard\update.log` on Windows (temp directory fallback elsewhere).

## Windows Graphical Installer (`.exe` with Inno Setup 6)

An isolated Windows 10/11 installer wizard (`deploy/windows/vsoundcard.iss`) packages the built console, backend, isolated icon, silent launcher (`launcher.ps1` + `start-vsoundcard.vbs`), the native ASIO driver (`drivers\dante_vsc_asio.dll`, built by `drivers/windows-dante-vsc/scripts/build.ps1 -SkipKernel` and registered/unregistered with `regsvr32` by the installer), and a SHA-256-verified portable **Node.js 22** runtime (`>= 22.18.0`). It installs side-by-side with **Dante Control Linux** using its own directory, `%LOCALAPPDATA%\AES67VirtualSoundcard` logs/PID path, default HTTP port (`3001`), and reversible private/domain **Windows Firewall** rules (`UDP 9875, 5004-5020, 4440, 8700, 5353` — the last one for mDNS discovery, scoped to `LocalSubnet` — and `TCP 3001` on `LocalSubnet`).

```powershell
# Build UI, verify isolation, bundle portable Node.js 22, and compile the .exe installer
pwsh -File packages/virtual-soundcard/scripts/build-windows-installer.ps1 -Version 1.0.0
```

Output: `packages/virtual-soundcard/build-win/out/AES67VirtualSoundcard-Setup-<version>-x64.exe`.

## Interoperability With Dante Control Linux

This package runs completely independently from **Dante Control Linux** (neither app imports or bundles the other). When the optional Dante ARC/ConMon bridge is enabled (`UDP 4440` / `UDP 8700`), the soundcard also runs a built-in mDNS/DNS-SD responder (`UDP 5353`) that announces `_netaudio-arc._udp.local` with `PTR`, `SRV`, `TXT` and `A` records for the configured `bindIp` and device name. **Dante Control Linux** discovers it via standard mDNS (from a remote Raspberry Pi or any LAN host), then routes audio to it over real UDP like any external Dante node. The web console shows `mDNS UDP 5353` in the interface hint and the advertised instance name in the footer; `GET /api/vsoundcard/status` exposes `mdnsListening` and `mdnsInstanceName`.
