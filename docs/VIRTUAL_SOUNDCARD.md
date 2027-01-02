# Standalone AES67 Virtual Soundcard (`packages/virtual-soundcard/`)

The Virtual Soundcard is distributed as a completely decoupled package with zero imports from the main app, its own Express server (port `3001`), its own web console, its own build archive, and its own CI workflow (`vsoundcard-ci.yml`). Module documentation: [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md).

## RFC-3550 RTP Engine (UDP)

Transmits and receives big-endian PCM packets (`L24` / `L16`, `48 kHz` / `96 kHz`, `ptime` `1 ms` / `0.25 ms`).

- **Tx Streams:** selectable source among the native ASIO driver (`native_driver`, default), silence (`0 PCM`), `1 kHz (-20 dBFS)` reference tone, or `Pink Noise (-20 dBFS)`, with RFC-4566 SDP copy support.
- **Rx Streams:** received/lost/out-of-order packet counters, RFC-3550 jitter (`us`), measured bandwidth (`Mbps`), and **Peak/RMS dBFS levels computed from real PCM bytes**.

## SAP/SDP Announcements and Discovery (`UDP 9875`, `239.255.255.255`)

Periodic RFC-2974 announcements, cancellation packet (`T=1`) sent on stop, decoding of network streams, and quick subscription via `Receive Stream`.

## Optional Dante ARC/ConMon Bridge (`:4440` / `:8700`)

Exposes the virtual soundcard as an external Dante node that `Dante Control Linux` can discover and route to over real UDP (`Subnet Discovery` or `Connect Node IP`).

### mDNS/DNS-SD Announcement (`_netaudio-arc._udp.local`, `UDP 5353`)

When the ARC bridge is active, the soundcard runs an embedded mDNS responder (`src/mdnsResponder.ts`) on the configured `bindIp`:

- answers PTR/SRV/TXT/A queries (and `_services._dns-sd._udp.local`) with `PTR`, `SRV` (port `danteArcPort`, target `<host>.local`), `TXT` (`txtvers`, `mf`, `model`, `prod_name`, `rate`, `conmon`, `version`/`router_vers`/`arcp_vers`), and `A` (address `bindIp`; omitted if bound to wildcard `0.0.0.0`);
- replies in unicast to the querier's source port (required for the Node controller's raw browse, which listens on an ephemeral port) and in multicast when the query originates from `UDP 5353`;
- sends spontaneous announcements at startup and periodically (`60 s`), refreshes the announcement on device rename (`SET_DEVICE_NAME`), and sends a TTL `0` goodbye on stop;
- a bind error (e.g., port already in use) is non-fatal: it is reported in `warnings` and the status exposes `mdnsListening: false`, `mdnsInstanceName: null`;
- variables: `VSOUNDCARD_MDNS_PORT` (alternate port, default `5353`), `VSOUNDCARD_APP_VERSION` (advertised version). On Windows, the firewall must allow inbound UDP `5353` on the local subnet (rule added by the installer).

Without this announcement, a remote controller (e.g., Raspberry Pi) can only detect the soundcard via `Subnet Discovery`/direct ARC scan or `Connect Node IP`.

## Linux Integration

Automatic host detection for `pipewire`, `pw-cli`, `pactl`, `jackd`, `aplay`, `arecord`, `ptp4l`, and the `snd_aloop` and `ravenna_lkm` kernel modules, with export and download of:

- `50-aes67-vsoundcard.conf` (`PipeWire` `module-rtp-sink` / `module-rtp-source`)
- `aes67-daemon.json` (`aes67-linux-daemon` / RAVENNA ALSA kernel driver)
- `aes67-ptp4l.cfg` (PTPv2 IEEE 1588-2008)

## Updates

The standalone virtual soundcard provides the same **Update** button and endpoints as the main app, independently (see [UPDATES.md](UPDATES.md)).

## Local Discovery and Windows

- **Windows 10/11 and Linux:** the controller queries the virtual soundcard via local HTTP (`VSOUNDCARD_URL`, default `http://127.0.0.1:3001`) in addition to the real ARC/ConMon probe; the soundcard appears in *Subnet Discovery* as `local-http` even when multicast/mDNS does not cross the LAN or firewall. From another LAN host (e.g., Raspberry Pi), the soundcard is found by mDNS discovery (`discoveredVia: "mdns-raw"`) thanks to the embedded responder, provided the soundcard is listening on the LAN address (`bindIp` other than `127.0.0.1`) and UDP `5353` is not blocked.
- **Automatic clock:** clocking is PTP network-based (BMCA) with `mode: automatic_ptp_network`; the PTP domain is 0-127. There is no manual source selector: only the **Preferred Leader** and **Sync to External** preferences are configured, sent by the controller via `SET_CLOCK_CONFIG` (wire format: 8-byte header + `[0x00, 0x00, flags, domain, priority1, 0x00]`, flags@10 bit0=Preferred Leader bit1=Sync to External, domain@11, priority1@12).
- **Clock honesty:** if no PTP stack (`ptp4l`/linuxptp) is running on the host, the status reports `ptpStackAvailable: false` and `ptpLocked: false`: the soundcard does not claim an unverified hardware lock.
- **Native ASIO (default):** the default profile uses the project driver `Dante Virtual Soundcard ASIO` / `native_dante_vs` (24-bit, 512 samples). The Windows installer bundles `dante_vsc_asio.dll` and registers it with `regsvr32` (COM + `HKLM\SOFTWARE\ASIO`). Actually installed ASIO drivers are read from the registry: if the native driver is not registered, the status reports this with installation instructions. When the soundcard starts with the native driver selected, the **native RTP-ASIO bridge** starts automatically:
  - the soundcard listens on a local UDP socket for DAW render (default `127.0.0.1:47120`) and sends capture to the DLL from an ephemeral local socket to `127.0.0.1:47121` (default), writing `%LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json` (keys `backend: "aes67"`, `tx_host`, `tx_port`, `rx_port`, `payload: "l24"`, `input_channels`, `output_channels`, `sample_rate`, `format`, `buffer_size`, `ssrc`) which the DLL reads on DAW startup;
  - **DAW render -> RTP Tx:** L24 RTP packets (PT 96) sent by the DLL are decoded and queued into every Tx stream whose source is `native_driver`; the 1 ms timer consumes the samples and transmits them on the AES67 stream;
  - **RTP Rx -> DAW capture:** every received RTP payload (PT 96) is re-encoded as L24 and forwarded to the DLL's listening socket (`rx_port`), making it available to the DAW;
  - ports can be overridden with `VSOUNDCARD_ASIO_RENDER_PORT` / `VSOUNDCARD_ASIO_CAPTURE_PORT` and the config file path with `DANTE_ASIO_CONFIG`; the DLL can also be configured via `DANTE_ASIO_*` variables (which take precedence over the file). Without the soundcard running or without a config file, the DLL stays on the `loopback` backend.
  - **Declared limitations:** no clock/rate adaptation between the DAW and the soundcard (the DAW must run at the same sample rate as the soundcard; missing Tx or Rx packets produce zeros/silence), the DLL is not Authenticode-signed, there is no PTP, and the bridge covers local loopback only. A saved profile from earlier versions using the FlexASIO default is automatically migrated to the native driver; an explicitly chosen FlexASIO profile remains unchanged, and the `FlexASIO.toml` export is only a legacy third-party alternative (it does not route audio).
- **ASIO/WDM module in `drivers/windows-dante-vsc/`:** the native ASIO 2.3 DLL (`dante_vsc_asio.dll`, registered as `Dante Virtual Soundcard ASIO`, included in the virtual soundcard installer) has `loopback`, `aes67` (unicast RTP UDP L16/L24, used by the RTP-ASIO bridge described above), or `dante` (unicast native Dante media S16/S24/S32 with keepalive, no discovery, control plane, or PTP) backends; the WDM/PortCls WaveRT kernel driver (`.sys` + INF) for virtual endpoints remains experimental. The WDM driver is derived from the Microsoft SysVAD sample (MS-PL, see `drivers/windows-dante-vsc/src/wdm/LICENSE-MS-PL.txt` and `THIRD_PARTY_NOTICES.md`) and includes a kernel-mode RTP/UDP transport via WSK (`dante_transport.cpp`): unicast render to `TxAddress:TxPort`, capture listening on `RxPort`, L16/L24 PCM, static configuration from the registry (`HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters`). The WDM driver is unsigned, has not been loaded or tested at runtime (it builds, `infverif` OK, `Inf2Cat` 0 errors), is not included in the installer, and does not support multicast, SAP/SDP, PTP, or Dante/AES67 discovery. Details in [`drivers/windows-dante-vsc/README.md`](../drivers/windows-dante-vsc/README.md).
- **Persistence:** configuration, clock flags, channel labels, subscriptions, and `wasRunning` are saved to `state.json` in the data directory (`VSOUNDCARD_DATA_DIR`, otherwise `%LOCALAPPDATA%\AES67VirtualSoundcard` on Windows or `~/.aes67-virtual-soundcard`). After a crash/restart the soundcard automatically restarts if it was running (disable with `VSOUNDCARD_AUTOSTART=0`).
- **Unimplemented ARC opcodes:** `SET_SAMPLE_RATE`, `SET_ENCODING`, `SET_LATENCY`, `SET_AES67_CONFIG`, multicast flow configuration, `SET_NETWORK_CONFIG`, `SET_SWITCH_MODE`, `SET_IDENTIFY`, and `SET_DEVICE_LOCK` reply with NACK `0x0002`. Invalid clock commands (domain > 127 or truncated frames) are rejected: the controller returns HTTP 400 without sending a frame and the soundcard replies with NACK.
