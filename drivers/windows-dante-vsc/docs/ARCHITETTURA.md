# Architettura del modulo esterno Dante Virtual Soundcard

Questo documento descrive **come sono fatti davvero** i sorgenti di `drivers/windows-dante-vsc/`. Ogni affermazione e' stata riletta sul codice; dove il comportamento non e' stato provato a runtime viene detto esplicitamente.

Il modulo contiene due binari indipendenti che condividono lo stesso sorgente `src/core/audio_core.*` (il core e' compilato solo nella DLL ASIO; il driver kernel non lo collega ancora):

| Binario | Modalita' | File sorgente | Stato |
| --- | --- | --- | --- |
| `dante_vsc_asio.dll` | user mode (COM in-process) | `src/asio/dante_asio.cpp`, `src/asio/asio_backend.cpp`, `src/core/audio_core.cpp` | compila, testato con host ASIO simulato |
| `dante_vsc_wdm.sys` | kernel mode (PortCls/KMDF) | `src/wdm/dante_vsc_wdm.cpp` | compila, INF e catalogo validati; mai caricato a runtime |

```text
drivers/windows-dante-vsc/
  include/asio_abi.h              ABI ASIO 2.3 clean-room (IASIO, struct, costanti, static_assert sui layout)
  src/core/audio_core.h/.cpp      codec PCM, FloatRing SPSC, helper RTP/AES67, codec nativo Dante (media, controllo flusso, keepalive)
  src/asio/asio_backend.h/.cpp    backend "loopback", "aes67" e "dante" + lettura variabili d'ambiente
  src/asio/dante_asio.cpp         IASIO + IClassFactory + registrazione COM/registro ASIO
  src/asio/dante_vsc_asio.def     export DLL
  src/wdm/dante_vsc_wdm.cpp       adattatore, miniport WaveRT, miniport Topologia, plumbing PnP
  src/wdm/dante_vsc_wdm.inf       INF per ROOT\DanteVirtualSoundcard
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

## 4. Driver WDM/PortCls WaveRT (`src/wdm/dante_vsc_wdm.cpp`)

Sorgente unico (~1650 righe), stile miniport PortCls con entry point WDF. Nessuna dipendenza dal core audio: il driver **non collega** il buffer a nessun trasporto, il contenuto resta silenzio.

### Sezioni e allocatori

- `DANTE_TAG 'CSVD'`, `DANTE_MAX_DEVS 4`.
- `operator new`/`delete` (scalari, array, sized) sovraccaricati per usare `ExAllocatePool2(POOL_FLAG_NON_PAGED, ...)` / `ExFreePoolWithTag` con tag `DANTE_TAG`.
- `#pragma code_seg("PAGE")` per la maggior parte del codice; `#pragma code_seg()` per `ResetPosition`, `UpdatePosition`, `GetPosition`, `SetState` (devono essere non paginati perche' chiamate a IRQL >= APC sotto spinlock); `#pragma code_seg("INIT")` per `DriverEntry`.

### Entry point e PnP

- `DriverEntry(DriverObject, RegistryPath)`:
  1. `WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK)`; `config.DriverInitFlags |= WdfDriverInitNoDispatchOverride`; `config.DriverPoolTag = DANTE_TAG`;
  2. `WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE)` (fallimento -> errore);
  3. `PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice)` (fallimento -> `WdfDriverMiniportUnload(WdfGetDriver())` ed errore);
  4. salva `g_PcUnloadRoutine = DriverObject->DriverUnload`, poi `DriverObject->DriverUnload = DriverUnload`;
  5. installa `DriverObject->MajorFunction[IRP_MJ_PNP] = PnpHandler`; `STATUS_SUCCESS`.
- `AddDevice`: `PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, StartDevice, DANTE_MAX_DEVS, 0)`.
- `PnpHandler`: per `IRP_MN_REMOVE_DEVICE`, `IRP_MN_SURPRISE_REMOVAL`, `IRP_MN_STOP_DEVICE`, se l'estensione dispositivo ha `Adapter != NULL` chiama `Cleanup()` e `Release()`, azzera il puntatore; poi **sempre** `PcDispatchIrp(DeviceObject, Irp)`.
- `DriverUnload`: chiama `g_PcUnloadRoutine(DriverObject)` se non nullo; se `WdfGetDriver() != NULL` chiama `WdfDriverMiniportUnload`.
- `DANTE_DEVICE_EXTENSION`: `ULONG_PTR Reserved1[2]; PDEVICE_OBJECT PhysicalDeviceObject; PVOID Reserved2; PVOID Reserved3; CAdapter *Adapter; PVOID Reserved4; PVOID Reserved5;` (i campi riservati iniziali sono quelli attesi da PortCls).
- `StartDevice(DeviceObject, Irp, ResourceList)`: `NewAdapter(...)` (allocazione non paginata) -> `QueryInterface(IID_IAdapterPowerManagement)` -> `adapter->Init(DeviceObject)` (salva `m_DeviceObject`, `m_PowerState = PowerDeviceD0`) -> `PcRegisterAdapterPowerManagement(PUNKNOWN(adapter), DeviceObject)` -> `adapter->InstallAllEndpoints(Irp)` (render: `TopologySpeaker` poi `WaveSpeaker`; capture: `TopologyMic` poi `WaveMic`); in caso di successo salva `extension->Adapter = adapter`.

### `CAdapter`

Implementa `IAdapterPowerManagement` + `CUnknown`; `QueryInterface` supporta `IID_IUnknown` e `IID_IAdapterPowerManagement`.

- `PowerChangeState(NewState)`: `PAGED_CODE()`, salva solo `m_PowerState = NewState.DeviceState`. Nessuna gestione di D1/D2/D3 (niente sospensione/ripresa di stream o endpoint).
- `QueryPowerChangeState` -> `STATUS_SUCCESS`; `QueryDeviceCapabilities` -> `STATUS_SUCCESS`.
- `Cleanup()`: corpo **vuoto** (solo `PAGED_CODE()`). La deregistrazione dei sottodispositivi alla rimozione e' delegata a PortCls; `UnregisterSubdevice` viene usato solo per il rollback in `InstallEndpoint`.
- `NewAdapter`/distruttore: `CUnknown` con riferimento iniziale 1.

### Registrazione dei sottodispositivi

`InstallSubdevice(Irp, Name, PortClassId, CreateMiniport, DeviceContext, Capture, OutPortUnknown)`:

1. `PcGetPhysicalDeviceObject(m_DeviceObject, &pdo)`;
2. `RtlInitUnicodeString(&reference, Name)` e `IoRegisterDeviceInterface(pdo, &KSCATEGORY_AUDIO, &reference, &symbolicLink)`: registra un'interfaccia di dispositivo con stringa di riferimento uguale al nome del sottodispositivo (`WaveSpeaker`, `TopologySpeaker`, ...); il `symbolicLink` viene liberato subito con `RtlFreeUnicodeString`;
3. `PcNewPort(&port, PortClassId)` (`CLSID_PortWaveRT` per i wave, `CLSID_PortTopology` per le topologie);
4. `CreateMiniport(...)` alloca il miniport non paginato con tag `DANTE_TAG`;
5. `port->Init(m_DeviceObject, Irp, miniport, PUNKNOWN(this), NULL)`;
6. `PcRegisterSubdevice(m_DeviceObject, Name, port)`;
7. se richiesto `port->QueryInterface(IID_IUnknown, OutPortUnknown)`; poi rilascia port e miniport.

`InstallEndpoint(Irp, TopologyName, WaveName, Capture)`: installa topologia e wave, poi `ConnectTopologies`; in caso di errore fa rollback con `UnregisterSubdevice` (`IID_IUnregisterSubdevice::UnregisterSubdevice(m_DeviceObject, Unknown)`) sui sottodispositivi gia' creati.

Connessioni fisiche (`PcRegisterPhysicalConnection`):

- render: `g_RenderConnections = { {TopologyPin=0, WavePin=1, WAVE_TO_TOPOLOGY} }` -> `PcRegisterPhysicalConnection(DeviceObject, Wave, 1, Topology, 0)`;
- capture: `g_CaptureConnections = { {TopologyPin=1, WavePin=0, TOPOLOGY_TO_WAVE} }` -> `PcRegisterPhysicalConnection(DeviceObject, Topology, 1, Wave, 0)`;
- `DisconnectTopologies` usa `IID_IUnregisterPhysicalConnection::UnregisterPhysicalConnection` (chiamata solo nel rollback di `ConnectTopologies`).

### Descrittori KS statici

- `g_PcmDataRange`: `KSDATARANGE_AUDIO`, maggior formato AUDIO, sottotipo PCM, specificatore WAVEFORMATEX, `MaximumChannels=2`, `MinimumBitsPerSample=16`, `MaximumBitsPerSample=32`, frequenze 44100..192000.
- `g_FloatDataRange`: AUDIO / IEEE_FLOAT / WAVEFORMATEX, 2 canali, 32 bit, 44100..192000.
- `g_AnalogBridgeRange`: AUDIO / ANALOG / NONE (usata dai pin "bridge").
- `g_SupportedRates = { 44100, 48000, 88200, 96000, 176400, 192000 }`.

Pin (tutti i pin hanno `KSCATEGORY_AUDIO` come categoria; le strutture non hanno nodi ne' tabelle di automazione):

| Filtro | Pin | Dataflow / comunicazione | DataRange |
| --- | --- | --- | --- |
| Wave render (`g_WaveRenderDescriptor`) | 0 (host) | `KSPIN_DATAFLOW_IN`, `KSPIN_COMMUNICATION_SINK`, istanze 1/1 | `g_StreamDataRanges` (PCM + float) |
| Wave render | 1 (bridge) | `KSPIN_DATAFLOW_OUT`, `KSPIN_COMMUNICATION_NONE`, istanze 0/0 | `g_BridgeDataRanges` |
| Wave capture (`g_WaveCaptureDescriptor`) | 0 (bridge) | `KSPIN_DATAFLOW_IN`, `NONE`, 0/0 | bridge |
| Wave capture | 1 (host) | `KSPIN_DATAFLOW_OUT`, `SINK`, 1/1 | stream |
| Topologia speaker (`g_TopologySpeakerDescriptor`) | 0 | `KSPIN_DATAFLOW_IN`, `NONE`, 0/0 | bridge |
| Topologia speaker | 1 | `KSPIN_DATAFLOW_OUT`, `NONE`, 0/0, categoria `KSNODETYPE_SPEAKER` | bridge |
| Topologia mic (`g_TopologyMicDescriptor`) | 0 | `KSPIN_DATAFLOW_IN`, `NONE`, 0/0, categoria `KSNODETYPE_MICROPHONE_ARRAY` | bridge |
| Topologia mic | 1 | `KSPIN_DATAFLOW_OUT`, `NONE`, 0/0 | bridge |

Entrambi i descrittori wave usano la stessa `g_WaveConnections = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } }`.

### `CMiniportWaveRT`

`QueryInterface`: `IUnknown`, `IMiniport`, `IMiniportWaveRT`.

- Costruttore: copia `g_WaveRenderDescriptor` o `g_WaveCaptureDescriptor` in `m_FilterDescriptor` a seconda di `Capture`. `GetDescription` restituisce `&m_FilterDescriptor`. `Init` ignora i parametri e ritorna `STATUS_SUCCESS`.
- `GetDeviceDescription`: azzera la struct e imposta `Master=TRUE`, `ScatterGather=TRUE`, `Dma32BitAddresses=TRUE`, `InterfaceType=PCIBus`, `MaximumLength=0xFFFFFFFF`. Sono valori dichiarativi: il dispositivo e' root-enumerated e non esiste hardware DMA dietro.
- `NewStream(OutStream, OuterUnknown, Pin, Capture, DataFormat)`:
  - `*OutStream = NULL`; se `Capture != m_Capture` -> `STATUS_INVALID_PARAMETER`;
  - il pin deve essere quello host: 0 per il render, 1 per il capture (`Pin != hostPin` -> `STATUS_INVALID_PARAMETER`);
  - `DanteValidateFormat(DataFormat)` (sotto);
  - alloca `CStream` non paginato, `stream->AddRef()`, `stream->Init(this, OuterUnknown, Pin, Capture, DataFormat)` (che fa `m_Miniport->AddRef()`), se OK imposta `*OutStream` e fa un altro `AddRef`, poi `Release()`. Vedi *Limiti* per il conteggio dei riferimenti.
- `DataRangeIntersection(PinId, DataRange, MatchingDataRange, OutputBufferLength, ResultantFormat, ResultantFormatLength)` (nota: `PinId` e `MatchingDataRange` sono **ignorati**; si usa `DataRange`, cioe' il range del client):
  - se `DataRange` e' nullo o lo specificatore non e' `WAVEFORMATEX` -> `STATUS_NOT_IMPLEMENTED`;
  - `requiredSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE)`; con `OutputBufferLength == 0` scrive `*ResultantFormatLength = requiredSize` e ritorna `STATUS_BUFFER_OVERFLOW`; se il buffer e' piu' piccolo -> `STATUS_BUFFER_TOO_SMALL`;
  - default: 2 canali, 16 bit, 48000 Hz, PCM;
  - se `client->FormatSize >= sizeof(KSDATARANGE_AUDIO)` (range audio completo):
    - PCM: se `MaximumBitsPerSample < 16` -> `STATUS_NO_MATCH`; sceglie **32** se il range copre 32, altrimenti **24** se copre 24, altrimenti **16**;
    - IEEE_FLOAT: richiede che il range copra 32 bit (altrimenti `STATUS_NO_MATCH`), sceglie 32;
    - altro sottotipo -> `STATUS_NO_MATCH`;
    - `MaximumChannels == 0` -> `STATUS_NO_MATCH`; canali = 2 se `MaximumChannels >= 2` altrimenti 1;
    - frequenza: scorre `g_SupportedRates` **partendo dalla piu' alta** (192000 -> 44100) e sceglie la prima compresa tra `MinimumSampleFrequency` e `MaximumSampleFrequency`; se nessuna -> `STATUS_NO_MATCH`;
  - se invece il range e' piu' corto di `KSDATARANGE_AUDIO`: PCM -> 16 bit; IEEE_FLOAT -> 32 bit; altro -> `STATUS_NO_MATCH`; restano i default (2 canali, 48000 Hz);
  - costruisce in `ResultantFormat`: `KSDATAFORMAT_WAVEFORMATEXTENSIBLE` con `FormatSize`, `MajorFormat=AUDIO`, `SubFormat`, `Specifier=WAVEFORMATEX`, `wFormatTag=WAVE_FORMAT_EXTENSIBLE`, `nChannels`, `nSamplesPerSec`, `wBitsPerSample=bits`, `nBlockAlign = channels * (bits/8)`, `nAvgBytesPerSec = rate * blockAlign`, `cbSize = sizeof(WAVEFORMATEXTENSIBLE)-sizeof(WAVEFORMATEX)`, `wValidBitsPerSample = bits`, `dwChannelMask = KSAUDIO_SPEAKER_STEREO` (2 canali) o `SPEAKER_FRONT_CENTER` (1 canale), `SubFormat`. `*ResultantFormatLength = requiredSize`, `STATUS_SUCCESS`.
  - Per il PCM 24 bit il risultato e' un contenitore da 24 bit (3 byte/campione), non 24-in-32.
- `DanteValidateFormat(DataFormat)`:
  - non nullo; `FormatSize >= sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE)`; `MajorFormat == AUDIO`; `Specifier == WAVEFORMATEX`;
  - `wFormatTag == WAVE_FORMAT_EXTENSIBLE`; `cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)`; `SubFormat` PCM o IEEE_FLOAT;
  - `nChannels` in 1..2; `nSamplesPerSec` in `g_SupportedRates`;
  - float: `wBitsPerSample == 32` e `wValidBitsPerSample` in `{0, 32}`; PCM: `wBitsPerSample` in `{16, 24, 32}` e `wValidBitsPerSample <= wBitsPerSample`;
  - `nBlockAlign == nChannels * (wBitsPerSample / 8)` e `nAvgBytesPerSec == nSamplesPerSec * nBlockAlign`;
  - ogni fallimento -> `STATUS_INVALID_PARAMETER`.

### `CMiniportTopology`

`QueryInterface`: `IUnknown`, `IMiniport`, `IMiniportTopology`. `GetDescription` restituisce il descrittore statico (speaker o mic). `Init` ignora i parametri. `DataRangeIntersection` -> `STATUS_NOT_IMPLEMENTED`.

### `CStream` (`IMiniportWaveRTStream`)

Membri: `m_PortStream`, `m_Miniport` (con `AddRef` in `Init`), `m_Pin`, `m_Capture`, `m_State = KSSTATE_STOP`, `m_BufferMdl`, `m_Buffer`, `m_BufferSize`, `m_BytesPerSecond = wf->Format.nAvgBytesPerSec`, `m_PerfFrequency`, `m_TimeStamp`, `m_TimeCarry`, `m_ByteCarry`, `m_PlayOffset`, `m_WriteOffset`, `m_PositionLock` (`KeInitializeSpinLock`). `QueryInterface`: `IUnknown`, `IMiniportWaveRTStream`.

- `SetFormat` -> `STATUS_NOT_SUPPORTED` (il formato si fissa alla creazione dello stream).
- `GetHWLatency`: azzera `ChipsetDelay`, `CodecDelay`, `FifoSize`.
- `GetPositionRegister` / `GetClockRegister` -> `STATUS_NOT_IMPLEMENTED` (nessun registro hardware).
- `AllocateAudioBuffer(RequestedSize, AudioBufferMdl, ActualSize, OffsetFromFirstPage, CacheType)`:
  - rifiuta con `STATUS_UNSUCCESSFUL` se `RequestedSize == 0`, non e' multiplo di `sizeof(LARGE_INTEGER)` o se un buffer e' gia' allocato;
  - `m_PortStream->AllocatePagesForMdl(highAddress = MAXLONGLONG, RequestedSize)` (NULL -> `STATUS_UNSUCCESSFUL`);
  - `m_PortStream->MapAllocatedPages(mdl, MmCached)` (NULL -> `FreePagesFromMdl` e `STATUS_INSUFFICIENT_RESOURCES`);
  - `RtlZeroMemory(buffer, RequestedSize)`; sotto spinlock salva mdl/buffer/dimensione e azzera timestamp, carry e offset;
  - restituisce `*AudioBufferMdl = mdl`, `*ActualSize = RequestedSize`, `*OffsetFromFirstPage = 0`, `*CacheType = MmCached`, `STATUS_SUCCESS`.
  - Il buffer non viene mai scritto ne' letto dal driver: resta silenzio.
- `FreeAudioBuffer(AudioBufferMdl, BufferSize)`: `UnmapAllocatedPages(m_Buffer, mdl)` + `FreePagesFromMdl(mdl)` se non nulli; sotto spinlock azzera mdl/buffer/dimensione/carry/offset. Non controlla che `AudioBufferMdl` coincida con `m_BufferMdl`.
- `ResetPosition`: azzera timestamp, carry e offset.
- `UpdatePosition(Qpc)` (non paginata): `now = KSCONVERT_PERFORMANCE_TIME(m_PerfFrequency.QuadPart, Qpc)` in unita' da 100 ns; `elapsed = (now - m_TimeStamp) + m_TimeCarry` (clamp a 0); `ms = elapsed / 10000`; `m_TimeCarry = elapsed % 10000`; `m_TimeStamp = now`; se `m_BufferSize == 0` o `m_BytesPerSecond == 0` esce; `scaled = m_BytesPerSecond * ms + m_ByteCarry`; `advance = scaled / 1000` byte; `m_ByteCarry = scaled % 1000`; `next = (m_WriteOffset + advance) % m_BufferSize`; `m_WriteOffset = m_PlayOffset = next`.
- `GetPosition(KSAUDIO_POSITION*)`: sotto spinlock, se `m_State == KSSTATE_RUN` e il buffer esiste chiama `UpdatePosition(KeQueryPerformanceCounter(NULL))`; copia `m_PlayOffset` e `m_WriteOffset` (byte) e ritorna `STATUS_SUCCESS`. **Entrambi** gli offset sono mantenuti uguali e avanzano della stessa quantita' calcolata dal tempo trascorso: non c'e' un vero cursore di lettura/scrittura separato ne' gestione di underrun/overrun.
- `SetState(State)`: `STOP` -> sotto spinlock `ResetPosition`; `ACQUIRE` -> nulla; `PAUSE` -> se lo stato precedente era `RUN` e il buffer esiste, aggiorna la posizione fino a ora; `RUN` -> legge `KeQueryPerformanceCounter(&m_PerfFrequency)`, azzera i carry e imposta `m_TimeStamp = KSCONVERT_PERFORMANCE_TIME(freq, qpc)`; altro -> `STATUS_INVALID_PARAMETER`. Infine `m_State = State`, `STATUS_SUCCESS`. Non invia notifiche di evento al client ne' implementa proprieta' KS di notifica (non ci sono callback `KSPROPERTY`).

---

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
| Import del driver | `dumpbin /imports build\wdm\dante_vsc_wdm.sys` | solo `portcls.sys` (PcAddAdapterDevice, PcInitializeAdapterDriver, PcNewPort, PcRegisterSubdevice, PcRegisterPhysicalConnection, PcRegisterAdapterPowerManagement, PcDispatchIrp, PcGetPhysicalDeviceObject), `ntoskrnl.exe` (ExAllocatePool2, ExFreePool, ExFreePoolWithTag, KeInitializeSpinLock, KeAcquireSpinLockRaiseToDpc, KeReleaseSpinLock, IoRegisterDeviceInterface, RtlInitUnicodeString, RtlFreeUnicodeString), `HAL.DLL` (KeQueryPerformanceCounter) |
| Stampa INF | `stampinf -f build\wdm\dante_vsc_wdm.inf -a amd64 -d <today> -v 1.0.0.0 -k 1.15` | eseguita (senza `-a amd64` la decorazione risulta errata) |
| Validazione INF | `infverif /w build\wdm\dante_vsc_wdm.inf` | exit 0, nessuna segnalazione |
| Firmabilita' catalogo | `Inf2Cat /driver:build\wdm /os:10_X64` | `Signability test complete. Errors: None Warnings: None`; genera `dante_vsc_wdm.cat` non firmato |

### Verifiche **non** eseguite

- Firma del pacchetto (nessun certificato disponibile) e caricamento su Windows: `bcdedit /set testsigning on`, `devcon install`, `regsvr2`/`regsvr32`, enumerazione degli endpoint in Windows Audio, riproduzione/cattura reale, stress test.
- Test con una DAW reale collegata via ASIO; il test host esistente simula l'host e verifica il contratto della DLL con il backend loopback.
- Prove su hardware di rete per il backend AES67 (i test del core coprono encode/decode RTP; il percorso socket UDP non e' coperto da test automatici).
- Prove con un dispositivo o software Dante reale per il backend `dante` (nessun test automatico dei thread/socket; il codec media, controllo flusso e keepalive e' coperto da `test_core`; `test_asio_host` esercita la DLL solo con il backend `loopback`).
- Negoziazione flussi sul control plane Dante (UDP 4455), discovery mDNS/CMC e sincronizzazione PTP: non implementate nel backend, solo codec per richiesta/stop/update e parsing delle risposte di allocazione.

---

## 7. Limiti noti e punti da verificare a runtime

Da considerare con onesta' prima di usare il modulo in produzione; i primi sono comportamenti deliberati, gli ultimi sono punti di codice che una revisione o un test reale deve confermare.

1. **Il driver WDM non trasporta audio.** `CStream` alloca un buffer MDL azzerato e non lo legge ne' lo scrive; non esiste comunicazione tra `dante_vsc_wdm.sys` e il backend AES67/RTP (che vive solo nella DLL ASIO in user mode). L'endpoint WDM attuale e' quindi un'impalcatura silenziosa.
2. **ASIO e WDM non sono collegati tra loro.** Sono due binari separati; condividono solo il linguaggio dei formati (PCM 16/24/32, float32, stessi tassi 44.1..192 kHz).
3. **Il clock WDM e' virtuale.** `GetPosition` deriva gli offset dal QPC e dal tempo trascorso; non c'e' aggancio a PTP ne' sincronizzazione con il clock del backend ASIO. `PlayOffset` e `WriteOffset` sono sempre uguali.
4. **Nessuna gestione di underrun/overrun lato WDM**: lo stato dell'audio (silenzi ripetuti o sovrascritture) non e' modellato perche' il buffer non viene toccato.
5. **Nessuna gestione di alimentazione**: `PowerChangeState` salva solo lo stato; non ferma/riprende stream. `Cleanup()` e' vuota e si affida a PortCls per la deregistrazione.
6. **`IoRegisterDeviceInterface` in `InstallSubdevice`**: viene registrata un'interfaccia `KSCATEGORY_AUDIO` con stringa di riferimento uguale al nome (`WaveSpeaker`, ecc.) in aggiunta a quanto fa `PcRegisterSubdevice`; il percorso `symbolicLink` viene liberato subito. Da verificare su PnP reale che non generi interfacce duplicate o inattese.
7. **`GetDeviceDescription`** dichiara `Master/ScatterGather/Dma32BitAddresses/PCIBus` pur essendo un dispositivo virtuale senza DMA.
8. **`NewStream`**: la sequenza `AddRef` iniziale (oggetto `CUnknown` creato con ref=1) + `*OutStream->AddRef()` + `Release()` lascia il conteggio a 2; se PortCls rilascia una sola volta lo stream non viene distrutto (possibile perdita di memoria, non verificata).
9. **`DataRangeIntersection`** ignora `PinId` e `MatchingDataRange`; per range audio completi propone la frequenza piu' alta del range (non necessariamente quella preferita dall'host); per PCM 24 bit produce un contenitore da 3 byte/campione; `DanteValidateFormat` accetta contenitori da 32 bit con `wValidBitsPerSample` minore o uguale (incluso 24-in-32), ma `DataRangeIntersection` non lo propone mai.
10. **INF**: `AddInterface` usa le categorie `KSCATEGORY_AUDIO` insieme alle sottocategorie; il binding degli endpoint e' dichiarato ma mai osservato a runtime.
11. **`PAGED_CODE()` in `PowerChangeState`**: da confermare che PortCls la invochi sempre a IRQL PASSIVE_LEVEL come previsto.
12. **Backend AES67**: solo unicast IPv4 (niente multicast/`IP_ADD_MEMBERSHIP`), niente DNS, niente SAP/SDP/PTP/RTCP/FEC, niente riordino pacchetti, payload solo L16/L24, pacchetti con extension/padding scartati, coda RX fissa di 96000 frame; se il mittente usa canali/payload diversi da quelli configurati la decodifica risulta errata.
12b. **Backend `dante`**: solo media unicast verso `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) e ricezione unicast su `DANTE_ASIO_RX_PORT`; niente discovery mDNS/CMC, niente allocazione/stop flussi sul control plane UDP 4455 (il codec c'e' ma non e' collegato), niente PTP (clock `steady_clock` di sistema), niente multicast ne' DNS; fino a 8 canali per flusso, payload S16/S24/S32 big-endian, FPP 2..256 con payload <= 1400 byte; il TX accetta il peer solo se i keepalive arrivano esattamente da `tx_host:tx_port` e tace se non arrivano keepalive; il RX ricorda solo l'ultimo mittente di media valido; niente riordino pacchetti ne' compensazione jitter oltre al ring da 96000 frame; non qualificato con Dante Controller o hardware reale.
13. **Latenza ASIO**: la dichiarazione `getLatencies` riporta `bufferFrames`; l'output reale parte all'emissione della callback successiva (un blocco in piu'), e ci sono jitter del timer software e la coda del backend.
14. **Timer software**: `timeBeginPeriod(1)` + sleep/`SwitchToThread`/`YieldProcessor`; non e' un clock sample-accurate come un driver hardware.
15. **Formati ASIO**: solo varianti LSB (`ASIOSTInt16LSB`, `Int24LSB`, `Int32LSB`, `Float32LSB`), selezione a runtime con `DANTE_ASIO_FORMAT`; il driver non converte tra formati diversi da quello configurato.

---

## 8. Troubleshooting

- **L'host ASIO non vede il driver**: verificare di aver eseguito `regsvr32` o `install-asio.ps1` come amministratore e che esistano `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` (valori `CLSID` e `Description`) e `HKEY_CLASSES_ROOT\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}\InprocServer32`. La DLL non e' firmata con Authenticode, ma COM in-process non richiede firma.
- **`start()` fallisce con `ASE_HWMalfunction`**: chiamare `getErrorMessage`; di solito e' un `DANTE_ASIO_*` non valido (es. porta occupata, `TX_HOST` non IPv4, porta RX gia' in uso, valore fuori range). Con backend `aes67` la porta RX 5004 su `0.0.0.0` puo' essere in conflitto con altri processi; `SO_REUSEADDR` e' impostato ma il bind puo' comunque fallire. Per il backend `dante` controllare `DANTE_ASIO_INPUT_CHANNELS`/`OUTPUT_CHANNELS` (max 8), `DANTE_ASIO_FPP` (2..256) e che il payload per pacchetto non superi 1400 byte; la porta RX default e' 4321.
- **Il backend `dante` non trasmette**: il peer deve inviare keepalive (`"KEEPALIVE\0"`, datagramma vuoto o `0x13 0x37`) da `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT`; senza keepalive il TX trasmette solo nei primi 5 secondi. Il backend non negozia flussi con un dispositivo Dante: va usato verso un peer che parla lo stesso formato media/keepalive.
- **Silenzio in cattura, `isActive` falso**: `getChannelInfo` riporta `isActive=ASIOTrue` solo per canali inclusi in `createBuffers` e solo dopo `createBuffers`. Il test host deve chiamare `init` -> `setSampleRate`/`createBuffers` -> `start`.
- **`ASE_InvalidMode` in `setSampleRate`**: la frequenza non si cambia con buffer preparati; chiamare `disposeBuffers` o impostarla prima di `createBuffers`.
- **`ASE_InvalidMode` in `stop()`/`disposeBuffers()`**: `stop()` senza buffer preparati e' considerato errore; `disposeBuffers()` senza buffer pure.
- **Nessun audio udibile in loopback**: il loopback richiede che l'host legga i canali di input; l'output scritto nella callback N compare in input con un blocco di latenza (piu' un blocco di trasporto).
- **Il driver WDM non compare in Windows**: non e' firmato; su x64 Windows rifiuta il caricamento. Serve firma attestation/WHQL o firma di test + `testsigning on`. Anche caricato, il dispositivo e' silenzio.
- **Verifica firma**: `Get-AuthenticodeSignature build\wdm\dante_vsc_wdm.sys` e `...\dante_vsc_wdm.cat`.
- **Rimozione**: `scripts\uninstall.ps1` (amministratore; per ASIO esegue `regsvr32.exe /s /u /n <dll>`). La DLL non esporta `DllInstall`: `regsvr32 /n /i` ripiega su `DllRegisterServer`, come usato da `scripts\install-asio.ps1`.
