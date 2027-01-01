# Scheda virtuale AES67 standalone (`packages/virtual-soundcard/`)

La Virtual Soundcard e distribuita come pacchetto completamente disaccoppiato, con zero import dall'app principale, un proprio server Express (porta `3001`), una propria console web, un proprio archivio di build e un proprio workflow CI (`vsoundcard-ci.yml`). Documentazione di modulo: [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md).

## Engine RTP RFC-3550 (UDP)

Trasmette e riceve pacchetti PCM big-endian (`L24` / `L16`, `48 kHz` / `96 kHz`, `ptime` `1 ms` / `0.25 ms`).

- **Tx Streams:** sorgente selezionabile tra driver ASIO nativo (`native_driver`, default), silenzio (`0 PCM`), tono di riferimento `1 kHz (-20 dBFS)` o `Pink Noise (-20 dBFS)`, con supporto copia SDP RFC-4566.
- **Rx Streams:** contatori pacchetti ricevuti/persi/fuori ordine, jitter RFC-3550 (`us`), banda misurata (`Mbps`) e livelli **Peak/RMS dBFS calcolati dai byte PCM reali**.

## Annunci SAP/SDP e discovery (`UDP 9875`, `239.255.255.255`)

Annunci periodici RFC-2974, pacchetto di cancellazione (`T=1`) inviato allo stop, decodifica degli stream di rete e sottoscrizione rapida tramite `Receive Stream`.

## Bridge opzionale Dante ARC/ConMon (`:4440` / `:8700`)

Espone la scheda virtuale come nodo Dante esterno che `Dante Control Linux` puo scoprire e a cui puo instradare tramite UDP reale (`Subnet Discovery` o `Connect Node IP` in `Linux Host`).

### Annuncio mDNS/DNS-SD (`_netaudio-arc._udp.local`, `UDP 5353`)

Quando il bridge ARC e attivo, la scheda esegue un responder mDNS incorporato (`src/mdnsResponder.ts`) sul `bindIp` configurato:

- risponde alle query PTR/SRV/TXT/A (e `_services._dns-sd._udp.local`) con `PTR`, `SRV` (porta `danteArcPort`, target `<host>.local`), `TXT` (`txtvers`, `mf`, `model`, `prod_name`, `rate`, `conmon`, `version`/`router_vers`/`arcp_vers`) e `A` (indirizzo `bindIp`; omesso se il bind e wildcard `0.0.0.0`);
- risponde in unicast alla porta sorgente del querier (necessario per il browse raw del controller Node, che ascolta su una porta effimera) e in multicast quando la query proviene da `UDP 5353`;
- invia annunci spontanei all'avvio e periodicamente (`60 s`), aggiorna l'annuncio al cambio nome dispositivo (`SET_DEVICE_NAME`) e invia un goodbye TTL `0` allo stop;
- un errore di bind (es. porta occupata) e non fatale: viene riportato in `warnings` e lo stato espone `mdnsListening: false`, `mdnsInstanceName: null`;
- variabili: `VSOUNDCARD_MDNS_PORT` (porta alternativa, default `5353`), `VSOUNDCARD_APP_VERSION` (versione annunciata). Su Windows il firewall deve consentire UDP `5353` in ingresso sulla subnet locale (regola aggiunta dall'installer).

Senza questo annuncio un controller remoto (es. Raspberry Pi) puo rilevare la scheda solo tramite `Subnet Discovery`/scan ARC diretto o `Connect Node IP`.

## Integrazione Linux

Rilevamento automatico dell'host per `pipewire`, `pw-cli`, `pactl`, `jackd`, `aplay`, `arecord`, `ptp4l` e i moduli kernel `snd_aloop` e `ravenna_lkm`, con export e download di:

- `50-aes67-vsoundcard.conf` (`PipeWire` `module-rtp-sink` / `module-rtp-source`)
- `aes67-daemon.json` (`aes67-linux-daemon` / driver kernel RAVENNA ALSA)
- `aes67-ptp4l.cfg` (PTPv2 IEEE 1588-2008)

## Aggiornamenti

La scheda virtuale standalone offre lo stesso pulsante **Aggiorna** e gli stessi endpoint dell'app principale, in modo indipendente (vedi [UPDATES.md](UPDATES.md)).

## Rilevamento locale e Windows

- **Windows 10/11 e Linux:** il controller interroga la scheda virtuale via HTTP locale (`VSOUNDCARD_URL`, default `http://127.0.0.1:3001`) oltre al probe ARC/ConMon reale; la scheda compare in *Subnet Discovery* come `local-http` anche quando multicast/mDNS non attraversano la LAN o il firewall. Da un altro host della LAN (es. Raspberry Pi) la scheda viene rilevata dal discovery mDNS (`discoveredVia: "mdns-raw"`) grazie al responder incorporato, purche la scheda sia in ascolto sull'indirizzo LAN (`bindIp` diverso da `127.0.0.1`) e UDP `5353` non sia bloccata.
- **Clock automatico:** il clock e' di rete PTP (BMCA) con `mode: automatic_ptp_network`; il dominio PTP e' 0-127. Non si sceglie una sorgente manuale: si impostano solo le preferenze **Preferred Leader** e **Sync to External**, inviate dal controller con `SET_CLOCK_CONFIG` (formato wire: header 8 byte + `[0x00, 0x00, flags, domain, priority1, 0x00]`, flags@10 bit0=Preferred Leader bit1=Sync to External, domain@11, priority1@12).
- **Onesta' del clock:** se nell'host non e' attivo uno stack PTP (`ptp4l`/linuxptp), lo stato riporta `ptpStackAvailable: false` e `ptpLocked: false`: la scheda non dichiara un lock hardware non verificato.
- **ASIO nativo (default):** il profilo di default usa il driver del progetto `Dante Virtual Soundcard ASIO` / `native_dante_vs` (24-bit, 512 campioni). L'installer Windows include `dante_vsc_asio.dll` e lo registra con `regsvr32` (COM + `HKLM\SOFTWARE\ASIO`). I driver ASIO realmente installati sono letti dal registro: se il driver nativo non e' registrato lo stato lo segnala con le istruzioni di installazione. Alla partenza della scheda, se il driver nativo e' selezionato, parte il **bridge RTP-ASIO nativo**:
  - la scheda si mette in ascolto su un socket UDP locale per il render della DAW (default `127.0.0.1:47120`) e invia la capture verso la DLL da un socket locale effimero a `127.0.0.1:47121` (default), e scrive `%LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json` (chiavi `backend: "aes67"`, `tx_host`, `tx_port`, `rx_port`, `payload: "l24"`, `input_channels`, `output_channels`, `sample_rate`, `format`, `buffer_size`, `ssrc`) letto dalla DLL all'avvio della DAW;
  - **render DAW -> RTP Tx:** i pacchetti RTP L24 (PT 96) inviati dalla DLL vengono decodificati e accodati in ogni stream Tx con sorgente `native_driver`; il timer da 1 ms consuma i campioni e li trasmette sullo stream AES67;
  - **RTP Rx -> capture DAW:** ogni payload RTP ricevuto (PT 96) viene ricodificato L24 e inoltrato al socket di ascolto della DLL (`rx_port`), che lo mette a disposizione della DAW;
  - porte sovrascrivibili con `VSOUNDCARD_ASIO_RENDER_PORT` / `VSOUNDCARD_ASIO_CAPTURE_PORT`, percorso del file di configurazione con `DANTE_ASIO_CONFIG`; la DLL puo' anche essere configurata con variabili `DANTE_ASIO_*` (prevalgono sul file). Senza scheda avviata o senza file di configurazione la DLL resta sul backend `loopback`.
  - **Limiti dichiarati:** nessun adattamento di clock/tasso tra DAW e scheda (la DAW deve girare allo stesso sample rate della scheda; in mancanza di pacchetti Tx o Rx vengono usati zeri/silenzio), la DLL non e' firmata Authenticode, niente PTP, il bridge copre solo il loopback locale. Un profilo salvato delle versioni precedenti con il default FlexASIO viene migrato automaticamente al driver nativo; un profilo FlexASIO scelto esplicitamente resta invariato e l'export `FlexASIO.toml` e' solo un'alternativa legacy di terze parti (non instrada l'audio).
- **Modulo ASIO/WDM in `drivers/windows-dante-vsc/`:** la DLL ASIO 2.3 nativa (`dante_vsc_asio.dll`, registrata come `Dante Virtual Soundcard ASIO`, inclusa nell'installer della scheda virtuale) ha backend `loopback`, `aes67` (RTP UDP unicast L16/L24, usato dal bridge RTP-ASIO descritto sopra) o `dante` (media nativo Dante unicast S16/S24/S32 con keepalive, senza discovery, control plane o PTP); il driver kernel WDM/PortCls WaveRT (`.sys` + INF) per endpoint virtuali resta sperimentale. Il driver WDM e' derivato dal campione Microsoft SysVAD (MS-PL, vedi `drivers/windows-dante-vsc/src/wdm/LICENSE-MS-PL.txt` e `THIRD_PARTY_NOTICES.md`) e include un trasporto RTP/UDP in kernel via WSK (`dante_transport.cpp`): render unicast verso `TxAddress:TxPort`, capture in ascolto su `RxPort`, PCM L16/L24, configurazione statica da registro (`HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`). Il driver WDM non e' firmato, non e' stato caricato ne' provato a runtime (compila, `infverif` OK, `Inf2Cat` 0 errori), non e' incluso nell'installer e non supporta multicast, SAP/SDP, PTP ne' discovery Dante/AES67. Dettagli in [`drivers/windows-dante-vsc/README.md`](../drivers/windows-dante-vsc/README.md).
- **Persistenza:** configurazione, flag clock, etichette canali, sottoscrizioni e `wasRunning` sono salvati in `state.json` nella cartella dati (`VSOUNDCARD_DATA_DIR`, altrimenti `%LOCALAPPDATA%\AES67VirtualSoundcard` su Windows o `~/.aes67-virtual-soundcard`). Dopo un crash/riavvio la scheda riparte automaticamente se era in esecuzione (disabilitabile con `VSOUNDCARD_AUTOSTART=0`).
- **Opcode ARC non implementati:** `SET_SAMPLE_RATE`, `SET_ENCODING`, `SET_LATENCY`, `SET_AES67_CONFIG`, configurazione flusso multicast, `SET_NETWORK_CONFIG`, `SET_SWITCH_MODE`, `SET_IDENTIFY`, `SET_DEVICE_LOCK` rispondono con NACK `0x0002`. Comandi clock non validi (dominio > 127 o frame troncati) vengono rifiutati: il controller risponde HTTP 400 senza inviare frame e la scheda risponde NACK.
