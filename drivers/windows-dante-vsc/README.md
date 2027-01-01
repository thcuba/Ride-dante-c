# Modulo esterno Windows: Dante Virtual Soundcard (ASIO 2.3 + WDM)

Modulo **esterno** e indipendente dal backend Node.js: realizza un driver audio per Windows che parla **ASIO 2.3** verso le DAW e, in parallelo, un driver kernel **WDM/PortCls WaveRT** che espone la scheda come endpoint di sistema (render + capture). L'obiettivo e' avere un unico modulo installabile che copra sia il flusso professionale ASIO sia il flusso WDM/MME/WASAPI del sistema operativo.

> **Stato reale (non gonfiato):** l'ASIO DLL e il driver WDM compilano, l'ASIO e' coperto da test automatici; il driver WDM e' stato verificato solo in compilazione/validazione INF/catalogo, **non e' firmato e non e' stato installato su un sistema reale**. Il driver WDM attuale e' un endpoint virtuale silenzioso: il trasporto di rete e' implementato solo lato ASIO (vedi *Limiti*).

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
    dante_vsc_wdm.cpp           # Driver kernel: adattatore PortCls, miniporti WaveRT e Topologia, clock di posizione
    dante_vsc_wdm.inf           # INF per dispositivo root-enumerated ROOT\DanteVirtualSoundcard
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
            +-----------------------+         +----------------------------------+
  DAW  ---> | dante_vsc_asio.dll    |         | dante_vsc_wdm.sys (kernel)       |
  (ASIO)    | IASIO / IClassFactory |         | PortCls + PortWaveRT + Topology  |
            |  impalcatura ASIO 2.3 |         |  buffer MDL (silenzio)           |
            +----------+------------+         +----------------+-----------------+
                       |                                       |
              +--------v---------+                    (futuro, non ancora
              | audio_core       |                     collegato: trasporto
              | PCM, ring, RTP   |                     di rete in kernel)
              +--------+---------+
                       |
         loopback (eco) | aes67 (UDP RTP L16/L24, 48/96 kHz, pt 96) | dante (media nativo UDP S16/S24/S32, keepalive)
                       v
              audio di rete / WDM endpoint di sistema
```

- **ASIO DLL (user mode).** Esporta la class factory COM (`DllGetClassObject`) e l'entry point di registrazione (`DllRegisterServer`). `DllRegisterServer` scrive `HKLM\SOFTWARE\Classes\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}` (InprocServer32, Apartment) e `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` con `CLSID` e `Description`: l'host ASIO la trova con il normale meccanismo COM. Tutte le chiamate dell'interfaccia `IASIO` sono implementate nello stile della specifica ASIO 2.x: `init`/`fini`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`/`stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`/`getSampleRate`/`setSampleRate`, clock, `createBuffers`/`disposeBuffers`, `prepareToPlay`, buffer switch con callback/addBuffers, `setPosition`, `getSamplePosition`, controllo pannello, future/callback di stato.
- **Core audio.** Conversioni PCM interi 16/24/32 bit e float32, ring lock-free a produttore/consumatore singolo, packetizer/depacketizer RTP conforme al formato di `packages/virtual-soundcard/src/aes67Engine.ts` (header 12 byte, payload type 96, campioni big-endian L16/L24, payload max 1200 byte, porta 5004). Nel namespace `dante_vsc::dante` c'e' il codec **nativo Dante**: pacchetti media (header 9 byte con marcatore `0x02`, secondi/subsecondi big-endian; payload PCM big-endian S16/S24/S32, max 1400 byte), controllo flusso (header 10 byte revisione `0x1102`, opcode `0x0100` richiesta flusso, `0x0101` stop, `0x0102` update; parsing delle risposte di allocazione con handle a 6 byte ed esiti dettagliati; porta UDP 4455) e framing keepalive (`"KEEPALIVE\0"`, vuoto, `0x13 0x37`). Il codec e' coperto da `test_core`; il client di controllo non e' ancora collegato al backend.
- **Backend ASIO.** `loopback` restituisce in capture cio' che viene suonato in output (utile per test e routing locale). `aes67` invia il render come RTP UDP verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` e riceve RTP sulla porta `DANTE_ASIO_RX_PORT` per il capture. `dante` usa il codec nativo: invia pacchetti media nativi verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) con unificazione sul clock di sistema, offset di timestamp e soglie di latenza/discontinuita'; accetta il peer solo se riceve keepalive esattamente da quell'endpoint (grazia iniziale 5 s, timeout 4 s), riceve media nativi su `DANTE_ASIO_RX_PORT` (default 4321) e invia keepalive inverso `"KEEPALIVE\0"` ogni 250 ms per 4 s dopo l'ultimo media valido. Limiti del backend `dante`: max 8 canali per flusso, FPP 2..256 con payload <= 1400 byte, solo unicast, niente discovery mDNS/CMC, niente allocazione flussi sul control plane UDP 4455, niente PTP. Configurazione via variabili d'ambiente lette all'avvio del driver (`DANTE_ASIO_BACKEND`, `DANTE_ASIO_FORMAT`, `DANTE_ASIO_INPUT_CHANNELS`, `DANTE_ASIO_OUTPUT_CHANNELS`, `DANTE_ASIO_SAMPLE_RATE`, `DANTE_ASIO_PAYLOAD`, `DANTE_ASIO_FPP`, `DANTE_ASIO_TX_HOST`, `DANTE_ASIO_TX_PORT`, `DANTE_ASIO_RX_PORT`, `DANTE_ASIO_SSRC`).
- **Driver WDM (kernel).** Unico file sorgente, stile PortCls/KMDF-miniport. `DriverEntry` crea il driver WDF in modalita' `WdfDriverInitNoDispatchOverride` (la dispatch la gestisce PortCls) e chiama `PcInitializeAdapterDriver`; `StartDevice` inizializza l'adattatore come `IAdapterPowerManagement`, crea i miniporti e registra quattro sottodispositivi: `WaveSpeaker` e `TopologySpeaker` (endpoint render), `WaveMic` e `TopologyMic` (endpoint capture), con le relative interfacce `KSCATEGORY_AUDIO/RENDER/CAPTURE/REALTIME/TOPOLOGY` e le connessioni fisiche topologia-flusso. Il miniport WaveRT negozia il formato (PCM 16/24/32 bit o float32, 1-2 canali, 44.1/48/88.2/96/176.4/192 kHz), assegna il buffer tramite MDL mappato in cache e un clock di posizione basato su `KeQueryPerformanceCounter`. Il buffer e' azzerato: il dispositivo suona e registra silenzio.

## Dipendenze e provenienza

- Nessun codice di terze parti e' incluso nel modulo. L'ABI ASIO e' stato riscritto pulitamente da zero in `include/asio_abi.h` sulla base della specifica pubblica del formato binario; **l'ASIO SDK Steinberg non e' committato** ne' richiesto per la build.
- `teodly/inferno` e' stato studiato come riferimento di protocollo (Dante/AoIP, licenza `GPL-3.0-or-later OR AGPL-3.0-or-later`, Rust/Linux); nessun suo codice e' stato copiato, solo osservazione del wire format (layout header controllo, opcode update `0x0102`, offset di clock, soglie keepalive, pacing TX).
- `chris-ritsen/network-audio-controller` ("netaudio", Unlicense) e' stato usato come riferimento per il wire format nativo lato destinazione (media header, richiesta di allocazione `0x0100`, risposte dettagliate, keepalive, timing del playout); nessun codice Rust e' stato copiato, il codec C++ e' originale.
- `bondagit/aes67-linux-daemon` e' un progetto **gia' in C**, ma Linux-only (driver ALSA RAVENNA, netlink, REST/WebUI) e sotto licenza GPL: non e' riutilizzabile in un driver Windows. E' utile solo come riferimento concettuale per discovery/SAP/mDNS e RTP L16/L24.
- Il driver WDM segue i pattern strutturali degli esempi Microsoft `sysvad/simpleaudiosample` (licenza MS-PL), senza copiarne il codice.

## Build

Requisiti: Windows x64, Visual Studio Build Tools (MSVC x64, `vcvars64.bat`), Windows Driver Kit con header `km`, `wdf/kmdf/1.15`, `shared/ks.h` e librerie `portcls.lib`, `wdfdriverentry.lib`, ecc. (testato con WDK 10.0.26100.6584 e MSVC 19.x).

```powershell
# Dalla radice del modulo
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -WdkDir "C:\Program Files (x86)\Windows Kits\10" -RunTests
```

Lo script rileva `vcvars64.bat` con `vswhere`, compila:
1. `build\obj\dante_vsc_asio.dll` + `test_core.exe` + `test_asio_host.exe`;
2. `build\wdm\dante_vsc_wdm.sys` con `cl /kernel` + `link /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry`;
3. copia l'INF in `build\wdm`, lo stampa con `stampinf` (`-a amd64 -k 1.15`), lo verifica con `infverif` e genera con `Inf2Cat` un `dante_vsc_wdm.cat` **non firmato** valido solo come controllo di firmabilita' (signability test superato, nessun errore).

Opzioni: `-Configuration Debug`, `-SkipKernel`, `-WdkDir` (oppure variabile d'ambiente `WDK_DIR`). Senza `-WdkDir` cerca il WDK in `%ProgramFiles(x86)%\Windows Kits\10`.

### Output attesi (ultima build verificata)

| Artefatto | Percorso | Note |
| --- | --- | --- |
| ASIO DLL | `build\obj\dante_vsc_asio.dll` | PE x64 user-mode, export COM/regsvr |
| Test core | `build\obj\test_core.exe` | `audio_core: all tests passed` |
| Test host ASIO | `build\obj\test_asio_host.exe` | `asio_host: all tests passed (40 callbacks in first session)` |
| Driver kernel | `build\wdm\dante_vsc_wdm.sys` | PE x64 Native, importa `portcls.sys`, `ntoskrnl.exe`, `HAL.DLL` |
| INF | `build\wdm\dante_vsc_wdm.inf` | `infverif` senza segnalazioni |
| Catalogo | `build\wdm\dante_vsc_wdm.cat` | non firmato (Inf2Cat signability: 0 errori, 0 warning) |

## Installazione

Tutti gli script richiedono **PowerShell come Amministratore**.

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

- **Non testato su macchina reale.** Compilazione, link, verifica INF, catalogo e test user-mode sono stati eseguiti; l'installazione (`regsvr32`, `devcon`, riproduzione/registrazione da Windows) non e' stata eseguita in questo ambiente (non amministratore, nessun certificato di firma). I bug di runtime del kernel sono quindi possibili.
- **Driver WDM senza trasporto di rete.** Il `.sys` e' un endpoint WaveRT virtuale completo come impalcatura (formati, clock, topologia, buffer), ma il buffer e' silenzio e non e' collegato al backend AES67/RTP. Solo l'ASIO DLL trasporta audio reale (loopback o RTP UDP). Il collegamento kernel <-> rete e' il passo successivo.
- **ASIO non ancora collegato al driver WDM.** I due percorsi condividono il core e il modello dati ma sono ancora due binari indipendenti; l'obiettivo "un modulo, due interfacce" richiede il bridge indicato sopra (oppure che il driver WDM esponga l'audio del core e la DLL ASIO lo usi come endpoint).
- **Formati ASIO.** L'ASIO DLL usa il formato selezionato a runtime tramite `DANTE_ASIO_FORMAT` (default int32) con al massimo 64 canali e buffer potenza di due tra 32 e 2048 frame; l'host sceglie il formato in `createBuffers`.
- **Multicast e PTP.** I backend ASIO inviano a un host unicast configurabile; non implementano join multicast, SAP/SDP o PTP. Il clock ASIO e' il timer di sistema (`getClockSources` lo dichiara come `"Dante internal (host timer)"`), non un clock disciplinato.
- **Backend `dante` non ancora qualificato.** Parla il formato media/keepalive nativo ma solo verso un peer configurato: mancano discovery mDNS/CMC, negoziazione dei flussi sul control plane UDP 4455 (il codec per richiesta/stop/update e parsing delle risposte c'e' ed e' testato, ma nessun socket lo usa), PTP e il riordino/compensazione del jitter. Non e' stato provato con Dante Controller o hardware Dante reale; il TX tace se non riceve keepalive dal peer dopo i primi 5 s. Per il multicast AES67 e' necessario estendere il backend (o instradare tramite il pacchetto `packages/virtual-soundcard`).
- **Licenze e marchi.** *Dante* e' marchio registrato di Audinate Pty Ltd; il modulo e' indipendente e non affiliato ad Audinate.

Vedi [`docs/ARCHITETTURA.md`](docs/ARCHITETTURA.md) per i dettagli di basso livello (layout delle interfacce, registro, flusso IRP, variabili d'ambiente, troubleshooting).
