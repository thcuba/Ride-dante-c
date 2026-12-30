# Aggiornamenti in-app (pulsante Aggiorna)

L'header della console web mostra il pulsante **Aggiorna** che confronta la versione installata con l'ultima GitHub Release di questo repository (`thcuba/Ride-dante`) e, se esiste una versione piu recente, scarica e installa il pacchetto adatto alla piattaforma corrente.

## Piattaforme

- **Linux:** installa l'archivio della release (`dante-control-linux-<v>-linux-x64.tar.gz`) sopra la directory di installazione (che deve essere scrivibile dall'utente che esegue il servizio). Sotto systemd il processo esce con codice `1` per far riavviare il servizio (`Restart=on-failure`); in esecuzione manuale/portable viene avviato il nuovo processo ed esce con codice `0`.
- **Windows:** lancia l'installer Inno Setup (`DanteControlLinux-Setup-<v>-x64.exe`) in modalita silenziosa (`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS`), chiedendo i privilegi di amministratore tramite UAC, poi riavvia l'app tramite il launcher silenzioso installato (`start-dante-control.vbs`).

## Dettagli

- Il pacchetto riporta la versione della release in `version.json` (scritto dagli step di packaging Linux/Windows); `GET /api/health` la restituisce come `version`. Ordine di risoluzione: variabile d'ambiente `DANTE_APP_VERSION`, `version.json`, `package.json` incluso.
- I download sono limitati agli URL ufficiali `https://github.com/thcuba/Ride-dante/releases/download/<tag>/<asset>` e devono corrispondere al digest SHA-256 nei metadati della release e nel sidecar `.sha256`. Gli archivi vengono rifiutati se contengono percorsi assoluti, `..`, link o voci non sicure.
- `POST /api/update/install` accetta solo richieste loopback (`127.0.0.1` / `::1`).
- Le build di sviluppo (`0.0.0-dev`, es. `npm run dev` senza `version.json`) controllano gli aggiornamenti ma non possono auto-aggiornarsi. I container Docker (`DANTE_NO_SELF_UPDATE=1`), gli host non x64 e le installazioni non scrivibili segnalano aggiornamento manuale.
- L'attivita e registrata in `<DATA_DIR>/update.log` (`%LOCALAPPDATA%\DanteControlLinux\update.log` su Windows).
- Le installazioni pacchettizzate prima dell'aggiunta di `version.json` riportano la versione del `package.json` incluso (es. `1.0.0`) e possono richiedere un aggiornamento manuale alla prima release che include il pulsante.

La **Virtual Soundcard AES67** standalone offre lo stesso pulsante e gli stessi endpoint in modo indipendente (vedi [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md)).
