# Third-party notices — WDM driver (`src/wdm`)

The kernel driver `dante_vsc_wdm.sys` is a derivative work of the Microsoft
**SysVAD** sample (`audio/sysvad` in `microsoft/Windows-driver-samples`),
distributed under the **Microsoft Public License (MS-PL)**. The full copy of
the license is in [`LICENSE-MS-PL.txt`](LICENSE-MS-PL.txt).

- Source: <https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad>
- Base commit: `bc620750290b6bd463a8168ade5e54255ab9cac7`
- Copyright: Microsoft Corporation (original copyright headers remain in the files).

## Changes Relative to SysVAD

Only the files required for a WaveRT adapter with one render endpoint
(`WaveSpeaker`/`TopologySpeaker`) and one capture endpoint
(`WaveMic`/`TopologyMic`) were imported into the module, removing unused paths
(Bluetooth/APO sideband, keyword detector, excess format tables). Unchanged
files retain their original text; the main modifications are:

| File | Change |
| --- | --- |
| `dante_transport.h`, `dante_transport.cpp` | **New.** Kernel-mode RTP/UDP transport via WSK (`netio.sys`): datagram sockets, transmit thread, receive callback, ring buffers, L16/L24 codec, registry configuration. Replaces the capture tone generator and render-to-disk saving. |
| `adapter.cpp`, `sysvad.h` | Global transport initialization/shutdown; removed unused sample code. |
| `EndpointsCommon/minwavertstream.cpp/.h` | Per-stream transport creation/destruction, start/stop, capture fill in `WriteBytes`, render submit in `ReadBytes`. Removed tone generation. |
| `EndpointsCommon/minwavert.cpp` | Trimmed the miniport to only the used paths. |
| `EndpointsCommon/MiniportAudioEngineNode.cpp`, `MiniportStreamAudioEngineNode.cpp` | Removed the sample default tone and loopback protection (now a stub returning `STATUS_SUCCESS`). |
| `common.cpp`, `TabletAudioSample/minipairs.h` | Reduced format descriptors and devices to just the render/capture endpoints. |
| `TabletAudioSample/TabletAudioSample.rc` | Re-branded (`dante_vsc_wdm.sys`); original Microsoft copyright retained. |
| `dante_vsc_wdm.inf` | Derived from the SysVAD INF, adapted to `ROOT\DanteVirtualSoundcard`, service/file name `DanteVSC`/`dante_vsc_wdm.sys`. |

## MS-PL Obligations

MS-PL (section 3) requires retaining all copyright, patent, and attribution
notices present in the original software and including a full copy of the
license when distributing source code; derivative object/binary files must be
distributed under a license compatible with MS-PL.
MS-PL does not grant any license to Microsoft or Audinate names, logos, or
trademarks.

## Other

- The driver includes no code from `teodly/inferno` (copyleft license) or
  `bondagit/aes67-linux-daemon` (GPL): they were used only as conceptual
  references for L16/L24 RTP. The module's codec and packetizer are written
  from scratch and share the contract with `src/core/audio_core.cpp`.
- The user-mode audio core, ASIO DLL, and tests under `src/core`, `src/asio`,
  `include`, and `tests` do not derive from third-party code.
