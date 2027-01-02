# Architecture of the Dante Virtual Soundcard External Module

This document describes **how the sources in `drivers/windows-dante-vsc/` are actually built**. Every claim has been re-verified against the code; wherever behavior has not been tested at runtime, it is stated explicitly.

The module contains two independent binaries: the ASIO DLL uses `src/core/audio_core.*` (user mode), while the kernel driver is derived from Microsoft SysVAD with its own RTP/UDP transport (`src/wdm/dante_transport.*`) replicating the same wire format. Default transport configuration is also declared in the INF (`[DanteVSC_SA.NT.Parameters]` section). The two binaries share no compiled code and do not exchange data directly:

| Binary | Mode | Source Files | Status |
| --- | --- | --- | --- |
| `dante_vsc_asio.dll` | user mode (in-process COM) | `src/asio/dante_asio.cpp`, `src/asio/asio_backend.cpp`, `src/core/audio_core.cpp` | builds, tested with simulated ASIO host |
| `dante_vsc_wdm.sys` | kernel mode (PortCls/KMDF, kernel-mode C++, WSK) | `src/wdm/*.cpp` (SysVAD, MS-PL) + `src/wdm/dante_transport.cpp` (new) | compiles/links with zero warnings, `infverif` OK, `Inf2Cat` 0 errors/0 warnings; never loaded or tested at runtime |

```text
drivers/windows-dante-vsc/
  include/asio_abi.h              clean-room ASIO 2.3 ABI (IASIO, structs, constants, layout static_asserts)
  src/core/audio_core.h/.cpp      PCM codec, SPSC FloatRing, RTP/AES67 helpers, native Dante codec (media, flow control, keepalive)
  src/asio/asio_backend.h/.cpp    "loopback", "aes67", and "dante" backends + environment variable reading
  src/asio/dante_asio.cpp         IASIO + IClassFactory + COM/ASIO registry registration
  src/asio/dante_vsc_asio.def     DLL exports
  src/wdm/adapter.cpp             derived from SysVAD: DriverEntry, PnP, subdevices, power
  src/wdm/dante_transport.h/.cpp  NEW: kernel-mode RTP/UDP transport via WSK
  src/wdm/EndpointsCommon/        derived from SysVAD: WaveRT miniport, stream, audio engine node, format tables
  src/wdm/TabletAudioSample/      derived from SysVAD: mic topology miniport, capture tables, .rc
  src/wdm/basetopo.*, common.*, sysvad.h, hw.*, kshelper.*, ...  derived from SysVAD (see THIRD_PARTY_NOTICES.md)
  src/wdm/dante_vsc_wdm.inf       INF derived from SysVAD for ROOT\DanteVirtualSoundcard
  src/wdm/LICENSE-MS-PL.txt       MS-PL license (SysVAD)
  src/wdm/THIRD_PARTY_NOTICES.md   provenance and changes relative to SysVAD
  tests/test_core.cpp             core unit tests
  tests/test_asio_host.cpp        simulated ASIO host loading the real DLL
  scripts/*.ps1                   build, install-asio, install-driver, uninstall
```

---

## 1. ASIO ABI (`include/asio_abi.h`)

Header rewritten from scratch, without the ASIO SDK. Namespace `dante_asio_abi`. Contains:

- `IASIO : IUnknown` with the 21 methods declared via the `DANTE_ASIO_METHODS` X-macro (vtable order: `init`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`, `stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`, `getSampleRate`, `setSampleRate`, `getClockSources`, `setClockSource`, `getSamplePosition`, `getChannelInfo`, `createBuffers`, `disposeBuffers`, `controlPanel`, `future`, `outputReady`).
- Packed structs: `ASIOBufferInfo` (24 B), `ASIOChannelInfo` (52 B), `ASIOClockSource` (48 B), `ASIODriverInfo` (172 B), `ASIOTime` (148 B), `ASIOCallbacks` (4 pointers), `ASIOSamples`, `ASIOTimeStamp`, `ASIOTimeCode`, `AsioTimeInfo`, `ASIOInputMonitor`, `ASIOChannelControls`, `ASIOTransportParameters`, `ASIOInternalBufferInfo`, `ASIOIoFormat`. The most critical layouts are locked with `static_assert`.
- Sample types: `ASIOSTInt16LSB=16`, `ASIOSTInt24LSB=17`, `ASIOSTInt32LSB=18`, `ASIOSTFloat32LSB=19` (plus MSB variants defined but unused).
- Errors: `ASE_OK=0`, `ASE_SUCCESS=0x3f4847a0`, `ASE_NotPresent=-1000`, `ASE_HWMalfunction=-999`, `ASE_InvalidParameter=-998`, `ASE_InvalidMode=-997`, `ASE_SPNotAdvancing=-996`, `ASE_NoClock=-995`, `ASE_NoMemory=-994`.
- `AsioMessageSelectors` (1..16) and `AsioFutureSelectors`.

**There is no public ASIO IID in this project.** The DLL uses its own CLSID:

```text
CLSID_DanteAsioDriver = {23463FA0-3DFF-423D-AE86-6F2EE4661A75}
```

### COM Object, Factory, and Exports

- `DanteAsioDriver` implements `IASIO` (and thus `IUnknown`). `QueryInterface` accepts `IID_IUnknown` **or the same CLSID** and returns the `IASIO` pointer; any other IID returns `E_NOINTERFACE`.
- `DanteAsioFactory` implements `IClassFactory`: `QueryInterface` accepts `IID_IUnknown` and `IID_IClassFactory`; `CreateInstance` rejects aggregation (`CLASS_E_NOAGGREGATION`), accepts `IID_IUnknown` or the CLSID, constructs the driver with `new (std::nothrow)` (`E_OUTOFMEMORY` on failure), and calls `QueryInterface`. `LockServer` increments/decrements the global counter `g_live_objects`.
- `g_live_objects` also counts: driver constructor/destructor and factory constructor/destructor. `DllCanUnloadNow` returns `S_OK` only when it is 0, otherwise `S_FALSE`.
- Exports (`dante_vsc_asio.def`): `DllMain`, `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`, `DllUnregisterServer`.
- `DllMain` only calls `DisableThreadLibraryCalls` on `DLL_PROCESS_ATTACH`.
- `DllGetClassObject`: null `ppv` -> `E_POINTER`; mismatched CLSID -> `CLASS_E_CLASSNOTAVAILABLE`; `riid` other than `IID_IUnknown`/`IID_IClassFactory` -> `E_NOINTERFACE`; allocates the factory, calls `QueryInterface`, and releases it.

### Registration

`write_registration(true)` (used by `DllRegisterServer`, requires administrator privileges for the HKLM key):

1. `HKEY_CLASSES_ROOT\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}`
   - default value: `Dante Virtual Soundcard ASIO (external module)`
   - subkey `InprocServer32`: default = full module path (`GetModuleFileNameW`), `ThreadingModel = Apartment`
2. `HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO`
   - `CLSID = {23463FA0-3DFF-423D-AE86-6F2EE4661A75}`
   - `Description = Dante Virtual Soundcard ASIO (external module)`

`HKEY_CLASSES_ROOT\CLSID` is a view of `HKLM\SOFTWARE\Classes\CLSID`. Unregistration calls `RegDeleteTreeW` on both keys and tolerates `ERROR_FILE_NOT_FOUND`. Note: many ASIO hosts read `HKLM\SOFTWARE\ASIO\<name>` directly to enumerate drivers; the registered CLSID is a private CLSID of this module, not the IID of any Steinberg interface.

### Identity Declared to the Host

| Method | Returned Value |
| --- | --- |
| `getDriverName` | `"Dante Virtual Soundcard ASIO"` (truncated to 31 chars + NUL) |
| `getDriverVersion` | `0x00010000` (1.0) |
| `getErrorMessage` | last internal error message, copied to at most 124 chars + NUL |

(The internal constant `kAsioVersion = 2` exists but is not exposed via `init`/`getDriverInfo`; `init` does not populate an `ASIODriverInfo` struct.)

### Behavior of `IASIO` Methods

| Method | Actual Behavior |
| --- | --- |
| `init(sysHandle)` | `ASIOFalse` if `sysHandle == nullptr` or buffers are already created (`prepared_`) or streaming is active. Otherwise saves the reference and returns `ASIOTrue`; a second `init` while idle is allowed and returns `ASIOTrue`. `fini()` is not a distinct method: `IUnknown::Release`/destructor stops the thread, stops the backend, and frees buffers. |
| `getChannels` | writes configured counts (default 16 input / 16 output); `ASE_InvalidParameter` if either pointer is null. |
| `getLatencies` | if buffers are created: `bufferFrames` for both input and output; otherwise 0 and 0. |
| `getBufferSize` | `min=32`, `max=2048`, `preferred=512`, `granularity=-1` (powers of two only). |
| `canSampleRate(rate)` | `ASE_OK` if `rate` is exactly 44100, 48000, 88200, 96000, 176400, or 192000; otherwise `ASE_NoClock`. |
| `getSampleRate` | returns the current rate; `ASE_InvalidParameter` if the pointer is null. |
| `setSampleRate(rate)` | if buffers are created (`prepared_`): `ASE_InvalidMode` ("cannot change sample rate while buffers are prepared"). Unsupported rate: `ASE_NoClock` ("unsupported sample rate"). Otherwise updates and returns `ASE_OK`. |
| `getClockSources` | single source, index 0, name `"Dante internal (host timer)"`: this is the system timer, **not** a disciplined PTP clock; `associatedChannel=-1`, `associatedGroup=-1`, `isCurrentSource=ASIOTrue`. When `clocks==nullptr`, writes only the count (1). If `*numSources < 1`: `ASE_InvalidParameter`. |
| `setClockSource(ref)` | `ASE_OK` only for `ref == 0`; any other value returns `ASE_InvalidParameter`. |
| `getSamplePosition` | reads atomics `position_` (emitted samples) and `timestamp_ns_` (QPC in nanoseconds); both split into `lo`/`hi`. |
| `getChannelInfo` | checks `channel` in `[0, input_channels)` or `[0, output_channels)`; `isActive` is `ASIOTrue` only if buffers are created, the channel was included in `createBuffers`, **and** the direction has at least one active channel; `channelGroup=0`; `type` depends on `DANTE_ASIO_FORMAT`; names `"Dante In 01".."Dante In 64"` / `"Dante Out 01".."Dante Out 64"`. |
| `createBuffers` | see below. |
| `disposeBuffers` | stops and joins the thread, stops the backend; if no buffers existed: `ASE_InvalidMode`; otherwise clears masks, frees slots (`_aligned_free`), and returns `ASE_OK`. |
| `controlPanel` | `ASE_NotPresent` (there is no control panel). |
| `outputReady` | `ASE_NotPresent` (no host processing-complete notification). |
| `future` | see table below. |

#### `future(selector, opt)`

| Selector | Result |
| --- | --- |
| `kAsioCanTimeInfo` | writes `1.0` (if `opt` is non-null), `ASE_SUCCESS` |
| `kAsioCanTimeCode`, `kAsioCanTransport`, `kAsioCanInputMonitor`, `kAsioCanInputGain`, `kAsioCanInputMeter`, `kAsioCanOutputGain`, `kAsioCanOutputMeter`, `kAsioCanReportOverload` | writes `0.0` (if `opt` is non-null), `ASE_SUCCESS` |
| `kAsioCanDoIoFormat` | null `opt` -> `ASE_InvalidParameter`; `FormatType == kASIOPCMFormat` -> `ASE_OK`, otherwise `ASE_InvalidParameter` |
| `kAsioGetIoFormat` | zeroes struct and sets `FormatType = kASIOPCMFormat`, `ASE_OK` |
| `kAsioSetIoFormat` | with buffers created: `ASE_InvalidMode`; accepts only `kASIOPCMFormat`, otherwise `ASE_InvalidParameter` |
| `kAsioGetInternalBufferSamples` | writes `inputSamples = outputSamples = bufferFrames`, `ASE_OK` |
| any other | `ASE_InvalidParameter` |

#### `createBuffers(infos, numChannels, bufferSize, callbacks)`

1. Rejects with `ASE_InvalidMode` if buffers are already created or streaming is active; with `ASE_InvalidParameter` if `infos`, `callbacks`, or `numChannels` are invalid; with `ASE_InvalidMode` ("buffer size must be a power of two between 32 and 2048") if `bufferSize` is not a power of two between 32 and 2048.
2. For each entry: `isInput` selects direction; `channelNum` must lie within that direction's range, otherwise `ASE_InvalidParameter`; duplicate channels in the same direction -> `ASE_InvalidParameter`.
3. Each channel gets an `_aligned_malloc(block*2 + 64, 64)` block where `block = bufferSize * bytes_per_sample(format)`; the host's A/B double buffers are the two contiguous halves (`mem` and `mem + block`), zeroed. On failure, already-allocated slots are freed and `ASE_NoMemory` is returned.
4. Populates `infos[i].buffers[0..1]`, records `enabled_in_`/`enabled_out_` masks, sets `active_in_`/`active_out_`, copies `ASIOCallbacks`, sets `prepared_ = true`, and resets position/timestamp. Returns `ASE_OK`.

### Streaming Loop (`stream_loop`)

- `start()` requires `prepared_` (`ASE_InvalidMode` "start() without createBuffers()" if missing; "driver already started" if already active). Builds `BackendConfig` from current channels/rate/buffer, calls `backend_config_from_env` (error -> `ASE_HWMalfunction` with message), instantiates the backend (`loopback`, `dante`, or `aes67`; default `loopback`), starts it (`false` -> `ASE_HWMalfunction` with backend error), allocates `decoded_`/`interleaved_`, and spawns `std::thread` running `stream_loop`. Returns `ASE_OK`.
- `stop()` stops and joins the thread and stops the backend; if buffers were not created, returns `ASE_InvalidMode` ("stop() without buffers"), otherwise `ASE_OK`.
- The thread calls `timeBeginPeriod(1)` and uses **absolute deadlines**: `next_deadline = start_ns + (samples_emitted * 1e9) / round(sample_rate)`; waits with `sleep_for` (adjusting remainder), then `SwitchToThread`, and finally `YieldProcessor` until the deadline.
- The **first** callback fires immediately at `start_ns` (no startup pre-buffer).
- On each subsequent iteration:
  1. `gather_outputs(index ^ 1)`: decodes the buffer the host filled during the **previous** callback (`DANTE_ASIO_FORMAT`, LSB, interleaved per channel) and builds the interleaved block of `out_channels` channels (unmanaged channels stay zero);
  2. if `out_channels > 0`, calls `backend_->write_output(interleaved, buffer_frames)`.
  3. `scatter_inputs(index)`: zeroes the host input buffers for slot `index`, calls `backend_->read_input`, and re-encodes received samples into the host format; missing frames stay zero.
  4. Prepares `ASIOTime` (`timeInfo.speed=1.0`, `systemTime` = QPC ns, `samplePosition` = emitted samples, `sampleRate`, flags `kSystemTimeValid|kSamplePositionValid|kSampleRateValid|kSpeedValid`; `timeCode.flags=0`), updates `timestamp_ns_` and `position_`.
  5. If `callbacks_.asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr)` is non-zero **and** `bufferSwitchTimeInfo` is set, calls `bufferSwitchTimeInfo(&time_info_, index, ASIOFalse)`; otherwise calls `bufferSwitch(index, ASIOFalse)`.
  6. Increments `samples_emitted` by `bufferFrames`, updates `position_`, toggles `index` (0/1), and recomputes the absolute deadline.
- The callback is invoked **without holding any mutex**. `gather_outputs`/`scatter_inputs` operate on the slot opposite the one just handed to the host (classic A/B double buffering).
- Practical consequences: output is transmitted **one callback after** the host wrote it (one block of inherent latency); the clock is a software timer (not hardware/PTP); every block is still emitted even when late (no drift compensation beyond recomputing against the absolute deadline).

### Sample Format (`DANTE_ASIO_FORMAT`)

Read **once** in the driver constructor: `int16` -> `ASIOSTInt16LSB`, `int24` -> `ASIOSTInt24LSB`, `int32` (default, also for unknown values) -> `ASIOSTInt32LSB`, `float32` -> `ASIOSTFloat32LSB`.

---

## 2. Audio Core (`src/core/audio_core.h/.cpp`)

Namespace `dante_vsc`.

- Constants: `kMaxChannels = 64`, `kMinBufferFrames = 32`, `kMaxBufferFrames = 2048`.
- `PcmFormat { Int16, Int24, Int32, Float32 }`; `bytes_per_sample` = 2/3/4/4; `container_bits` = 16/24/32/32 (`container_bits` is not actually used by the WDM driver, which performs its own checks).
- `is_valid_buffer_size(frames)`: power of two in `[32, 2048]`.
- `is_valid_sample_rate(rate)`: 44100, 48000, 88200, 96000, 176400, 192000.
- `decode_sample`: Int16 -> `v / 32768.0f`; Int24 (3 signed little-endian bytes) -> `v / 8388608.0f`; Int32 -> `v / 2147483648.0f`; Float32 read as-is. `encode_sample`: rounds away from zero and saturates (Int16 `[-32768, 32767]` scaled by 32768; Int24 `[-8388608, 8388607]` scaled by 8388608; Int32 scaled by 2147483648 clamped to 32 bits; Float32 direct copy). `decode_interleaved`/`encode_interleaved` iterate over `frames * channels` samples.
- `FloatRing(channels, capacity_frames)`: **lock-free SPSC** ring indexed in frames; atomic `head_`/`tail_` (`acquire`/`release`); storage of `channels * capacity` floats; `write` writes up to free space, `read` reads up to available; `available()` = `head - tail`; `reset()` zeroes indices (lockless, used only before streaming).

### AES67/RTP Helpers (`dante_vsc::aes67`)

- Constants: RTP port 5004, payload type 96, 12-byte header, max 1200-byte payload; encodings `L16` (2 bytes/sample) and `L24` (3 bytes/sample), both big-endian.
- `RtpHeader { version=2, marker, payload_type=96, sequence, timestamp, ssrc }`.
- `encode_rtp_packet(hdr, enc, interleaved, channels, frames, out, capacity)`: writes header and payload (L16 clamps to `[-1.0, 0.99996948]` and rounds `v * 32767`; L24 uses `encode_payload` with the same 24-bit codec); returns bytes written or 0 if input is invalid, payload > 1200, or capacity is insufficient.
- `parse_rtp_header(data, size, hdr)`: requires version 2 and at least 12 bytes; computes CSRC count (`data[0] & 0x0f`) and returns `12 + 4*csrc` (or 0 if invalid).
- `decode_rtp_payload(payload, payload_bytes, enc, channels, interleaved, max_frames)`: converts to normalized floats; returns decoded frames (capped at `max_frames`).
- `StreamState { sequence=0, timestamp=0, ssrc=1, payload_type=96 }` and `packetize(state, enc, interleaved, channels, frames, out, out_capacity)`: sets `marker` only when `sequence == 0`, computes `max_frames = 1200 / (channels * sample_bytes)`, encodes **one** packet of `min(frames, max_frames)` frames, increments `sequence` and `timestamp += n`. Returns `{total_bytes, frames_consumed, sequence}`; `total_bytes == 0` if there is no room or parameters are invalid.
- The `aes67` backend does **not** use SAP/SDP, PTP, FEC, or RTCP: it is uncompressed UDP RTP compatible with `packages/virtual-soundcard`. The native Dante protocol (media + flow control + keepalive) is implemented separately in the `dante_vsc::dante` namespace below.

### Native Dante Codec (`dante_vsc::dante`)

Clean-room implementation derived from observing the wire format of reference projects (netaudio, Unlicense; Inferno, GPL-3.0-or-later OR AGPL-3.0-or-later), without copying code. Everything resides in `audio_core.h/.cpp` with no Winsock dependency (testable in `test_core`).

- **Media**: `MediaEncoding { S16=2, S24=3, S32=4 }`; `MediaHeader { marker=0x02, seconds, subsec }`; packet = 9-byte header (`0x02`, `seconds` u32 BE = `timestamp / sample_rate`, `subsec` u32 BE = `timestamp % sample_rate`) + frame-major interleaved big-endian integer PCM payload (16/24/32-bit). `encode_media_packet` validates parameters and payload <= `kMaxPayloadBytes` (1400); `parse_media_packet` requires at least 9 bytes; `decode_media_payload` decodes at most `max_frames` whole frames (`payload_bytes / (channels * sample_bytes)`), ignoring any partial trailing bytes. `float_to_s32`/`write_s16`/`write_s24` scale by +/-2^N: -1.0 -> exact minimum, +1.0 clamps to maximum. `timestamp_to_seconds_subsec` / `timestamp_from_seconds_subsec` convert between sample position and `(seconds, subsec)`.
- **Flow control** (UDP port 4455, revision 0x1102): common 10-byte big-endian header `ControlHeader { revision=0x1102, declared_length, sequence, operation, result }`; `parse_control_header` requires `declared_length == size` and 10..1400 bytes. Operations: `0x0100` flow request (`build_flow_request`), `0x0101` stop (`build_flow_stop`), `0x0102` channel update (`build_flow_update`, Inferno extension). `build_flow_request` mirrors netaudio's layout: hostname offset, sample rate, bits per sample, slot count, endpoint offset, channel IDs (u16 BE), extension block, host/flow names, and endpoint descriptor (8 bytes: family, transport, RX port u16 BE, IP). Validation: non-empty names, at least one non-zero channel ID, 1..0x1000 channels, `bps` 2/3/4, `fpp` 2..256, non-zero port, unicast IP not `0.0.0.0` and not multicast (>=224). `parse_allocation_reply` accepts only `result == 1` (allocated handle) or bit `0x8000` (detailed outcomes); handles non-zero 6-byte `FlowHandle`, per-interface outcome directory, extension with extent in words, and detail array with alignment/overlap/truncation checks. `flow_handle_valid` accepts any handle with at least one non-zero byte. `is_reverse_keepalive` (empty datagram or 10-byte `"KEEPALIVE\0"`), `is_compact_keepalive` (`0x13 0x37`), `is_peer_keepalive` (both).
- The codec is covered by `test_core` (`test_dante_media_codec`, `test_dante_flow_control`, `test_dante_keepalive_framing`). The control client (socket to port 4455, flow allocation/stop) is **not** yet wired to the backend: for now, the `dante` backend uses only the media codec and keepalives.

---

## 3. Transport Backends (`src/asio/asio_backend.h/.cpp`)

`AudioBackend` interface: `start(const BackendConfig&, std::string& error)`, `stop()`, `read_input(float* interleaved, uint32_t frames)` (returns produced frames, caller zeroes the remainder), `write_output(const float* interleaved, uint32_t frames)`, `name()`.

`BackendConfig` (defaults): `input_channels=16`, `output_channels=16`, `sample_rate=48000`, `block_frames=512`, `tx_host="127.0.0.1"`, `tx_port=5004`, `rx_port=5004`, `payload=L24`, `ssrc=1`.

### `loopback` (`create_loopback_backend`)

- `start`: creates a `FloatRing` with `max(input_channels, output_channels)` channels and **48000-frame** capacity; pre-fills it with **one block of zeros** (`block_frames` frames) so capture never reflects the block the host is currently writing; scratch buffer of `channels * 2048` floats.
- `read_input`: reads up to `min(frames, 2048)` frames from the ring and copies the first `input_channels` channels into the caller's interleaved buffer.
- `write_output`: writes the block; if the ring has more channels than `output_channels`, repacks through scratch with zeros in missing channels.
- `stop`: resets the ring pointer. Echo with one block of latency; if the ring is full, output is dropped (non-blocking).

### `aes67` (`create_aes67_backend`)

- `start`: `WSAStartup(2.2)`; UDP TX socket; resolves `tx_host` with `inet_pton(AF_INET, ...)` (error `"invalid DANTE_ASIO_TX_HOST (expected IPv4 address)"`; no DNS); UDP RX socket with `SO_REUSEADDR`, bound to `INADDR_ANY:rx_port` (error `"cannot bind AES67 RX UDP port"`) and `SO_RCVTIMEO = 10 ms`; receive ring `FloatRing(max(input_channels,1), 96000 frames)`; `decode_scratch_` `channels * 2048` floats; `rtp_state_.ssrc = ssrc`; starts `rx_loop` thread. Socket errors: `"cannot create AES67 TX socket"` / `"cannot create AES67 RX socket"`. `stop()` joins the thread (within ~10 ms due to timeout), closes sockets, calls `WSACleanup`, and resets the ring.
- `write_output`: splits frames into packets of `floor(1200 / (output_channels * sample_bytes))` frames (minimum 1), calls `packetize`, and sends each packet via `sendto` to `tx_host:tx_port`; stops if a packet cannot be produced. Sends nothing if `output_channels == 0` (caller skips it) or TX is inactive.
- `rx_loop`: `recvfrom` into a 2048 B buffer; discards packets with invalid headers or payload type other than 96; **also discards packets with padding (`0x20`) or extension (`0x10`) bits**, because it only handles packed payloads; decodes payload with configured encoding and input channels and writes frames to the ring.
- `read_input`: reads up to `min(frames, 2048)` from the ring. If empty or underrunning, missing frames remain zero (caller zeroes). No reordering or jitter compensation (just the 96000-frame queue); lost packets = gaps of zeros.
- Capture uses `DANTE_ASIO_PAYLOAD` and `DANTE_ASIO_INPUT_CHANNELS` for decoding as well: the sender must use matching parameters.

### `dante` (`create_dante_backend`)

Unicast native Dante **media** transport to a configured peer, without discovery (mDNS/CMC), control-plane flow allocation, or PTP clock. Uses the `dante_vsc::dante` codec for media packets and keepalives; `DANTE_ASIO_TX_PORT`/`DANTE_ASIO_RX_PORT` act as media ports (default 4321). The clock is the system timer (`steady_clock`).

- `start`: validates in/out channels <= 8 (`"dante backend supports at most 8 channels per flow"`) and `dante_fpp` in 2..256 (`"invalid DANTE_ASIO_FPP (use 2..256)"`); with active output requires payload `out_ch * bytes * fpp <= 1400` (`"DANTE_ASIO_FPP too large for the enabled output channels and encoding"`). Then `WSAStartup`, non-blocking UDP TX socket bound to `INADDR_ANY:0` (errors `"cannot create Dante TX socket"`, `"cannot bind Dante TX socket"`, `"invalid DANTE_ASIO_TX_HOST (expected IPv4 address)"`), TX ring `FloatRing(out_ch, 96000)`, scratch `fpp*out_ch`, packet buffer `9+1400`; with active input, RX socket with `SO_REUSEADDR`, bound to `INADDR_ANY:rx_port`, `SO_RCVTIMEO = 10 ms` (errors `"cannot create Dante RX socket"`, `"cannot bind Dante RX UDP port"`), RX ring `FloatRing(in_ch, 96000)`, `decode_scratch_` `in_ch*2048`. Spawns `tx_thread_` and/or `rx_thread_`. `stop()` stops and joins threads, closes sockets, calls `WSACleanup`, and resets rings.
- `tx_loop`: drains incoming datagrams on the TX socket; accepts as peer keepalive only those originating from the exact `tx_host:tx_port` with content matching `is_peer_keepalive` (empty, `"KEEPALIVE\0"`, `0x13 0x37`) and updates `last_keepalive_ns_`. The peer is treated as alive for an initial 5 s without keepalive (`kInitialKeepaliveGraceMs`), after which a keepalive is required within 4 s (`kKeepaliveTimeoutMs`); when it comes back alive, the TX ring is reset. Sample position comes from `steady_clock` since start; `next_ts` is aligned to the next multiple of `fpp`; if lag exceeds `kTxLatencyMs` (4 ms) or the peer falls behind past the discontinuity threshold, it realigns. When `now_samples >= next_ts`, the packet timestamp is `next_ts + kClockOffsetNs` (Inferno offset -500000 ns, about -24 samples at 48 kHz, clamped >= 0), reads `fpp` frames from the TX ring (zeros if short), calls `encode_media_packet`, and sends via `sendto` to the peer; `next_ts` advances only after a successful send, otherwise retries after 500 us.
- `rx_loop`: `recvfrom` into a 2048 B buffer with 10 ms timeout; accepts only packets with valid media header, `marker == 0x02`, `subsec < sample_rate`, non-empty payload that is a multiple of `in_ch * sample_bytes`; decodes up to 2048 frames into the RX ring. Remembers the last valid media sender and, for 4 s after the last received media packet, sends `"KEEPALIVE\0"` (10 bytes) every 250 ms (`kReverseKeepaliveHoldMs`, `kKeepaliveIntervalMs`).
- `read_input`/`write_output`: read/write the ring up to `min(frames, 2048)`. No packet reordering or jitter compensation beyond the 96000-frame queue; ASIO `getLatencies` has not been tuned for this backend.

### Environment Configuration (`backend_config_from_env`)

Values are read via `GetEnvironmentVariableA` (max 511 chars), trimming spaces/tabs. Invoked twice: in the driver constructor (only to obtain initial channels and sample rate; errors are ignored here) and in `start()` (where errors become `ASE_HWMalfunction` reported by `getErrorMessage`).

| Variable | Values | Default | Error When Invalid |
| --- | --- | --- | --- |
| `DANTE_ASIO_BACKEND` | `loopback`, `aes67`, or `dante` | `loopback` | `unknown DANTE_ASIO_BACKEND (use loopback, aes67 or dante)` |
| `DANTE_ASIO_INPUT_CHANNELS` | integer 0..64 (`dante` backend: 0..8) | 16 | `invalid value for DANTE_ASIO_INPUT_CHANNELS`; for `dante` above 8: `dante backend supports at most 8 channels per flow` |
| `DANTE_ASIO_OUTPUT_CHANNELS` | integer 0..64 (`dante` backend: 0..8) | 16 | `invalid value for DANTE_ASIO_OUTPUT_CHANNELS`; for `dante` above 8: `dante backend supports at most 8 channels per flow` |
| `DANTE_ASIO_TX_PORT` | integer 1..65535 | 5004 (`dante`: 4321) | `invalid value for DANTE_ASIO_TX_PORT` |
| `DANTE_ASIO_RX_PORT` | integer 1..65535 | 5004 (`dante`: 4321) | `invalid value for DANTE_ASIO_RX_PORT` |
| `DANTE_ASIO_SSRC` | integer 1..0xFFFFFFFF | 1 | `invalid value for DANTE_ASIO_SSRC` |
| `DANTE_ASIO_SAMPLE_RATE` | `atof` + `is_valid_sample_rate` | 48000 | `invalid DANTE_ASIO_SAMPLE_RATE` |
| `DANTE_ASIO_TX_HOST` | string (validated in `start` as IPv4) | `127.0.0.1` | (in `start`: `invalid DANTE_ASIO_TX_HOST (expected IPv4 address)`) |
| `DANTE_ASIO_PAYLOAD` | `dante` backend: `s16`/`S16`, `s24`/`S24`, `s31`/`S31`/`s32`/`S32`; others: `l16`/`L16` or `l24`/`L24` (loopback also accepts `s16`/`s24`/`s32`) | `l24` (`dante`: `s24`) | `invalid DANTE_ASIO_PAYLOAD (use s16, s24 or s32 for the dante backend)` or `invalid DANTE_ASIO_PAYLOAD (use l16 or l24; the dante backend uses s16, s24 or s32)` |
| `DANTE_ASIO_FPP` | `dante` backend only: integer 2..256 | 32 | `invalid DANTE_ASIO_FPP (use 2..256)`; with active output and payload over 1400 bytes: `DANTE_ASIO_FPP too large for the enabled output channels and encoding` |
| `DANTE_ASIO_FORMAT` | `int16`/`int24`/`int32`/`float32` | `int32` | none: unknown values -> `int32` |

For the `dante` backend, default port (4321), payload (S24), and FPP (32) are set before applying environment variables; `DANTE_ASIO_SAMPLE_RATE` remains 48000. If both channel counts are 0: `at least one ASIO channel must be enabled`. Read ordering means the last assigned error wins; errors are still surfaced as a string in `start()`.

Note: channels, sample rate, and format are fixed when the driver object is constructed (when the host loads the DLL); `setSampleRate` can change the rate. `DANTE_ASIO_BACKEND`/`TX_*`/`RX_*`/`PAYLOAD`/`SSRC`/`FPP` are re-read in `start()`.

---

## 4. WDM/PortCls WaveRT Driver (`src/wdm/`, derived from SysVAD + `dante_transport.*`)

Provenance: the driver is a derivative work of **Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`, **MS-PL** license). Only the files needed for one render endpoint and one capture endpoint were imported into `src/wdm/`; the full map of unchanged vs. modified files is in [`../src/wdm/THIRD_PARTY_NOTICES.md`](../src/wdm/THIRD_PARTY_NOTICES.md). The old clean-room driver (`dante_vsc_wdm.cpp`, silent buffer) has been removed.

### What Comes from SysVAD (Unchanged)

- `EndpointsCommon/mintopo.cpp`, `speakertopo.cpp`, `TabletAudioSample/micintopo.cpp`, `basetopo.*`: topology miniports (pins, connections, nodes) and common infrastructure.
- `EndpointsCommon/MiniportAudioEngineNode.cpp`, `MiniportStreamAudioEngineNode.cpp`, `AudioModuleHelper.*`, `AudioModule0/1/2.h`: audio engine control nodes (volume, mute, meter) used by the WaveRT miniport; sideband parts (Bluetooth/APO/USB) stay excluded by `SYSVAD_BTH_BYPASS`/`SYSVAD_USB_SIDEBAND` guards, undefined in the build.
- `common.*`, `hw.*`, `kshelper.*`, `NewDelete.*`, `simple.h`: common adapter (registry, stream state, power) and non-paged pool `new`/`delete` allocators (`ExAllocatePool2`/`ExFreePoolWithTag`).
- `EndpointsCommon/minwavert.cpp`, `minwavertstream.cpp`, `speakertoptable.h`, `speakerwavtable.h`, `TabletAudioSample/micinwavtable.h`, `micintoptable.h`, `minipairs.h`, `UnittestData.h`: WaveRT/stream miniport and format tables.
- `adapter.cpp`, `sysvad.h`: `DriverEntry` (WDF + PortCls), PnP, installation of render (`WaveSpeaker` + `TopologySpeaker`) and capture (`WaveMic` + `TopologyMic`), power management.

### Main Changes Relative to SysVAD

- **Real audio chain instead of tone.** In SysVAD, capture generates a sine tone and render saves to disk; both are removed here. `CMiniportWaveRTStream` owns a `PDANTE_TRANSPORT m_pTransport`:
  - created in `Init()` via `DanteTransportCreate(&m_pTransport, &m_pWfExt->Format, m_bCapture)` once format and DMA buffer are set; destroyed in the destructor;
  - `DanteTransportStart(m_pTransport)` when state enters `KSSTATE_RUN` (and resuming from pause), `DanteTransportStop` on `STOP`/`PAUSE`;
  - in the **capture** path (port stream `WriteBytes`), `DanteTransportFillCapture(m_pTransport, m_pDmaBuffer + bufferOffset, runWrite)` writes frames decoded from the RX ring (or zeros if empty) into the MDL buffer;
  - in the **render** path (`ReadBytes`), `DanteTransportWriteRender(m_pTransport, m_pDmaBuffer + bufferOffset, runWrite)` reads frames from the MDL buffer and queues them into the TX ring.
  If the transport is unavailable (disabled, missing WSK provider, unsupported format), `m_pTransport` stays `NULL` and the stream falls back to silence on capture and discarded audio on render.
- **Tone generator and disk saving removed**: the sections of `minwavertstream.cpp` that filled the buffer with a sine wave or wrote it to file were removed, leaving only the transport calls above. The notification timer and QPC sample position calculation remain (they emulate DMA cadence and advance the stream).
- **Sideband/APO not compiled**: `minipairs.h` is trimmed to just the render/capture pairs; `common.cpp`, `minwavert.cpp`, and `minwavertstream.cpp` retain SysVAD's Bluetooth/USB/APO code, all gated behind `SYSVAD_BTH_BYPASS` / `SYSVAD_USB_SIDEBAND`, which `build.ps1` does not define. `ContosoKeywordDetector.h` and the keyword detector path remain in source but are unreachable from the trimmed endpoint.
- **`adapter.cpp`**: in `DriverEntry`, after `WdfDriverCreate` and `GetRegistrySettings`, calls `DanteTransportGlobalInit()` (non-fatal if it fails); in `DriverUnload` (and `DriverEntry` rollback), calls `DanteTransportGlobalShutdown()`.

### Supported Formats

The remaining SysVAD tables expose:

| Endpoint | Host Formats (`IsFormatSupported`) |
| --- | --- |
| Render (WaveSpeaker, 2 channels) | 16-bit PCM, 2 ch, 24000 / 32000 / 44100 / 48000 / 88200 / 96000 Hz (default audio engine format: 2 ch 44100 Hz 16-bit; mix: 2 ch 48000 Hz 16-bit) |
| Capture (WaveMic, mono) | 16-bit PCM, 1 ch, 8000 / 11025 / 16000 / 22050 / 24000 / 32000 / 44100 / 48000 Hz |

The tables contain 16-bit PCM only. The transport accepts PCM (or `WAVE_FORMAT_EXTENSIBLE` with PCM subtype) with 1-8 channels, 1..384000 Hz, 16/24/32-bit container, and `nBlockAlign <= 512`, but the WDM host currently negotiates only the formats in the tables (16-bit).

### `dante_transport.h/.cpp` — Kernel-Mode RTP/UDP Transport

New, ~1500 lines, kernel-mode C++ without STL. Uses **WSK** (Winsock Kernel) in datagram mode; WSK IRPs are built with `IoAllocateIrp(1, FALSE)` + `IoSetCompletionRoutine` and awaited synchronously with a `KEVENT` (`DanteWaitIrp`). WSK functions are exported by `NETIO.SYS`; `NPI_WSK_INTERFACE_ID` comes from `uuid.lib`.

**Configuration (`DanteLoadConfig`)**: key `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`, read via `IoOpenDriverRegistryKey` + `RtlQueryRegistryValues`; missing or invalid values fall back to defaults.

| Value | Type | Default | Meaning |
| --- | --- | --- | --- |
| `TransportEnabled` | REG_DWORD | 1 | 0 disables the transport |
| `TxAddress` | REG_SZ | `"127.0.0.1"` | render destination IPv4 (unicast) |
| `TxPort` | REG_DWORD | 5004 | render destination UDP port |
| `RxPort` | REG_DWORD | 5004 | capture listening UDP port (`INADDR_ANY`) |
| `PayloadType` | REG_DWORD | 96 | RTP payload type, 0..127 |
| `PayloadEncoding` | REG_SZ | `"L16"` | `"L16"` (2 bytes/sample) or `"L24"` (3 bytes/sample) on the wire |
| `Ssrc` | REG_DWORD | 1 | RTP SSRC of transmitted packets |

**Global lifecycle**: `DanteTransportGlobalInit` loads config, calls `WskRegister` with the NPI client, and calls `WskCaptureProviderNPI` (up to 5 s wait) to acquire `g_DanteProviderNpi` (client + dispatch). `DanteTransportGlobalShutdown` releases the NPI and deregisters. If registration fails, the driver still loads and streams stay silent.

**`DanteTransportCreate(Out, Format, Capture)`**: always returns `STATUS_SUCCESS`; `*Out` is `NULL` if the transport is disabled, provider is missing, or format is rejected; otherwise allocates (`POOL_FLAG_NON_PAGED`) the `DANTE_TRANSPORT` struct (`TxRing`/`RxRing` of 16384 wire frames each, 2048-byte `RxScratch`, `Rundown` initialized via `ExInitializeRundownProtection`, `WakeEvent`, `RingLock` `KSPIN_LOCK`); computes `WireFrameBytes = channels * (2 or 3)`, `FramesPerPacket = 1200 / WireFrameBytes`. Then:

1. `WskSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP, WSK_FLAG_DATAGRAM_SOCKET, ..., &g_DanteDatagramDispatch, ..., irp)`.
2. `WskBind`: capture on `0.0.0.0:RxPort`; render on `0.0.0.0:0` (ephemeral port).
3. Capture: `WskControlSocket(WskSetOption, SO_WSK_EVENT_CALLBACK, SOL_SOCKET, &{NpiId=&NPI_WSK_INTERFACE_ID, EventMask=WSK_EVENT_RECEIVE_FROM})`, then waits passively. Buffers: `RxRing` (16384 wire frames) + `RxScratch` (2048 bytes).
4. Render: allocates `TxRing` + `PacketBuffer` (12 + 1200 bytes) with MDL (`IoAllocateMdl` + `MmBuildMdlForNonPagedPool`); spawns system thread `DanteWorkerThread` with `PsCreateSystemThread` and takes a reference with `ObReferenceObjectByHandle(*PsThreadType)`.
5. On error (failure path): `Stopping=1`, wakes and waits on the thread (`NtWaitForSingleObject`, declared `extern "C" NTSYSAPI` because it is exported with C linkage by `ntoskrnl.lib`), closes the socket if allocated, and frees MDL/buffers/struct.

**Transmit thread (`DanteWorkerThread`)** (render only): loops until `Stopping`; waits on `WakeEvent` with a 4 ms timeout; if `Started` and the ring holds at least `FramesPerPacket` frames: copies `FramesPerPacket` frames into the payload after the RTP header, updates the header (V=2, marker=true on the first packet only, PT, big-endian sequence number, RTP timestamp incremented by frame count, SSRC), advances the ring tail under `RingLock`, and sends via `WskSendTo(Socket, &WSK_BUF{PacketMdl, Offset=0, Length}, 0, &RemoteAddress, 0, NULL, 0, irp)`. Transmission is fire-and-forget on the datagram socket; send failures are logged (`DPF(D_VERBOSE)`).

**Receive callback (`DanteReceiveEvent`)** (capture only): acquires rundown protection (`ExAcquireRundownProtection`), walks the `WSK_DATAGRAM_INDICATION` list; for each, copies the datagram into `RxScratch` (`MmGetSystemAddressForMdlSafe` + `RtlCopyMemory`, max 2048 bytes) and, if `Started`: checks `(byte0 & 0xC0) == 0x80` (RTP v2) and `(byte1 & 0x7F) == PayloadType`, skips CSRCs (`byte0 & 0x0F` * 4 bytes) and the extension header if present (flag `0x10`, length in 32-bit words), handles padding (flag `0x20`, last byte = bytes to subtract), computes whole frames in the remaining payload, and queues them into `RxRing` (drops packet if full). Finally calls `ExReleaseRundownProtection`.

**Stream API**:
- `DanteTransportStart`: under `RingLock`, if not already `Started`, zeroes TX/RX indices, resets render sequence/timestamp and arms marker on first packet, then sets `Started=1` and wakes the worker.
- `DanteTransportStop`: under `RingLock`, sets `Started=0` and zeroes indices.
- `DanteTransportWriteRender(Transport, Src, Frames)`: encodes PCM frames from the MDL buffer as big-endian wire L16/L24 into `TxRing` (drops overflow) and wakes the worker when at least one packet is ready.
- `DanteTransportFillCapture(Transport, Dst, Frames)`: decodes up to the available frames in `RxRing` into the device format (16/24/32-bit container, sign-extended, 24-in-32 padding) and zero-fills the remainder.
- `DanteTransportDestroy`: `Started=0`, `Stopping=1`, wakes and awaits thread exit, `ObDereferenceObject`, `ZwClose`, `ExWaitForRundownProtectionRelease` (waiting for any in-flight RX callback), closes socket (`DanteCloseSocket` with IRP; if `IoAllocateIrp` fails, logs and skips closing), frees MDL, buffers, and struct.

**Codec**: `DanteEncodeFrame`/`DanteDecodeFrame` read/write signed PCM samples (little-endian device side, big-endian wire side) and convert between container (16/24/32-bit) and wire (16 -> L16, 24 -> L24; 32-bit on L16 wire uses the most significant 16 bits). Byte-compatible with `dante_vsc::aes67` in `src/core/audio_core.*` (12-byte header, PT 96, max 1200-byte payload, marker on first packet).

**Synchronization**: `RingLock` is a `KSPIN_LOCK`; the worker sends without holding the spinlock; the WDM MDL buffer is read/written in port stream call context. No other locks exist between the WDM host and the transport: the WaveRT position clock remains SysVAD's QPC-based model (no lock to RTP/PTP).

## 5. INF (`src/wdm/dante_vsc_wdm.inf`)

Driver package INF for a root-enumerated device, installed with `devcon`/`pnputil` (not hardware Plug and Play):

- `[Version]`: `Signature="$Windows NT$"`, `Class=MEDIA`, `ClassGUID={4d36e96c-e325-11ce-bfc1-08002be10318}`, `DriverVer=01/01/2026,1.0.0.0` (rewritten by `stampinf`), `CatalogFile=dante_vsc_wdm.cat`, `PnpLockDown=1`.
- `[SourceDisksNames] 222 = "Dante VSC WDM Driver Disk",,222`; `[SourceDisksFiles] dante_vsc_wdm.sys=222`; `[DestinationDirs] DanteVSC_SA.CopyList=13` (driver store).
- Model: `%DanteVSC_SA.DeviceDesc% = DanteVSC_SA, ROOT\DanteVirtualSoundcard` for the `NT$ARCH$.10.0...22000` decoration.
- `[DanteVSC_SA.NT]`: `Include=ks.inf,wdmaudio.inf`, `Needs=KS.Registration,WDMAUDIO.Registration`, copies `.sys`, applies `DanteVSC_SA.AddReg`.
- `[DanteVSC_SA.NT.Interfaces]`: `AddInterface` for `KSCATEGORY_AUDIO`, `KSCATEGORY_RENDER`, `KSCATEGORY_REALTIME` (name `%KSNAME_WaveSpeaker%`) for wave render; `KSCATEGORY_AUDIO` + `KSCATEGORY_TOPOLOGY` for `TopologySpeaker`; `KSCATEGORY_AUDIO` + `KSCATEGORY_CAPTURE` + `KSCATEGORY_REALTIME` for `WaveMic`; `KSCATEGORY_AUDIO` + `KSCATEGORY_TOPOLOGY` for `TopologyMic`.
- `[DanteVSC_SA.NT.Services]`: `AddService=DanteVSC,0x2` with `ServiceType=1`, `StartType=3`, `ErrorControl=1`, `ServiceBinary=%13%\dante_vsc_wdm.sys`.
- `[DanteVSC_SA.HW.AddReg]`: `HKR,,DeviceType,0x10001,0x0000001D`, `HKR,,Security,,"D:P(A;;GA;;;SY)(A;;GRGWGX;;;BA)(A;;GRGWGX;;;WD)(A;;GRGWGX;;;RC)"`.
- `[DanteVSC_SA.NT.Wdf]`: `KmdfService=DanteVSC,DanteVSC_WdfSect`; `[DanteVSC_WdfSect] KmdfLibraryVersion=$KMDFVERSION$`.
- `[DanteVSC_SA.AddReg]`: `wdmaud` key (`AssociatedFilters="wdmaud,swmidi,redbook"`, `Driver="dante_vsc_wdm.sys"`, `Drivers\SubClasses="wave,midi,mixer"`, `wdmaud.drv` driver for wave/midi/mixer with description); interface sections with `CLSID={17CCA71B-ECD7-11D0-B908-00A0C9223196}` (KS proxy), `FriendlyName`, and for topology the `EP\0` association with `KSNODETYPE_ANY` and `Supports_EventDriven_Mode=1`.
- Strings: `ProviderName`/`MfgName` = `Ride-dante-c`; `DeviceDesc` and `DanteVSC_SA.DeviceDesc` = `Dante Virtual Soundcard (WDM)`; interface names `Dante Virtual Soundcard (Render)` / `(Capture)` and `Dante Virtual Soundcard Topology (Render)` / `(Capture)`; GUIDs `KSCATEGORY_AUDIO`, `KSCATEGORY_RENDER`, `KSCATEGORY_CAPTURE`, `KSCATEGORY_REALTIME`, `KSCATEGORY_TOPOLOGY`; keys `PKEY_AudioEndpoint_Association` and `PKEY_AudioEndpoint_Supports_EventDriven_Mode`.

`stampinf` replaces `$ARCH$` with `amd64`, `$KMDFVERSION$` with the requested version (e.g. 1.15), and updates date/version. Catalog generation is performed by `Inf2Cat /driver:<dir> /os:10_X64`, producing an **unsigned** `.cat`.

---

## 6. Verifications Actually Performed

| Check | Command / Tool | Outcome |
| --- | --- | --- |
| Full build + tests | `powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build.ps1 -WdkDir <wdk> -RunTests` | succeeded, 0 errors |
| Core unit tests | `build\obj\test_core.exe` | `audio_core: all tests passed` |
| ASIO host test (loads DLL via `LoadLibrary`+`DllGetClassObject`) | `build\obj\test_asio_host.exe build\obj\dante_vsc_asio.dll` | `asio_host: all tests passed (40 callbacks in first session)` |
| Driver PE header | `dumpbin /headers build\wdm\dante_vsc_wdm.sys` | PE x64, machine 8664, subsystem Native, entry `GsDriverEntry`; sections `.text .rdata .pdata .data .reloc INIT PAGE` |
| Driver compile/link | `cl /kernel` + `rc` + `link /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry` | `dante_vsc_wdm.sys` 83,456 bytes, zero MSVC/linker warnings |
| Driver imports | `dumpbin /imports build\wdm\dante_vsc_wdm.sys` | `portcls.sys`, `NETIO.SYS` (WskRegister, WskDeregister, WskCaptureProviderNPI, WskReleaseProviderNPI), `ntoskrnl.exe` (including `NtWaitForSingleObject`, `PsCreateSystemThread`, `ObReferenceObjectByHandle`, `ExWaitForRundownProtectionRelease`, `IoAllocateIrp`, ...), `HAL.DLL`, `WDFLDR.SYS`; no user-mode DLL imports |
| INF stamping | `stampinf -f build\wdm\dante_vsc_wdm.inf -a amd64 -d <today> -v 1.0.0.0 -k 1.15` | completed (without `-a amd64` the decoration is wrong) |
| INF validation | `infverif /w build\wdm\dante_vsc_wdm.inf` | exit 0, no issues |
| Catalog signability | `Inf2Cat /driver:build\wdm /os:10_X64` | `Signability test complete. Errors: None Warnings: None`; produces unsigned `dante_vsc_wdm.cat` |

### Verifications **Not** Performed

- Package signing (no certificate available) and loading on Windows: `bcdedit /set testsigning on`, `devcon install`, `regsvr2`/`regsvr32`, endpoint enumeration in Windows Audio, real playback/capture, stress testing.
- **WDM transport at runtime**: no RTP packet has actually been sent or received by the kernel; WSK registration, socket creation, TX thread, RX callback, power/removal handling, IRQL, and concurrency are verified only by compilation and code review. Must be tested on a test machine with test signing and an RTP peer (e.g. `ffmpeg`/`gst-launch` or this module's core).
- Testing with a real DAW connected via ASIO; the existing host test simulates the host and verifies the DLL contract using the loopback backend.
- Network hardware testing for the AES67 backend (core tests cover RTP encode/decode; the UDP socket path has no automated tests).
- Testing with a real Dante device or software for the `dante` backend (no automated tests for threads/sockets; media, flow-control, and keepalive codecs are covered by `test_core`; `test_asio_host` exercises the DLL only with the `loopback` backend).
- Flow negotiation on the Dante control plane (UDP 4455), mDNS/CMC discovery, and PTP sync: not implemented in the backend; only codecs for request/stop/update and allocation reply parsing exist.

---

## 7. Known Limitations and Items to Verify at Runtime

Consider these honestly before using the module in production; the first items are deliberate design choices, while the later ones are code paths that a review or real test must confirm.

1. **Minimal WDM transport, untested at runtime.** Unicast RTP/UDP with L16 or L24 PCM only, statically configured from the registry at driver load. No multicast, SAP/SDP/mDNS, PTP, RTCP, or native Dante protocol; payload type is not negotiated; sequence/timestamp/SSRC are generated locally. Capture binds to the same `RxPort` per stream, so a second simultaneous capture stream fails. Render exceeding the TX ring is dropped, and capture without packets yields silence. The entire WSK path must be validated on real hardware.
2. **ASIO and WDM are not linked.** They are two separate binaries sharing only the wire format (RTP header, PT 96, L16/L24, max 1200-byte payload) and port conventions. There is no in-process bridge between them.
3. **The WDM clock is virtual.** `GetPosition` derives offsets from QPC and elapsed time (inherited from SysVAD); there is no lock to PTP or incoming RTP timestamps.
4. **No WDM underrun/overrun handling beyond rings**: the RX jitter buffer is a fixed 16384-frame ring with no reordering or drift compensation.
5. **Power management**: follows SysVAD (PoFx, `PowerChangeState`); suspend/resume with active streams and transport has not been tested at runtime. `PowerChangeState` does not explicitly pause/resume the transport.
6. **Missing field test session**: WSK registration, synchronous `WskSocket`/`WskBind` with hand-allocated IRPs, `WskSendTo` from the system thread, `WSK_EVENT_RECEIVE_FROM` callback at DISPATCH_LEVEL with spinlock, and `ExWaitForRundownProtectionRelease` + `NtWaitForSingleObject` in `Destroy` are sound in review but unobserved at runtime; IRQL, deadlock, or use-after-free bugs will only surface under real testing (Driver Verifier, stress).
7. **INF and enumeration**: the INF is derived from SysVAD and adapted to root node `ROOT\DanteVirtualSoundcard`; `AddInterface`, endpoint binding, service name, and installation via `pnputil`/`devcon` have never been executed on Windows.
8. **SysVAD leftovers in source**: sample symbols and names remain (`TabletAudioSample` folder, `ContosoKeywordDetector.h`, uncompiled Bluetooth/USB branches, `GetRegistrySettings` reading `DisableBthScoBypass`/`DisableUsbSideband`). `GetRegistrySettings` opens the service's `Parameters` key and, if unreadable, `DriverEntry` fails with `Registry Configuration error`. The INF now declares `Parameters = DanteVSC_SA.NT.Parameters` with transport defaults so `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters` is created on install; this INF section has not been tested on Windows.
9. **Formats**: the remaining SysVAD tables expose only 16-bit PCM (render stereo 24-96 kHz, capture mono 8-48 kHz). The transport accepts 16/24/32-bit containers, but the WDM host cannot reach formats outside the tables. 32-bit container <-> L16/L24 conversion is implemented but untested.
10. **AES67 backend**: IPv4 unicast only (no multicast/`IP_ADD_MEMBERSHIP`), no DNS, no SAP/SDP/PTP/RTCP/FEC, no packet reordering, L16/L24 payload only, packets with extension/padding are dropped, fixed 96000-frame RX queue; if the sender uses different channels/payload than configured, decoding will be wrong.
10b. **`dante` backend**: unicast media only to `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) and unicast receive on `DANTE_ASIO_RX_PORT`; no mDNS/CMC discovery, no flow allocation/stop on UDP 4455 control plane (codec exists but is unwired), no PTP (uses system `steady_clock`), no multicast or DNS; up to 8 channels per flow, big-endian S16/S24/S32 payload, FPP 2..256 with payload <= 1400 bytes; TX accepts the peer only if keepalives arrive from the exact `tx_host:tx_port` and goes silent without keepalives; RX remembers only the last valid media sender; no reordering or jitter compensation beyond the 96000-frame ring; not qualified against Dante Controller or real hardware.
11. **ASIO latency**: `getLatencies` reports `bufferFrames`; actual output leaves on the next callback (one extra block), plus software timer jitter and backend queue delay.
12. **Software timer**: `timeBeginPeriod(1)` + sleep/`SwitchToThread`/`YieldProcessor`; not a sample-accurate clock like hardware.
13. **ASIO formats**: LSB variants only (`ASIOSTInt16LSB`, `Int24LSB`, `Int32LSB`, `Float32LSB`), selected at runtime via `DANTE_ASIO_FORMAT`; the driver does not convert across formats other than the configured one.

---

## 8. Troubleshooting

- **ASIO host does not see the driver**: verify that `regsvr32` or `install-asio.ps1` was run as administrator and that `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` (`CLSID` and `Description`) and `HKEY_CLASSES_ROOT\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}\InprocServer32` exist. The DLL is not Authenticode-signed, but in-process COM does not require signing.
- **`start()` fails with `ASE_HWMalfunction`**: check `getErrorMessage`; usually an invalid `DANTE_ASIO_*` value (e.g. port in use, non-IPv4 `TX_HOST`, RX port already bound, value out of range). With the `aes67` backend, RX port 5004 on `0.0.0.0` can collide with other processes; `SO_REUSEADDR` is set, but bind can still fail. For the `dante` backend, check `DANTE_ASIO_INPUT_CHANNELS`/`OUTPUT_CHANNELS` (max 8), `DANTE_ASIO_FPP` (2..256), and that per-packet payload does not exceed 1400 bytes; default RX port is 4321.
- **`dante` backend does not transmit**: the peer must send keepalives (`"KEEPALIVE\0"`, empty datagram, or `0x13 0x37`) from `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT`; without keepalives TX transmits only for the first 5 seconds. The backend does not negotiate flows with a Dante device: use it with a peer speaking the same media/keepalive format.
- **Silence on capture, `isActive` false**: `getChannelInfo` reports `isActive=ASIOTrue` only for channels included in `createBuffers` and only after `createBuffers`. The host must call `init` -> `setSampleRate`/`createBuffers` -> `start`.
- **`ASE_InvalidMode` in `setSampleRate`**: sample rate cannot change while buffers are prepared; call `disposeBuffers` or set it before `createBuffers`.
- **`ASE_InvalidMode` in `stop()`/`disposeBuffers()`**: calling `stop()` or `disposeBuffers()` without prepared buffers returns an error.
- **No audible audio in loopback**: loopback requires the host to read input channels; output written in callback N appears on input one block later (plus one transport block).
- **WDM driver does not appear in Windows**: it is unsigned; x64 Windows refuses to load it. Attestation/WHQL signing or test signing + `testsigning on` is required.
- **Silence on WDM endpoints**: verify that `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters` exists with the desired values (`TransportEnabled=1`, `TxAddress`, `TxPort`, `RxPort`, `PayloadType`, `PayloadEncoding`, `Ssrc`); `DPF` logs (Debug build, DebugView) print `DanteTransport: config ...`, `WSK provider captured`, or any `WskRegister`/`WskBind`/`WskSocket` error. The peer must send/receive the exact same PT and L16/L24 encoding on that address and port, as there is no negotiation.
- **Signature check**: `Get-AuthenticodeSignature build\wdm\dante_vsc_wdm.sys` and `...\dante_vsc_wdm.cat`.
- **Removal**: `scripts\uninstall.ps1` (administrator; for ASIO runs `regsvr32.exe /s /u /n <dll>`). The DLL does not export `DllInstall`: `regsvr32 /n /i` falls back to `DllRegisterServer`, as used by `scripts\install-asio.ps1`.
