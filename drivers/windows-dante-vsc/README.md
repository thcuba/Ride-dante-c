# Windows External Module: Dante Virtual Soundcard (ASIO 2.3 + WDM)

Windows module of the project: implements the native audio driver speaking **ASIO 2.3** to DAWs (`Dante Virtual Soundcard ASIO`, bundled and registered by the AES67 Virtual Soundcard installer and connected over RTP to its engine) and, in parallel, an experimental **WDM/PortCls WaveRT** kernel driver that exposes the soundcard as a system endpoint (render + capture). The goal is a single installable module covering both the professional ASIO path and the OS WDM/MME/WASAPI path.

> **Honest status (not inflated):** the ASIO DLL and the WDM driver build without warnings, and ASIO is covered by automated tests; the WDM driver is derived from the Microsoft SysVAD sample and includes a kernel-mode RTP/UDP transport (WSK). It has been verified by compilation/linking, `infverif`, `Inf2Cat`, and import inspection, but **it is unsigned and has not been loaded or tested on a real system**: runtime behavior of the kernel transport still needs to be verified (see *Limitations*).

## Structure

```text
drivers/windows-dante-vsc/
  include/asio_abi.h            # Clean-room public ASIO 2.3 ABI (IASIO, structs, constants)
  src/core/
    audio_core.h/.cpp           # Dependency-free audio core: PCM codec, SPSC ring, AES67 RTP, native Dante codec (media, flow control, keepalive), format validation
  src/asio/
    asio_backend.h/.cpp         # Transport backends: "loopback" (echo), "aes67" (RTP UDP L16/L24), and "dante" (unicast native Dante media)
    dante_asio.cpp              # IASIO + IClassFactory + COM/ASIO registry registration
    dante_vsc_asio.def          # DLL exports: DllGetClassObject, DllCanUnloadNow, DllRegisterServer, DllUnregisterServer
  src/wdm/
    dante_transport.h/.cpp      # NEW: kernel-mode RTP/UDP transport via WSK (sockets, TX thread, RX callback, rings, L16/L24 codec)
    adapter.cpp, sysvad.h, ...  # Derived from Microsoft SysVAD (MS-PL): adapter, WaveRT/Topology miniports, endpoints
    EndpointsCommon/            # WaveRT miniports, stream, audio engine node, and format tables (derived from SysVAD)
    TabletAudioSample/          # Mic topology miniport, capture format tables, .rc (derived from SysVAD)
    dante_vsc_wdm.inf           # INF derived from SysVAD for ROOT\DanteVirtualSoundcard
    LICENSE-MS-PL.txt           # Microsoft Public License for the SysVAD code
    THIRD_PARTY_NOTICES.md      # Provenance, commit, and list of changes relative to SysVAD
  tests/
    test_core.cpp               # Core unit tests (codec, ring, RTP, formats)
    test_asio_host.cpp          # Host-side test: loads the DLL like a DAW and runs a callback session
  scripts/
    build.ps1                   # Full build: ASIO DLL, tests, kernel .sys, stamped INF, unsigned catalog
    install-asio.ps1            # regsvr32 of the DLL (administrator)
    install-driver.ps1          # WDM package install via devcon/pnputil (administrator, signature required)
    uninstall.ps1               # Removal of both (administrator)
  docs/
    ARCHITETTURA.md             # Technical details: ASIO ABI, WDM/PortCls flow, formats, registry
  build/                        # Generated, untracked (obj/, wdm/)
```

## Architecture Overview

```
            +-----------------------+         +-------------------------------------+
  DAW  ---> | dante_vsc_asio.dll    |         | dante_vsc_wdm.sys (kernel)          |
  (ASIO)    | IASIO / IClassFactory |         | SysVAD (MS-PL) + dante_transport    |
            |  ASIO 2.3 scaffolding |         | PortCls WaveRT + WSK UDP RTP        |
            +----------+------------+         +------------------+------------------+
                       |                                       |  render TX / capture RX
              +--------v---------+                             |  (UDP unicast, L16/L24)
              | audio_core       |                             |
              | PCM, ring, RTP   |                             |
              +--------+---------+                             |
                       |                                       |
         loopback (echo) | aes67 (UDP RTP L16/L24, pt 96) | dante (native media UDP S16/S24/S32, keepalive)
                                                                  |
                       v                                       v
                    network audio  <-------  same RTP convention (src/core/audio_core.h)
```

- **ASIO DLL (user mode).** Exports the COM class factory (`DllGetClassObject`) and registration entry point (`DllRegisterServer`). `DllRegisterServer` writes `HKLM\SOFTWARE\Classes\CLSID\{23463FA0-3DFF-423D-AE86-6F2EE4661A75}` (InprocServer32, Apartment) and `HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO` with `CLSID` and `Description`: ASIO hosts discover it through the standard COM mechanism. All calls on the `IASIO` interface are implemented in the style of the ASIO 2.x specification: `init`/`fini`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`/`stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`/`getSampleRate`/`setSampleRate`, clock, `createBuffers`/`disposeBuffers`, `prepareToPlay`, buffer switch with callbacks/addBuffers, `setPosition`, `getSamplePosition`, control panel, and future/status callbacks.
- **Audio core.** 16/24/32-bit integer PCM and float32 conversions, lock-free single-producer/single-consumer ring, and RTP packetizer/depacketizer matching the format of `packages/virtual-soundcard/src/aes67Engine.ts` (12-byte header, payload type 96, big-endian L16/L24 samples, max 1200-byte payload, port 5004). The `dante_vsc::dante` namespace holds the **native Dante** codec: media packets (9-byte header with `0x02` marker, big-endian seconds/subseconds; big-endian S16/S24/S32 PCM payload, max 1400 bytes), flow control (10-byte header revision `0x1102`, opcode `0x0100` flow request, `0x0101` stop, `0x0102` update; parsing of allocation replies with 6-byte handles and detailed outcomes; UDP port 4455), and keepalive framing (`"KEEPALIVE\0"`, empty, `0x13 0x37`). The codec is covered by `test_core`; the control client is not yet wired to the backend.
- **ASIO backends.** `loopback` echoes playback back into capture (useful for tests and local routing). `aes67` sends render as UDP RTP to `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` and receives RTP on `DANTE_ASIO_RX_PORT` for capture. `dante` uses the native codec: it sends native media packets to `DANTE_ASIO_TX_HOST:DANTE_ASIO_TX_PORT` (default UDP 4321) aligned to the system clock, with timestamp offset and latency/discontinuity thresholds; it accepts the peer only while receiving keepalives from that exact endpoint (5 s initial grace, 4 s timeout), receives native media on `DANTE_ASIO_RX_PORT` (default 4321), and sends reverse keepalive `"KEEPALIVE\0"` every 250 ms for 4 s after the last valid media packet. Limits of the `dante` backend: max 8 channels per flow, FPP 2..256 with payload <= 1400 bytes, unicast only, no mDNS/CMC discovery, no flow allocation over the UDP 4455 control plane, no PTP. Configuration is read at driver startup: `DANTE_ASIO_*` environment variables (`DANTE_ASIO_BACKEND`, `DANTE_ASIO_FORMAT`, `DANTE_ASIO_INPUT_CHANNELS`, `DANTE_ASIO_OUTPUT_CHANNELS`, `DANTE_ASIO_SAMPLE_RATE`, `DANTE_ASIO_PAYLOAD`, `DANTE_ASIO_FPP`, `DANTE_ASIO_TX_HOST`, `DANTE_ASIO_TX_PORT`, `DANTE_ASIO_RX_PORT`, `DANTE_ASIO_SSRC`) override the JSON file; if unset, the DLL reads `%LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json` (or the path in `DANTE_ASIO_CONFIG`), written by AES67 Virtual Soundcard when it starts the **native RTP-ASIO bridge**. In that file, `backend: "aes67"`, `tx_host: "127.0.0.1"`, `tx_port` (default 47120) is the port where the DLL sends L24 RTP render, and `rx_port` (default 47121) is the local port where the DLL receives L24 RTP capture forwarded by the soundcard. JSON keys: `backend`, `tx_host`, `tx_port`, `rx_port`, `payload`, `input_channels`, `output_channels`, `sample_rate`, `ssrc`, `format`, `buffer_size`. Without the soundcard running or a config file present, the DLL uses the `loopback` (echo) backend. Bridge limits: no clock/rate adaptation, no PTP, local loopback only.
- **WDM driver (kernel).** Derived from the Microsoft **SysVAD** sample (`audio/sysvad`, MS-PL license, see `THIRD_PARTY_NOTICES.md`): PortCls/KMDF adapter with `DriverEntry` in `adapter.cpp`, WaveRT/Topology miniports, and four subdevices (`WaveSpeaker`/`TopologySpeaker` render, `WaveMic`/`TopologyMic` capture). The sample's tone generator and render-to-disk saving were **removed** and replaced by `dante_transport.cpp`:
  - on global initialization (`DanteTransportGlobalInit`), reads configuration from the registry and registers the **WSK** provider (`WskRegister`/`WskCaptureProviderNPI`, `netio.sys`);
  - for each stream (`DanteTransportCreate`), creates an AF_INET/UDP datagram socket: render calls `WskSendTo` from a system thread to `TxAddress:TxPort` with one RTP packet whenever the transmit ring holds enough frames; capture calls `WskBind` on `RxPort`, enables `WSK_EVENT_RECEIVE_FROM`, and copies valid RTP payloads (version 2, matching payload type, skipping CSRC/extension/padding) into the receive ring;
  - `WriteBytes` (capture) fills the MDL buffer with received audio (`DanteTransportFillCapture`, zero-filling if the ring is empty); `ReadBytes` (render) takes audio from the MDL buffer and queues it into the transmit ring (`DanteTransportWriteRender`);
  - the wire format matches `src/core/audio_core.h`: fixed 12-byte RTP header, default PT 96, big-endian L16 or L24 PCM, max 1200-byte payload, marker on the first packet;
  - clock/position remains SysVAD's `KeQueryPerformanceCounter`-based model (no PTP lock).
  The formats exposed to the host are those from the remaining SysVAD tables: render 16-bit stereo PCM at 24/32/44.1/48/88.2/96 kHz, capture 16-bit mono PCM at 8/11.025/16/22.05/24/32/44.1/48 kHz. The transport rejects non-PCM formats or containers other than 16/24/32 bits, leaving the stream silent.
  - **Configuration** (key `HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`, read at driver load; missing values fall back to defaults): `TransportEnabled` (DWORD, 1; 0 disables transport), `TxAddress` (SZ, `"127.0.0.1"`), `TxPort` (DWORD, 5004), `RxPort` (DWORD, 5004), `PayloadType` (DWORD, 96, 0..127), `PayloadEncoding` (SZ, `"L16"` or `"L24"`), `Ssrc` (DWORD, 1). The INF declares the `[DanteVSC_SA.NT.Parameters]` section with these defaults so the key is created on install (behavior not tested on Windows).

## Dependencies and Provenance

- **The WDM driver (`src/wdm`) is a derivative work of Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`), distributed under the **Microsoft Public License (MS-PL)**: license in `src/wdm/LICENSE-MS-PL.txt`, list of changes in `src/wdm/THIRD_PARTY_NOTICES.md`. The `dante_transport.*` transport is new. `src/core`, `src/asio`, `include`, and `tests` contain no SysVAD code.
- The ASIO ABI was rewritten from scratch in `include/asio_abi.h` based on the public binary format specification; **the Steinberg ASIO SDK is not committed** and is not required to build.
- `teodly/inferno` was studied as a protocol reference (Dante/AoIP, GPL-style copyleft license, Rust/Linux); none of its code was copied.
- `chris-ritsen/network-audio-controller` ("netaudio", Unlicense) was used as a reference for the destination-side native wire format (media header, `0x0100` allocation request, detailed replies, keepalive, playout timing); no Rust code was copied, and the C++ codec is original.
- `bondagit/aes67-linux-daemon` is **already in C**, but Linux-only (ALSA RAVENNA driver, netlink, REST/WebUI) and GPL-licensed: it cannot be reused in a Windows driver. It is useful only as a conceptual reference for discovery/SAP/mDNS and L16/L24 RTP.

## Build

Requirements: Windows x64, Visual Studio Build Tools (MSVC x64, `vcvars64.bat`), Windows Driver Kit 10.0.26100 (`km`, `wdf/kmdf/1.15` headers, `portcls.lib`, `wdfdriverentry.lib`, `netio.lib`, ... libraries), **and** Windows SDK 10.0.26100 installed (for shared headers like `ks.h`/`ws2def.h` and `um\x64\uuid.lib` for `NPI_WSK_INTERFACE_ID`). Tested with WDK 10.0.26100 (extracted NuGet package) and MSVC 14.52. The kernel code is C++ (kernel-mode subset: no STL/exceptions, non-paged pool, IRQL-aware).

```powershell
# From the module root
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 -WdkDir "C:\Program Files (x86)\Windows Kits\10" -RunTests
```

The script detects `vcvars64.bat` via `vswhere` and builds:
1. `build\obj\dante_vsc_asio.dll` + `test_core.exe` + `test_asio_host.exe`;
2. `build\wdm\dante_vsc_wdm.sys` with `cl /kernel` (all `src/wdm/*.cpp` sources) + `rc` + `link /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry` and `portcls.lib stdunk.lib netio.lib uuid.lib ...`;
3. copies the INF to `build\wdm`, stamps it with `stampinf` (`-a amd64 -k 1.15`), validates it with `infverif`, and generates an **unsigned** `dante_vsc_wdm.cat` via `Inf2Cat` valid only as a signability check (signability test passed, zero errors).

Options: `-Configuration Debug`, `-SkipKernel`, `-WdkDir` (or `WDK_DIR` environment variable). Without `-WdkDir`, it searches for the WDK under `%ProgramFiles(x86)%\Windows Kits\10`.

### Expected Outputs (Last Verified Build)

| Artifact | Path | Notes |
| --- | --- | --- |
| ASIO DLL | `build\obj\dante_vsc_asio.dll` | User-mode PE x64, COM/regsvr exports |
| Core tests | `build\obj\test_core.exe` | `audio_core: all tests passed` |
| ASIO host test | `build\obj\test_asio_host.exe` | `asio_host: all tests passed (41 callbacks in first session)` |
| Kernel driver | `build\wdm\dante_vsc_wdm.sys` | Native PE x64 (~83 KB), zero warnings compiling/linking; imports `portcls.sys`, `NETIO.SYS` (Wsk*), `ntoskrnl.exe`, `HAL.DLL`, `WDFLDR.SYS` |
| INF | `build\wdm\dante_vsc_wdm.inf` | `infverif` clean |
| Catalog | `build\wdm\dante_vsc_wdm.cat` | unsigned (Inf2Cat signability: 0 errors, 0 warnings) |

## Installation

All scripts require **PowerShell as Administrator**.

The AES67 Virtual Soundcard installer (`packages\virtual-soundcard\deploy\windows\vsoundcard.iss`) builds and bundles `drivers\dante_vsc_asio.dll` and automatically registers/unregisters it with `regsvr32`. Alternatively, manually:

```powershell
# 1. ASIO (COM registration + HKLM\SOFTWARE\ASIO key)
.\scripts\install-asio.ps1
#    or: regsvr32 build\obj\dante_vsc_asio.dll

# 2. WDM driver (after signing .sys and .cat with a valid or test certificate)
.\scripts\install-driver.ps1 -DevCon "C:\...\devcon.exe"
```

### Signing (Mandatory on Windows x64)

The generated package is unsigned. Loading it requires **one** of these paths:

- **attestation/WHQL** signing of the driver package via Microsoft Hardware Dev Center (signed `.sys` + `.cat`), then `devcon install build\wdm\dante_vsc_wdm.inf ROOT\DanteVirtualSoundcard`;
- **test signing** with a self-signed certificate (`signtool sign /fd sha256 /a /ac ...`), root certificate installed in `Trusted Root`/`Trusted Publishers`, and `bcdedit /set testsigning on` (reboot). The scripts do not modify `bcdedit`.

Check signature status: `Get-AuthenticodeSignature build\wdm\dante_vsc_wdm.sys` and `...\dante_vsc_wdm.cat`.

### Uninstall

```powershell
.\scripts\uninstall.ps1 -DevCon "C:\...\devcon.exe"
```

## Declared Limitations

- **Not tested at runtime.** Compilation, linking, INF validation, catalog generation, and user-mode tests have been run; loading the `.sys` (`devcon`, `testsigning`) and real audio traffic through the WDM endpoints have not been tested in this environment (non-admin, no signature, no virtual audio device installed). The WSK kernel transport is new and must be considered field-untested: IRQL, concurrency, IRP handling, or binding bugs are possible.
- **Minimal WDM transport.** Unicast UDP/RTP only with L16 or L24 PCM, static registry configuration read at driver load; no multicast, SAP/SDP, mDNS, PTP, discovery, or native Dante/AoIP protocol; payload type is not validated against an SDP PT; no RTCP; SSRC/sequence/timestamp are generated locally and not synced to the system clock. Capture calls `WskBind` on the same `RxPort` for every stream: a second simultaneous capture stream fails (stays silent).
- **WDM formats limited to remaining SysVAD tables** (render 16-bit stereo, capture 16-bit mono). 32-bit container formats are accepted by the transport but not exposed to the host. Render data exceeding the ring is dropped; missing packets yield silence in capture.
- **Unsigned, non-WHQL driver.** The catalog produced by `Inf2Cat` is only a signability test. Without attestation/WHQL signing or test signing + `testsigning on`, Windows x64 will refuse to load the driver.
- **Multicast and PTP.** The ASIO backends send to a configurable unicast host; they do not implement multicast join, SAP/SDP, or PTP. The ASIO clock is the system timer (`getClockSources` reports it as `"Dante internal (host timer)"`), not a disciplined clock.
- **`dante` backend not yet qualified.** It speaks the native media/keepalive format only toward a configured peer: it lacks mDNS/CMC discovery, flow negotiation on the UDP 4455 control plane (the request/stop/update and reply-parsing codec exists and is tested, but no socket uses it), PTP, and reordering/jitter compensation. It has not been tested against Dante Controller or real Dante hardware; TX goes silent if no keepalive arrives from the peer after the first 5 s. For AES67 multicast, the backend must be extended (or routed through the `packages/virtual-soundcard` package).
- **Independent ASIO and WDM binaries.** The two binaries share only the wire contract (12-byte RTP header, PT 96, big-endian L16/L24, max 1200-byte payload, default port 5004) and do not exchange data directly; the ASIO backend stays in user mode.
- **Licenses and trademarks.** The WDM driver derives from SysVAD and is subject to MS-PL. *Dante* is a registered trademark of Audinate Pty Ltd; this module is independent and not affiliated with Audinate or Microsoft.

See [`docs/ARCHITETTURA.md`](docs/ARCHITETTURA.md) for low-level details (interface layouts, registry, IRP flow, environment variables, troubleshooting).
