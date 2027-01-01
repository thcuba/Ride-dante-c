# Dante Control Linux

Interfaccia web e backend Node.js/Linux per scoprire, diagnosticare e configurare reti audio **Dante** tramite ARC (`UDP 4440`), ConMon (`UDP 8700`) e mDNS/DNS-SD (`UDP 5353`). Il repository include anche un backend **C++20** (`cpp/`) basato sui 10 moduli open source elencati da Audinate per **CLI Dante Activator (Linux x86_64)** e un pacchetto autonomo **AES67 Virtual Soundcard** (`packages/virtual-soundcard/`, porta `3001`) con engine RTP e bridge opzionale per ARC/ConMon.

> **Ambito e stato:** la parte Node.js e la scheda virtuale sono una base sperimentale, non un controller o una scheda virtuale certificati da Audinate. La libreria `netaudioProtocol` decodifica e valida flussi e buste native, ma non sostituisce un'implementazione ufficiale delle API Dante. Il modulo Windows in `drivers/windows-dante-vsc/` realizza il driver ASIO 2.3 nativo del progetto (`dante_vsc_asio.dll`, `Dante Virtual Soundcard ASIO`), compilato e registrato dall'installer della scheda virtuale e collegato via RTP al suo engine AES67; il driver WDM/PortCls resta sperimentale e non deve essere considerato operativo fino a nuova verifica.

## Avvio rapido

Requisiti principali: **Node.js >= 22.18.0**, Linux raccomandato per multicast mDNS, `ptp4l` e PipeWire/ALSA; porta HTTP locale `3000` (configurabile con `PORT`).

```bash
npm install
npm run dev          # sviluppo su http://localhost:3000
npm run lint         # controllo TypeScript
npm run build
npm run start        # produzione su http://localhost:3000
```

Installazione automatica Linux: `bash scripts/install-linux-deps.sh --dry-run` per l'anteprima. Dettagli per Docker, pacchetti, installer Windows e workflow GitHub Actions in [`docs/INSTALLATION.md`](docs/INSTALLATION.md) e [`docs/CI_WORKFLOWS.md`](docs/CI_WORKFLOWS.md).

## Funzionalita principali

- **Controllo rete Dante:** matrice di routing Tx -> Rx, patch diagonale, filtri, indicatori di stato, protezione dal self-routing e sintesi delle coppie Tx/Rx; vista clock PTPv2/BMCA con preferenze e telemetria; modali di configurazione per nome dispositivo, etichette canale, rate, latenza e opzioni Device/AES67 disponibili; stato rete con banda stimata e contatori ConMon; log eventi; **Linux Host** con Packet Inspector, probe ARC, query mDNS raw, dump esadecimali e preset XML.
- **Affidabilita:** scheduler per dispositivo con priorita (`src/server/deviceRequestQueue.ts`), hub `/ws/live` con heartbeat e polling telemetria single-flight, separazione tra riepilogo telemetria e log eventi.
- **Libreria protocolli nativa (`src/utils/netaudioProtocol.ts`):** profili ARC, capacita, validazione buste ARC/ConMon, parser di flussi TX/RX (anche video segmentati), heartbeat e macchina a stati `FlowInventory`. Solo decodifica/validazione/pianificazione: non invia comandi nativi all'hardware e non sostituisce il dialetto di loopback locale. Vedi [`docs/PROTOCOL_LAYOUTS.md`](docs/PROTOCOL_LAYOUTS.md).
- **AES67 Virtual Soundcard standalone:** engine RTP RFC-3550 (`L24`/`L16`, 48/96 kHz), annunci SAP/SDP (porta 9875), bridge ARC/ConMon opzionale, rilevamento integrazione Linux (`PipeWire`, RAVENNA ALSA, `ptp4l`) con export configurazioni.
- **Aggiornamenti in-app:** pulsante **Aggiorna** via GitHub Releases con verifica SHA-256 e installazione per piattaforma.
- **Sicurezza:** allowlist opcode ARC, validazione parametri, destinazioni di rete ristrette a LAN privata/link-local/loopback e multicast `239.x.x.x`, nessuna esecuzione via shell string.

## Stato delle funzionalita

| Area | Stato |
| --- | --- |
| Controller web Node.js/React | Implementato come console locale, con test unitari, lint e build di produzione |
| Discovery e telemetria ARC/ConMon/mDNS | Implementati tramite UDP locale e parsing; alcuni dispositivi possono esporre dialetti o firmware non supportati |
| Libreria `netaudioProtocol` | Implementa decodifica, validazione e pianificazione; non invia comandi native a hardware esterno |
| Backend C++20 | Compila i 10 moduli pinned ed espone la CLI; le funzioni hardware dipendono dal supporto reale del sistema |
| AES67 Virtual Soundcard | Engine RTP/SAP reale, bridge ARC/ConMon opzionale e bridge RTP-ASIO nativo (DAW render -> RTP Tx, RTP Rx -> capture DAW) tramite `dante_vsc_asio.dll`; l'export FlexASIO resta solo un'alternativa legacy di terze parti |
| DLL ASIO Windows | Driver ASIO 2.3 nativo del progetto (`Dante Virtual Soundcard ASIO`) con backend loopback, RTP unicast o Dante nativo; testato in host simulato e via bridge RTP, non in una DAW commerciale |
| Driver WDM/PortCls | Derivato da Microsoft SysVAD (MS-PL) con trasporto RTP/UDP in kernel via WSK: compila senza warning, `infverif` OK, `Inf2Cat` 0 errori/0 warning; non firmato, mai caricato ne' provato a runtime |

## Documentazione

Tutta la documentazione estesa e in [`docs/`](docs/README.md):

| Documento | Contenuto |
| --- | --- |
| [`docs/README.md`](docs/README.md) | Indice della documentazione |
| [`docs/INSTALLATION.md`](docs/INSTALLATION.md) | Requisiti, avvio, installazione Linux automatica, Docker, installer Windows |
| [`docs/CI_WORKFLOWS.md`](docs/CI_WORKFLOWS.md) | CI, build automatiche, release e Dependabot |
| [`docs/PROTOCOL_LAYOUTS.md`](docs/PROTOCOL_LAYOUTS.md) | Layout ARC/ConMon, profili, dialetto nativo e parser, affidabilita |
| [`docs/UPDATES.md`](docs/UPDATES.md) | Aggiornamenti in-app |
| [`docs/API.md`](docs/API.md) | API HTTP del backend e feed WebSocket live |
| [`docs/SECURITY.md`](docs/SECURITY.md) | Validazione e sicurezza |
| [`docs/PROJECT_STRUCTURE.md`](docs/PROJECT_STRUCTURE.md) | Mappa del repository |
| [`docs/VIRTUAL_SOUNDCARD.md`](docs/VIRTUAL_SOUNDCARD.md) | Scheda virtuale AES67 standalone |
| [`docs/CPP_BACKEND.md`](docs/CPP_BACKEND.md) | Backend C++20 Activator e 10 moduli pinned |
| [`docs/CREDITS.md`](docs/CREDITS.md) | Crediti, licenze e provenienza delle idee esterne |
| [`cpp/README.md`](cpp/README.md) | Build e API del backend C++20 |
| [`packages/virtual-soundcard/README.md`](packages/virtual-soundcard/README.md) | Documentazione di modulo della scheda virtuale |
| [`drivers/windows-dante-vsc/README.md`](drivers/windows-dante-vsc/README.md) | Modulo esterno Windows ASIO 2.3 + driver WDM/PortCls WaveRT (sperimentale) |

## Crediti

Le idee di protocollo derivate da [NetAudio / `chris-ritsen/network-audio-controller`](https://github.com/chris-ritsen/network-audio-controller) (autore **Chris Ritsen**, licenza **Unlicense**) sono state reimplementate in TypeScript; [`armio/OpenVirtualSoundcard`](https://github.com/armio/OpenVirtualSoundcard) (GPL-3.0-or-later) e stato usato solo come riferimento documentale, senza copiare codice; le licenze dei moduli C++ sono in [`cpp/THIRD_PARTY_NOTICES.md`](cpp/THIRD_PARTY_NOTICES.md). Dettagli e limiti in [`docs/CREDITS.md`](docs/CREDITS.md).

> *Dante e un marchio registrato di Audinate Pty Ltd. Questo progetto e indipendente e non affiliato ad Audinate.*

Pull requests are welcome. One fix or one feature per PR.

## Windows e scheda virtuale AES67

Su Windows 10/11 controller e scheda virtuale AES67 funzionano side-by-side: il controller trova la scheda tramite HTTP locale (`127.0.0.1:3001`) e bridge ARC/ConMon UDP reale. Il clock e' automatico PTP di rete con preferenze *Preferred Leader* / *Sync to External*. Il driver ASIO nativo del progetto (`Dante Virtual Soundcard ASIO`, `dante_vsc_asio.dll`) e' incluso nell'installer di AES67 Virtual Soundcard, che lo registra e attiva il bridge RTP-ASIO: cio' che la DAW riproduce viene trasmesso sugli stream Tx AES67 e i pacchetti RTP ricevuti arrivano in capture. FlexASIO non e' piu' necessario (resta solo un'alternativa legacy di terze parti). Dettagli in [docs/VIRTUAL_SOUNDCARD.md](docs/VIRTUAL_SOUNDCARD.md).

In piu', in [`drivers/windows-dante-vsc/`](drivers/windows-dante-vsc/README.md) e' disponibile un **modulo esterno sperimentale** per Windows: una DLL ASIO 2.3 nativa in user mode (`dante_vsc_asio.dll`, backend `loopback`, `aes67` RTP unicast L16/L24 o `dante` media nativo unicast S16/S24/S32 con keepalive, canali e tassi configurabili tramite variabili `DANTE_ASIO_*`) e un driver kernel WDM/PortCls WaveRT derivato da Microsoft SysVAD (licenza MS-PL, provenienza in `drivers/windows-dante-vsc/src/wdm/THIRD_PARTY_NOTICES.md`) con trasporto RTP/UDP in kernel via WSK (`dante_transport.cpp`, L16/L24, configurazione da registro) per endpoint render/capture. La DLL e' collegata all'engine TypeScript della scheda virtuale tramite `asio-bridge.json` (scritto dalla scheda all'avvio del bridge) e comunicazione RTP su loopback. La DLL viene coperta da test automatici; il driver WDM **compila senza warning** con verifica INF e catalogo (non firmato) ma **non e' stato caricato ne' provato a runtime** e non e' dichiarato operativo finche' firma, installazione e test audio reale su Windows non saranno verificati.
