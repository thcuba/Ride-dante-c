# ARC / ConMon Protocol Layouts and Versions Table

This document collects the reference table of versions, header layouts, offset conventions, and fallback strategy used by **Dante Control Linux** across the C++20 core (`cpp/include/dante/wire.hpp`, `cpp/src/wire.cpp`), the shared TypeScript helpers (`src/utils/danteWire.ts`), and the isolated subset in the AES67 virtual soundcard (`packages/virtual-soundcard/src/internal/danteWireLite.ts`).

> **Two distinct dialects.** Loopback communication between the controller and the virtual soundcard uses local opcodes and payloads defined in `danteWire.ts` / `danteWireLite.ts` / `wire.hpp`. By contrast, `src/utils/netaudioProtocol.ts` describes the native Audinate dialect derived from NetAudio for validation and capability planning: it is not used to send native commands to hardware and does not alter the local encoders.

---

## 1. Resolution Strategy (Nearest-Known Fallback)

When a device advertises an ARC protocol version not explicitly listed in the table:

1. If the version field (first 2 big-endian bytes of the UDP packet) matches a known profile exactly, that profile is selected (`exact = true`, `layoutFallback = false`).
2. Otherwise, if the value falls inside the supported ARC family (`0x2700..0x28FF`), the **highest known profile with `version <= advertisedVersion`** is selected (`layoutFallback = true`).
   - Example: `0x2800` falls back to `arc-27ff` (`0x27FF`); `0x2802..0x2808` to `arc-2801`; `0x280A..0x280B` to `arc-2809`; `0x280D..0x280E` to `arc-280C`; `0x2810..0x28FF` to `arc-280F` instead of being rejected.
3. Packets outside the family (`< 0x2729` or `> 0x28FF`) are dropped as invalid headers to prevent false positives from arbitrary UDP traffic.

For **ConMon**, the local resolver explicitly recognizes only the `0xFFFF` profile (`conmon-dcl-ffff`) used by the internal telemetry of the controller and the AES67 virtual soundcard.

---

## 2. Offset and Pointer Conventions

To stay consistent with public interoperability documentation:

| Symbol | Meaning | Formula |
| --- | --- | --- |
| `p` | Absolute offset from the first byte of the UDP payload (header included) | `0`-based |
| `c` | Offset into ARC / CMC / DBCP content (after the 10-byte header) | `c = p - 10` |
| `r` | Offset into the ConMon record (starting at the revision word) | `r = p - 24` |
| `ptr` | Big-endian `u16` pointer | Always absolute offset `p` (`0` = absent) |

All multi-byte numeric fields are **big-endian (network byte order)**.

---

## 3. Reference UDP Ports

| Port | Protocol | Role |
| --- | --- | --- |
| `4440` | ARC | Routing, subscriptions, channel/device names, and audio control commands |
| `4455` | Secondary ARC | Alternate ARC channel |
| `5353` | mDNS / DNS-SD | Discovery (`_netaudio-arc._udp`, etc.) |
| `8700` | ConMon (settings/control) | Control/monitoring settings and telemetry |
| `8702` | ConMon info/status | Status and diagnostic/monitoring traffic |
| `8708` | Heartbeat | Device keepalive |
| `8751` / `8752` | Metering | Controller / multicast metering |
| `8800` | CMC | Connection Management / control service |
| `319` / `320` | PTP | Clock synchronization (event / general) |

Native ports are exposed as constants in `NET_AUDIO_PORTS`; the ports used by local loopback remain `4440` (ARC) and `8700` (ConMon).

---

## 4. ARC Layout Table

| Profile ID | Version (hex) | Description | Header (bytes) | Content Offset (`c`) | Status Offset | Default Port | Pointers | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `arc-legacy-2729` | `0x2729` | Legacy ARC 2.7.x series (firmware `2.7.41`) | `10` | `10` | `8` | `4440` | Absolute (`p`) | Known (decode) |
| `arc-27ff` | `0x27FF` | Default ARC emitted by Dante Control Linux (firmware `2.8.0`) | `10` | `10` | `8` | `4440` | Absolute (`p`) | Default TX/RX |
| `arc-2801` | `0x2801` | ARC 2.8.1 series; fallback for `0x2802..0x2808` | `10` | `10` | `8` | `4440` | Absolute (`p`) | Known (decode) |
| `arc-2809` | `0x2809` | ARC 2.8.9 series; fallback for `0x280A..0x280B` | `10` | `10` | `8` | `4440` | Absolute (`p`) | Known (decode) |
| `arc-280c` | `0x280C` | ARC 2.8.12 series; fallback for `0x280D..0x280E` | `10` | `10` | `8` | `4440` | Absolute (`p`) | Known (decode) |
| `arc-280f` | `0x280F` | ARC 2.8.15 series; fallback for `0x2810..0x28FF` | `10` | `10` | `8` | `4440` | Absolute (`p`) | Known (decode) |

> The known profiles derived from NetAudio are `0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, and `0x280F`. Both the local resolvers and the virtual soundcard share the same profiles and fallback ranges.

**Framing and decoding note:** **request** frames emitted by `build_arc_frame` / `buildArcFrame` use an **8-byte** header (`[version 2B][len 2B][seq 2B][opcode 2B]`, with at least 2 bytes of payload -> total length >= 10 bytes), while **response** frames use a **10-byte** header (`+ status 2B`, with content offset `c = p - 10`). `decodeArcHeader` / `decode_arc_header` and all ARC response decoders (`device name`, `channel count`, `tx channels`, `rx channels`) accept any profile resolved from this table, report `protocolVersion`, `layoutId`, and `layoutFallback`, and reject NACK responses (`status != 0x0000 && status != 0x0001`). Encoders continue to emit `0x27FF` for full backward compatibility.

---

## 5. ConMon Layout Table

| Profile ID | Header (hex) | Description | Header (bytes) | Status Offset | Internal Payload Offset | Native Record Offset (`r`) | Telemetry Port | Related Ports | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `conmon-dcl-ffff` | `0xFFFF` | Dante Control Linux ConMon v1 telemetry (opcode `0x0010`) | `8` | `8` | `10` (`metrics 10..67`, `meter dB 68+`) | `24` *(native ConMon reference only)* | `8700` | `8702` (status), `8800` (CMC) | Active |

> **Technical note on current limits:** local encoding/decoding of internal opcodes (`0x1000..0x3014` on ARC and `0xFFFF / 0x0010` on ConMon) is a unified format used between the Dante Control Linux controller and the AES67 virtual soundcard. In `opcode 0x0010`, byte offset `24` contains `frequencyOffsetPpm` (float scaled by 1000), while `recordOffset = 24` (`r = p - 24`) is retained solely as a conventional reference for native Audinate ConMon packets. The local format is not the native ConMon dialect: `netaudioProtocol.ts` provides a separate validator for that.

---

## 6. Native Audinate Dialect: Validation and Capabilities

`src/utils/netaudioProtocol.ts` is a pure module (no Node/DOM dependencies) providing reference helpers derived from NetAudio, without transmitting over the network:

- **Firmware -> protocol mapping:** `arcProtocolFromFirmware` uses the nibble layout `(major << 12) | (minor << 8) | patch` clamped to `15.15.255`, then `knownArcProtocol` selects the highest known profile `<=` that identifier, falling back to `0x27FF` for invalid input. Examples: `2.8.1 -> 0x2801`, `2.8.9 -> 0x2809`, `2.8.12 -> 0x280C`, `2.8.15 -> 0x280F`, `2.9.0 -> 0x280F`, `4.2.1 -> 0x280F`.
- **Capabilities:** `arcProtocolCapabilities` and `transmitFlowInventoryProtocols` distinguish modern devices (`0x2809`, `0x280C`, `0x280F`: channel inventory in pages of `32`, paged subscriptions, segmented flows) from legacy ones (batches of `16` unhandled, pages of `32` handled; probes and inventory across multiple protocols).
- **Native ARC response envelope (10 bytes):** `inspectNativeArcResponse` checks `[protocol u16][length u16][transaction u16][opcode u16][result u16][body...]`, declared length matching the datagram, expected protocol/opcode, and accepted result. Distinguishes `tooShort`, `lengthMismatch`, `unexpectedProtocol`, `unexpectedOpcode`, and `rejectedResult`; accepts `Success (0x0001)` and `MorePages (0x8112)` by default.
- **Native ConMon envelope (minimum 28 bytes):** `inspectNativeConMonEnvelope` requires protocol `0xFFFF`, matching length, ASCII magic `Audinate` at offset `16..23`, and `u16` opcode at offset `26`; distinguishes `tooShort`, `wrongProtocol`, `lengthMismatch`, `wrongMagic`, and `unexpectedOpcode`.
- **Flow authoring:** `flowAuthoringCapabilities` chooses the segmented family (`0x2601`, `media_local_flow_id`, up to `65535`) if bit `0x1000` of the capability word is set; otherwise the fixed family (`0x2201`, `global_flow_id`, `MAX_LEGACY_FLOW_ID = 32`). Exposed media modes are `native_dante` and `rtp_aes67`.
- **PCM encoding:** `pcmEncodingCapabilities` exposes supported encodings only when the bitmap is complete and includes the current encoding: bit `0x0002 -> PCM16`, `0x0004 -> PCM24`, `0x0008 -> PCM32`; otherwise `supportedEncodings = null`.
- **Protocol constants and helpers:** `NET_AUDIO_PROTOCOLS`, `COMMON_ARC_PROTOCOL_IDS`, `MODERN_ARC_PROTOCOL_IDS`, `DEVICE_SETTINGS_ARC_PROTOCOL_IDS`, `FIXED_RECEIVER_FLOW_PROTOCOL_IDS`, `SUBSCRIPTION_PAGE_CAPACITY = 32`, `LEGACY_SUBSCRIPTION_BATCH_CAPACITY = 16`, `NET_AUDIO_PORTS`, `ARC_RESULT_CODES` (`Success 0x0001`, `Error 0x0022`, `FrontendUnavailable 0x0030`, `MorePages 0x8112`), `arcResultStatus`, `nextMessageId` (16-bit, never 0), `[protocol, opcode]` pair generators (`commonArcProtocolOpcodes`, `deviceSettingsArcProtocolOpcodes`, `modernArcProtocolOpcodes`), `NET_AUDIO_SETTING_IDS` (AES67, sample rate, ns latencies), `MEDIA_TYPE_CODES` (audio 3, video 4), `FLOW_FLAG_BITS` (automatic, persistent, destination, unadvertised), `NET_AUDIO_SERVICE_NAMES`, and `NET_AUDIO_MULTICAST_ADDRESSES`.
- **Settings planning:** `settingsCapabilities`, `audioCapabilityControl`, `redundancyControl` / `redundancyFromFlags` (switched, redundant, split redundant with confirmation and readback), `availability`, `validateFlowSlots`, `validateFlowDestination` (IPv4 multicast destination and valid ports), `sampleRatePullupChoices`, and `reportedSource`.
- **Heartbeat (UDP 8708, multicast `224.0.0.233`):** `parseHeartbeatRecords` requires protocol `0xFFFE`, a `0x20`-byte header, and declared length equal to the datagram; lists 4-byte-aligned `(type u16, bytes)` records. `parseHeartbeatDeviceExtendedUniqueIdentifier` / `parseHeartbeatIdentity` extract the EUI-64 (offset `8..16`, lowercase hex) only when non-zero and not all `0xFF`.
- **Monitoring:** `monitoringPayload(record, minimum)` validates total length, sub-header, and payload length and returns the offset of the first usable byte.

### Flow Parsers

All return `null` on malformed input (inconsistent length, unexpected protocol/opcode/result, out-of-range pointers, duplicate or zero IDs).

- **Fixed TX pages (`parseTxFlowPage` / `parseTxFlowPageWithCapacity`):** `u16` pointer table after the 10-byte header, records containing flow number, flags, sample rate, metadata, encoding, destinations, channels, and optional extension (frames per packet, media class, NUL-terminated name); `flow_type` multicast/unicast/unknown and `media_mode` `native_dante` (1) / `rtp_aes67` (3).
- **Modern TX flow status (`parseTransmitterFlowStatusPage`, `0x2600`):** accepted for protocols `0x2809`, `0x280C`, `0x280F` with result `Success`; exposes `maximum_flow_slots`, `reported_flow_count`, flows, and `unparsed_records`.
- **Modern RX flow status (`parseModernArcReceiverFlowStatusPage`, `0x3600`):** accepted for `0x2809`/`0x280C`/`0x280F` with `Success` or `MorePages`; directory sized to `maximum_flow_slots` and table of reported records. Audio rows (`0x1422`, 84 bytes), extended rows (`0x1626`, 92 bytes), and **segmented video** rows, with `page_disposition` and `flows`.
- **Legacy RX pages (`parseReceiverFlowPage`, `0x3200`, protocols `0x2729`/`0x2801`/`0x2809`/`0x280C`/`0x280F`):** protocol `0x27FF` must be normalized to `0x2729` before parsing. Each entry is either a fixed 48-byte record (`flags & 0x4000`, with external RTP identity only if transport is 3) or a short variable record with bitmap, status descriptor, and `effective_subscription_identities`.
- **Paged inventory (`FlowInventory`):** state machine by direction (`transmitter`/`receiver`), family (`fixed`/`segmented`), and protocol, with a page limit of `1..256`; exposes `snapshot()` and `state()` with the next command and any partial inventory. Rejects pages past the limit, malformed envelopes, protocol switches (allowed only as a downgrade on the first page of a fixed RX inventory), layout or capacity changes, zero/repeated/out-of-range IDs, non-progressing pages, and overflow at `0xFFFF`; a rejected page does not mutate state.

### Current Limitations

- The library is covered by `src/utils/netaudioProtocol.test.ts` (25 tests) but is **not yet wired to the server or UI**: it is only imported by tests.
- No native commands are sent to commercial hardware; local encoders and decoders remain those of the loopback dialect (`src/utils/danteWire.ts`, `wire.hpp`, `danteWireLite.ts`).
- Session/transaction IDs are handled as 16-bit integers (`nextMessageId`); 64-bit fields in native envelopes are not yet exposed as `BigInt`.
- Still to be ported: `0x2601` multicast flow creation parser, `findings.rs`, response parsers for device/identity/network/receiver ranges/clock/ConMon, channel status `0x2400`/`0x3400`, name reconciliation `0x2438`, and transmit channel capabilities `0x2032`. This list is also tracked in [CREDITS.md](CREDITS.md#netaudio-ideas-not-yet-ported).

---

## 7. Controller and Live Feed Reliability

- **Per-device scheduler (`src/server/deviceRequestQueue.ts`):** `sendArcExchange` queues requests by `ip:port` destination, with a maximum of `4` in-flight and `64` pending requests per device. High-priority requests overtake queued low-priority requests while preserving FIFO within the same priority; background discovery, subnet probes, and telemetry polling use low priority, while user commands remain high. Timeouts and aborts while queued remove work before dispatch; a full queue rejects without occupying a slot.
- **`/ws/live` feed (`src/server/systemRoutes.ts`):** WebSocket ping heartbeat to clients silent for `15 s`, closure of clients without traffic for `45 s`, cleanup of non-writable sockets, and an anti-overlap guard on telemetry polling.
- **Telemetry/event separation (`src/utils/liveWsFeed.ts`, `SystemHubView.tsx`):** `telemetry` frames update only the summary state; significant events remain in the log (up to `32` entries), with HTTP fallback and reconnection unchanged.

---

## 8. Credits and Interoperability References

- **NetAudio / `chris-ritsen/network-audio-controller`** - Author: **Chris Ritsen**  
  Repository: <https://github.com/chris-ritsen/network-audio-controller>  
  License: **Unlicense** (public domain)  
  *Contribution:* fallback to the nearest known layout version `<=` the advertised version, complete ARC profile catalog (`0x2729`, `0x27FF`, `0x2801`, `0x2809`, `0x280C`, `0x280F`), nibble firmware mapping, capabilities and pagination, native ARC/ConMon envelope validation, flow authoring families and PCM bitmaps, TX/RX flow parsers (including segmented video records), heartbeat/EUI-64, `monitoringPayload`, and the `FlowInventory` state machine, as well as the inspiration for the priority scheduler and live feed hardening.

- **OpenVirtualSoundcard (`docs/PROTOCOL.md`)** - Repository: <https://github.com/armio/OpenVirtualSoundcard>  
  Upstream repository license: **GPL-3.0-or-later**  
  *Use in this project:* **documentary informational reference only** (no GPL code copied or derived) for offset conventions (`p`, `c = p - 10`, `r = p - 24`, absolute `u16` pointers), 10-byte ARC header version IDs (`0x2729`, `0x27FF`, `0x2809`), and informational UDP port mapping (`8700`, `8702`, `8800`).

- **Licenses of the 10 native Dante Activator CLI modules (Linux x86_64):** see [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md).

The full list of credits, licenses, limitations, and unported ideas is in [CREDITS.md](CREDITS.md).

*Dante is a registered trademark of Audinate Pty Ltd. This project is independent and not affiliated with Audinate.*
