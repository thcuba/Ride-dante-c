# Installazione, avvio e build

## Requisiti

- **Node.js** `>= 22.18.0` (esecuzione nativa di TypeScript cancellabile in produzione)
- **Linux** raccomandato per i socket multicast di LAN (`mDNS`/`DNS-SD` UDP 5353, anche senza Avahi), `ptp4l` e l'integrazione PipeWire/ALSA
- **Backend C++20 (opzionale):** Linux x86_64 con `gcc`/`g++`, `make`, `cmake`, `ninja-build`, `perl` per i 10 moduli pinned (compilati da sorgente con `make -C cpp deps`)
- Porta HTTP locale: `3000` (configurabile con la variabile d'ambiente `PORT`)

## Avvio rapido e build

```bash
# Installa le dipendenze
npm install

# Avvia in sviluppo (Express + middleware Vite su http://localhost:3000)
npm run dev

# Controllo TypeScript
npm run lint

# Build del frontend per produzione e avvio del server
npm run build
npm run start

# Opzionale: avvia il modulo indipendente Virtual Soundcard su http://localhost:3001
npm run build:vsoundcard
npm run start:vsoundcard
```

## Installazione automatica su Linux (dipendenze esterne)

`scripts/install-linux-deps.sh` supporta **Debian/Ubuntu/Mint/Pop!_OS** (`apt`), **Fedora/RHEL/Rocky/Alma** (`dnf`) e **Arch/Manjaro/EndeavourOS** (`pacman`). Installa i pacchetti di sistema (`linuxptp`, `pipewire`, `wireplumber`, `alsa-utils`, `iproute2`; nessun pacchetto Avahi richiesto), configura `/etc/linuxptp/aes67.cfg`, verifica Node.js `>= 22` ed esegue `npm install && npm run build`.

```bash
# Dry run senza modifiche al sistema
bash scripts/install-linux-deps.sh --dry-run

# Setup completo con profilo AES67 PipeWire, regole UFW e servizio systemd
bash scripts/install-linux-deps.sh \
  --iface eth0 \
  --with-pipewire-config \
  --configure-ufw \
  --with-systemd
```

Opzioni aggiuntive:

- `--ptp-domain <0-127>` per impostare il dominio PTPv2 in `/etc/linuxptp/aes67.cfg`
- `--port <1024-65535>` per cambiare la porta HTTP locale (default `3000`)
- `--with-ravenna-alsa` per installare anche le dipendenze di build e gli header del kernel per `MergingTechnologies/ravenna-alsa-lkm` (compilazione e caricamento del modulo `.ko` restano un passaggio manuale da `root`)
- `--skip-npm` per installare solo i pacchetti di sistema

## Esecuzione con Docker (LAN Linux)

Il `Dockerfile` gira come utente non privilegiato `node` e installa solo `ca-certificates` (nessun `avahi-daemon`/`avahi-utils`: l'mDNS usa raw UDP 5353 nel server Node, mentre il controller C++ incorpora mDNSResponder 379.27.1). Il file `docker-compose.yml` usa `network_mode: host` cosi AES67 multicast, mDNS e ARC funzionano sulla rete locale:

```bash
docker compose up --build -d
```

> Nota: `ptp4l`, PipeWire, WirePlumber, ALSA (`snd-aloop`), `ravenna-alsa-lkm` e `iproute2` vanno eseguiti direttamente sull'host Linux, non nel container non privilegiato. Non serve montare socket D-Bus/Avahi: il server Node interroga direttamente `224.0.0.251:5353` con mDNS multicast raw e il controller C++ esegue in-process il core mDNSResponder incorporato.

## Installer grafico Windows (`.exe` con Inno Setup 6)

E disponibile un pacchetto completo per **Windows 10/11**, limitato al server locale e ai protocolli UDP nativi (ARC, ConMon, mDNS raw, AES67 RTP, SAP/SDP), senza driver kernel ne modifiche alla configurazione Linux:

- **Procedura guidata grafica (`deploy/windows/dante-control.iss`):** installa l'applicazione compilata insieme a un runtime **Node.js 22** portabile verificato via SHA-256, crea collegamenti Desktop/Start Menu con launcher silenzioso (`launcher.ps1` + `start-dante-control.vbs`), offre l'avvio automatico opzionale e configura regole **Windows Firewall** reversibili per la LAN privata (`UDP 4440, 8700, 5353, 9875, 5004-5020` e `TCP 3000` su `LocalSubnet`).
- **Preset utente:** su Windows i preset sono salvati in `%LOCALAPPDATA%\DanteControlLinux` per evitare problemi di permessi in `Program Files` e possono essere mantenuti o rimossi in disinstallazione.

### Build locale su Windows

Requisiti: **PowerShell 7+** (o Windows PowerShell), **Node.js >= 22** e **Inno Setup 6** (`ISCC.exe`).

```powershell
# Build del frontend, bundle di Node.js 22 portabile (verificato via SHA-256) e generazione dell'installer .exe
pwsh -File scripts/build-windows-installer.ps1 -Version 1.0.0

# Opzionale: riusa un node.exe locale e/o applica firma Authenticode
pwsh -File scripts/build-windows-installer.ps1 `
  -Version 1.0.0 `
  -NodeExePath "C:\Program Files\nodejs\node.exe" `
  -SignCertPath "C:\certs\codesign.pfx" `
  -SignCertPassword "<password>"
```

L'eseguibile finale viene scritto in `build-win/out/DanteControlLinux-Setup-<version>-x64.exe`.

> Nota SmartScreen: se l'installer `.exe` non e firmato con un certificato Authenticode, Windows Defender SmartScreen puo mostrare un avviso al primo avvio.

## Build automatiche su GitHub Actions

L'elenco completo dei workflow (CI, build Linux/Windows, release, E2E, validazione workflow, Dependabot) e i relativi trigger e output sono descritti in [CI_WORKFLOWS.md](CI_WORKFLOWS.md).
