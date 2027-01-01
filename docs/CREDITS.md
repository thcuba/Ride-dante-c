# Crediti e riferimenti esterni

Questo progetto e indipendente e non affiliato ad Audinate Pty Ltd. **Dante** e un marchio registrato di Audinate Pty Ltd. Qui sotto sono elencate, in modo trasparente, le fonti esterne che hanno ispirato o aiutato il lavoro, con licenza e tipo di contributo.

## NetAudio - `chris-ritsen/network-audio-controller`

- **Autore:** Chris Ritsen
- **Repository:** <https://github.com/chris-ritsen/network-audio-controller> (revisione di riferimento: v0.6.6, crate Rust `netaudio-core`)
- **Licenza:** **Unlicense** (pubblico dominio)
- **Contributo:** conoscenza del protocollo nativo Audinate e idee di progetto, reimplementate in TypeScript in `src/utils/netaudioProtocol.ts` e integrate nel controller:
  - fallback al profilo noto piu alto `<=` alla versione annunciata (`Nearest-Known Fallback`) e catalogo dei sei profili ARC (`0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`), rispecchiato anche nelle tabelle wire di TypeScript, scheda virtuale e C++;
  - mappatura firmware -> protocollo a nibble (`(major << 12) | (minor << 8) | patch` con clamp `15.15.255`);
  - costanti di protocollo: porte UDP native, opcode ARC, setting ID ConMon, bit di flag dei flussi, tipi media, nomi di servizio DNS-SD (`_netaudio-arc._udp.local.`, `_netaudio-chan._udp.local.`, `_netaudio-cmc._udp.local.`, `_netaudio-dbc._udp.local.`, `_dantevideo._udp.local.`), indirizzi multicast (`224.0.0.233` heartbeat, `224.0.0.231` control/monitoring);
  - pianificazione capability: `arcProtocolCapabilities` (pagine da 32 per i moderni, batch legacy da 16, protocolli di probe/inventario), `transmitFlowInventoryProtocols`, `flowAuthoringCapabilities` (famiglia segmentata `0x2601` vs fissa `0x2201`), `pcmEncodingCapabilities` (bitmap PCM16/24/32), `settingsCapabilities`, `audioCapabilityControl`, `redundancyControl`/`redundancyFromFlags`, `availability`, `validateFlowSlots`, `validateFlowDestination`;
  - validazione delle buste native di risposta ARC (`inspectNativeArcResponse`: protocollo, lunghezza, transazione, opcode, `Success`/`MorePages`) e ConMon (`inspectNativeConMonEnvelope`: protocollo `0xFFFF`, magic `Audinate`, opcode);
  - parser dei flussi: pagine TX fisse (`parseTxFlowPage` / `parseTxFlowPageWithCapacity`), stato flussi TX moderni `0x2600` (`parseTransmitterFlowStatusPage`), stato flussi RX moderni `0x3600` con righe audio `0x1422`, estese `0x1626` e video segmentate (`parseModernArcReceiverFlowStatusPage`), pagine RX legacy con record fissi da 48 byte e record variabili corti con identita RTP esterna (`parseReceiverFlowPage`);
  - helper per heartbeat (`parseHeartbeatRecords`, `parseHeartbeatDeviceExtendedUniqueIdentifier`, `parseHeartbeatIdentity`, protocollo `0xFFFE`, header `0x20` byte, EUI-64) e monitoring (`monitoringPayload`);
  - macchina a stati di paginazione `FlowInventory` (transmitter legacy/moderno, receiver fisso/segmentato, limiti di pagina, downgrade di protocollo in inventario, rilevamento di loop/duplicati/overflow di identificativi);
  - spunto per lo scheduler per dispositivo a priorita (`src/server/deviceRequestQueue.ts`), l'hardening del feed `/ws/live` (`src/utils/liveWsFeed.ts`) e la separazione telemetria/eventi.

Il codice Rust di NetAudio **non e stato copiato**: la libreria TypeScript e una reimplementazione indipendente, basata su lettura della sorgente come riferimento di protocollo, compatibile con il modello input/output puro del progetto. Vedi [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md) per i dettagli.

### Idee di NetAudio non ancora portate

Per completezza, questi elementi presenti in `netaudio-core` non sono ancora stati implementati:

- parser della creazione flusso multicast `0x2809` (`parse_multicast_flow_creation_2809`, opcode `0x2601`), irrilevante finche il controller non crea flussi nativi;
- modulo `findings.rs` (diagnosi aggregate sui problemi di rete);
- parser di risposte per dispositivo/identita/rete/intervalli porta receiver/clock/ConMon;
- stato canali trasmittenti/riceventi (`0x2400`, `0x3400`), riconciliazione nomi canali trasmettitore (`0x2438`) e capability dei canali di trasmissione (`0x2032`);
- integrazione della libreria nel server e nella UI: oggi `netaudioProtocol.ts` e importato solo dai test; non vengono inviati comandi nativi a hardware commerciale e il dialetto di loopback locale tra controller e scheda virtuale non e stato modificato.

## OpenVirtualSoundcard (`docs/PROTOCOL.md`)

- **Repository:** <https://github.com/armio/OpenVirtualSoundcard>
- **Licenza del repository upstream:** **GPL-3.0-or-later**
- **Uso nel presente progetto:** **solo riferimento informativo documentale**, nessun codice GPL copiato o derivato. Ha aiutato a confermare convenzioni sugli offset (`p`, `c = p - 10`, `r = p - 24`, puntatori `u16` assoluti), gli identificativi di versione header ARC da 10 byte (`0x2729`, `0x27FF`, `0x2809`) e il mapping informativo delle porte UDP (`8700`, `8702`, `8800`).

## Moduli nativi C++20

Le licenze dei 10 moduli nativi CLI Dante Activator (Linux x86_64) sono in [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md). L'elenco dei moduli deriva dalla pagina di licenze open source pubblicata da Audinate per il profilo CLI Dante Activator.

## Modulo esterno Windows ASIO 2.3 / WDM (`drivers/windows-dante-vsc/`)

Fonti studiate come riferimento, senza copiare codice:

- **[`teodly/inferno`](https://github.com/teodly/inferno)** (mirror non ufficiale di Inferno, implementazione Dante/AoIP in Rust, licenza `GPL-3.0-or-later OR AGPL-3.0-or-later`): studiato per capire struttura di un nodo Dante (flussi, canali, clock) e osservato come riferimento di wire format (header controllo a 10 byte, opcode `0x0100`/`0x0101`/`0x0102`, offset di clock, soglie keepalive, pacing TX); orientato a Linux e con licenza copyleft, nessuna riga e' stata riutilizzata nel modulo Windows. Il codec C++ in `src/core/audio_core.*` e' una reimplementazione originale clean-room.
- **[`chris-ritsen/network-audio-controller`](https://github.com/chris-ritsen/network-audio-controller)** ("netaudio", Unlicense): usato come riferimento piu' avanzato per il wire format nativo lato destinazione (header media a 9 byte, richiesta di allocazione `0x0100` con layout di nomi/endpoint, risposte dettagliate, keepalive `"KEEPALIVE\0"` e `0x13 0x37`, timing di playout). Anche qui nessun codice e' stato copiato: il codec e' stato scritto da zero in C++.
- **Protocollo nativo nel modulo Windows:** il modulo ora ha un backend `dante` che parla il protocollo media/keepalive nativo verso un peer unicast configurato e un codec di controllo flusso (richiesta, stop, update, parsing allocazione, porta 4455) testato ma non ancora collegato a un socket. Restano fuori discovery mDNS/CMC, negoziazione flussi sul control plane, PTP e qualificazione con hardware/software Dante reale. Il backend `aes67` resta RTP UDP non compresso in formato AES67-like (payload type 96, L16/L24 big-endian, porta 5004).
- **[`bondagit/aes67-linux-daemon`](https://github.com/bondagit/aes67-linux-daemon)** (C, GPL): e' scritto in C ma e' un demone Linux con driver ALSA RAVENNA nel kernel, comunicazione netlink e WebUI/REST; non e' portabile ne' riutilizzabile in un driver WDM Windows. Usato solo come riferimento concettuale per l'idea di separare trasporto RTP, clock e configurazione.
- **Steinberg ASIO SDK 2.3.x**: l'header `drivers/windows-dante-vsc/include/asio_abi.h` e' stato riscritto da zero sulla base del layout binario pubblico dell'interfaccia `IASIO` (namespace `dante_asio_abi`, `static_assert` sui `sizeof`). L'SDK non e' committato nel repository e non e' necessario per la build.
- **Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`, licenza MS-PL): **incorporato come opera derivata** in `drivers/windows-dante-vsc/src/wdm/` (adattatore PortCls/KMDF, miniporti WaveRT e topologia, tabelle dei formati). Licenza in `src/wdm/LICENSE-MS-PL.txt`, elenco dei file modificati e dei nuovi in `src/wdm/THIRD_PARTY_NOTICES.md`. Il precedente driver clean-room `dante_vsc_wdm.cpp` e' stato rimosso; il trasporto RTP/UDP in kernel (`dante_transport.cpp`) e' nuovo.
- **WDK 10.0.26100** (in sviluppo estratto dal pacchetto NuGet `Microsoft.Windows.WDK.x64` 10.0.26100.6584; non committato), **Windows SDK 10.0.26100** e **MSVC 14.52** per la build del driver.: usato solo come toolchain di compilazione locale, non committato.
