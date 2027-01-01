# Modulo esterno Windows: Dante Virtual Soundcard (ASIO 2.3 + WDM)

Modulo Windows del progetto: realizza il driver audio nativo che parla **ASIO 2.3** verso le DAW (`Dante Virtual Soundcard ASIO`, incluso e registrato dall'installer di AES67 Virtual Soundcard e collegato via RTP al suo engine) e, in parallelo, un driver kernel sperimentale **WDM/PortCls WaveRT** che espone la scheda come endpoint di sistema (render + capture). L'obiettivo e' avere un unico modulo installabile che copra sia il flusso professionale ASIO sia il flusso WDM/MME/WASAPI del sistema operativo.

> **Stato reale (non gonfiato):** l'ASIO DLL e il driver WDM compilano senza warning, l'ASIO e' coperto da test automatici; il driver WDM e' derivato dal campione Microsoft SysVAD e include un trasporto RTP/UDP in kernel (WSK). E' stato verificato in compilazione/link, `infverif`, `Inf2Cat` e ispezione degli import, ma **non e' firmato e non e' stato caricato ne' provato su un sistema reale**: il comportamento a runtime del trasporto kernel e' da verificare (vedi *Limiti*).

## Struttura

```text
drivers/windows-dante-vsc/
  include/asio_abi.h            # ABI ASIO 2.3 pubblico, clean-room (IASIO, struct, costanti)
  src/core/
    audio_core.h/.cpp           # Core audio senza dipendenze: codec PCM, ring SPSC, RTP AES67, codec nativo Dante (media, controllo flusso, keepalive), validazione formati
  src/asio/
    asio_backend.h/.cpp         # Backend di trasporto: "loopback" (eco), "aes67" (RTP UDP L16/L24) e "dante" (media nativo Dante unicast)
    dante_asio.cpp              # Implementazione IASIO + IClassFactory + registrazione COM/registro ASIO
    dante_vsc_asio.def          # Export DLL: DllGetClassObject, DllCanUnloadNow, DllRegisterServer, DllUnregisterServer
  src/wdm/
    dante_transport.h/.cpp      # NUOVO: trasporto RTP/UDP in kernel via WSK (socket, thread TX, callback RX, ring, codec L16/L24)
    adapter.cpp, sysvad.h, ...  # Derivati da Microsoft SysVAD (MS-PL): adattatore, miniporti WaveRT/Topologia, endpoint
    EndpointsCommon/            # Miniporti WaveRT, stream, audio engine node e tabelle formati (derivati da SysVAD)
    TabletAudioSample/          # Miniport topologia mic, tabelle formati capture, .rc (derivati da SysVAD)
    dante_vsc_wdm.inf           # INF derivato da SysVAD per ROOT\DanteVirtualSoundcard
    LICENSE-MS-PL.txt           # Licenza Microsoft Public License del codice SysVAD
    THIRD_PARTY_NOTICES.md      # Provenienza, commit e elenco modifiche rispetto a SysVAD
  tests/
    test_core.cpp               # Test unitari del core (codec, ring, RTP, formati)
    test_asio_host.cpp          # Test host-side: carica la DLL come una DAW, esegue una sessione a callback
  scripts/
    build.ps1                   # Build completa: ASIO DLL, test, .sys kernel, INF stampato, catalogo non firmato
    install-asio.ps1            # regsvr32 della DLL (amministratore)
    install-driver.ps1          # Installazione del pacchetto WDM via devcon/pnputil (amministratore, firma richiesta)
    uninstall.ps1               # Rimozione di entrambi (amministratore)
  docs/
    ARCHITETTURA.md             # Dettagli tecnici: ABI ASIO, flusso WDM/PortCls, formati, registro
  build/                        # Generato, non versionato (obj/, wdm/)
```

## Architettura in breve

```
            +-----------------------+         +-------------------------------------+
  DAW  ---> | dante_vsc_asio.dll    |         | dante_vsc_wdm.sys (kernel)          |
  (ASIO)    | IASIO / IClassFactory |         | SysVAD (MS-PL) + dante_transport    |
            |  impalcatura ASIO 2.3 |         | PortCls WaveRT + WSK UDP RTP        |
            +----------+------------+         +------------------+------------------+
                       |                                       |  render TX / capture RX
              +--------v---------+                             |  (UDP unicast, L16/L24)
              | audio_core       |                             |
              | PCM, ring, RTP   |                             |
              +--------+---------+                             |
                       |                                       |
         loopback (eco) | aes67 (UDP RTP L16/L24, pt 96) | dante (media nativo UDP S16/S24/S32, keepalive)
                                                                  |
                       v                                       v
                    audio di rete  <-------  stessa convenzione RTP (src/core/audio_core.h)
```

- **ASIO DLL (user mode).** Esporta la class factory COM (`DllGetClassObject`) e l'entry point di registrazione (`DllRegisterServer`). `DllRegisterServer` scrive `HKLM\SOFTWARE\Classes\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}` (InprocServer32, Apartment) e `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` con `CLSID` e `Description`: l'host ASIO la trova con il normale meccanismo COM. Tutte le chiamate dell'interfaccia `IASIO` sono implementate nello stile della specifica ASIO 2.x: `init`/`fini`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`/`stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`/`getSampleRate`/`setSampleRate`, clock, `createBuffers`/`disposeBuffers`, `prepareToPlay`, buffer switch con callback/addBuffers, `setPosition`, `getSamplePosition`, controllo pannello, future/callback di stato.
- **Core audio.** Conversioni PCM interi 16/24/32 bit e float32, ring lock-free a produttore/consumatore singolo, packetizer/depacketizer RTP conforme al formato di `packages/virtual-soundcard/src/aes67Engine.ts` (header 12 byte, payload type 96, campioni big-endian L16/L24, payload max 1200 byte, porta 5004). Nel namespace `dante_vsc::dante` c'e' il codec **nativo Dante**: pacchetti media (header 9 byte con marcatore `0x02`, secondi/subsecondi big-endian; payload PCM big-endian S16/S24/S32, max 1400 byte), controllo flusso (header 10 byte revisione `0x1102`, opcode `0x0100` richiesta flusso, `0x0101` stop, `0x0102` update; parsing delle risposte di allocazione con handle a 6 byte ed esiti dettagliati; porta UDP 4455) e framing keepalive (`"KEEPALIVE\0"`, vuoto, `0x13 0x37`). Il codec e' coperto da `test_core`; il client di controllo non e' ancora collegato al backend.
- **Backend ASIO.** `loopback` restituisce in capture cio' che viene suonato in output (utile per test e routing locale). `aes67` invia il render come RTP UDP verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` e riceve RTP sulla porta `DANTE_ASIO_RX_PORT` per il capture. `dante` usa il codec nativo: invia pacchetti media nativi verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) con unificazione sul clock di sistema, offset di timestamp e soglie di latenza/discontinuita'; accetta il peer solo se riceve keepalive esattamente da quell'endpoint (grazia iniziale 5 s, timeout 4 s), riceve media nativi su `DANTE_ASIO_RX_PORT` (default 4321) e invia keepalive inverso `"KEEPALIVE\0"` ogni 250 ms per 4 s dopo l'ultimo media valido. Limiti del backend `dante`: max 8 canali per flusso, FPP 2..256 con payload <= 1400 byte, solo unicast, niente discovery mDNS/CMC, niente allocazione flussi sul control plane UDP 4455, niente PTP. Configurazione letta all'avvio del driver: variabili d'ambiente `DANTE_ASIO_*` (`DANTE_ASIO_BACKEND`, `DANTE_ASIO_FORMAT`, `DANTE_ASIO_INPUT_CHANNELS`, `DANTE_ASIO_OUTPUT_CHANNELS`, `DANTE_ASIO_SAMPLE_RATE`, `DANTE_ASIO_PAYLOAD`, `DANTE_ASIO_FPP`, `DANTE_ASIO_TX_HOST`, `DANTE_ASIO_TX_PORT`, `DANTE_ASIO_RX_PORT`, `DANTE_ASIO_SSRC`) che prevalgono sul file JSON; se non impostate, la DLL legge `%LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json` (oppure il percorso in `DANTE_ASIO_CONFIG`), scritto da AES67 Virtual Soundcard quando avvia il **bridge RTP-ASIO nativo**. In quel file `backend: "aes67"`, `tx_host: "127.0.0.1"`, `tx_port` (default 47120) e' la porta dove la DLL invia il render RTP L24, `rx_port` (default 47121) e' la porta locale dove la DLL riceve il capture RTP L24 inoltrato dalla scheda. Chiavi JSON: `backend`, `tx_host`, `tx_port`, `rx_port`, `payload`, `input_channels`, `output_channels`, `sample_rate`, `ssrc`, `format`, `buffer_size`. Senza scheda avviata/file presente la DLL usa il backend `loopback` (echo). Limiti del bridge: nessun adattamento di clock/tasso, niente PTP, solo loopback locale.
- **Driver WDM (kernel).** Derivato dal campione Microsoft **SysVAD** (`audio/sysvad`, licenza MS-PL, vedi `THIRD_PARTY_NOTICES.md`): adattatore PortCls/KMDF con `DriverEntry` in `adapter.cpp`, miniporti WaveRT/Topologia e quattro sottodispositivi (`WaveSpeaker`/`TopologySpeaker` render, `WaveMic`/`TopologyMic` capture). Il generatore di tono dell'esempio e il salvataggio su disco del render sono stati **rimossi** e sostituiti da `dante_transport.cpp`:
  - all'inizializzazione globale (`DanteTransportGlobalInit`) legge la configurazione dal registro e registra il provider **WSK** (`WskRegister`/`WskCaptureProviderNPI`, `netio.sys`);
  - per ogni stream (`DanteTransportCreate`) crea un socket datagram AF_INET/UDP: il render fa `WskSendTo` da un thread di sistema verso `TxAddress:TxPort` con un pacchetto RTP ogni volta che il ring di trasmissione contiene abbastanza frame; la capture fa `WskBind` su `RxPort`, abilita `WSK_EVENT_RECEIVE_FROM` e copia i payload RTP validi (versione 2, payload type corrispondente, salto di CSRC/estensione/padding) nel ring di ricezione;
  - `WriteBytes` (capture) riempie il buffer MDL con l'audio ricevuto (`DanteTransportFillCapture`, zero-fill se il ring e' vuoto); `ReadBytes` (render) preleva l'audio del buffer MDL e lo accoda al ring di trasmissione (`DanteTransportWriteRender`);
  - il wire format e' quello di `src/core/audio_core.h`: header RTP fisso di 12 byte, PT 96 di default, PCM big-endian L16 o L24, payload massimo 1200 byte, marker sul primo pacchetto;
  - il clock/posizione resta quello SysVAD basato su `KeQueryPerformanceCounter` (nessun aggancio PTP).
  I formati esposti dall'host sono quelli delle tabelle SysVAD rimaste: render PCM 16-bit stereo 24/32/44.1/48/88.2/96 kHz, capture PCM 16-bit mono 8/11.025/16/22.05/24/32/44.1/48 kHz. Il trasporto rifiuta formati non PCM o con contenitore diverso da 16/24/32 bit, lasciando lo stream in silenzio.
  - **Configurazione** (chiave `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`, letta all'avvio del driver; valori mancanti -> default): `TransportEnabled` (DWORD, 1; 0 disabilita il trasporto), `TxAddress` (SZ, `"127.0.0.1"`), `TxPort` (DWORD, 5004), `RxPort` (DWORD, 5004), `PayloadType` (DWORD, 96, 0..127), `PayloadEncoding` (SZ, `"L16"` oppure `"L24"`), `Ssrc` (DWORD, 1). L'INF dichiara la sezione `[DanteVSC_SA.NT.Parameters]` con questi default, cosi' la chiave viene creata all'installazione (comportamento non provato su Windows).

## Dipendenze e provenienza

- **Il driver WDM (`src/wdm`) e' un'opera derivata da Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`), distribuito sotto **Microsoft Public License (MS-PL)**: licenza in `src/wdm/LICENSE-MS-PL.txt`, elenco delle modifiche in `src/wdm/THIRD_PARTY_NOTICES.md`. Il trasporto `dante_transport.*` e' nuovo. `src/core`, `src/asio`, `include` e `tests` non contengono codice SysVAD.
- L'ABI ASIO e' stato riscritto da zero in `include/asio_abi.h` sulla base della specifica pubblica del formato binario; **l'ASIO SDK Steinberg non e' committato** ne' richiesto per la build.
- `teodly/inferno` e' stato studiato come riferimento di protocollo (Dante/AoIP, licenza GPL-style copyleft, Rust/Linux); nessun suo codice e' stato copiato.
- `chris-ritsen/network-audio-controller` ("netaudio", Unlicense) e' stato usato come riferimento per il wire format nativo lato destinazione (media header, richiesta di allocazione `0x0100`, risposte dettagliate, keepalive, timing del playout); nessun codice Rust e' stato copiato, il codec C++ e' originale.
- `bondagit/aes67-linux-daemon` e' un progetto **gia' in C**, ma Linux-only (driver ALSA RAVENNA, netlink, REST/WebUI) e sotto licenza GPL: non e' riutilizzabile in un driver Windows. E' utile solo come riferimento concettuale per discovery/SAP/mDNS e RTP L16/L24.

## Build

Requisiti: Windows x64, Visual Studio Build Tools (MSVC x64, `vcvars64.bat`), Windows Driver Kit 10.0.26100 (header `km`, `wdf/kmdf/1.15`, librerie `portcls.lib`, `wdfdriverentry.lib`, `netio.lib`, ...) **e** Windows SDK 10.0.26100 installato (servono gli header condivisi come `ks.h`/`ws2def.h` e `um\x64\uuid.lib` per `NPI_WSK_INTERFACE_ID`). Testato con WDK 10.0.26100 (pacchetto NuGet estratto) e MSVC 14.52. Il codice kernel e' C++ (kernel-mode subset: niente STL/eccezioni, pool non paginato, IRQL).

```powershell
# Dalla radice del modulo
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -WdkDir "C:\Program Files (x86)\Windows Kits\10" -RunTests
```

Lo script rileva `vcvars64.bat` con `vswhere`, compila:
1. `build\obj\dante_vsc_asio.dll` + `test_core.exe` + `test_asio_host.exe`;
2. `build\wdm\dante_vsc_wdm.sys` con `cl /kernel` (tutti i sorgenti `src/wdm/*.cpp`) + `rc` + `link /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry` e `portcls.lib stdunk.lib netio.lib uuid.lib ...`;
3. copia l'INF in `build\wdm`, lo stampa con `stampinf` (`-a amd64 -k 1.15`), lo verifica con `infverif` e genera con `Inf2Cat` un `dante_vsc_wdm.cat` **non firmato** valido solo come controllo di firmabilita' (signability test superato, nessun errore).

Opzioni: `-Configuration Debug`, `-SkipKernel`, `-WdkDir` (oppure variabile d'ambiente `WDK_DIR`). Senza `-WdkDir` cerca il WDK in `%ProgramFiles(x86)%\Windows Kits\10`.

### Output attesi (ultima build verificata)

| Artefatto | Percorso | Note |
| --- | --- | --- |
| ASIO DLL | `build\obj\dante_vsc_asio.dll` | PE x64 user-mode, export COM/regsvr |
| Test core | `build\obj\test_core.exe` | `audio_core: all tests passed` |
| Test host ASIO | `build\obj\test_asio_host.exe` | `asio_host: all tests passed (41 callbacks in first session)` |
| Driver kernel | `build\wdm\dante_vsc_wdm.sys` | PE x64 Native (~83 KB), compilazione/link senza warning; importa `portcls.sys`, `NETIO.SYS` (Wsk*), `ntoskrnl.exe`, `HAL.DLL`, `WDFLDR.SYS` |
| INF | `build\wdm\dante_vsc_wdm.inf` | `infverif` senza segnalazioni |
| Catalogo | `build\wdm\dante_vsc_wdm.cat` | non firmato (Inf2Cat signability: 0 errori, 0 warning) |

## Installazione

Tutti gli script richiedono **PowerShell come Amministratore**.

L'installer di AES67 Virtual Soundcard (`packages\virtual-soundcard\deploy\windows\vsoundcard.iss`) compila e include `drivers\dante_vsc_asio.dll` e lo registra/disinstalla automaticamente con `regsvr32`. In alternativa, manualmente:

```powershell
# 1. ASIO (registrazione COM + chiave HKLM\SOFTWARE\ASIO)
.\scripts\install-asio.ps1
#    oppure: regsvr32 build\obj\dante_vsc_asio.dll

# 2. Driver WDM (dopo aver firmato .sys e .cat con un certificato valido o di test)
.\scripts\install-driver.ps1 -DevCon "C:\...\devcon.exe"
```

### Firma (obbligatoria su Windows x64)

Il pacchetto generato non e' firmato. Per caricarlo serve **una** di queste strade:

- firma **attestation/WHQL** del driver package presso il Microsoft Hardware Dev Center (`.sys` + `.cat` firmati), poi `devcon install build\wdm\dante_vsc_wdm.inf ROOT\DanteVirtualSoundcard`;
- firma di **test** con certificato self-signed (`signtool sign /fd sha256 /a /ac ...`), certificato radice installato in `Trusted Root`/`Trusted Publishers` e `bcdedit /set testsigning on` (riavvio). Gli script non modificano `bcdedit`.

Verifica stato firma: `Get-AuthenticodeSignature build\wdm\dante_vsc_wdm.sys` e `...\dante_vsc_wdm.cat`.

### Disinstallazione

```powershell
.\scripts\uninstall.ps1 -DevCon "C:\...\devcon.exe"
```

## Limiti dichiarati

- **Non provato a runtime.** Compilazione, link, verifica INF, catalogo e test user-mode sono stati eseguiti; il caricamento del `.sys` (`devcon`, `testsigning`) e il traffico audio reale tramite gli endpoint WDM non sono stati provati in questo ambiente (non amministratore, nessuna firma, nessun dispositivo audio virtuale installato). Il trasporto kernel WSK e' nuovo e va considerato non testato sul campo: possibili bug di IRQL, concorrenza, gestione IRP o di binding.
- **Trasporto WDM essenziale.** Solo UDP unicast/RTP con payload PCM L16 o L24, configurazione statica da registro letta al caricamento del driver; niente multicast, SAP/SDP, mDNS, PTP, discovery ne' protocollo nativo Dante/AoIP; il payload type non viene validato contro il PT SDP; niente RTCP; SSRC/sequence/timestamp sono generati localmente e non sincronizzati con il clock di sistema. La capture fa `WskBind` sulla stessa `RxPort` per ogni stream: un secondo stream di cattura simultaneo fallisce (resta in silenzio).
- **Formati WDM limitati alle tabelle SysVAD rimaste** (render 16-bit stereo, capture 16-bit mono). Formati con contenitore a 32 bit sono accettati dal trasporto ma non esposti dall'host. Il buffer di render in eccesso rispetto al ring viene scartato; in mancanza di pacchetti la capture restituisce silenzio.
- **Driver non firmato e non WHQL.** Il catalogo generato da `Inf2Cat` e' solo un test di firmabilita'. Senza firma attestation/WHQL o firma di test + `testsigning on` Windows x64 non carica il driver.
- **Multicast e PTP.** I backend ASIO inviano a un host unicast configurabile; non implementano join multicast, SAP/SDP o PTP. Il clock ASIO e' il timer di sistema (`getClockSources` lo dichiara come `"Dante internal (host timer)"`), non un clock disciplinato.
- **Backend `dante` non ancora qualificato.** Parla il formato media/keepalive nativo ma solo verso un peer configurato: mancano discovery mDNS/CMC, negoziazione dei flussi sul control plane UDP 4455 (il codec per richiesta/stop/update e parsing delle risposte c'e' ed e' testato, ma nessun socket lo usa), PTP e il riordino/compensazione del jitter. Non e' stato provato con Dante Controller o hardware Dante reale; il TX tace se non riceve keepalive dal peer dopo i primi 5 s. Per il multicast AES67 e' necessario estendere il backend (o instradare tramite il pacchetto `packages/virtual-soundcard`).
- **ASIO e WDM indipendenti.** I due binari condividono solo il contratto wire (header RTP 12 byte, PT 96, L16/L24 big-endian, payload max 1200 byte, porta 5004 di default) e non si scambiano dati direttamente; il backend ASIO resta in user mode.
- **Licenze e marchi.** Il driver WDM deriva da SysVAD ed e' soggetto a MS-PL. *Dante* e' marchio registrato di Audinate Pty Ltd; il modulo e' indipendente e non affiliato ad Audinate ne' a Microsoft.

Vedi [`docs/ARCHITETTURA.md`](docs/ARCHITETTURA.md) per i dettagli di basso livello (layout delle interfacce, registro, flusso IRP, variabili d'ambiente, troubleshooting).
