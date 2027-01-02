# Security and Validation

- No arbitrary UDP forwarding: the server enforces a strict allowlist of ARC opcodes and validates every parameter (RFC device names, channel labels without `@`, sample rate, encoding, latencies, 4-digit PIN, ports `1024-65535`).
- Allowed network destinations:
  - **Dante ARC / ConMon unicast:** private RFC1918 LAN (`10.x`, `172.16-31.x`, `192.168.x`), Dante link-local (`169.254.x.x` excluding `169.254.169.254`), and loopback (`127.0.0.1`).
  - **AES67 / Dante multicast:** `239.x.x.x` only.
  - Public IPs, `0.0.0.0`, broadcast addresses, and cloud metadata endpoints are rejected with `HTTP 400`.
- No command execution via shell strings: system tools are invoked only with `execFile` and fixed/sanitized arguments.
- Update endpoints accept installs only from loopback and verify official URLs and SHA-256 digests (see [UPDATES.md](UPDATES.md)).

## Protocol Helpers

`src/utils/netaudioProtocol.ts` is a pure decoding, validation, and planning module: it performs no I/O, opens no sockets, and sends no commands to devices. Parsers reject malformed input (inconsistent lengths, out-of-range pointers, duplicate or zero IDs, capacities changing during pagination) by returning `null` or explicit error codes; `FlowInventory` does not mutate state when a page is rejected. See [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md) for details.
