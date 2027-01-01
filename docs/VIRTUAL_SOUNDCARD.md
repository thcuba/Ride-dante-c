# Scheda virtuale AES67 standalone (`packages/virtual-soundcard/`)

La Virtual Soundcard e distribuita come pacchetto completamente disaccoppiato, con zero import dall'app principale, un proprio server Express (porta `3001`), una propria console web, un proprio archivio di build e un proprio workflow CI (`vsoundcard-ci.yml`). Documentazione di modulo: [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md).

## Engine RTP RFC-3550 (UDP)

Trasmette e riceve pacchetti PCM big-endian (`L24` / `L16`, `48 kHz` / `96 kHz`, `ptime` `1 ms` / `0.25 ms`).

- **Tx Streams:** sorgente selezionabile tra silenzio (`0 PCM`), tono di riferimento `1 kHz (-20 dBFS)` o `Pink Noise (-20 dBFS)`, con supporto copia SDP RFC-4566.
- **Rx Streams:** contatori pacchetti ricevuti/persi/fuori ordine, jitter RFC-3550 (`us`), banda misurata (`Mbps`) e livelli **Peak/RMS dBFS calcolati dai byte PCM reali**.

## Annunci SAP/SDP e discovery (`UDP 9875`, `239.255.255.255`)

Annunci periodici RFC-2974, pacchetto di cancellazione (`T=1`) inviato allo stop, decodifica degli stream di rete e sottoscrizione rapida tramite `Receive Stream`.

## Bridge opzionale Dante ARC/ConMon (`:4440` / `:8700`)

Espone la scheda virtuale come nodo Dante esterno che `Dante Control Linux` puo scoprire e a cui puo instradare tramite UDP reale (`Subnet Discovery` o `Connect Node IP` in `Linux Host`).

## Integrazione Linux

Rilevamento automatico dell'host per `pipewire`, `pw-cli`, `pactl`, `jackd`, `aplay`, `arecord`, `ptp4l` e i moduli kernel `snd_aloop` e `ravenna_lkm`, con export e download di:

- `50-aes67-vsoundcard.conf` (`PipeWire` `module-rtp-sink` / `module-rtp-source`)
- `aes67-daemon.json` (`aes67-linux-daemon` / driver kernel RAVENNA ALSA)
- `aes67-ptp4l.cfg` (PTPv2 IEEE 1588-2008)

## Aggiornamenti

La scheda virtuale standalone offre lo stesso pulsante **Aggiorna** e gli stessi endpoint dell'app principale, in modo indipendente (vedi [UPDATES.md](UPDATES.md)).

## Rilevamento locale e Windows

- **Windows 10/11 e Linux:** il controller interroga la scheda virtuale via HTTP locale (`VSOUNDCARD_URL`, default `http://127.0.0.1:3001`) oltre al probe ARC/ConMon reale; la scheda compare in *Subnet Discovery* come `local-http` anche quando multicast/mDNS non attraversano la LAN o il firewall.
- **Clock automatico:** il clock e' di rete PTP (BMCA) con `mode: automatic_ptp_network`; il dominio PTP e' 0-127. Non si sceglie una sorgente manuale: si impostano solo le preferenze **Preferred Leader** e **Sync to External**, inviate dal controller con `SET_CLOCK_CONFIG` (formato wire: header 8 byte + `[0x00, 0x00, flags, domain, priority1, 0x00]`, flags@10 bit0=Preferred Leader bit1=Sync to External, domain@11, priority1@12).
- **Onesta' del clock:** se nell'host non e' attivo uno stack PTP (`ptp4l`/linuxptp), lo stato riporta `ptpStackAvailable: false` e `ptpLocked: false`: la scheda non dichiara un lock hardware non verificato.
- **ASIO:** il profilo di default e' `FlexASIO` / `flexasio_wasapi` (24-bit, 128 campioni). I driver ASIO realmente installati sono letti dal registro `HKLM\SOFTWARE\ASIO`: se FlexASIO non e' installato lo stato lo segnala. L'export `FlexASIO.toml` e' un profilo descrittivo, non installa driver e l'audio RTP generato internamente non viene ancora instradato dal driver ASIO del DAW (limite dichiarato).
- **Modulo ASIO/WDM esterno sperimentale:** fuori dal pacchetto, in `drivers/windows-dante-vsc/`, esiste una DLL ASIO 2.3 nativa (`dante_vsc_asio.dll`, registrata come `Dante Virtual Soundcard ASIO`) con backend `loopback`, `aes67` (RTP UDP unicast L16/L24) o `dante` (media nativo Dante unicast S16/S24/S32 con keepalive, senza discovery, control plane o PTP) e un driver kernel WDM/PortCls WaveRT (`.sys` + INF) per endpoint virtuali. Il driver WDM e' derivato dal campione Microsoft SysVAD (MS-PL, vedi `drivers/windows-dante-vsc/src/wdm/LICENSE-MS-PL.txt` e `THIRD_PARTY_NOTICES.md`) e include un trasporto RTP/UDP in kernel via WSK (`dante_transport.cpp`): render unicast verso `TxAddress:TxPort`, capture in ascolto su `RxPort`, PCM L16/L24, configurazione statica da registro (`HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`). E' indipendente dall'engine RTP/ASIO descritto sopra, non e' firmato, non e' stato caricato ne' provato a runtime (compila, `infverif` OK, `Inf2Cat` 0 errori), e non supporta multicast, SAP/SDP, PTP ne' discovery Dante/AES67. Dettagli in [`drivers/windows-dante-vsc/README.md`](../drivers/windows-dante-vsc/README.md).
- **Persistenza:** configurazione, flag clock, etichette canali, sottoscrizioni e `wasRunning` sono salvati in `state.json` nella cartella dati (`VSOUNDCARD_DATA_DIR`, altrimenti `%LOCALAPPDATA%\AES67VirtualSoundcard` su Windows o `~/.aes67-virtual-soundcard`). Dopo un crash/riavvio la scheda riparte automaticamente se era in esecuzione (disabilitabile con `VSOUNDCARD_AUTOSTART=0`).
- **Opcode ARC non implementati:** `SET_SAMPLE_RATE`, `SET_ENCODING`, `SET_LATENCY`, `SET_AES67_CONFIG`, configurazione flusso multicast, `SET_NETWORK_CONFIG`, `SET_SWITCH_MODE`, `SET_IDENTIFY`, `SET_DEVICE_LOCK` rispondono con NACK `0x0002`. Comandi clock non validi (dominio > 127 o frame troncati) vengono rifiutati: il controller risponde HTTP 400 senza inviare frame e la scheda risponde NACK.
