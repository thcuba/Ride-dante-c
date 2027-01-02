# Backend API

The main HTTP API is served by `server.ts` (port `3000`, configurable via `PORT`).

## Endpoints

| Method | Endpoint | Description |
| --- | --- | --- |
| `GET` | `/api/health` | Local server health status |
| `GET` | `/api/network/interfaces` | List of host IPv4 network interfaces |
| `POST` | `/api/network/scan` | Linux host diagnostics and scanning |
| `GET` / `POST` / `DELETE` | `/api/presets` / `/api/presets/:id` | Local XML preset persistence |
| `POST` | `/api/dante/discover` | mDNS discovery (legacy `avahi-browse` when available + raw `UDP 5353` in the Node server; DNS-SD via embedded mDNSResponder in the C++ controller) and node sync |
| `POST` | `/api/dante/probe` | Direct ARC `GET_DEVICE_NAME` probe (`UDP 4440`) |
| `POST` | `/api/dante/mdns-browse` | Raw PTR query for `_netaudio-arc._udp.local` |
| `POST` | `/api/dante/sync-device` | Full sync of a single IP (ARC + ConMon) |
| `POST` | `/api/dante/telemetry` | ConMon telemetry polling (`UDP 8700`) |
| `POST` | `/api/dante/arc-send` | Send binary ARC commands validated against the allowlist |
| `GET` | `/api/update/check` | Compare installed version against the latest GitHub Release (`?force=1` bypasses cache) |
| `GET` | `/api/update/status` | Current update phase, progress, and last error |
| `POST` | `/api/update/install` | Download, SHA-256 verify, and install the latest release (loopback only) |

Validation rules for opcodes and network destinations are documented in [SECURITY.md](SECURITY.md); the update flow is in [UPDATES.md](UPDATES.md).

## Live WebSocket

The `/ws/live` feed (in `src/server/systemRoutes.ts`, logic in `src/utils/liveWsFeed.ts`) exposes real-time status updates:

- heartbeat sending WebSocket pings to clients silent for `15 s`, closing clients with no traffic for `45 s`, and cleaning up unwritable sockets;
- overlap guard on telemetry polling;
- separation between `telemetry` frames (updating summary state) and significant events (log capped at `32` entries), with HTTP fallback and reconnection.

## Virtual Soundcard API

The Virtual Soundcard HTTP API (`/api/vsoundcard/*`) is served exclusively by the standalone module `packages/virtual-soundcard/src/standaloneServer.ts` (default port `3001`). See [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md) and [VIRTUAL_SOUNDCARD.md](VIRTUAL_SOUNDCARD.md).

## Local Virtual Soundcard Discovery

- `POST /api/dante/local-soundcard`: queries the virtual soundcard's local HTTP endpoint (`VSOUNDCARD_URL`, default `http://127.0.0.1:3001`) and exposes its status, `arcBridgeActive`, ARC channels, and clock preferences as the `local-vsoundcard` device.
- `POST /api/dante/discover`: includes the local result (`discoveredVia: "local-http"`) alongside mDNS/Avahi and configured devices. Virtual Soundcard instances on other LAN hosts are discovered via mDNS (`discoveredVia: "mdns-raw"`) through the DNS-SD responder embedded in `packages/virtual-soundcard` (`UDP 5353`, service `_netaudio-arc._udp.local`).
- `GET /api/vsoundcard/status` (standalone soundcard server, default `http://127.0.0.1:3001`): among status fields it exposes `mdnsListening` (mDNS responder active) and `mdnsInstanceName` (e.g., `Linux-AES67-VSC._netaudio-arc._udp.local`, `null` if inactive).
- `POST /api/dante/arc-send` with `type: "set_clock_config"`: boolean `preferredLeader` and `syncToExternal`, integer `domain` 0-127 (default 0), integer `priority1` 0-255 (default 128). Invalid or out-of-range values return HTTP `400` without sending a frame.
