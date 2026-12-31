/**
 * Minimal duplicated wire-format and validation helpers for the standalone
 * AES67 Virtual Soundcard package. Keeping this subset internal guarantees
 * zero imports outside `packages/virtual-soundcard`.
 */

export const ARC_OPCODES = {
  GET_CHANNEL_COUNT: 0x1000,
  GET_DEVICE_NAME: 0x1002,
  SET_DEVICE_NAME: 0x1003,
  SET_CLOCK_CONFIG: 0x1200,
  GET_TX_CHANNELS: 0x2000,
  SET_TX_CHANNEL_NAME: 0x2010,
  GET_RX_CHANNELS: 0x3000,
  SET_RX_CHANNEL_NAME: 0x3001,
  ADD_SUBSCRIPTION: 0x3010,
  CLEAR_SUBSCRIPTION: 0x3014,
} as const;

export const CONMON_HEADER = 0xffff;
export const CONMON_TELEMETRY_OPCODE = 0x0010;

/**
 * Isolated mirror of the ARC & ConMon version/layout table with nearest-known-at-or-below fallback.
 * - Fallback strategy inspired by chris-ritsen/network-audio-controller (Unlicense).
 * - Offset conventions (p, c=p-10, r=p-24, absolute u16 pointers) and ARC version IDs
 *   (0x2729, 0x27FF, 0x2801, 0x2809, 0x280C, 0x280F) referenced for interoperability only from
 *   armio/OpenVirtualSoundcard docs/PROTOCOL.md (GPL-3.0-or-later, no GPL code copied).
 * - See docs/PROTOCOL_LAYOUTS.md for full details and credits.
 */
export interface ArcLayoutProfile {
  readonly version: number;
  readonly id: string;
  readonly label: string;
  readonly headerBytes: number;
  readonly contentOffset: number;
  readonly statusOffset: number;
  readonly defaultPort: number;
}

export interface ConMonLayoutProfile {
  readonly header: number;
  readonly id: string;
  readonly label: string;
  readonly headerBytes: number;
  readonly statusOffset: number;
  /** Native Audinate ConMon reference (r = p - 24); internal opcode 0x0010 payload starts at p = 10. */
  readonly recordOffset: number;
  readonly defaultPort: number;
  readonly statusPort: number;
  readonly cmcPort: number;
}

export interface ResolvedLayout<T> {
  readonly profile: T;
  readonly advertisedVersion: number;
  readonly exact: boolean;
  readonly fallback: boolean;
}

export const ARC_LAYOUT_PROFILES: readonly ArcLayoutProfile[] = [
  {
    version: 0x2729,
    id: 'arc-legacy-2729',
    label: 'ARC 0x2729 (legacy 2.7.x)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
  {
    version: 0x27ff,
    id: 'arc-27ff',
    label: 'ARC 0x27FF (Dante Control Linux default)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
  {
    version: 0x2801,
    id: 'arc-2801',
    label: 'ARC 0x2801 (2.8.1)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
  {
    version: 0x2809,
    id: 'arc-2809',
    label: 'ARC 0x2809 (2.8.x)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
  {
    version: 0x280c,
    id: 'arc-280c',
    label: 'ARC 0x280C (2.8.12)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
  {
    version: 0x280f,
    id: 'arc-280f',
    label: 'ARC 0x280F (2.8.15)',
    headerBytes: 10,
    contentOffset: 10,
    statusOffset: 8,
    defaultPort: 4440,
  },
] as const;

export const CONMON_LAYOUT_PROFILES: readonly ConMonLayoutProfile[] = [
  {
    header: 0xffff,
    id: 'conmon-dcl-ffff',
    label: 'ConMon 0xFFFF (Dante Control Linux telemetry v1)',
    headerBytes: 8,
    statusOffset: 8,
    recordOffset: 24,
    defaultPort: 8700,
    statusPort: 8702,
    cmcPort: 8800,
  },
] as const;

export function resolveArcLayout(versionWord: number): ResolvedLayout<ArcLayoutProfile> | undefined {
  if (!Number.isInteger(versionWord) || versionWord < 0x2700 || versionWord > 0x28ff) return undefined;
  let candidate: ArcLayoutProfile | undefined;
  for (const entry of ARC_LAYOUT_PROFILES) {
    if (entry.version === versionWord) {
      return { profile: entry, advertisedVersion: versionWord, exact: true, fallback: false };
    }
    if (entry.version <= versionWord && (!candidate || entry.version > candidate.version)) {
      candidate = entry;
    }
  }
  if (!candidate) return undefined;
  return { profile: candidate, advertisedVersion: versionWord, exact: false, fallback: true };
}

export function resolveConMonLayout(headerWord: number): ResolvedLayout<ConMonLayoutProfile> | undefined {
  if (!Number.isInteger(headerWord) || headerWord < 0 || headerWord > 0xffff) return undefined;
  for (const entry of CONMON_LAYOUT_PROFILES) {
    if (entry.header === headerWord) {
      return { profile: entry, advertisedVersion: headerWord, exact: true, fallback: false };
    }
  }
  return undefined;
}

export interface ConMonTelemetryData {
  temperatureC: number;
  uptimeHours: number;
  offsetUs: number;
  jitterUs: number;
  frequencyOffsetPpm: number;
  primaryLinkUp: boolean;
  secondaryLinkUp: boolean;
  primarySpeedMbps: 0 | 100 | 1000 | 10000;
  secondarySpeedMbps: 0 | 100 | 1000 | 10000;
  rxErrors: number;
  txErrors: number;
  crcErrors: number;
  droppedPackets: number;
  latencyHistogram: [number, number, number, number, number, number];
  txLevelsDb: number[];
  rxLevelsDb: number[];
}

export interface ArcHeader {
  valid: boolean;
  length: number;
  sequenceId: number;
  opcode: number;
  statusCode: number;
  protocolVersion?: number;
  layoutId?: string;
  layoutFallback?: boolean;
}

export function isStrictIpv4(value: string): boolean {
  const parts = value.trim().split('.');
  if (parts.length !== 4) return false;
  return parts.every((part) => {
    if (!/^\d{1,3}$/.test(part)) return false;
    const n = Number(part);
    return n >= 0 && n <= 255;
  });
}

/**
 * Validates that a target IP is a safe unicast LAN, link-local, or loopback IPv4.
 * Explicitly blocks cloud metadata (169.254.169.254), multicast (224+), broadcast, and 0.0.0.0.
 */
export function isAllowedDanteTargetIp(value: string): boolean {
  const ip = value.trim();
  if (!isStrictIpv4(ip)) return false;
  const [a, b, c, d] = ip.split('.').map(Number);
  if (a === 0 || a >= 224) return false;
  if (a === 169 && b === 254 && c === 169 && d === 254) return false;
  const isPrivate10 = a === 10;
  const isPrivate172 = a === 172 && b >= 16 && b <= 31;
  const isPrivate192 = a === 192 && b === 168;
  const isLinkLocal = a === 169 && b === 254;
  const isLoopback = a === 127 && b === 0 && c === 0 && d === 1;
  return isPrivate10 || isPrivate172 || isPrivate192 || isLinkLocal || isLoopback;
}

export function isValidDanteLabel(value: string): boolean {
  if (typeof value !== 'string') return false;
  const trimmed = value.trim();
  if (trimmed.length === 0 || trimmed.length > 31) return false;
  if (trimmed.includes('@')) return false;
  return !/[\x00-\x1F\x7F]/.test(trimmed);
}

export function isAllowedMulticastIpv4(value: string): boolean {
  const ip = value.trim();
  if (!isStrictIpv4(ip)) return false;
  const [a] = ip.split('.').map(Number);
  return a === 239;
}

export function decodeArcHeader(bytes: Uint8Array): ArcHeader {
  if (bytes.length < 10) {
    return { valid: false, length: bytes.length, sequenceId: 0, opcode: 0, statusCode: 0xffff };
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const versionWord = view.getUint16(0, false);
  const resolved = resolveArcLayout(versionWord);
  if (!resolved || resolved.profile.statusOffset + 2 > bytes.length) {
    return {
      valid: false,
      length: view.getUint16(2, false),
      sequenceId: view.getUint16(4, false),
      opcode: view.getUint16(6, false),
      statusCode: view.getUint16(8, false),
      protocolVersion: versionWord,
    };
  }
  return {
    valid: true,
    length: view.getUint16(2, false),
    sequenceId: view.getUint16(4, false),
    opcode: view.getUint16(6, false),
    statusCode: view.getUint16(resolved.profile.statusOffset, false),
    protocolVersion: versionWord,
    layoutId: resolved.profile.id,
    layoutFallback: resolved.fallback,
  };
}

function encodeSpeedCode(speed: 0 | 100 | 1000 | 10000): number {
  if (speed === 10000) return 3;
  if (speed === 1000) return 2;
  if (speed === 100) return 1;
  return 0;
}

export function encodeConMonTelemetryReply(
  sequenceId: number,
  data: ConMonTelemetryData
): Uint8Array {
  const txCount = Math.min(64, data.txLevelsDb.length);
  const rxCount = Math.min(64, data.rxLevelsDb.length);
  const totalLen = 8 + 2 + 44 + 12 + 2 + txCount + rxCount;
  const buf = new Uint8Array(totalLen);
  const view = new DataView(buf.buffer);
  view.setUint16(0, CONMON_HEADER, false);
  view.setUint16(2, totalLen, false);
  view.setUint16(4, sequenceId & 0xffff, false);
  view.setUint16(6, CONMON_TELEMETRY_OPCODE, false);
  view.setUint16(8, 0x0000, false);
  view.setUint16(10, Math.round(data.temperatureC * 10), false);
  view.setUint32(12, Math.max(0, Math.round(data.uptimeHours * 10)), false);
  view.setInt32(16, Math.round(data.offsetUs * 1000), false);
  view.setUint32(20, Math.max(0, Math.round(data.jitterUs * 1000)), false);
  view.setInt32(24, Math.round(data.frequencyOffsetPpm * 1000), false);
  const linkFlags = (data.primaryLinkUp ? 0x01 : 0x00) | (data.secondaryLinkUp ? 0x02 : 0x00);
  buf[28] = linkFlags;
  buf[29] = encodeSpeedCode(data.primarySpeedMbps);
  buf[30] = encodeSpeedCode(data.secondarySpeedMbps);
  buf[31] = 0;
  view.setUint32(32, data.rxErrors >>> 0, false);
  view.setUint32(36, data.txErrors >>> 0, false);
  view.setUint32(40, data.crcErrors >>> 0, false);
  view.setUint32(44, data.droppedPackets >>> 0, false);
  view.setUint32(48, 0, false);
  view.setUint16(52, 0, false);
  for (let i = 0; i < 6; i++) {
    view.setUint16(54 + i * 2, Math.max(0, Math.min(100, Math.round(data.latencyHistogram[i] ?? 0))), false);
  }
  buf[66] = txCount;
  buf[67] = rxCount;
  for (let i = 0; i < txCount; i++) {
    const raw = data.txLevelsDb[i];
    const safe = Number.isFinite(raw) ? raw : -96;
    buf[68 + i] = Math.max(-96, Math.min(0, Math.round(safe))) & 0xff;
  }
  for (let i = 0; i < rxCount; i++) {
    const raw = data.rxLevelsDb[i];
    const safe = Number.isFinite(raw) ? raw : -96;
    buf[68 + txCount + i] = Math.max(-96, Math.min(0, Math.round(safe))) & 0xff;
  }
  return buf;
}
