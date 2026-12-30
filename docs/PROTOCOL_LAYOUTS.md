# Tabella Layout e Versioni Protocolli ARC / ConMon

Questo documento raccoglie la tabella di riferimento delle versioni, dei layout header, delle convenzioni offset e della strategia di fallback adottati da **Dante Control Linux** sia nel core C++20 (`cpp/include/dante/wire.hpp`, `cpp/src/wire.cpp`), sia nei helper TypeScript condivisi (`src/utils/danteWire.ts`), sia nel subset isolato della scheda virtuale AES67 (`packages/virtual-soundcard/src/internal/danteWireLite.ts`).

> **Due dialetti distinti.** Il loopback tra controller e scheda virtuale usa opcode e payload locali definite in `danteWire.ts` / `danteWireLite.ts` / `wire.hpp`. Il modulo `src/utils/netaudioProtocol.ts` descrive invece il dialetto nativo Audinate derivato da NetAudio per validazione e pianificazione delle capability: non viene usato per inviare comandi nativi all'hardware e non modifica gli encoder locali.

---

## 1. Strategia di risoluzione (Nearest-Known Fallback)

Quando un dispositivo annuncia una versione di protocollo ARC non elencata esplicitamente nella tabella:

1. Se il campo versione (primi 2 byte big-endian del pacchetto UDP) coincide esattamente con un profilo noto, viene selezionato quel profilo (`exact = true`, `layoutFallback = false`).
2. Altrimenti, se il valore rientra nella famiglia ARC supportata (`0x2700..0x28FF`), viene selezionato il **profilo noto piu alto con `version <= advertisedVersion`** (`layoutFallback = true`).
   - Esempio: `0x2800` ricade su `arc-27ff` (`0x27FF`); `0x2802..0x2808` su `arc-2801`; `0x280A..0x280B` su `arc-2809`; `0x280D..0x280E` su `arc-280C`; `0x2810..0x28FF` su `arc-280F` anziche venire rifiutati.
3. I pacchetti al fuori della famiglia (`< 0x2729` o `> 0x28FF`) vengono scartati come header non validi per evitare falsi positivi da traffico UDP arbitrario.

Per **ConMon**, il resolver locale riconosce esplicitamente solo il profilo `0xFFFF` (`conmon-dcl-ffff`) usato dalla telemetria interna del controller e della scheda virtuale AES67.

---

## 2. Convenzioni su offset e puntatori

Per mantenere coerenza con la documentazione pubblica di interoperabilita:

| Simbolo | Significato | Formula |
| --- | --- | --- |
| `p` | Offset assoluto dal primo byte del payload UDP (header incluso) | `0`-based |
| `c` | Offset nel contenuto ARC / CMC / DBCP (dopo l'header da 10 byte) | `c = p - 10` |
| `r` | Offset nel record ConMon (a partire dalla word di revisione) | `r = p - 24` |
| `ptr` | Puntatore `u16` big-endian | Sempre offset assoluto `p` (`0` = assente) |

Tutti i campi numerici multi-byte sono **big-endian (network byte order)**.

---

## 3. Porte UDP di riferimento

| Porta | Protocollo | Ruolo |
| --- | --- | --- |
| `4440` | ARC | Routing, subscription, nomi canali/dispositivo e comandi di controllo audio |
| `4455` | ARC secondaria | Canale ARC alternativo |
| `5353` | mDNS / DNS-SD | Discovery (`_netaudio-arc._udp`, ecc.) |
| `8700` | ConMon (settings/control) | Impostazioni e telemetria di controllo/monitoraggio |
| `8702` | ConMon info/status | Stato e traffico diagnostico/monitoring |
| `8708` | Heartbeat | Keepalive del dispositivo |
| `8751` / `8752` | Metering | Metering controller / multicast |
| `8800` | CMC | Connection Management / control service |
| `319` / `320` | PTP | Sincronizzazione clock (event / general) |

Le porte native sono esposte come costante in `NET_AUDIO_PORTS`; le porte usate dal loopback locale restano `4440` (ARC) e `8700` (ConMon).

---

## 4. Tabella layout ARC

| ID profilo | Versione (hex) | Descrizione | Header (byte) | Offset contenuto (`c`) | Offset stato | Porta default | Puntatori | Stato |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `arc-legacy-2729` | `0x2729` | ARC legacy serie 2.7.x (firmware `2.7.41`) | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |
| `arc-27ff` | `0x27FF` | ARC default emesso da Dante Control Linux (firmware `2.8.0`) | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Default TX/RX |
| `arc-2801` | `0x2801` | ARC serie 2.8.1; fallback per `0x2802..0x2808` | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |
| `arc-2809` | `0x2809` | ARC serie 2.8.9; fallback per `0x280A..0x280B` | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |
| `arc-280c` | `0x280C` | ARC serie 2.8.12; fallback per `0x280D..0x280E` | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |
| `arc-280f` | `0x280F` | ARC serie 2.8.15; fallback per `0x2810..0x28FF` | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |

> I profili noti derivati da NetAudio sono `0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`. I resolver locali e la scheda virtuale condividono gli stessi profili e gli stessi intervalli di fallback.

**Nota di framing e decodifica:** i frame **di richiesta** emessi da `build_arc_frame` / `buildArcFrame` usano un header da **8 byte** (`[version 2B][len 2B][seq 2B][opcode 2B]`, con almeno 2 byte di payload -> lunghezza totale >= 10 byte), mentre i frame **di risposta** usano un header da **10 byte** (`+ status 2B`, con offset contenuto `c = p - 10`). I decoder `decodeArcHeader` / `decode_arc_header` e tutti i decoder di risposta ARC (`device name`, `channel count`, `tx channels`, `rx channels`) accettano qualsiasi profilo risolto da questa tabella, riportano `protocolVersion`, `layoutId` e `layoutFallback`, e rifiutano le risposte NACK (`status != 0x0000 && status != 0x0001`). Gli encoder continuano a emettere `0x27FF` per piena retrocompatibilita.

---

## 5. Tabella layout ConMon

| ID profilo | Header (hex) | Descrizione | Header (byte) | Offset stato | Offset payload interno | Offset record nativo (`r`) | Porta telemetria | Porte correlate | Stato |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `conmon-dcl-ffff` | `0xFFFF` | Telemetria ConMon v1 di Dante Control Linux (opcode `0x0010`) | `8` | `8` | `10` (`metriche 10..67`, `meter dB 68+`) | `24` *(solo riferimento ConMon nativo)* | `8700` | `8702` (status), `8800` (CMC) | Attivo |

> **Nota tecnica sui limiti attuali:** la codifica/decodifica locale degli opcode interni (`0x1000..0x3014` su ARC e `0xFFFF / 0x0010` su ConMon) e un formato unificato usato tra il controller Dante Control Linux e la scheda virtuale AES67. In `opcode 0x0010`, l'offset byte `24` contiene `frequencyOffsetPpm` (float scalato x1000), mentre `recordOffset = 24` (`r = p - 24`) e conservato solo come riferimento convenzionale per pacchetti ConMon nativi Audinate. Il formato locale non e il dialetto ConMon nativo: per quello il modulo `netaudioProtocol.ts` mette a disposizione un validatore separato.

---

## 6. Dialetto nativo Audinate: validazione e capability

`src/utils/netaudioProtocol.ts` e un modulo puro (nessuna dipendenza Node/DOM) con helper di riferimento derivati da NetAudio, senza trasmettersi su rete:

- **Mappatura firmware -> protocollo:** `arcProtocolFromFirmware` usa il layout a nibble `(major << 12) | (minor << 8) | patch` con clamp a `15.15.255`, poi `knownArcProtocol` seleziona il profilo noto piu alto `<=` identificatore, con fallback `0x27FF` per input non validi. Esempi: `2.8.1 -> 0x2801`, `2.8.9 -> 0x2809`, `2.8.12 -> 0x280C`, `2.8.15 -> 0x280F`, `2.9.0 -> 0x280F`, `4.2.1 -> 0x280F`.
- **Capability:** `arcProtocolCapabilities` e `transmitFlowInventoryProtocols` distinguono dispositivi moderni (`0x2809`, `0x280C`, `0x280F`: inventario canali a pagine da `32`, subscription paginata, flussi segmentati) da quelli legacy (batch da `16` non gestiti, pagine da `32` gestiti; probe e inventario su piu protocolli).
- **Busta di risposta ARC nativa (10 byte):** `inspectNativeArcResponse` verifica `[protocol u16][length u16][transaction u16][opcode u16][result u16][body...]`, lunghezza dichiarata uguale al datagramma, protocollo/opcode attesi e risultato accettato. Distingue `tooShort`, `lengthMismatch`, `unexpectedProtocol`, `unexpectedOpcode`, `rejectedResult`; accetta `Success (0x0001)` e `MorePages (0x8112)` di default.
- **Busta ConMon nativa (minimo 28 byte):** `inspectNativeConMonEnvelope` richiede protocollo `0xFFFF`, lunghezza coincidente, magic ASCII `Audinate` all'offset `16..23` e opcode `u16` all'offset `26`; distingue `tooShort`, `wrongProtocol`, `lengthMismatch`, `wrongMagic`, `unexpectedOpcode`.
- **Autore dei flussi:** `flowAuthoringCapabilities` sceglie la famiglia segmentata (`0x2601`, `media_local_flow_id`, fino a `65535`) se il bit `0x1000` della capability word e impostato; altrimenti la famiglia fissa (`0x2201`, `global_flow_id`, `MAX_LEGACY_FLOW_ID = 32`). I modi media esposti sono `native_dante` e `rtp_aes67`.
- **Encoding PCM:** `pcmEncodingCapabilities` espone gli encoding supportati solo se la bitmap e completa e contiene l'encoding corrente: bit `0x0002 -> PCM16`, `0x0004 -> PCM24`, `0x0008 -> PCM32`; in caso contrario `supportedEncodings = null`.

Questi helper sono coperti da `src/utils/netaudioProtocol.test.ts`. L'invio di comandi nativi a hardware commerciale resta fuori ambito finche il percorso di controllo nativo completo non sara implementato e validato.

---

## 7. Affidabilita del controller e del feed live

- **Scheduler per dispositivo (`src/server/deviceRequestQueue.ts`):** `sendArcExchange` accoda le richieste per destinazione `ip:port`, con massimo `4` richieste in volo e `64` in attesa per dispositivo. Le richieste ad alta priorita superano quelle in coda a bassa priorita, mantenendo FIFO tra pari priorita; discovery in background, probe subnet e polling telemetria usano priorita bassa, mentre i comandi utente restano alta. Timeout e abort in coda rimuovono il lavoro prima dell'avvio; una coda piena rifiuta senza occupare slot.
- **Feed `/ws/live` (`src/server/systemRoutes.ts`):** heartbeat con ping WebSocket ai client silenziosi da `15 s`, chiusura di quelli senza traffico da `45 s`, pulizia dei socket non scrivibili e guardia anti-sovrapposizione del polling telemetria.
- **Separazione telemetria/eventi (`src/utils/liveWsFeed.ts`, `SystemHubView.tsx`):** i frame `telemetry` aggiornano solo lo stato sintetico; gli eventi significativi restano nel log (massimo `32` voci), con fallback HTTP e riconnessione invariati.

---

## 8. Crediti e riferimenti di interoperabilita

- **NetAudio / `chris-ritsen/network-audio-controller`** - Autore: **Chris Ritsen**  
  Repository: <https://github.com/chris-ritsen/network-audio-controller>  
  Licenza: **Unlicense** (pubblico dominio)  
  *Contributo:* fallback al layout di versione nota piu vicina `<=` alla versione annunciata, catalogo completo dei profili ARC (`0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`), mappatura firmware a nibble, capability e paginazione, validazione delle buste ARC/ConMon native, famiglie di autoraggio flussi e bitmap PCM, oltre allo spunto per scheduler a priorita e hardening del feed live.

- **OpenVirtualSoundcard (`docs/PROTOCOL.md`)** - Repository: <https://github.com/armio/OpenVirtualSoundcard>  
  Licenza del repository upstream: **GPL-3.0-or-later**  
  *Uso nel presente progetto:* **solo riferimento informativo documentale** (nessun codice GPL copiato o derivato) per le convenzioni sugli offset (`p`, `c = p - 10`, `r = p - 24`, puntatori `u16` assoluti), gli identificativi di versione header ARC da 10 byte (`0x2729`, `0x27FF`, `0x2809`) e il mapping informativo delle porte UDP (`8700`, `8702`, `8800`).

- **Licenze dei 10 moduli nativi CLI Dante Activator (Linux x86_64):** vedere `cpp/THIRD_PARTY_NOTICES.md`.

*Dante e un marchio registrato di Audinate Pty Ltd. Questo progetto e indipendente e non affiliato ad Audinate.*
