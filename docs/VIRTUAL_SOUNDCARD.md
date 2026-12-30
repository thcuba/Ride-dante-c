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
