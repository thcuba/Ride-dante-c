# API del backend

Le API HTTP principali sono servite da `server.ts` (porta `3000`, configurabile via `PORT`).

## Endpoint

| Metodo | Endpoint | Descrizione |
| --- | --- | --- |
| `GET` | `/api/health` | Stato del server locale |
| `GET` | `/api/network/interfaces` | Elenco delle interfacce IPv4 dell'host |
| `POST` | `/api/network/scan` | Diagnostica e scansione dell'host Linux |
| `GET` / `POST` / `DELETE` | `/api/presets` / `/api/presets/:id` | Persistenza locale dei preset XML |
| `POST` | `/api/dante/discover` | Discovery mDNS (legacy `avahi-browse` quando disponibile + raw `UDP 5353` nel server Node; DNS-SD con mDNSResponder incorporato nel controller C++) e sync dei nodi |
| `POST` | `/api/dante/probe` | Probe ARC diretto `GET_DEVICE_NAME` (`UDP 4440`) |
| `POST` | `/api/dante/mdns-browse` | Query PTR raw per `_netaudio-arc._udp.local` |
| `POST` | `/api/dante/sync-device` | Sync completo di un singolo IP (ARC + ConMon) |
| `POST` | `/api/dante/telemetry` | Polling telemetria ConMon (`UDP 8700`) |
| `POST` | `/api/dante/arc-send` | Invio di comandi ARC binari validati tramite allowlist |
| `GET` | `/api/update/check` | Confronto tra versione installata e ultima GitHub Release (`?force=1` bypassa la cache) |
| `GET` | `/api/update/status` | Fase corrente dell'aggiornamento, progresso e ultimo errore |
| `POST` | `/api/update/install` | Download, verifica SHA-256 e installazione dell'ultima release (solo loopback) |

Le regole di validazione su opcode e destinazioni di rete sono descritte in [SECURITY.md](SECURITY.md); il flusso di aggiornamento è in [UPDATES.md](UPDATES.md).

## WebSocket live

Il feed `/ws/live` (in `src/server/systemRoutes.ts`, logica in `src/utils/liveWsFeed.ts`) espone aggiornamenti di stato in tempo reale:

- heartbeat con ping WebSocket ai client silenziosi da `15 s`, chiusura di quelli senza traffico da `45 s`, pulizia dei socket non scrivibili;
- guardia anti-sovrapposizione sul polling telemetria;
- separazione tra frame `telemetry` (aggiornano lo stato sintetico) ed eventi significativi (log con massimo `32` voci), con fallback HTTP e riconnessione.

## API della Virtual Soundcard

L'API HTTP della Virtual Soundcard (`/api/vsoundcard/*`) e servita esclusivamente dal modulo standalone `packages/virtual-soundcard/src/standaloneServer.ts` (porta predefinita `3001`). Vedi [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md) e [VIRTUAL_SOUNDCARD.md](VIRTUAL_SOUNDCARD.md).

## Discovery locale della Virtual Soundcard

- `POST /api/dante/local-soundcard`: interroga l'HTTP locale della scheda virtuale (`VSOUNDCARD_URL`, default `http://127.0.0.1:3001`), ne espone stato, `arcBridgeActive`, canali ARC e preferenze clock come dispositivo `local-vsoundcard`.
- `POST /api/dante/discover`: include il risultato locale (`discoveredVia: "local-http"`) insieme a mDNS/Avahi e ai dispositivi configurati. Le istanze della Virtual Soundcard su altri host della LAN vengono rilevate via mDNS (`discoveredVia: "mdns-raw"`) tramite il responder DNS-SD incorporato nel package `packages/virtual-soundcard` (`UDP 5353`, servizio `_netaudio-arc._udp.local`).
- `GET /api/vsoundcard/status` (server standalone della scheda, default `http://127.0.0.1:3001`): tra i campi di stato espone `mdnsListening` (responder mDNS attivo) e `mdnsInstanceName` (es. `Linux-AES67-VSC._netaudio-arc._udp.local`, `null` se non attivo).
- `POST /api/dante/arc-send` con `type: "set_clock_config"`: `preferredLeader` e `syncToExternal` booleani, `domain` intero 0-127 (default 0), `priority1` intero 0-255 (default 128). Valori non validi o fuori range restituiscono HTTP `400` senza inviare frame.
