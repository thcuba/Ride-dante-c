# Architettura del modulo esterno Dante Virtual Soundcard

Questo documento descrive **come sono fatti davvero** i sorgenti di `drivers/windows-dante-vsc/`. Ogni affermazione e' stata riletta sul codice; dove il comportamento non e' stato provato a runtime viene detto esplicitamente.

Il modulo contiene due binari indipendenti: la DLL ASIO usa `src/core/audio_core.*` (user mode), il driver kernel e' derivato da Microsoft SysVAD con un trasporto RTP/UDP proprio (`src/wdm/dante_transport.*`) che ripete lo stesso formato wire. La configurazione di default del trasporto e' dichiarata anche nell'INF (sezione `[DanteVSC_SA.NT.Parameters]`). I due binari non condividono codice compilato e non si scambiano dati direttamente:

| Binario | Modalita' | File sorgente | Stato |
| --- | --- | --- | --- |
| `dante_vsc_asio.dll` | user mode (COM in-process) | `src/asio/dante_asio.cpp`, `src/asio/asio_backend.cpp`, `src/core/audio_core.cpp` | compila, testato con host ASIO simulato |
| `dante_vsc_wdm.sys` | kernel mode (PortCls/KMDF, C++ kernel-mode, WSK) | `src/wdm/*.cpp` (SysVAD, MS-PL) + `src/wdm/dante_transport.cpp` (nuovo) | compila/linka senza warning, `infverif` OK, `Inf2Cat` 0 errori/0 warning; mai caricato ne' provato a runtime |

```text
drivers/windows-dante-vsc/
  include/asio_abi.h              ABI ASIO 2.3 clean-room (IASIO, struct, costanti, static_assert sui layout)
  src/core/audio_core.h/.cpp      codec PCM, FloatRing SPSC, helper RTP/AES67, codec nativo Dante (media, controllo flusso, keepalive)
  src/asio/asio_backend.h/.cpp    backend "loopback", "aes67" e "dante" + lettura variabili d'ambiente
  src/asio/dante_asio.cpp         IASIO + IClassFactory + registrazione COM/registro ASIO
  src/asio/dante_vsc_asio.def     export DLL
  src/wdm/adapter.cpp             derivato da SysVAD: DriverEntry, PnP, sottodispositivi, power
  src/wdm/dante_transport.h/.cpp  NUOVO: trasporto RTP/UDP in kernel via WSK
  src/wdm/EndpointsCommon/        derivati da SysVAD: miniport WaveRT, stream, audio engine node, tabelle formati
  src/wdm/TabletAudioSample/      derivati da SysVAD: miniport topologia mic, tabelle capture, .rc
  src/wdm/basetopo.*, common.*, sysvad.h, hw.*, kshelper.*, ...  derivati da SysVAD (vedi THIRD_PARTY_NOTICES.md)
  src/wdm/dante_vsc_wdm.inf       INF derivato da SysVAD per ROOT\DanteVirtualSoundcard
  src/wdm/LICENSE-MS-PL.txt       licenza MS-PL (SysVAD)
  src/wdm/THIRD_PARTY_NOTICES.md   provenienza e modifiche rispetto a SysVAD
  tests/test_core.cpp             test unitari del core
  tests/test_asio_host.cpp        host ASIO simulato che carica la DLL reale
  scripts/*.ps1                   build, install-asio, install-driver, uninstall
```

---

## 1. ABI ASIO (`include/asio_abi.h`)

Header riscritto da zero, senza ASIO SDK. Namespace `dante_asio_abi`. Contiene:

- `IASIO : IUnknown` con i 21 metodi dichiarati tramite la X-macro `DANTE_ASIO_METHODS` (ordine della vtable: `init`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`, `stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`, `getSampleRate`, `setSampleRate`, `getClockSources`, `setClockSource`, `getSamplePosition`, `getChannelInfo`, `createBuffers`, `disposeBuffers`, `controlPanel`, `future`, `outputReady`).
- Struct packed: `ASIOBufferInfo` (24 B), `ASIOChannelInfo` (52 B), `ASIOClockSource` (48 B), `ASIODriverInfo` (172 B), `ASIOTime` (148 B), `ASIOCallbacks` (4 puntatori), `ASIOSamples`, `ASIOTimeStamp`, `ASIOTimeCode`, `AsioTimeInfo`, `ASIOInputMonitor`, `ASIOChannelControls`, `ASIOTransportParameters`, `ASIOInternalBufferInfo`, `ASIOIoFormat`. I layout piu' importanti sono bloccati con `static_assert`.
- Tipi campione: `ASIOSTInt16LSB=16`, `ASIOSTInt24LSB=17`, `ASIOSTInt32LSB=18`, `ASIOSTFloat32LSB=19` (piu' le varianti MSB definite ma non usate).
- Errori: `ASE_OK=0`, `ASE_SUCCESS=0x3f4847a0`, `ASE_NotPresent=-1000`, `ASE_HWMalfunction=-999`, `ASE_InvalidParameter=-998`, `ASE_InvalidMode=-997`, `ASE_SPNotAdvancing=-996`, `ASE_NoClock=-995`, `ASE_NoMemory=-994`.
- Selettori `AsioMessageSelectors` (1..16) e `AsioFutureSelectors`.

**Non esiste alcun IID ASIO pubblico in questo progetto.** La DLL usa un CLSID proprio:

```text
CLSID_DanteAsioDriver = {23463FA0-3DFF-423D-AE86-6F2EE4661A75}
```

### Oggetto COM, factory ed export

- `DanteAsioDriver` implementa `IASIO` (quindi `IUnknown`). `QueryInterface` accetta `IID_IUnknown` **oppure lo stesso CLSID** e restituisce il puntatore `IASIO`; qualsiasi altro IID da' `E_NOINTERFACE`.
- `DanteAsioFactory` implementa `IClassFactory`: `QueryInterface` accetta `IID_IUnknown` e `IID_IClassFactory`; `CreateInstance` rifiuta l'aggregazione (`CLASS_E_NOAGGREGATION`), accetta `IID_IUnknown` o il CLSID, crea il driver con `new (std::nothrow)` (`E_OUTOFMEMORY` se fallisce) e ne fa il `QueryInterface`. `LockServer` incrementa/decrementa il contatore globale `g_live_objects`.
- `g_live_objects` conta anche: costruttore/distruttore del driver, costruttore/distruttore della factory. `DllCanUnloadNow` restituisce `S_OK` solo se vale 0, altrimenti `S_FALSE`.
- Export (`dante_vsc_asio.def`): `DllMain`, `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`, `DllUnregisterServer`.
- `DllMain` in `DLL_PROCESS_ATTACH` chiama solo `DisableThreadLibraryCalls`.
- `DllGetClassObject`: `ppv` nullo -> `E_POINTER`; CLSID diverso -> `CLASS_E_CLASSNOTAVAILABLE`; `riid` diverso da `IID_IUnknown`/`IID_IClassFactory` -> `E_NOINTERFACE`; alloca la factory, fa `QueryInterface` e la rilascia.

### Registrazione

`write_registration(true)` (usata da `DllRegisterServer`, richiede privilegi di amministratore per la chiave HKLM):

1. `HKEY_CLASSES_ROOT\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}`
   - valore predefinito: `Dante Virtual Soundcard ASIO (external module)`
   - sottochiave `InprocServer32`: predefinito = percorso completo del modulo (`GetModuleFileNameW`), `ThreadingModel = Apartment`
2. `HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO`
   - `CLSID = {23463FA0-3DFF-423D-AE86-6F2EE4661A75}`
   - `Description = Dante Virtual Soundcard ASIO (external module)`

`HKEY_CLASSES_ROOT\CLSID` e' una vista di `HKLM\SOFTWARE\Classes\CLSID`. La disregistrazione usa `RegDeleteTreeW` su entrambe le chiavi e tollera `ERROR_FILE_NOT_FOUND`. Nota: molti host ASIO leggono direttamente `HKLM\SOFTWARE\ASIO\<nome>` per elencare i driver; il CLSID registrato e' un CLSID privato del modulo, non l'IID di alcuna interfaccia Steinberg.

### Identita' dichiarata all'host

| Metodo | Valore restituito |
| --- | --- |
| `getDriverName` | `"Dante Virtual Soundcard ASIO"` (troncato a 31 caratteri + NUL) |
| `getDriverVersion` | `0x00010000` (1.0) |
| `getErrorMessage` | ultimo messaggio d'errore interno, copiato in al massimo 124 caratteri + NUL |

(La costante interna `kAsioVersion = 2` esiste ma non viene esposta tramite `init`/`getDriverInfo`; `init` non compila alcuna struct `ASIODriverInfo`.)

### Comportamento dei metodi `IASIO`

| Metodo | Comportamento effettivo |
| --- | --- |
| `init(sysHandle)` | `ASIOFalse` se `sysHandle == nullptr` oppure se i buffer sono gia' creati (`prepared_`) o lo streaming e' in corso. Altrimenti salva il riferimento e restituisce `ASIOTrue`; una seconda `init` a riposo e' ammessa e ritorna `ASIOTrue`. `fini()` non e' un metodo distinto: la IUnknown Release/distruttore ferma il thread, ferma il backend e libera i buffer. |
| `getChannels` | escreve i conteggi configurati (default 16 input / 16 output); `ASE_InvalidParameter` se uno dei puntatori e' nullo. |
| `getLatencies` | se i buffer sono creati: `bufferFrames` sia in input sia in output; altrimenti 0 e 0. |
| `getBufferSize` | `min=32`, `max=2048`, `preferred=512`, `granularity=-1` (solo potenze di due). |
| `canSampleRate(rate)` | `ASE_OK` se `rate` e' esattamente 44100, 48000, 88200, 96000, 176400 o 192000; altrimenti `ASE_NoClock`. |
| `getSampleRate` | restituisce la frequenza corrente; `ASE_InvalidParameter` se il puntatore e' nullo. |
| `setSampleRate(rate)` | se i buffer sono creati (`prepared_`): `ASE_InvalidMode` ("cannot change sample rate while buffers are prepared"). Frequenza non supportata: `ASE_NoClock` ("unsupported sample rate"). Altrimenti aggiorna e `ASE_OK`. |
| `getClockSources` | una sola sorgente, indice 0, nome `"Dante internal (host timer)"`: e' il timer di sistema, **non** un clock PTP disciplinato; `associatedChannel=-1`, `associatedGroup=-1`, `isCurrentSource=ASIOTrue`. Con `clocks==nullptr` scrive solo il numero (1). Se `*numSources < 1`: `ASE_InvalidParameter`. |
| `setClockSource(ref)` | `ASE_OK` solo per `ref == 0`; qualunque altro valore `ASE_InvalidParameter`. |
| `getSamplePosition` | legge gli atomici `position_` (campioni emessi) e `timestamp_ns_` (QPC in nanosecondi); entrambi in `lo`/`hi`. |
| `getChannelInfo` | verifica `channel` in `[0, input_channels)` o `[0, output_channels)`; `isActive` e' `ASIOTrue` solo se i buffer sono creati, il canale e' stato incluso in `createBuffers` **e** la direzione ha almeno un canale attivo; `channelGroup=0`; `type` dipende da `DANTE_ASIO_FORMAT`; nomi `"Dante In 01".."Dante In 64"` / `"Dante Out 01".."Dante Out 64"`. |
| `createBuffers` | vedi sotto. |
| `disposeBuffers` | ferma e joina il thread, ferma il backend; se non c'erano buffer: `ASE_InvalidMode`; altrimenti azzera maschere, libera gli slot (`_aligned_free`) e `ASE_OK`. |
| `controlPanel` | `ASE_NotPresent` (non esiste pannello di controllo). |
| `outputReady` | `ASE_NotPresent` (nessuna segnalazione di fine elaborazione da parte dell'host). |
| `future` | vedi tabella seguente. |

#### `future(selector, opt)`

| Selettore | Risultato |
| --- | --- |
| `kAsioCanTimeInfo` | scrive `1.0` (se `opt` non e' nullo), `ASE_SUCCESS` |
| `kAsioCanTimeCode`, `kAsioCanTransport`, `kAsioCanInputMonitor`, `kAsioCanInputGain`, `kAsioCanInputMeter`, `kAsioCanOutputGain`, `kAsioCanOutputMeter`, `kAsioCanReportOverload` | scrive `0.0` (se `opt` non e' nullo), `ASE_SUCCESS` |
| `kAsioCanDoIoFormat` | `opt` nullo -> `ASE_InvalidParameter`; `FormatType == kASIOPCMFormat` -> `ASE_OK`, altrimenti `ASE_InvalidParameter` |
| `kAsioGetIoFormat` | azzera la struct e imposta `FormatType = kASIOPCMFormat`, `ASE_OK` |
| `kAsioSetIoFormat` | con buffer creati: `ASE_InvalidMode`; accetta solo `kASIOPCMFormat`, altrimenti `ASE_InvalidParameter` |
| `kAsioGetInternalBufferSamples` | scrive `inputSamples = outputSamples = bufferFrames`, `ASE_OK` |
| qualsiasi altro | `ASE_InvalidParameter` |

#### `createBuffers(infos, numChannels, bufferSize, callbacks)`

1. Rifiuta con `ASE_InvalidMode` se i buffer sono gia' creati o lo streaming e' in corso; con `ASE_InvalidParameter` se `infos`, `callbacks` o `numChannels` non sono validi; con `ASE_InvalidMode` ("buffer size must be a power of two between 32 and 2048") se `bufferSize` non e' una potenza di due tra 32 e 2048.
2. Per ogni voce: `isInput` sceglie il verso; `channelNum` deve essere nell'intervallo della direzione, altrimenti `ASE_InvalidParameter`; canali duplicati nella stessa direzione -> `ASE_InvalidParameter`.
3. Ogni canale riceve un blocco `_aligned_malloc(block*2 + 64, 64)` dove `block = bufferSize * bytes_per_sample(format)`; i due buffer A/B dell'host sono le due meta' contigue (`mem` e `mem + block`), azzerate. In caso di fallimento vengono liberati gli slot gia' allocati e si ritorna `ASE_NoMemory`.
4. Riempie `infos[i].buffers[0..1]`, registra le maschere `enabled_in_`/`enabled_out_`, imposta `active_in_`/`active_out_`, salva la copia di `ASIOCallbacks`, `prepared_ = true`, azzera posizione/timestamp. `ASE_OK`.

### Loop di streaming (`stream_loop`)

- `start()` richiede `prepared_` (`ASE_InvalidMode` "start() without createBuffers()" se manca; "driver already started" se gia' attivo). Costruisce `BackendConfig` da canali/frequenza/buffer correnti, richiama `backend_config_from_env` (errore -> `ASE_HWMalfunction` con il messaggio), crea il backend (`loopback`, `dante` o `aes67`; default `loopback`), lo avvia (`false` -> `ASE_HWMalfunction` con l'errore del backend), alloca `decoded_`/`interleaved_` e lancia `std::thread` che esegue `stream_loop`. `ASE_OK`.
- `stop()` ferma e joina il thread, ferma il backend; se i buffer non erano creati `ASE_InvalidMode` ("stop() without buffers"), altrimenti `ASE_OK`.
- Il thread chiama `timeBeginPeriod(1)` e usa **scadenze assolute**: `next_deadline = start_ns + (samples_emitted * 1e9) / round(sample_rate)`; attende con `sleep_for` (aggiustando il residuo), poi `SwitchToThread` e infine `YieldProcessor` fino alla scadenza.
- La **prima** callback scatta subito a `start_ns` (nessun pre-buffer di avvio).
- Ad ogni giro successivo:
  1. `gather_outputs(index ^ 1)`: decodifica il buffer che l'host ha riempito nella callback **precedente** (formato `DANTE_ASIO_FORMAT`, LSB, decodifica interleaved per canale) e compone il blocco interleaved a `out_channels` canali (canali non gestiti restano a zero);
  2. se `out_channels > 0`, `backend_->write_output(interleaved, buffer_frames)`.
  3. `scatter_inputs(index)`: azzera i buffer host di input dello slot `index`, chiama `backend_->read_input` e ricodifica i campioni ricevuti nel formato host; i frame mancanti restano a zero.
  4. Prepara `ASIOTime` (`timeInfo.speed=1.0`, `systemTime` = QPC ns, `samplePosition` = campioni emessi, `sampleRate`, flag `kSystemTimeValid|kSamplePositionValid|kSampleRateValid|kSpeedValid`; `timeCode.flags=0`), aggiorna `timestamp_ns_` e `position_`.
  5. Se `callbacks_.asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr)` e' non nullo/non zero **e** `bufferSwitchTimeInfo` esiste, chiama `bufferSwitchTimeInfo(&time_info_, index, ASIOFalse)`; altrimenti `bufferSwitch(index, ASIOFalse)`.
  6. Incrementa `samples_emitted` di `bufferFrames`, aggiorna `position_`, scambia `index` (0/1) e ricalcola la scadenza assoluta.
- La callback viene invocata **senza mutex** trattenuti. `gather_outputs`/`scatter_inputs` lavorano sullo slot opposto a quello appena consegnato all'host (classico double buffer A/B).
- Conseguenze pratiche: l'output viene trasmesso **una callback dopo** essere stato scritto dall'host (latenza intrinseca di un blocco); il clock e' un timer software (non e' un clock hardware/PTP); ogni blocco viene comunque emesso anche se in ritardo (non c'e' compensazione dei ritardi accumulati se non il ricalcolo sulla scadenza assoluta).

### Formato campione (`DANTE_ASIO_FORMAT`)

Letto **una sola volta** nel costruttore del driver: `int16` -> `ASIOSTInt16LSB`, `int24` -> `ASIOSTInt24LSB`, `int32` (default, anche per valori sconosciuti) -> `ASIOSTInt32LSB`, `float32` -> `ASIOSTFloat32LSB`.

---

## 2. Core audio (`src/core/audio_core.h/.cpp`)

Namespace `dante_vsc`.

- Costanti: `kMaxChannels = 64`, `kMinBufferFrames = 32`, `kMaxBufferFrames = 2048`.
- `PcmFormat { Int16, Int24, Int32, Float32 }`; `bytes_per_sample` = 2/3/4/4; `container_bits` = 16/24/32/32 (in realta' `container_bits` non e' usato dal driver WDM, che ha i suoi controlli).
- `is_valid_buffer_size(frames)`: potenza di due in `[32, 2048]`.
- `is_valid_sample_rate(rate)`: 44100, 48000, 88200, 96000, 176400, 192000.
- `decode_sample`: Int16 -> `v / 32768.0f`; Int24 (3 byte little-endian con segno) -> `v / 8388608.0f`; Int32 -> `v / 2147483648.0`; Float32 letto com'e'. `encode_sample`: arrotonda lontano da zero e satura (Int16 `[-32768, 32767]` con scala 32768; Int24 `[-8388608, 8388607]` con scala 8388608; Int32 con scala 2147483648 e clamp a 32 bit; Float32 copia diretta). `decode_interleaved`/`encode_interleaved` iterano su `frames * channels` campioni.
- `FloatRing(channels, capacity_frames)`: ring **SPSC lock-free** indicizzato in frame; `head_`/`tail_` atomici (`acquire`/`release`); memoria `channels * capacity` float; `write` scrive al massimo lo spazio libero, `read` legge al massimo il disponibile; `available()` = `head - tail`; `reset()` azzera gli indici (senza lock, usato solo prima dello streaming).

### Helper AES67/RTP (`dante_vsc::aes67`)

- Costanti: porta RTP 5004, payload type 96, header 12 byte, payload massimo 1200 byte; codifiche `L16` (2 byte/campione) e `L24` (3 byte/campione), entrambe big-endian.
- `RtpHeader { version=2, marker, payload_type=96, sequence, timestamp, ssrc }`.
- `encode_rtp_packet(hdr, enc, interleaved, channels, frames, out, capacity)`: scrive header e payload (per L16 satura a `[-1.0, 0.99996948]` e arrotonda a `v * 32767`; per L24 usa `encode_payload` con lo stesso codec a 24 bit); restituisce i byte scritti o 0 se input non valido, payload > 1200 o capacita' insufficiente.
- `parse_rtp_header(data, size, hdr)`: richiede versione 2 e almeno 12 byte; calcola il numero di CSRC (`data[0] & 0x0f`) e restituisce `12 + 4*csrc` (o 0 se invalido).
- `decode_rtp_payload(payload, payload_bytes, enc, channels, interleaved, max_frames)`: converte in float normalizzati; restituisce i frame decodificati (troncati a `max_frames`).
- `StreamState { sequence=0, timestamp=0, ssrc=1, payload_type=96 }` e `packetize(state, enc, interleaved, channels, frames, out, out_capacity)`: imposta `marker` solo quando `sequence == 0`, calcola `max_frames = 1200 / (channels * sample_bytes)`, codifica **un** pacchetto con `min(frames, max_frames)` frame, incrementa `sequence` e `timestamp += n`. Restituisce `{total_bytes, frames_consumed, sequence}`; `total_bytes == 0` se non c'e' spazio o i parametri non sono validi.
- Il backend `aes67` **non** usa SAP/SDP, PTP, FEC, RTCP: e' RTP UDP non compresso in formato compatibile con `packages/virtual-soundcard`. Il protocollo nativo Dante (media + controllo flusso + keepalive) e' implementato a parte nel namespace `dante_vsc::dante` descritto sotto.

### Codec nativo Dante (`dante_vsc::dante`)

Implementazione clean-room ricavata dall'osservazione del wire format dei progetti di riferimento (netaudio, Unlicense; Inferno, GPL-3.0-or-later OR AGPL-3.0-or-later), senza copiarne codice. Tutto in `audio_core.h/.cpp`, senza dipendenze Winsock (testabile in `test_core`).

- **Media**: `MediaEncoding { S16=2, S24=3, S32=4 }`; `MediaHeader { marker=0x02, seconds, subsec }`; pacchetto = 9 byte header (`0x02`, `seconds` u32 BE = `timestamp / sample_rate`, `subsec` u32 BE = `timestamp % sample_rate`) + payload PCM interleaved frame-major, big-endian, campioni interi a 16/24/32 bit. `encode_media_packet` valida parametri e payload <= `kMaxPayloadBytes` (1400); `parse_media_packet` richiede almeno 9 byte; `decode_media_payload` decodifica al massimo `max_frames` frame interi (`payload_bytes / (channels * sample_bytes)`), ignorando un eventuale residuo parziale. `float_to_s32`/`write_s16`/`write_s24` scalano per +/-2^N: -1.0 -> minimo esatto, +1.0 satura al massimo. `timestamp_to_seconds_subsec` / `timestamp_from_seconds_subsec` convertono fra posizione in campioni e coppia (secondi, subsecondi).
- **Controllo flusso** (porta UDP 4455, revisione 0x1102): header comune di 10 byte big-endian `ControlHeader { revision=0x1102, declared_length, sequence, operation, result }`; `parse_control_header` richiede `declared_length == size` e 10..1400 byte. Operazioni: `0x0100` richiesta flusso (`build_flow_request`), `0x0101` stop (`build_flow_stop`), `0x0102` aggiornamento canali (`build_flow_update`, estensione Inferno). `build_flow_request` replica il layout di netaudio: hostname offset, sample rate, bit per campione, numero di slot, endpoint offset, ID canali (u16 BE), blocco estensione, nomi host/flusso e descrittore endpoint (8 byte: famiglia, trasporto, porta RX u16 BE, IP). Validazioni: nomi non vuoti, almeno un ID canale non nullo, 1..0x1000 canali, `bps` 2/3/4, `fpp` 2..256, porta non nulla, IP unicast non `0.0.0.0` e non multicast (>=224). `parse_allocation_reply` accetta solo `result == 1` (handle allocato) o bit `0x8000` (esiti dettagliati); gestisce `FlowHandle` di 6 byte non nullo, directory degli esiti per interfaccia, estensione con extent in word e array dei dettagli con controllo di allineamento/sovrapposizione/troncamento. `flow_handle_valid` accetta qualunque handle con almeno un byte non nullo. `is_reverse_keepalive` (datagramma vuoto o `"KEEPALIVE\0"` di 10 byte), `is_compact_keepalive` (`0x13 0x37`), `is_peer_keepalive` (entrambi).
- Il codec e' coperto da `test_core` (`test_dante_media_codec`, `test_dante_flow_control`, `test_dante_keepalive_framing`). Il client di controllo (socket verso porta 4455, allocazione/stop flussi) **non** e' ancora collegato al backend: per ora il backend `dante` usa solo il codec media e i keepalive.

---

## 3. Backend di trasporto (`src/asio/asio_backend.h/.cpp`)

Interfaccia `AudioBackend`: `start(const BackendConfig&, std::string& error)`, `stop()`, `read_input(float* interleaved, uint32_t frames)` (restituisce i frame prodotti, il chiamante azzera il resto), `write_output(const float* interleaved, uint32_t frames)`, `name()`.

`BackendConfig` (default): `input_channels=16`, `output_channels=16`, `sample_rate=48000`, `block_frames=512`, `tx_host="127.0.0.1"`, `tx_port=5004`, `rx_port=5004`, `payload=L24`, `ssrc=1`.

### `loopback` (`create_loopback_backend`)

- `start`: crea un `FloatRing` con `max(input_channels, output_channels)` canali e capacita' **48000 frame**; lo pre-riempie con **un blocco di zeri** (`block_frames` frame) cosi' il capture non riflette mai il blocco che l'host sta scrivendo in quel momento; buffer di scratch `channels * 2048` float.
- `read_input`: legge fino a `min(frames, 2048)` frame dal ring e ne copia i primi `input_channels` canali nel formato interleaved atteso dal chiamante.
- `write_output`: scrive il blocco; se i canali del ring sono di piu' degli `output_channels` del blocco, ricompone in scratch con zeri nei canali mancanti.
- `stop`: azzera il puntatore al ring. E' un eco con un blocco di latenza; se il ring e' pieno l'output viene scartato (nessun blocco).

### `aes67` (`create_aes67_backend`)

- `start`: `WSAStartup(2.2)`; socket UDP TX; risolve `tx_host` con `inet_pton(AF_INET, ...)` (errore `"invalid DANTE_ASIO_TX_HOST (expected IPv4 address)"`; niente DNS); socket UDP RX con `SO_REUSEADDR`, bind su `INADDR_ANY:rx_port` (errore `"cannot bind AES67 RX UDP port"`) e `SO_RCVTIMEO = 10 ms`; ring di ricezione `FloatRing(max(input_channels,1), 96000 frame)`; `decode_scratch_` `channels * 2048` float; `rtp_state_.ssrc = ssrc`; avvia il thread `rx_loop`. Errori di socket: `"cannot create AES67 TX socket"` / `"cannot create AES67 RX socket"`. `stop()` joina il thread (entro ~10 ms grazie al timeout), chiude i socket, chiama `WSACleanup` e azzera il ring.
- `write_output`: suddivide i frame in pacchetti da `floor(1200 / (output_channels * sample_bytes))` frame (minimo 1), chiama `packetize` e invia ciascun pacchetto con `sendto` verso `tx_host:tx_port`; si ferma se un pacchetto non viene prodotto. Non spedisce nulla se `output_channels == 0` (il chiamante non lo invoca) o se il TX non e' attivo.
- `rx_loop`: `recvfrom` su buffer da 2048 B; scarta pacchetti con header non valido o payload type diverso da 96; **scarta anche i pacchetti con bit padding (`0x20`) o extension (`0x10`)**, perche' gestisce solo il caso packed; decodifica il payload con la codifica configurata e i canali di input, e scrive i frame nel ring.
- `read_input`: legge dal ring fino a `min(frames, 2048)`. Se il ring e' vuoto o in underrun i frame mancanti restano a zero (il chiamante azzera). Non c'e' riordino ne' compensazione di jitter (solo la coda di 96000 frame); pacchetti persi = buchi di zeri.
- Il capture usa `DANTE_ASIO_PAYLOAD` e `DANTE_ASIO_INPUT_CHANNELS` anche per decodificare: il mittente deve usare gli stessi parametri.

### `dante` (`create_dante_backend`)

Trasporto **media** nativo Dante unicast verso un peer configurato, senza discovery (mDNS/CMC), senza allocazione flussi sul control plane e senza clock PTP. Usa il codec `dante_vsc::dante` per i pacchetti media e per i keepalive; `DANTE_ASIO_TX_PORT`/`DANTE_ASIO_RX_PORT` fanno da porta media (default 4321). Il clock e' il timer di sistema (`steady_clock`).

- `start`: valida canali in/out <= 8 (`"dante backend supports at most 8 channels per flow"`) e `dante_fpp` in 2..256 (`"invalid DANTE_ASIO_FPP (use 2..256)"`); con output attivo richiede payload `out_ch * bytes * fpp <= 1400` (`"DANTE_ASIO_FPP too large for the enabled output channels and encoding"`). Poi `WSAStartup`, socket TX UDP non bloccante legato a `INADDR_ANY:0` (errori `"cannot create Dante TX socket"`, `"cannot bind Dante TX socket"`, `"invalid DANTE_ASIO_TX_HOST (expected IPv4 address)"`), ring TX `FloatRing(out_ch, 96000)`, scratch `fpp*out_ch`, buffer pacchetto `9+1400`; con input attivo socket RX con `SO_REUSEADDR`, bind `INADDR_ANY:rx_port`, `SO_RCVTIMEO = 10 ms` (errori `"cannot create Dante RX socket"`, `"cannot bind Dante RX UDP port"`), ring RX `FloatRing(in_ch, 96000)`, `decode_scratch_` `in_ch*2048`. Avvia `tx_thread_` e/o `rx_thread_`. `stop()` ferma e joina i thread, chiude i socket, chiama `WSACleanup`, azzera i ring.
- `tx_loop`: drena i datagrammi in arrivo sul socket TX; accetta come keepalive del peer solo quelli provenienti esattamente da `tx_host:tx_port` con contenuto `is_peer_keepalive` (vuoto, `"KEEPALIVE\0"`, `0x13 0x37`) e aggiorna `last_keepalive_ns_`. Il peer e' considerato vivo per 5 s iniziali senza keepalive (`kInitialKeepaliveGraceMs`), poi serve un keepalive ricevuto entro 4 s (`kKeepaliveTimeoutMs`); quando torna vivo il ring TX viene azzerato. La posizione in campioni deriva da `steady_clock` dall'avvio; `next_ts` viene allineato al prossimo multiplo di `fpp`; se il ritardo supera `kTxLatencyMs` (4 ms) o il peer e' indietro oltre la soglia di discontinuita' si riallinea. Quando `now_samples >= next_ts`, il timestamp del pacchetto e' `next_ts + kClockOffsetNs` (offset Inferno -500000 ns, circa -24 campioni a 48 kHz, limitato a >= 0), legge `fpp` frame dal ring TX (zeri se mancano), chiama `encode_media_packet` e invia con `sendto` al peer; `next_ts` avanza solo dopo un invio riuscito, altrimenti ritenta dopo 500 us.
- `rx_loop`: `recvfrom` su buffer da 2048 B con timeout 10 ms; accetta solo pacchetti con header media valido, `marker == 0x02`, `subsec < sample_rate`, payload non vuoto e multiplo di `in_ch * sample_bytes`; decodifica fino a 2048 frame e li scrive nel ring RX. Ricorda l'ultimo mittente di media valido e, per 4 s dopo l'ultimo media ricevuto, invia al mittente `"KEEPALIVE\0"` (10 byte) ogni 250 ms (`kReverseKeepaliveHoldMs`, `kKeepaliveIntervalMs`).
- `read_input`/`write_output`: leggono/scrivono il ring fino a `min(frames, 2048)`. Nessun riordino pacchetti ne' compensazione di jitter oltre alla coda da 96000 frame; `getLatencies` ASIO non e' stato tarato su questo backend.

### Configurazione da ambiente (`backend_config_from_env`)

Valori letti con `GetEnvironmentVariableA` (max 511 caratteri), trimmando spazi/tab. Viene invocata due volte: nel costruttore del driver (solo per ricavare canali e frequenza iniziali; gli errori qui vengono ignorati) e in `start()` (dove gli errori diventano `ASE_HWMalfunction` riportato da `getErrorMessage`).

| Variabile | Valori | Default | Errore se non valida |
| --- | --- | --- | --- |
| `DANTE_ASIO_BACKEND` | `loopback`, `aes67` o `dante` | `loopback` | `unknown DANTE_ASIO_BACKEND (use loopback, aes67 or dante)` |
| `DANTE_ASIO_INPUT_CHANNELS` | intero 0..64 (backend `dante`: 0..8) | 16 | `invalid value for DANTE_ASIO_INPUT_CHANNELS`; per `dante` oltre 8: `dante backend supports at most 8 channels per flow` |
| `DANTE_ASIO_OUTPUT_CHANNELS` | intero 0..64 (backend `dante`: 0..8) | 16 | `invalid value for DANTE_ASIO_OUTPUT_CHANNELS`; per `dante` oltre 8: `dante backend supports at most 8 channels per flow` |
| `DANTE_ASIO_TX_PORT` | intero 1..65535 | 5004 (`dante`: 4321) | `invalid value for DANTE_ASIO_TX_PORT` |
| `DANTE_ASIO_RX_PORT` | intero 1..65535 | 5004 (`dante`: 4321) | `invalid value for DANTE_ASIO_RX_PORT` |
| `DANTE_ASIO_SSRC` | intero 1..0xFFFFFFFF | 1 | `invalid value for DANTE_ASIO_SSRC` |
| `DANTE_ASIO_SAMPLE_RATE` | `atof` + `is_valid_sample_rate` | 48000 | `invalid DANTE_ASIO_SAMPLE_RATE` |
| `DANTE_ASIO_TX_HOST` | stringa (validata in `start` come IPv4) | `127.0.0.1` | (in `start`: `invalid DANTE_ASIO_TX_HOST (expected IPv4 address)`) |
| `DANTE_ASIO_PAYLOAD` | backend `dante`: `s16`/`S16`, `s24`/`S24`, `s31`/`S31`/`s32`/`S32`; altri backend: `l16`/`L16` o `l24`/`L24` (loopback accetta anche `s16`/`s24`/`s32`) | `l24` (`dante`: `s24`) | `invalid DANTE_ASIO_PAYLOAD (use s16, s24 or s32 for the dante backend)` oppure `invalid DANTE_ASIO_PAYLOAD (use l16 or l24; the dante backend uses s16, s24 or s32)` |
| `DANTE_ASIO_FPP` | solo backend `dante`: intero 2..256 | 32 | `invalid DANTE_ASIO_FPP (use 2..256)`; con output attivo e payload oltre 1400 byte: `DANTE_ASIO_FPP too large for the enabled output channels and encoding` |
| `DANTE_ASIO_FORMAT` | `int16`/`int24`/`int32`/`float32` | `int32` | nessuno: valori ignoti -> `int32` |

Per il backend `dante` i default di porta (4321), payload (S24) e FPP (32) vengono impostati prima di applicare le variabili d'ambiente; `DANTE_ASIO_SAMPLE_RATE` resta 48000. Se entrambi i conteggi canali sono 0: `at least one ASIO channel must be enabled`. L'ordine di lettura fa si' che l'ultimo errore assegnato vinca; gli errori vengono comunque riportati come stringa in `start()`.

Nota: i valori di canali, frequenza e formato vengono fissati alla costruzione dell'oggetto driver (al caricamento della DLL da parte dell'host); `setSampleRate` puo' cambiare la frequenza. Le variabili `DANTE_ASIO_BACKEND`/`TX_*`/`RX_*`/`PAYLOAD`/`SSRC`/`FPP` vengono invece rilette in `start()`.

---

## 4. Driver WDM/PortCls WaveRT (`src/wdm/`, derivato da SysVAD + `dante_transport.*`)

Provenienza: il driver e' un'opera derivata da **Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`, licenza **MS-PL**). Sono stati importati in `src/wdm/` solo i file necessari a un endpoint render e uno capture; la mappa completa di cosa e' invariato e cosa e' stato modificato e' in [`../src/wdm/THIRD_PARTY_NOTICES.md`](../src/wdm/THIRD_PARTY_NOTICES.md). Il vecchio driver clean-room (`dante_vsc_wdm.cpp`, buffer in silenzio) e' stato rimosso.

### Cosa arriva da SysVAD (invariato)

- `EndpointsCommon/mintopo.cpp`, `speakertopo.cpp`, `TabletAudioSample/micintopo.cpp`, `basetopo.*`: miniporti di topologia (pin, connessioni, nodi) e infrastruttura comune.
- `EndpointsCommon/MiniportAudioEngineNode.cpp`, `MiniportStreamAudioEngineNode.cpp`, `AudioModuleHelper.*`, `AudioModule0/1/2.h`: nodi di controllo dell'audio engine (volume, mute, meter) usati dal miniport WaveRT; le parti sideband (Bluetooth/APO/USB) restano escluse dai guard `SYSVAD_BTH_BYPASS`/`SYSVAD_USB_SIDEBAND`, non definiti nella build.
- `common.*`, `hw.*`, `kshelper.*`, `NewDelete.*`, `simple.h`: adapter common (registro, stato degli stream, power), allocatori `new`/`delete` su pool non paginato (`ExAllocatePool2`/`ExFreePoolWithTag`).
- `EndpointsCommon/minwavert.cpp`, `minwavertstream.cpp`, `speakertoptable.h`, `speakerwavtable.h`, `TabletAudioSample/micinwavtable.h`, `micintoptable.h`, `minipairs.h`, `UnittestData.h`: miniport WaveRT/stream e tabelle dei formati.
- `adapter.cpp`, `sysvad.h`: `DriverEntry` (WDF + PortCls), PnP, installazione di render (`WaveSpeaker` + `TopologySpeaker`) e capture (`WaveMic` + `TopologyMic`), power management.

### Modifiche principali rispetto a SysVAD

- **Catena audio reale al posto del tono.** In SysVAD la capture genera un tono sinusoidale e il render salva su disco; qui entrambi sono rimossi. `CMiniportWaveRTStream` possiede un `PDANTE_TRANSPORT m_pTransport`:
  - creato in `Init()` con `DanteTransportCreate(&m_pTransport, &m_pWfExt->Format, m_bCapture)` dopo che il formato e il buffer DMA sono stati impostati; distrutto nel distruttore;
  - `DanteTransportStart(m_pTransport)` quando lo stato diventa `KSSTATE_RUN` (e in ripresa da pausa), `DanteTransportStop` su `STOP`/`PAUSE`;
  - nel percorso **capture** (`WriteBytes` del port stream) `DanteTransportFillCapture(m_pTransport, m_pDmaBuffer + bufferOffset, runWrite)` scrive nel buffer MDL i frame decodificati dal ring RX (o zeri se non ci sono dati);
  - nel percorso **render** (`ReadBytes`) `DanteTransportWriteRender(m_pTransport, m_pDmaBuffer + bufferOffset, runWrite)` legge i frame dal buffer MDL e li accoda al ring TX.
  Se il trasporto non e' disponibile (disabilitato, provider WSK assente, formato non supportato) `m_pTransport` resta `NULL` e lo stream si comporta come prima: silenzio in capture, audio scartato in render.
- **Generatore di tono e salvataggio su disco rimossi**: le parti che in SysVAD riempivano il buffer con il tono o lo scaricavano su file sono state tolte da `minwavertstream.cpp`; al loro posto restano solo le chiamate al trasporto indicate sopra. Il timer di notifica e il calcolo di posizione QPC del campione sono invece rimasti (servono a emulare la cadenza del DMA e a far avanzare lo stream).
- **Sideband/APO non compilati**: `minipairs.h` e' ridotto alle sole coppie render/capture; `common.cpp`, `minwavert.cpp`, `minwavertstream.cpp` conservano il codice Bluetooth/USB/APO di SysVAD, ma e' tutto dentro i guard `SYSVAD_BTH_BYPASS` / `SYSVAD_USB_SIDEBAND`, che `build.ps1` non definisce. `ContosoKeywordDetector.h` e il percorso keyword detector restano nel sorgente ma non sono raggiunti dall'endpoint ridotto.
- **`adapter.cpp`**: in `DriverEntry`, dopo `WdfDriverCreate` e `GetRegistrySettings`, chiama `DanteTransportGlobalInit()` (non fatale se fallisce); in `DriverUnload` (e nel rollback di `DriverEntry`) chiama `DanteTransportGlobalShutdown()`.

### Formati supportati

Le tabelle SysVAD rimaste espongono:

| Endpoint | Formati host (`IsFormatSupported`) |
| --- | --- |
| Render (WaveSpeaker, 2 canali) | PCM 16-bit, 2 ch, 24000 / 32000 / 44100 / 48000 / 88200 / 96000 Hz (formato di default dell'audio engine: 2 ch 44100 Hz 16-bit; mix: 2 ch 48000 Hz 16-bit) |
| Capture (WaveMic, mono) | PCM 16-bit, 1 ch, 8000 / 11025 / 16000 / 22050 / 24000 / 32000 / 44100 / 48000 Hz |

Le tabelle contengono solo PCM 16-bit. Il trasporto accetta PCM (o `WAVE_FORMAT_EXTENSIBLE` con sottotipo PCM) con 1-8 canali, 1..384000 Hz, contenitore 16/24/32 bit e `nBlockAlign <= 512`, ma l'host WDM oggi negozia solo i formati in tabella (16-bit).

### `dante_transport.h/.cpp` ? trasporto RTP/UDP in kernel

Nuovo, ~1500 righe, C++ kernel-mode senza STL. Usa **WSK** (Winsock Kernel) in modalita' datagram; gli IRP WSK sono costruiti con `IoAllocateIrp(1, FALSE)` + `IoSetCompletionRoutine` e attesi in modo sincrono con un `KEVENT` (`DanteWaitIrp`). Le funzioni WSK sono esportate da `NETIO.SYS`; `NPI_WSK_INTERFACE_ID` da `uuid.lib`.

**Configurazione (`DanteLoadConfig`)**: chiave `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`, letta con `IoOpenDriverRegistryKey` + `RtlQueryRegistryValues`; valori mancanti o non validi -> default.

| Valore | Tipo | Default | Significato |
| --- | --- | --- | --- |
| `TransportEnabled` | REG_DWORD | 1 | 0 disabilita il trasporto |
| `TxAddress` | REG_SZ | `"127.0.0.1"` | IPv4 di destinazione del render (unicast) |
| `TxPort` | REG_DWORD | 5004 | porta UDP di destinazione del render |
| `RxPort` | REG_DWORD | 5004 | porta UDP di ascolto della capture (`INADDR_ANY`) |
| `PayloadType` | REG_DWORD | 96 | payload type RTP, 0..127 |
| `PayloadEncoding` | REG_SZ | `"L16"` | `"L16"` (2 byte/campione) o `"L24"` (3 byte/campione) sul wire |
| `Ssrc` | REG_DWORD | 1 | SSRC RTP dei pacchetti inviati |

**Ciclo di vita globale**: `DanteTransportGlobalInit` carica la config, chiama `WskRegister` con il client NPI e `WskCaptureProviderNPI` (attesa fino a 5 s) per ottenere `g_DanteProviderNpi` (client + dispatch). `DanteTransportGlobalShutdown` rilascia l'NPI e deregistra. Se la registrazione fallisce il driver carica comunque e gli stream restano silenziosi.

**`DanteTransportCreate(Out, Format, Capture)`**: ritorna sempre `STATUS_SUCCESS`; `*Out` e' `NULL` se il trasporto e' disabilitato/provider assente/formato rifiutato, altrimenti alloca (`POOL_FLAG_NON_PAGED`) la struct `DANTE_TRANSPORT` (ring `TxRing`/`RxRing` da 16384 frame wire ciascuno, `RxScratch` di 2048 byte, `Rundown` inizializzata con `ExInitializeRundownProtection`, `WakeEvent`, `RingLock` come `KSPIN_LOCK`); calcola `WireFrameBytes = canali * (2 o 3)`, `FramesPerPacket = 1200 / WireFrameBytes`. Quindi:

1. `WskSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP, WSK_FLAG_DATAGRAM_SOCKET, ..., &g_DanteDatagramDispatch, ..., irp)`.
2. `WskBind`: capture su `0.0.0.0:RxPort`; render su `0.0.0.0:0` (porta effimera).
3. Capture: `WskControlSocket(WskSetOption, SO_WSK_EVENT_CALLBACK, SOL_SOCKET, &{NpiId=&NPI_WSK_INTERFACE_ID, EventMask=WSK_EVENT_RECEIVE_FROM})`, poi resta in attesa passiva. Buffer: `RxRing` (16384 frame wire) + `RxScratch` (2048 byte).
4. Render: alloca `TxRing` + `PacketBuffer` (12 + 1200 byte) con MDL (`IoAllocateMdl` + `MmBuildMdlForNonPagedPool`); avvia con `PsCreateSystemThread` il thread di sistema `DanteWorkerThread` e ne prende un riferimento con `ObReferenceObjectByHandle(*PsThreadType)`.
5. Su errore (failure path): `Stopping=1`, sveglia e attende il thread (`NtWaitForSingleObject`, dichiarato `extern "C" NTSYSAPI` perche' esportato con linkage C da `ntoskrnl.lib`), chiude il socket se allocato, libera MDL/buffer/struct.

**Thread di trasmissione (`DanteWorkerThread`)** (solo render): loop fino a `Stopping`; attende `WakeEvent` con timeout 4 ms; se `Started` e nel ring ci sono almeno `FramesPerPacket` frame: copia `FramesPerPacket` frame nel payload dopo l'header RTP, aggiorna l'header (V=2, marker=true solo sul primo pacchetto, PT, sequence number big-endian, timestamp RTP incrementato del numero di frame, SSRC), avanza il tail del ring con `RingLock` e invia con `WskSendTo(Socket, &WSK_BUF{PacketMdl, Offset=0, Length}, 0, &RemoteAddress, 0, NULL, 0, irp)`. La trasmissione e' fire-and-forget sul socket datagram; un invio fallito viene loggato (`DPF(D_VERBOSE)`).

**Callback di ricezione (`DanteReceiveEvent`)** (solo capture): acquisisce la rundown protection (`ExAcquireRundownProtection`), scorre la lista di `WSK_DATAGRAM_INDICATION`; per ognuna copia il datagramma in `RxScratch` (`MmGetSystemAddressForMdlSafe` + `RtlCopyMemory`, max 2048 byte) e, se `Started`: verifica `(byte0 & 0xC0) == 0x80` (RTP v2) e `(byte1 & 0x7F) == PayloadType`, salta i CSRC (`byte0 & 0x0F` * 4 byte) e l'header di estensione se presente (flag `0x10`, lunghezza in word di 32 bit), gestisce il padding (flag `0x20`, ultimo byte = conteggio byte da sottrarre), calcola i frame interi nel payload residuo e li accoda in `RxRing` (scarta il pacchetto se non c'e' spazio). Infine `ExReleaseRundownProtection`.

**API verso lo stream**:
- `DanteTransportStart`: sotto `RingLock`, se non gia' `Started` azzera gli indici TX/RX, per il render azzera sequence/timestamp e imposta il marker sul primo pacchetto, poi `Started=1` e sveglia il worker.
- `DanteTransportStop`: sotto `RingLock` `Started=0` e indici a zero.
- `DanteTransportWriteRender(Transport, Src, Frames)`: codifica i frame PCM del buffer MDL in wire L16/L24 big-endian nel `TxRing` (scarta quelli che non trovano posto) e sveglia il worker se c'e' almeno un pacchetto pronto.
- `DanteTransportFillCapture(Transport, Dst, Frames)`: decodifica fino ai frame disponibili in `RxRing` nel formato del dispositivo (contenitore 16/24/32 bit, segno esteso, padding 24-in-32) e riempie d'zeri il resto.
- `DanteTransportDestroy`: `Started=0`, `Stopping=1`, sveglia e attende la fine del thread, `ObDereferenceObject`, `ZwClose`, `ExWaitForRundownProtectionRelease` (in attesa di eventuale callback RX in corso), chiude il socket (`DanteCloseSocket` con IRP; se `IoAllocateIrp` fallisce lo segnala e non chiude il socket), libera MDL, buffer e struct.

**Codec**: `DanteEncodeFrame`/`DanteDecodeFrame` leggono/scrivono campioni PCM con segno (little-endian lato dispositivo, big-endian lato wire) e convertono tra contenitore (16/24/32 bit) e wire (16 -> L16, 24 -> L24; 32-bit sul wire L16 usa i 16 bit piu' significativi). Byte-compatibile con `dante_vsc::aes67` di `src/core/audio_core.*` (header 12 byte, PT 96, payload max 1200 byte, marker sul primo pacchetto).

**Sincronizzazione**: `RingLock` e' uno spinlock `KSPIN_LOCK`; il worker invia senza tenere lo spinlock; il buffer MDL WDM viene letto/scritto nel contesto delle chiamate del port stream. Non esistono altri lock tra host WDM e trasporto: il clock di posizione WaveRT resta quello SysVAD basato su QPC (nessun aggancio a RTP/PTP).

## 5. INF (`src/wdm/dante_vsc_wdm.inf`)

INF di pacchetto driver per dispositivo root-enumerated, da installare con `devcon`/`pnputil` (non plug-and-play hardware):

- `[Version]`: `Signature="$Windows NT$"`, `Class=MEDIA`, `ClassGUID={4d36e96c-e325-11ce-bfc1-08002be10318}`, `DriverVer=01/01/2026,1.0.0.0` (riscritto da `stampinf`), `CatalogFile=dante_vsc_wdm.cat`, `PnpLockDown=1`.
- `[SourceDisksNames] 222 = "Dante VSC WDM Driver Disk",,222`; `[SourceDisksFiles] dante_vsc_wdm.sys=222`; `[DestinationDirs] DanteVSC_SA.CopyList=13` (driver store).
- Modello: `%DanteVSC_SA.DeviceDesc% = DanteVSC_SA, ROOT\DanteVirtualSoundcard` per la decorazione `NT$ARCH$.10.0...22000`.
- `[DanteVSC_SA.NT]`: `Include=ks.inf,wdmaudio.inf`, `Needs=KS.Registration,WDMAUDIO.Registration`, copia il `.sys`, applica `DanteVSC_SA.AddReg`.
- `[DanteVSC_SA.NT.Interfaces]`: `AddInterface` per `KSCATEGORY_AUDIO`, `KSCATEGORY_RENDER`, `KSCATEGORY_REALTIME` (nome `%KSNAME_WaveSpeaker%`) per il wave render; `KSCATEGORY_AUDIO` + `KSCATEGORY_TOPOLOGY` per `TopologySpeaker`; `KSCATEGORY_AUDIO` + `KSCATEGORY_CAPTURE` + `KSCATEGORY_REALTIME` per `WaveMic`; `KSCATEGORY_AUDIO` + `KSCATEGORY_TOPOLOGY` per `TopologyMic`.
- `[DanteVSC_SA.NT.Services]`: `AddService=DanteVSC,0x2` con `ServiceType=1`, `StartType=3`, `ErrorControl=1`, `ServiceBinary=%13%\dante_vsc_wdm.sys`.
- `[DanteVSC_SA.HW.AddReg]`: `HKR,,DeviceType,0x10001,0x0000001D`, `HKR,,Security,,"D:P(A;;GA;;;SY)(A;;GRGWGX;;;BA)(A;;GRGWGX;;;WD)(A;;GRGWGX;;;RC)"`.
- `[DanteVSC_SA.NT.Wdf]`: `KmdfService=DanteVSC,DanteVSC_WdfSect`; `[DanteVSC_WdfSect] KmdfLibraryVersion=$KMDFVERSION$`.
- `[DanteVSC_SA.AddReg]`: chiave `wdmaud` (`AssociatedFilters="wdmaud,swmidi,redbook"`, `Driver="dante_vsc_wdm.sys"`, `Drivers\SubClasses="wave,midi,mixer"`, driver `wdmaud.drv` per wave/midi/mixer con descrizione); sezioni interfacce con `CLSID={17CCA71B-ECD7-11D0-B908-00A0C9223196}` (proxy KS), `FriendlyName`, e per la topologia l'associazione `EP\0` con `KSNODETYPE_ANY` e `Supports_EventDriven_Mode=1`.
- Stringhe: `ProviderName`/`MfgName` = `Ride-dante-c`; `DeviceDesc` e `DanteVSC_SA.DeviceDesc` = `Dante Virtual Soundcard (WDM)`; nomi interfaccia `Dante Virtual Soundcard (Render)` / `(Capture)` e `Dante Virtual Soundcard Topology (Render)` / `(Capture)`; GUID `KSCATEGORY_AUDIO`, `KSCATEGORY_RENDER`, `KSCATEGORY_CAPTURE`, `KSCATEGORY_REALTIME`, `KSCATEGORY_TOPOLOGY`; chiavi `PKEY_AudioEndpoint_Association` e `PKEY_AudioEndpoint_Supports_EventDriven_Mode`.

`stampinf` sostituisce `$ARCH$` con `amd64`, `$KMDFVERSION$` con la versione richiesta (es. 1.15), aggiorna data/versione. La generazione del catalogo e' fatta da `Inf2Cat /driver:<dir> /os:10_X64` e produce un `.cat` **non firmato**.

---

## 6. Verifiche realmente eseguite

| Verifica | Comando / strumento | Esito |
| --- | --- | --- |
| Build completa + test | `powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build.ps1 -WdkDir <wdk> -RunTests` | riuscita, 0 errori |
| Test unitari core | `build\obj\test_core.exe` | `audio_core: all tests passed` |
| Test host ASIO (carica la DLL via `LoadLibrary`+`DllGetClassObject`) | `build\obj\test_asio_host.exe build\obj\dante_vsc_asio.dll` | `asio_host: all tests passed (40 callbacks in first session)` |
| Intestazione PE driver | `dumpbin /headers build\wdm\dante_vsc_wdm.sys` | PE x64, machine 8664, subsystem Native, entry `GsDriverEntry`; sezioni `.text .rdata .pdata .data .reloc INIT PAGE` |
| Compilazione/link driver | `cl /kernel` + `rc` + `link /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry` | `dante_vsc_wdm.sys` 83.456 byte, nessun warning MSVC/linker |
| Import del driver | `dumpbin /imports build\wdm\dante_vsc_wdm.sys` | `portcls.sys`, `NETIO.SYS` (WskRegister, WskDeregister, WskCaptureProviderNPI, WskReleaseProviderNPI), `ntoskrnl.exe` (tra cui `NtWaitForSingleObject`, `PsCreateSystemThread`, `ObReferenceObjectByHandle`, `ExWaitForRundownProtectionRelease`, `IoAllocateIrp`, ...), `HAL.DLL`, `WDFLDR.SYS`; nessun import da DLL user-mode |
| Stampa INF | `stampinf -f build\wdm\dante_vsc_wdm.inf -a amd64 -d <today> -v 1.0.0.0 -k 1.15` | eseguita (senza `-a amd64` la decorazione risulta errata) |
| Validazione INF | `infverif /w build\wdm\dante_vsc_wdm.inf` | exit 0, nessuna segnalazione |
| Firmabilita' catalogo | `Inf2Cat /driver:build\wdm /os:10_X64` | `Signability test complete. Errors: None Warnings: None`; genera `dante_vsc_wdm.cat` non firmato |

### Verifiche **non** eseguite

- Firma del pacchetto (nessun certificato disponibile) e caricamento su Windows: `bcdedit /set testsigning on`, `devcon install`, `regsvr2`/`regsvr32`, enumerazione degli endpoint in Windows Audio, riproduzione/cattura reale, stress test.
- **Trasporto WDM a runtime**: nessun pacchetto RTP e' stato realmente inviato o ricevuto dal kernel; registrazione WSK, creazione socket, thread TX, callback RX, gestione power/rimozione, IRQL e concorrenza sono verificati solo per compilazione e revisione del codice. Da provare su macchina di test con firma di test e un peer RTP (es. `ffmpeg`/`gst-launch` o il core del modulo).
- Test con una DAW reale collegata via ASIO; il test host esistente simula l'host e verifica il contratto della DLL con il backend loopback.
- Prove su hardware di rete per il backend AES67 (i test del core coprono encode/decode RTP; il percorso socket UDP non e' coperto da test automatici).
- Prove con un dispositivo o software Dante reale per il backend `dante` (nessun test automatico dei thread/socket; il codec media, controllo flusso e keepalive e' coperto da `test_core`; `test_asio_host` esercita la DLL solo con il backend `loopback`).
- Negoziazione flussi sul control plane Dante (UDP 4455), discovery mDNS/CMC e sincronizzazione PTP: non implementate nel backend, solo codec per richiesta/stop/update e parsing delle risposte di allocazione.

---

## 7. Limiti noti e punti da verificare a runtime

Da considerare con onesta' prima di usare il modulo in produzione; i primi sono comportamenti deliberati, gli ultimi sono punti di codice che una revisione o un test reale deve confermare.

1. **Trasporto WDM essenziale e non provato a runtime.** Solo RTP/UDP unicast con PCM L16 o L24, configurato staticamente da registro all'avvio del driver. Niente multicast, SAP/SDP/mDNS, PTP, RTCP ne' protocollo nativo Dante; il payload type non viene negoziato; sequence/timestamp/SSRC sono generati localmente. Il binding della capture su `RxPort` (stessa porta per ogni stream) fa fallire un secondo stream di capture simultaneo. Il render in eccesso rispetto al ring TX viene scartato e la capture senza pacchetti restituisce silenzio. Tutto il percorso WSK e' da validare su macchina reale.
2. **ASIO e WDM non sono collegati tra loro.** Sono due binari separati; condividono solo il formato wire (header RTP, PT 96, L16/L24, payload max 1200 byte) e le convenzioni di porta. Nessun bridge in-process tra di essi.
3. **Il clock WDM e' virtuale.** `GetPosition` deriva gli offset dal QPC e dal tempo trascorso (eredita il modello SysVAD); non c'e' aggancio a PTP ne' al timestamp RTP in ricezione.
4. **Nessuna gestione di underrun/overrun lato WDM oltre ai ring**: il jitter buffer RX e' un ring fisso di 16384 frame senza riordino ne' compensazione di drift.
5. **Power management**: il percorso e' quello SysVAD (PoFx, `PowerChangeState`); la sospensione/ripresa con stream attivi e il trasporto non sono stati provati a runtime. `PowerChangeState` non ferma/riprende esplicitamente il trasporto.
6. **Sessione di test mancante sul campo**: registrazione WSK, `WskSocket`/`WskBind` sincroni con IRP allocati a mano, `WskSendTo` dal thread di sistema, callback `WSK_EVENT_RECEIVE_FROM` a IRQL DISPATCH_LEVEL con spinlock, `ExWaitForRundownProtectionRelease` e `NtWaitForSingleObject` in `Destroy` sono ragionevoli ma non osservati in esecuzione; eventuali bug di IRQL, deadlock o use-after-free emergeranno solo con un test reale (verificatore standard, Driver Verifier, stress).
7. **INF ed enumerazione**: l'INF e' derivato da SysVAD e adattato al nodo root `ROOT\DanteVirtualSoundcard`; `AddInterface`, binding degli endpoint, nome del servizio e installazione con `pnputil`/`devcon` non sono mai stati eseguiti su Windows.
8. **Residui SysVAD nel sorgente**: restano simboli e nomi del campione (cartella `TabletAudioSample`, `ContosoKeywordDetector.h`, rami Bluetooth/USB non compilati, registro `GetRegistrySettings` che legge `DisableBthScoBypass`/`DisableUsbSideband`). `GetRegistrySettings` apre la chiave `Parameters` del servizio e, se non e' leggibile, `DriverEntry` fallisce con `Registry Configuration error`. L'INF ora dichiara `Parameters = DanteVSC_SA.NT.Parameters` con i valori di default del trasporto, cosi' la chiave `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters` viene creata all'installazione; il comportamento di questa sezione INF non e' stato provato su Windows.
9. **Formati**: le tabelle SysVAD rimaste espongono solo PCM 16-bit (render stereo 24-96 kHz, capture mono 8-48 kHz). Il trasporto accetta container 16/24/32 bit ma non e' raggiungibile dall'host WDM con formati diversi da quelli in tabella. La conversione 32-bit container <-> L16/L24 e' implementata ma non coperta da test.
10. **Backend AES67**: solo unicast IPv4 (niente multicast/`IP_ADD_MEMBERSHIP`), niente DNS, niente SAP/SDP/PTP/RTCP/FEC, niente riordino pacchetti, payload solo L16/L24, pacchetti con extension/padding scartati, coda RX fissa di 96000 frame; se il mittente usa canali/payload diversi da quelli configurati la decodifica risulta errata.
10b. **Backend `dante`**: solo media unicast verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) e ricezione unicast su `DANTE_ASIO_RX_PORT`; niente discovery mDNS/CMC, niente allocazione/stop flussi sul control plane UDP 4455 (il codec c'e' ma non e' collegato), niente PTP (clock `steady_clock` di sistema), niente multicast ne' DNS; fino a 8 canali per flusso, payload S16/S24/S32 big-endian, FPP 2..256 con payload <= 1400 byte; il TX accetta il peer solo se i keepalive arrivano esattamente da `tx_host:tx_port` e tace se non arrivano keepalive; il RX ricorda solo l'ultimo mittente di media valido; niente riordino pacchetti ne' compensazione jitter oltre al ring da 96000 frame; non qualificato con Dante Controller o hardware reale.
11. **Latenza ASIO**: la dichiarazione `getLatencies` riporta `bufferFrames`; l'output reale parte all'emissione della callback successiva (un blocco in piu'), e ci sono jitter del timer software e la coda del backend.
12. **Timer software**: `timeBeginPeriod(1)` + sleep/`SwitchToThread`/`YieldProcessor`; non e' un clock sample-accurate come un driver hardware.
13. **Formati ASIO**: solo varianti LSB (`ASIOSTInt16LSB`, `Int24LSB`, `Int32LSB`, `Float32LSB`), selezione a runtime con `DANTE_ASIO_FORMAT`; il driver non converte tra formati diversi da quello configurato.

---

## 8. Troubleshooting

- **L'host ASIO non vede il driver**: verificare di aver eseguito `regsvr32` o `install-asio.ps1` come amministratore e che esistano `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` (valori `CLSID` e `Description`) e `HKEY_CLASSES_ROOT\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}\InprocServer32`. La DLL non e' firmata con Authenticode, ma COM in-process non richiede firma.
- **`start()` fallisce con `ASE_HWMalfunction`**: chiamare `getErrorMessage`; di solito e' un `DANTE_ASIO_*` non valido (es. porta occupata, `TX_HOST` non IPv4, porta RX gia' in uso, valore fuori range). Con backend `aes67` la porta RX 5004 su `0.0.0.0` puo' essere in conflitto con altri processi; `SO_REUSEADDR` e' impostato ma il bind puo' comunque fallire. Per il backend `dante` controllare `DANTE_ASIO_INPUT_CHANNELS`/`OUTPUT_CHANNELS` (max 8), `DANTE_ASIO_FPP` (2..256) e che il payload per pacchetto non superi 1400 byte; la porta RX default e' 4321.
- **Il backend `dante` non trasmette**: il peer deve inviare keepalive (`"KEEPALIVE\0"`, datagramma vuoto o `0x13 0x37`) da `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT`; senza keepalive il TX trasmette solo nei primi 5 secondi. Il backend non negozia flussi con un dispositivo Dante: va usato verso un peer che parla lo stesso formato media/keepalive.
- **Silenzio in cattura, `isActive` falso**: `getChannelInfo` riporta `isActive=ASIOTrue` solo per canali inclusi in `createBuffers` e solo dopo `createBuffers`. Il test host deve chiamare `init` -> `setSampleRate`/`createBuffers` -> `start`.
- **`ASE_InvalidMode` in `setSampleRate`**: la frequenza non si cambia con buffer preparati; chiamare `disposeBuffers` o impostarla prima di `createBuffers`.
- **`ASE_InvalidMode` in `stop()`/`disposeBuffers()`**: `stop()` senza buffer preparati e' considerato errore; `disposeBuffers()` senza buffer pure.
- **Nessun audio udibile in loopback**: il loopback richiede che l'host legga i canali di input; l'output scritto nella callback N compare in input con un blocco di latenza (piu' un blocco di trasporto).
- **Il driver WDM non compare in Windows**: non e' firmato; su x64 Windows rifiuta il caricamento. Serve firma attestation/WHQL o firma di test + `testsigning on`.
- **Silenzio sugli endpoint WDM**: controllare che `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters` esista con i valori desiderati (`TransportEnabled=1`, `TxAddress`, `TxPort`, `RxPort`, `PayloadType`, `PayloadEncoding`, `Ssrc`); il log `DPF` (build Debug, DebugView) riporta `DanteTransport: config ...`, `WSK provider captured` o l'errore `WskRegister`/`WskBind`/`WskSocket`. Il peer deve inviare/ricevere lo stesso PT e lo stesso encoding L16/L24 su quell'indirizzo e porta, perche' non c'e' negoziazione.
- **Verifica firma**: `Get-AuthenticodeSignature build\wdm\dante_vsc_wdm.sys` e `...\dante_vsc_wdm.cat`.
- **Rimozione**: `scripts\uninstall.ps1` (amministratore; per ASIO esegue `regsvr32.exe /s /u /n <dll>`). La DLL non esporta `DllInstall`: `regsvr32 /n /i` ripiega su `DllRegisterServer`, come usato da `scripts\install-asio.ps1`.
