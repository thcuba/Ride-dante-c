/**
 * Minimal mDNS / DNS-SD responder (RFC 6762) advertising the virtual soundcard as a
 * Dante/AES67 ARC endpoint (`_netaudio-arc._udp.local`).
 *
 * Windows ships its own mDNS responder and does not announce third-party services, so
 * controllers on the LAN could only reach the card by subnet scan. This responder binds
 * UDP 5353 on the configured interface, answers PTR/SRV/TXT/A queries (unicast to the
 * querier's source port, plus multicast for standard port-5353 queriers) and sends
 * unsolicited announcements / goodbye packets.
 */

import dgram from 'node:dgram';
import os from 'node:os';

export const MDNS_MULTICAST_ADDR = '224.0.0.251';
export const MDNS_PORT = 5353;
export const MDNS_SERVICE_NAME = '_netaudio-arc._udp.local';
export const MDNS_META_SERVICE_NAME = '_services._dns-sd._udp.local';
export const MDNS_DEFAULT_TTL_SEC = 120;
export const MDNS_ANNOUNCE_INTERVAL_MS = 60_000;
export const MDNS_DEFAULT_VERSION = '1.0.0';

const DNS_TYPE_A = 1;
const DNS_TYPE_PTR = 12;
const DNS_TYPE_TXT = 16;
const DNS_TYPE_SRV = 33;
const DNS_TYPE_ANY = 255;
const DNS_CLASS_IN = 1;
const DNS_CLASS_MASK = 0x7fff;
const DNS_FLAG_RESPONSE = 0x8000;
const DNS_FLAG_AUTHORITATIVE = 0x0400;
const DNS_HEADER_BYTES = 12;

export interface MdnsResponderOptions {
  /** IPv4 address of the LAN interface to bind and advertise (e.g. 192.168.1.25). */
  bindIp: string;
  deviceName: string;
  arcPort: number;
  conmonPort?: number;
  /** 0 lets the OS pick an ephemeral port (useful for tests). Defaults to 5353. */
  port?: number;
  /** Host label (without `.local`) used as SRV target. Derived from os.hostname() when omitted. */
  hostLabel?: string;
  sampleRate?: number;
  version?: string;
  /** Extra TXT entries overriding the defaults. */
  txt?: Record<string, string>;
  /** Periodic multicast announcement interval; 0 disables timers. */
  announceIntervalMs?: number;
  /** Delays (ms) of the unsolicited announcements sent after startup. */
  initialAnnounceDelaysMs?: number[];
  onWarning?: (message: string) => void;
}

export interface MdnsServiceUpdate {
  deviceName?: string;
  sampleRate?: number;
  version?: string;
}

export interface MdnsQuestion {
  name: string;
  type: number;
  qclass: number;
  unicastResponse: boolean;
}

export interface MdnsRecord {
  name: string;
  type: number;
  ttl: number;
  rdata: Buffer;
}

function isIpv4Address(value: string): boolean {
  const parts = value.trim().split('.');
  if (parts.length !== 4) return false;
  return parts.every((p) => /^\d{1,3}$/.test(p) && Number(p) >= 0 && Number(p) <= 255);
}

function isLoopbackIp(value: string): boolean {
  return value === '127.0.0.1' || value.startsWith('127.');
}

function normalizeName(name: string): string {
  return name.trim().replace(/\.+$/, '').toLowerCase();
}

/** Sanitizes a single mDNS label: no dots, no control characters, at most 63 UTF-8 bytes. */
export function sanitizeMdnsLabel(raw: string, fallback = 'AES67-VSC'): string {
  const cleaned = String(raw ?? '')
    .replace(/[\u0000-\u001f\u007f]/g, ' ')
    .replace(/\./g, '-')
    .replace(/\s+/g, ' ')
    .trim();
  if (!cleaned) return fallback;
  let out = '';
  for (const ch of cleaned) {
    if (Buffer.byteLength(out + ch, 'utf8') > 63) break;
    out += ch;
  }
  return out || fallback;
}

export function defaultMdnsHostLabel(): string {
  let host = '';
  try {
    host = os.hostname();
  } catch {
    host = '';
  }
  const slug = host
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, '-')
    .replace(/^-+|-+$/g, '');
  return (slug || 'aes67-vsc').slice(0, 63).replace(/-+$/, '') || 'aes67-vsc';
}

/** Encodes a dotted DNS name as uncompressed wire labels terminated by the root label. */
export function encodeDnsName(name: string): Buffer {
  const parts: Buffer[] = [];
  for (const label of name.split('.')) {
    const trimmed = label.trim();
    if (!trimmed) continue;
    const raw = Buffer.from(trimmed, 'utf8');
    const len = Math.min(raw.length, 63);
    parts.push(Buffer.from([len]), raw.subarray(0, len));
  }
  parts.push(Buffer.from([0]));
  return Buffer.concat(parts);
}

/** Reads a DNS name starting at `startOffset`, following compression pointers. */
export function decodeDnsName(
  bytes: Buffer,
  startOffset: number
): { name: string; nextOffset: number } {
  const labels: string[] = [];
  let offset = startOffset;
  let nextOffset = startOffset;
  let jumped = false;
  let guard = 0;

  while (offset < bytes.length && guard++ < 64) {
    const len = bytes[offset];
    if (len === 0) {
      if (!jumped) nextOffset = offset + 1;
      break;
    }
    if ((len & 0xc0) === 0xc0) {
      if (offset + 1 >= bytes.length) break;
      const ptr = ((len & 0x3f) << 8) | bytes[offset + 1];
      if (!jumped) nextOffset = offset + 2;
      offset = ptr;
      jumped = true;
      continue;
    }
    const end = offset + 1 + len;
    if (end > bytes.length) break;
    labels.push(bytes.toString('utf8', offset + 1, end));
    offset = end;
    if (!jumped) nextOffset = offset;
  }

  return { name: labels.join('.'), nextOffset };
}

/**
 * Parses the question section of an mDNS query. Returns `null` for malformed packets,
 * and `isResponse: true` for packets that answer instead of asking.
 */
export function parseMdnsQuery(
  bytes: Buffer
): { id: number; isResponse: boolean; questions: MdnsQuestion[] } | null {
  if (bytes.length < DNS_HEADER_BYTES) return null;
  const id = bytes.readUInt16BE(0);
  const flags = bytes.readUInt16BE(2);
  if ((flags & DNS_FLAG_RESPONSE) !== 0) return { id, isResponse: true, questions: [] };
  const opcode = (flags >> 11) & 0x0f;
  if (opcode !== 0) return { id, isResponse: false, questions: [] };
  const qdCount = bytes.readUInt16BE(4);
  const questions: MdnsQuestion[] = [];
  let offset = DNS_HEADER_BYTES;
  for (let i = 0; i < Math.min(qdCount, 64); i++) {
    if (offset >= bytes.length) break;
    const { name, nextOffset } = decodeDnsName(bytes, offset);
    offset = nextOffset;
    if (offset + 4 > bytes.length) break;
    const type = bytes.readUInt16BE(offset);
    const rawClass = bytes.readUInt16BE(offset + 2);
    offset += 4;
    const qclass = rawClass & DNS_CLASS_MASK;
    if (qclass !== DNS_CLASS_IN) continue;
    const unicastResponse = (rawClass & 0x8000) !== 0;
    questions.push({ name, type, qclass, unicastResponse });
  }
  return { id, isResponse: false, questions };
}

function encodeTxtEntries(entries: Record<string, string>): Buffer {
  const parts: Buffer[] = [];
  for (const [key, value] of Object.entries(entries)) {
    const raw = Buffer.from(`${key}=${value}`, 'utf8');
    const chunk = raw.subarray(0, 255);
    parts.push(Buffer.from([chunk.length]), chunk);
  }
  if (parts.length === 0) parts.push(Buffer.from([0]));
  return Buffer.concat(parts);
}

function encodeRecord(record: MdnsRecord): Buffer {
  const name = encodeDnsName(record.name);
  const fixed = Buffer.alloc(10);
  fixed.writeUInt16BE(record.type, 0);
  fixed.writeUInt16BE(DNS_CLASS_IN, 2);
  fixed.writeUInt32BE(Math.max(0, Math.min(0xffffffff, Math.round(record.ttl))) >>> 0, 4);
  fixed.writeUInt16BE(record.rdata.length, 8);
  return Buffer.concat([name, fixed, record.rdata]);
}

/** Builds a DNS response frame (authoritative answer, question section not echoed). */
export function buildMdnsResponse(id: number, records: MdnsRecord[]): Buffer {
  const header = Buffer.alloc(DNS_HEADER_BYTES);
  header.writeUInt16BE(id & 0xffff, 0);
  header.writeUInt16BE(DNS_FLAG_RESPONSE | DNS_FLAG_AUTHORITATIVE, 2);
  header.writeUInt16BE(0, 4);
  header.writeUInt16BE(records.length, 6);
  header.writeUInt16BE(0, 8);
  header.writeUInt16BE(0, 10);
  return Buffer.concat([header, ...records.map(encodeRecord)]);
}

/** Builds a single-question mDNS query (PTR by default), optionally with compression-free encoding. */
export function buildMdnsQuery(
  name: string,
  type: number = DNS_TYPE_PTR,
  options: { id?: number; qclass?: number; unicastResponse?: boolean } = {}
): Buffer {
  const header = Buffer.alloc(DNS_HEADER_BYTES);
  header.writeUInt16BE((options.id ?? 0) & 0xffff, 0);
  header.writeUInt16BE(0, 2);
  header.writeUInt16BE(1, 4);
  const tail = Buffer.alloc(4);
  tail.writeUInt16BE(type, 0);
  tail.writeUInt16BE(((options.unicastResponse ? 0x8000 : 0) | (options.qclass ?? DNS_CLASS_IN)) & 0xffff, 2);
  return Buffer.concat([header, encodeDnsName(name), tail]);
}

export { DNS_TYPE_A, DNS_TYPE_PTR, DNS_TYPE_TXT, DNS_TYPE_SRV, DNS_TYPE_ANY };

export class MdnsResponder {
  private readonly bindIp: string;
  private readonly requestedPort: number;
  private boundPort = 0;
  private readonly hostLabel: string;
  private readonly arcPort: number;
  private readonly conmonPort: number;
  private version: string;
  private readonly extraTxt: Record<string, string>;
  private readonly announceIntervalMs: number;
  private readonly initialAnnounceDelaysMs: number[];
  private readonly onWarning: (message: string) => void;

  private deviceName: string;
  private sampleRate: number;
  private socket: dgram.Socket | null = null;
  private listening = false;
  private lastQuerier: { address: string; port: number } | null = null;
  private announceTimer: NodeJS.Timeout | null = null;
  private initialAnnounceTimers: NodeJS.Timeout[] = [];

  constructor(options: MdnsResponderOptions) {
    const rawIp = (options.bindIp ?? '').trim();
    this.bindIp = isIpv4Address(rawIp) ? rawIp : '0.0.0.0';
    const requested = Number(options.port ?? MDNS_PORT);
    this.requestedPort =
      Number.isInteger(requested) && requested >= 0 && requested <= 65535 ? requested : MDNS_PORT;
    this.hostLabel = sanitizeMdnsLabel(options.hostLabel ?? defaultMdnsHostLabel(), 'aes67-vsc').toLowerCase();
    this.deviceName = options.deviceName;
    this.sampleRate = Number.isFinite(options.sampleRate) ? Number(options.sampleRate) : 48000;
    this.version = options.version?.trim() || MDNS_DEFAULT_VERSION;
    this.arcPort = options.arcPort;
    this.conmonPort = options.conmonPort ?? 8700;
    this.extraTxt = { ...(options.txt ?? {}) };
    this.announceIntervalMs = options.announceIntervalMs ?? MDNS_ANNOUNCE_INTERVAL_MS;
    this.initialAnnounceDelaysMs = options.initialAnnounceDelaysMs ?? [0, 1000, 3000];
    this.onWarning = options.onWarning ?? (() => undefined);
  }

  public get isListening(): boolean {
    return this.listening && Boolean(this.socket);
  }

  public get port(): number {
    return this.boundPort || this.requestedPort;
  }

  public get address(): string {
    return this.bindIp;
  }

  public get hostFqdn(): string {
    return `${this.hostLabel}.local`;
  }

  public get instanceFqdn(): string {
    return `${this.instanceLabel()}.${MDNS_SERVICE_NAME}`;
  }

  private instanceLabel(deviceName = this.deviceName): string {
    return sanitizeMdnsLabel(deviceName);
  }

  private buildTxt(): Record<string, string> {
    return {
      txtvers: '1',
      mf: 'AES67 Virtual Soundcard',
      model: 'Virtual Soundcard',
      prod_name: 'AES67 Virtual Soundcard',
      rate: String(this.sampleRate),
      conmon: String(this.conmonPort),
      version: this.version,
      router_vers: this.version,
      arcp_vers: this.version,
      ...this.extraTxt,
    };
  }

  /** Builds the PTR/SRV/TXT/A record set for the current identity (or an overridden one). */
  public buildRecords(
    ttl: number,
    override?: { deviceName?: string; hostLabel?: string; arcPort?: number }
  ): MdnsRecord[] {
    const label = this.instanceLabel(override?.deviceName ?? this.deviceName);
    const instanceFqdn = `${label}.${MDNS_SERVICE_NAME}`;
    const hostFqdn = `${override?.hostLabel ?? this.hostLabel}.local`;
    const arcPort = override?.arcPort ?? this.arcPort;

    const srvTarget = encodeDnsName(hostFqdn);
    const srvRdata = Buffer.alloc(6 + srvTarget.length);
    srvRdata.writeUInt16BE(0, 0);
    srvRdata.writeUInt16BE(0, 2);
    srvRdata.writeUInt16BE(Math.max(0, Math.min(65535, Math.round(arcPort))), 4);
    srvTarget.copy(srvRdata, 6);

    const records: MdnsRecord[] = [
      { name: MDNS_SERVICE_NAME, type: DNS_TYPE_PTR, ttl, rdata: encodeDnsName(instanceFqdn) },
      { name: instanceFqdn, type: DNS_TYPE_SRV, ttl, rdata: srvRdata },
      { name: instanceFqdn, type: DNS_TYPE_TXT, ttl, rdata: encodeTxtEntries(this.buildTxt()) },
    ];

    if (this.bindIp !== '0.0.0.0') {
      records.push({
        name: hostFqdn,
        type: DNS_TYPE_A,
        ttl,
        rdata: Buffer.from(this.bindIp.split('.').map((p) => Number(p) & 0xff)),
      });
    }
    return records;
  }

  public start(): Promise<boolean> {
    if (this.socket) return Promise.resolve(this.listening);
    return new Promise((resolve) => {
      const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
      let settled = false;
      const finish = (ok: boolean) => {
        if (!settled) {
          settled = true;
          resolve(ok);
        }
      };

      sock.on('error', (err) => {
        this.clearAnnouncements();
        if (!settled) {
          this.onWarning(`mDNS UDP ${this.requestedPort} (${this.bindIp}): ${err.message}`);
          this.listening = false;
          if (this.socket === sock) {
            this.socket = null;
            this.boundPort = 0;
          }
          try {
            sock.close();
          } catch {
            // ignore
          }
          finish(false);
          return;
        }
        // Socket was already bound: report the failure and release it so a restart
        // cannot silently keep a dead responder.
        if (this.socket === sock) {
          this.onWarning(`mDNS UDP ${this.boundPort || this.requestedPort} (${this.bindIp}): ${err.message}`);
          const querier = this.lastQuerier;
          this.lastQuerier = null;
          this.socket = null;
          this.listening = false;
          this.boundPort = 0;
          void this.sendGoodbyeAndClose(sock, querier);
        }
      });

      sock.on('message', (msg, rinfo) => {
        try {
          this.handleQuery(msg, rinfo);
        } catch {
          // Malformed packets are ignored, never fatal.
        }
      });

      sock.bind(this.requestedPort, this.bindIp, () => {
        try {
          this.boundPort = sock.address().port;
        } catch {
          this.boundPort = this.requestedPort;
        }
        this.socket = sock;
        this.listening = true;
        this.configureMulticast(sock);
        this.scheduleAnnouncements();
        finish(true);
      });
    });
  }

  private configureMulticast(sock: dgram.Socket): void {
    try {
      sock.setMulticastTTL(255);
    } catch {
      // ignore
    }
    try {
      sock.setMulticastLoopback(true);
    } catch {
      // ignore
    }
    if (isLoopbackIp(this.bindIp)) return;
    try {
      if (this.bindIp === '0.0.0.0') {
        sock.addMembership(MDNS_MULTICAST_ADDR);
      } else {
        sock.setMulticastInterface(this.bindIp);
        sock.addMembership(MDNS_MULTICAST_ADDR, this.bindIp);
      }
    } catch (err) {
      this.onWarning(
        `mDNS multicast ${MDNS_MULTICAST_ADDR} su ${this.bindIp}: ${(err as Error).message}`
      );
    }
  }

  private scheduleAnnouncements(): void {
    for (const delay of this.initialAnnounceDelaysMs) {
      const timer = setTimeout(
        () => {
          if (this.socket) {
            this.sendMulticast(buildMdnsResponse(0, this.buildRecords(MDNS_DEFAULT_TTL_SEC)));
          }
        },
        Math.max(0, delay)
      );
      timer.unref?.();
      this.initialAnnounceTimers.push(timer);
    }
    if (this.announceIntervalMs > 0) {
      this.announceTimer = setInterval(() => {
        if (this.socket) {
          this.sendMulticast(buildMdnsResponse(0, this.buildRecords(MDNS_DEFAULT_TTL_SEC)));
        }
      }, this.announceIntervalMs);
      this.announceTimer.unref?.();
    }
  }

  private clearAnnouncements(): void {
    for (const timer of this.initialAnnounceTimers) clearTimeout(timer);
    this.initialAnnounceTimers = [];
    if (this.announceTimer) {
      clearInterval(this.announceTimer);
      this.announceTimer = null;
    }
  }

  private sendMulticast(packet: Buffer): void {
    const sock = this.socket;
    if (!sock || isLoopbackIp(this.bindIp)) return;
    try {
      sock.send(packet, MDNS_PORT, MDNS_MULTICAST_ADDR, () => {
        // Best-effort announcement.
      });
    } catch {
      // ignore
    }
  }

  private handleQuery(msg: Buffer, rinfo: dgram.RemoteInfo): void {
    const parsed = parseMdnsQuery(msg);
    if (!parsed || parsed.isResponse) return;

    const instanceKey = normalizeName(this.instanceFqdn);
    const hostKey = normalizeName(this.hostFqdn);
    let serviceWanted = false;
    let metaWanted = false;

    for (const q of parsed.questions) {
      const name = normalizeName(q.name);
      if (name === MDNS_SERVICE_NAME) {
        if (q.type === DNS_TYPE_PTR || q.type === DNS_TYPE_ANY) serviceWanted = true;
      } else if (name === instanceKey) {
        if (q.type === DNS_TYPE_SRV || q.type === DNS_TYPE_TXT || q.type === DNS_TYPE_ANY) {
          serviceWanted = true;
        }
      } else if (name === hostKey) {
        if (q.type === DNS_TYPE_A || q.type === DNS_TYPE_ANY) serviceWanted = true;
      } else if (name === MDNS_META_SERVICE_NAME) {
        if (q.type === DNS_TYPE_PTR || q.type === DNS_TYPE_ANY) metaWanted = true;
      }
    }

    if (!serviceWanted && !metaWanted) return;

    const records: MdnsRecord[] = [];
    if (metaWanted) {
      records.push({
        name: MDNS_META_SERVICE_NAME,
        type: DNS_TYPE_PTR,
        ttl: MDNS_DEFAULT_TTL_SEC,
        rdata: encodeDnsName(MDNS_SERVICE_NAME),
      });
    }
    if (serviceWanted) records.push(...this.buildRecords(MDNS_DEFAULT_TTL_SEC));

    const response = buildMdnsResponse(parsed.id, records);
    const sock = this.socket;
    if (!sock) return;
    this.lastQuerier = { address: rinfo.address, port: rinfo.port };
    // Controllers (and other raw UDP queriers) listen on an ephemeral port: reply directly.
    sock.send(response, rinfo.port, rinfo.address, () => {
      // Best-effort reply.
    });
    // Standard mDNS queriers (Avahi, Bonjour) ask from port 5353 and expect the multicast answer.
    if (rinfo.port === MDNS_PORT) this.sendMulticast(response);
  }

  /** Updates the advertised identity and re-announces (goodbye for the old instance name). */
  public update(patch: MdnsServiceUpdate): void {
    const prevDeviceName = this.deviceName;
    const prevSampleRate = this.sampleRate;
    const prevVersion = this.version;

    if (patch.deviceName !== undefined) this.deviceName = patch.deviceName;
    if (patch.sampleRate !== undefined && Number.isFinite(patch.sampleRate)) {
      this.sampleRate = Number(patch.sampleRate);
    }
    if (patch.version !== undefined) this.version = patch.version.trim() || MDNS_DEFAULT_VERSION;

    const instanceChanged =
      this.instanceLabel(prevDeviceName) !== this.instanceLabel(this.deviceName);
    const txtChanged = prevSampleRate !== this.sampleRate || prevVersion !== this.version;
    if (!instanceChanged && !txtChanged) return;
    if (!this.socket) return;

    if (instanceChanged) {
      const oldInstance = `${this.instanceLabel(prevDeviceName)}.${MDNS_SERVICE_NAME}`;
      this.sendMulticast(
        buildMdnsResponse(0, [
          {
            name: MDNS_SERVICE_NAME,
            type: DNS_TYPE_PTR,
            ttl: 0,
            rdata: encodeDnsName(oldInstance),
          },
          ...this.buildRecords(0, { deviceName: prevDeviceName }),
        ])
      );
    }
    this.sendMulticast(buildMdnsResponse(0, this.buildRecords(MDNS_DEFAULT_TTL_SEC)));
  }

  /** Goodbye packet (TTL 0) for the currently advertised instance. */
  public buildGoodbye(deviceName = this.deviceName): Buffer {
    const label = this.instanceLabel(deviceName);
    return buildMdnsResponse(0, [
      {
        name: MDNS_SERVICE_NAME,
        type: DNS_TYPE_PTR,
        ttl: 0,
        rdata: encodeDnsName(`${label}.${MDNS_SERVICE_NAME}`),
      },
      ...this.buildRecords(0, { deviceName }),
    ]);
  }

  private sendGoodbyeAndClose(sock: dgram.Socket, querier: { address: string; port: number } | null): Promise<void> {
    const goodbye = this.buildGoodbye();
    const sendOnce = (port: number, address: string) =>
      new Promise<void>((resolve) => {
        let done = false;
        const finish = () => {
          if (!done) {
            done = true;
            resolve();
          }
        };
        const fallback = setTimeout(finish, 150);
        fallback.unref?.();
        try {
          sock.send(goodbye, port, address, () => {
            clearTimeout(fallback);
            finish();
          });
        } catch {
          clearTimeout(fallback);
          finish();
        }
      });
    return (async () => {
      // Notify the last raw querier directly, then multicast (skipped on loopback).
      if (querier) await sendOnce(querier.port, querier.address);
      if (!isLoopbackIp(this.bindIp)) await sendOnce(MDNS_PORT, MDNS_MULTICAST_ADDR);
      try {
        sock.close();
      } catch {
        // ignore
      }
    })();
  }

  /** Sends the goodbye announcement and closes the socket. Safe to call multiple times. */
  public close(): Promise<void> {
    this.clearAnnouncements();
    const sock = this.socket;
    const querier = this.lastQuerier;
    this.lastQuerier = null;
    this.socket = null;
    this.listening = false;
    this.boundPort = 0;
    if (!sock) return Promise.resolve();
    return this.sendGoodbyeAndClose(sock, querier);
  }
}
