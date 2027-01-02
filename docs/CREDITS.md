# Credits and External References

This project is independent and not affiliated with Audinate Pty Ltd. **Dante** is a registered trademark of Audinate Pty Ltd. Below are the external sources that inspired or informed this work, transparently listed with their license and contribution type.

## NetAudio - `chris-ritsen/network-audio-controller`

- **Author:** Chris Ritsen
- **Repository:** <https://github.com/chris-ritsen/network-audio-controller> (reference revision: v0.6.6, Rust crate `netaudio-core`)
- **License:** **Unlicense** (public domain)
- **Contribution:** native Audinate protocol knowledge and design ideas, reimplemented in TypeScript in `src/utils/netaudioProtocol.ts` and integrated across the controller:
  - fallback to the highest known profile `<=` the advertised version (`Nearest-Known Fallback`) and the six-profile ARC catalog (`0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`), mirrored in the TypeScript, virtual soundcard, and C++ wire tables;
  - nibble firmware-to-protocol mapping (`(major << 12) | (minor << 8) | patch` clamped to `15.15.255`);
  - protocol constants: native UDP ports, ARC opcodes, ConMon setting IDs, flow flag bits, media types, DNS-SD service names (`_netaudio-arc._udp.local.`, `_netaudio-chan._udp.local.`, `_netaudio-cmc._udp.local.`, `_netaudio-dbc._udp.local.`, `_dantevideo._udp.local.`), multicast addresses (`224.0.0.233` heartbeat, `224.0.0.231` control/monitoring);
  - capability planning: `arcProtocolCapabilities` (32-item pages for modern devices, 16-item legacy batches, probe/inventory protocols), `transmitFlowInventoryProtocols`, `flowAuthoringCapabilities` (segmented `0x2601` family vs fixed `0x2201` family), `pcmEncodingCapabilities` (PCM16/24/32 bitmap), `settingsCapabilities`, `audioCapabilityControl`, `redundancyControl`/`redundancyFromFlags`, `availability`, `validateFlowSlots`, `validateFlowDestination`;
  - native envelope validation for ARC responses (`inspectNativeArcResponse`: protocol, length, transaction, opcode, `Success`/`MorePages`) and ConMon (`inspectNativeConMonEnvelope`: protocol `0xFFFF`, `Audinate` magic, opcode);
  - flow parsers: fixed TX pages (`parseTxFlowPage` / `parseTxFlowPageWithCapacity`), modern `0x2600` TX flow status (`parseTransmitterFlowStatusPage`), modern `0x3600` RX flow status with `0x1422` audio rows, `0x1626` extended rows, and segmented video rows (`parseModernArcReceiverFlowStatusPage`), legacy RX pages with 48-byte fixed records and short variable records carrying external RTP identity (`parseReceiverFlowPage`);
  - heartbeat helpers (`parseHeartbeatRecords`, `parseHeartbeatDeviceExtendedUniqueIdentifier`, `parseHeartbeatIdentity`, protocol `0xFFFE`, `0x20`-byte header, EUI-64) and monitoring (`monitoringPayload`);
  - `FlowInventory` pagination state machine (legacy/modern transmitter, fixed/segmented receiver, page limits, protocol downgrade during inventory, loop/duplicate/identifier-overflow detection);
  - design inspiration for the per-device priority scheduler (`src/server/deviceRequestQueue.ts`), `/ws/live` feed hardening (`src/utils/liveWsFeed.ts`), and telemetry/event separation.

NetAudio's Rust code was **not copied**: the TypeScript library is an independent reimplementation based on reading the source as a protocol reference, compatible with the project's pure input/output model. See [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md) for details.

### NetAudio Ideas Not Yet Ported

For completeness, these items present in `netaudio-core` have not been implemented yet:

- `0x2809` multicast flow creation parser (`parse_multicast_flow_creation_2809`, opcode `0x2601`), irrelevant until the controller creates native flows;
- `findings.rs` module (aggregated network issue diagnostics);
- response parsers for device/identity/network/receiver port ranges/clock/ConMon;
- transmitter/receiver channel status (`0x2400`, `0x3400`), transmitter channel name reconciliation (`0x2438`), and transmit channel capabilities (`0x2032`);
- server/UI integration of the library: today `netaudioProtocol.ts` is imported only by tests; no native commands are sent to commercial hardware and the local loopback dialect between the controller and virtual soundcard has not been changed.

## OpenVirtualSoundcard (`docs/PROTOCOL.md`)

- **Repository:** <https://github.com/armio/OpenVirtualSoundcard>
- **Upstream repository license:** **GPL-3.0-or-later**
- **Usage in this project:** **documentation reference only**; no GPL code was copied or derived. It helped confirm offset conventions (`p`, `c = p - 10`, `r = p - 24`, absolute `u16` pointers), 10-byte ARC header version identifiers (`0x2729`, `0x27FF`, `0x2809`), and informational UDP port mappings (`8700`, `8702`, `8800`).

## Native C++20 Modules

Licenses for the 10 native CLI Dante Activator (Linux x86_64) modules are listed in [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md). The module list originates from Audinate's published open-source licensing page for the CLI Dante Activator profile.

## External Windows ASIO 2.3 / WDM Module (`drivers/windows-dante-vsc/`)

Sources studied as references without copying code:

- **[`teodly/inferno`](https://github.com/teodly/inferno)** (unofficial Inferno mirror, Dante/AoIP implementation in Rust, `GPL-3.0-or-later OR AGPL-3.0-or-later`): studied to understand the structure of a Dante node (flows, channels, clock) and observed as a wire-format reference (10-byte control header, opcodes `0x0100`/`0x0101`/`0x0102`, clock offset, keepalive thresholds, TX pacing); Linux-oriented and copyleft-licensed, so no line was reused in the Windows module. The C++ codec in `src/core/audio_core.*` is an original clean-room reimplementation.
- **[`chris-ritsen/network-audio-controller`](https://github.com/chris-ritsen/network-audio-controller)** ("netaudio", Unlicense): used as a more advanced reference for the destination-side native wire format (9-byte media header, `0x0100` allocation request with name/endpoint layout, detailed replies, `"KEEPALIVE\0"` and `0x13 0x37` keepalives, playout timing). Here too no code was copied: the codec was written from scratch in C++.
- **Native protocol in the Windows module:** the module now has a `dante` backend speaking the native media/keepalive protocol to a configured unicast peer and a flow-control codec (request, stop, update, allocation reply parsing, port 4455) that is tested but not yet wired to a socket. mDNS/CMC discovery, control-plane flow negotiation, PTP, and qualification against real Dante hardware/software remain out of scope. The `aes67` backend remains uncompressed UDP RTP in an AES67-like format (payload type 96, L16/L24 big-endian, port 5004).
- **[`bondagit/aes67-linux-daemon`](https://github.com/bondagit/aes67-linux-daemon)** (C, GPL): written in C, but it is a Linux daemon with a kernel ALSA RAVENNA driver, netlink communication, and WebUI/REST; it is neither portable nor reusable in a Windows WDM driver. Used only as a conceptual reference for separating RTP transport, clocking, and configuration.
- **Steinberg ASIO SDK 2.3.x**: `drivers/windows-dante-vsc/include/asio_abi.h` was rewritten from scratch based on the public binary layout of the `IASIO` interface (`dante_asio_abi` namespace, `static_assert` checks on `sizeof`). The SDK is not committed to the repository and is not required for the build.
- **Microsoft SysVAD** (`microsoft/Windows-driver-samples`, `audio/sysvad`, commit `bc620750290b6bd463a8168ade5e54255ab9cac7`, MS-PL license): **incorporated as a derivative work** in `drivers/windows-dante-vsc/src/wdm/` (PortCls/KMDF adapter, WaveRT and topology miniports, format tables). License in `src/wdm/LICENSE-MS-PL.txt`; modified and newly added files are listed in `src/wdm/THIRD_PARTY_NOTICES.md`. The previous clean-room driver `dante_vsc_wdm.cpp` was removed; the kernel-mode RTP/UDP transport (`dante_transport.cpp`) is new.
- **WDK 10.0.26100** (in development, extracted from NuGet package `Microsoft.Windows.WDK.x64` 10.0.26100.6584; not committed), **Windows SDK 10.0.26100**, and **MSVC 14.52** for driver builds: used strictly as a local build toolchain, not committed.
