# Tabella Layout e Versioni Protocolli ARC / ConMon

Questo documento raccoglie la tabella di riferimento delle versioni, dei layout header, delle convenzioni offset e della strategia di fallback adottati da **Dante Control Linux** sia nel core C++20 (`cpp/include/dante/wire.hpp`, `cpp/src/wire.cpp`), sia nei helper TypeScript condivisi (`src/utils/danteWire.ts`), sia nel subset isolato della scheda virtuale AES67 (`packages/virtual-soundcard/src/internal/danteWireLite.ts`).

---

## 1. Strategia di risoluzione (Nearest-Known Fallback)

Quando un dispositivo annuncia una versione di protocollo ARC non elencata esplicitamente nella tabella:

1. Se il campo versione (primi 2 byte big-endian del pacchetto UDP) coincide esattamente con un profilo noto, viene selezionato quel profilo (`exact = true`, `layoutFallback = false`).
2. Altrimenti, se il valore rientra nella famiglia ARC supportata (`0x2700..0x28FF`), viene selezionato il **profilo noto più alto con `version <= advertisedVersion`** (`layoutFallback = true`).
   - Esempio: `0x2800`–`0x2808` ricadono su `arc-27ff` (`0x27FF`); `0x280A`–`0x280E` (e fino a `0x28FF`) utilizzano in fallback il layout `arc-2809` (`0x2809`) anziché venire rifiutati.
3. I pacchetti al di fuori della famiglia (`< 0x2729` o `> 0x28FF`) vengono scartati come header non validi per evitare falsi positivi da traffico UDP arbitrario.

Per **ConMon**, il resolver attuale riconosce esplicitamente solo il profilo locale `0xFFFF` (`conmon-dcl-ffff`) usato dalla telemetria interna del controller e della scheda virtuale AES67.

---

## 2. Convenzioni su offset e puntatori

Per mantenere coerenza con la documentazione pubblica di interoperabilità:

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
| `5353` | mDNS / DNS-SD | Discovery (`_netaudio-arc._udp`, ecc.) |
| `8700` | ConMon (settings/control) | Impostazioni e telemetria di controllo/monitoraggio |
| `8702` | ConMon (status/monitoring) | Stato e traffico diagnostico/monitoring |
| `8800` | CMC | Connection Management / control service |
| `319` / `320` | PTP | Sincronizzazione clock (event / general) |

---

## 4. Tabella layout ARC

| ID profilo | Versione (hex) | Descrizione | Header (byte) | Offset contenuto (`c`) | Offset stato | Porta default | Puntatori | Stato |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `arc-legacy-2729` | `0x2729` | ARC legacy serie 2.7.x | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode) |
| `arc-27ff` | `0x27FF` | ARC default emesso da Dante Control Linux | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Default TX/RX |
| `arc-2809` | `0x2809` | ARC serie 2.8.x | `10` | `10` | `8` | `4440` | Assoluti (`p`) | Noto (decode + fallback per `0x280A..0x28FF`) |

**Nota di framing e decodifica:** i frame **di richiesta** emessi da `build_arc_frame` / `buildArcFrame` usano un header da **8 byte** (`[version 2B][len 2B][seq 2B][opcode 2B]`, con almeno 2 byte di payload -> lunghezza totale >= 10 byte), mentre i frame **di risposta** usano un header da **10 byte** (`+ status 2B`, con offset contenuto `c = p - 10`). I decoder `decodeArcHeader` / `decode_arc_header` e tutti i decoder di risposta ARC (`device name`, `channel count`, `tx channels`, `rx channels`) accettano qualsiasi profilo risolto da questa tabella, riportano `protocolVersion`, `layoutId` e `layoutFallback`, e rifiutano le risposte NACK (`status != 0x0000 && status != 0x0001`). Gli encoder continuano a emettere `0x27FF` per piena retrocompatibilità.

---

## 5. Tabella layout ConMon

| ID profilo | Header (hex) | Descrizione | Header (byte) | Offset stato | Offset payload interno | Offset record nativo (`r`) | Porta telemetria | Porte correlate | Stato |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `conmon-dcl-ffff` | `0xFFFF` | Telemetria ConMon v1 di Dante Control Linux (opcode `0x0010`) | `8` | `8` | `10` (`metriche 10..67`, `meter dB 68+`) | `24` *(solo riferimento ConMon nativo)* | `8700` | `8702` (status), `8800` (CMC) | Attivo |

> **Nota tecnica sui limiti attuali:** la nostra codifica/decodifica degli opcode interni (`0x1000..0x3014` su ARC e `0xFFFF / 0x0010` su ConMon) è un formato unificato usato tra il controller Dante Control Linux e la nostra scheda virtuale AES67. In `opcode 0x0010`, l'offset byte `24` contiene `frequencyOffsetPpm` (float scalato ×1000), mentre `recordOffset = 24` (`r = p - 24`) è conservato nella tabella solo come riferimento convenzionale per pacchetti ConMon nativi Audinate. Su hardware Dante commerciale alcune versioni firmware utilizzano opcode e payload aggiuntivi specifici non ancora mappati: questa tabella prepara la struttura di risoluzione multi-versione e il fallback senza alterare i byte già usati dai test e dal loopback locale.

---

## 6. Crediti e riferimenti di interoperabilità

- **NetAudio / `chris-ritsen/network-audio-controller`** — Autore: **Chris Ritsen**  
  Repository: <https://github.com/chris-ritsen/network-audio-controller>  
  Licenza: **Unlicense** (pubblico dominio)  
  *Contributo ispirazionale:* strategia di **fallback al layout di versione nota più vicino `<=` alla versione annunciata** (es. gestione delle versioni `2.8.10–2.8.14` introdotta in NetAudio v0.5.7) e separazione chiara tra dominio ARC e ConMon.

- **OpenVirtualSoundcard (`docs/PROTOCOL.md`)** — Repository: <https://github.com/armio/OpenVirtualSoundcard>  
  Licenza del repository upstream: **GPL-3.0-or-later**  
  *Uso nel presente progetto:* **solo riferimento informativo documentale** (nessun codice GPL copiato o derivato) per le convenzioni sugli offset (`p`, `c = p - 10`, `r = p - 24`, puntatori `u16` assoluti), gli identificativi di versione header ARC da 10 byte (`0x2729`, `0x27FF`, `0x2809`) e il mapping informativo delle porte UDP (`8700`, `8702`, `8800`).

- **Licenze dei 10 moduli nativi CLI Dante Activator (Linux x86_64):** vedere `cpp/THIRD_PARTY_NOTICES.md`.

*Dante® è un marchio registrato di Audinate Pty Ltd. Questo progetto è indipendente e non affiliato ad Audinate.*
