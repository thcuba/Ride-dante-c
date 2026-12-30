/**
 * Pure, dependency-free reference helpers adapted from
 * chris-ritsen/network-audio-controller (NetAudio, Unlicense).
 *
 * These helpers describe Audinate's native ARC / ConMon dialect for validation
 * and capability planning. They intentionally do not replace the local DCL
 * loopback framing in `danteWire.ts`, and they do not transmit native commands
 * to hardware. See docs/PROTOCOL_LAYOUTS.md for the full profile table.
 */

export const NET_AUDIO_PROTOCOLS = {
  ARC_2729: 0x2729,
  ARC_DEFAULT: 0x27ff,
  ARC_2801: 0x2801,
  ARC_2809: 0x2809,
  ARC_280C: 0x280c,
  ARC_280F: 0x280f,
  CMC: 0x1200,
  SETTINGS: 0xffff,
} as const;

export const KNOWN_ARC_PROTOCOL_IDS = [
  NET_AUDIO_PROTOCOLS.ARC_2729,
  NET_AUDIO_PROTOCOLS.ARC_DEFAULT,
  NET_AUDIO_PROTOCOLS.ARC_2801,
  NET_AUDIO_PROTOCOLS.ARC_2809,
  NET_AUDIO_PROTOCOLS.ARC_280C,
  NET_AUDIO_PROTOCOLS.ARC_280F,
] as const;

export const COMMON_ARC_PROTOCOL_IDS = [
  NET_AUDIO_PROTOCOLS.ARC_DEFAULT,
  NET_AUDIO_PROTOCOLS.ARC_2729,
  NET_AUDIO_PROTOCOLS.ARC_2809,
] as const;

export const DEVICE_SETTINGS_ARC_PROTOCOL_IDS = [
  NET_AUDIO_PROTOCOLS.ARC_DEFAULT,
  NET_AUDIO_PROTOCOLS.ARC_2729,
  NET_AUDIO_PROTOCOLS.ARC_2801,
  NET_AUDIO_PROTOCOLS.ARC_2809,
] as const;

export const MODERN_ARC_PROTOCOL_IDS = [
  NET_AUDIO_PROTOCOLS.ARC_2809,
  NET_AUDIO_PROTOCOLS.ARC_280C,
  NET_AUDIO_PROTOCOLS.ARC_280F,
] as const;

export const SUBSCRIPTION_PAGE_CAPACITY = 32;
export const LEGACY_SUBSCRIPTION_BATCH_CAPACITY = 16;

export const NET_AUDIO_PORTS = {
  ARC: 4440,
  ARC_SECONDARY: 4455,
  SETTINGS_CONMON: 8700,
  INFO: 8702,
  HEARTBEAT: 8708,
  CMC: 8800,
  CONTROLLER_METERING: 8751,
  MULTICAST_METERING: 8752,
} as const;

export const ARC_RESULT_CODES = {
  Request: 0x0000,
  Success: 0x0001,
  Error: 0x0022,
  FrontendUnavailable: 0x0030,
  MorePages: 0x8112,
} as const;

export type ArcResultCode = 0x0000 | 0x0001 | 0x0022 | 0x0030 | 0x8112;

export function arcResultStatus(code: number): {
  code: number;
  name: string;
  label: string;
  accepted: boolean;
} {
  switch (code) {
    case ARC_RESULT_CODES.Success:
      return {
        code,
        name: 'RESULT_CODE_SUCCESS',
        label: 'success',
        accepted: true,
      };
    case ARC_RESULT_CODES.MorePages:
      return {
        code,
        name: 'RESULT_CODE_SUCCESS_EXTENDED',
        label: 'success (paginated)',
        accepted: true,
      };
    case ARC_RESULT_CODES.Request:
      return { code, name: 'Request', label: 'request', accepted: false };
    case ARC_RESULT_CODES.Error:
      return { code, name: 'RESULT_CODE_ERROR', label: 'error', accepted: false };
    case ARC_RESULT_CODES.FrontendUnavailable:
      return {
        code,
        name: 'FrontendUnavailable',
        label: 'frontend unavailable',
        accepted: false,
      };
    default:
      return { code, name: 'Unknown', label: 'unknown', accepted: false };
  }
}

/** Highest known ARC profile at or below the advertised identifier, else 0x27FF. */
export function knownArcProtocol(protocolId: number): number {
  if (!Number.isInteger(protocolId)) return NET_AUDIO_PROTOCOLS.ARC_DEFAULT;
  let match: number = NET_AUDIO_PROTOCOLS.ARC_DEFAULT;
  for (const known of KNOWN_ARC_PROTOCOL_IDS) {
    if (known <= protocolId) match = known;
  }
  return match;
}

/**
 * Map a firmware version string to a known ARC identifier using NetAudio's
 * nibble layout: (major << 12) | (minor << 8) | patch, clamped per field.
 */
export function arcProtocolFromFirmware(version: string): number {
  const parts = version.trim().split('.');
  const readComponent = (part: string | undefined): number | undefined => {
    if (part === undefined || part.length === 0 || !/^\d+$/.test(part)) return undefined;
    return Number(part);
  };
  const major = readComponent(parts[0]);
  const minor = readComponent(parts[1]);
  if (major === undefined || minor === undefined) return NET_AUDIO_PROTOCOLS.ARC_DEFAULT;
  const patch = readComponent(parts[2]) ?? 0;
  const identifier =
    ((Math.min(major, 15) << 12) |
      (Math.min(minor, 15) << 8) |
      Math.min(patch, 255)) &
    0xffff;
  return knownArcProtocol(identifier);
}

export interface ArcProtocolCapabilities {
  protocolId: number;
  modernChannelInventory: boolean;
  subscriptionPage: boolean;
  subscriptionBatchLimit: number;
  channelNameProbeProtocolId: number;
  flowQueryProtocolIds: number[];
}

export function isModernArcProtocol(protocolId: number): boolean {
  return (MODERN_ARC_PROTOCOL_IDS as readonly number[]).includes(protocolId);
}

export function arcProtocolCapabilities(protocolId: number, managed = false): ArcProtocolCapabilities {
  const known = knownArcProtocol(protocolId);
  const modern = isModernArcProtocol(known);
  return {
    protocolId: known,
    modernChannelInventory: modern,
    subscriptionPage: modern,
    subscriptionBatchLimit:
      managed || modern ? SUBSCRIPTION_PAGE_CAPACITY : LEGACY_SUBSCRIPTION_BATCH_CAPACITY,
    channelNameProbeProtocolId: modern ? known : NET_AUDIO_PROTOCOLS.ARC_2809,
    flowQueryProtocolIds: modern
      ? [known]
      : [
          NET_AUDIO_PROTOCOLS.ARC_2729,
          NET_AUDIO_PROTOCOLS.ARC_2801,
          NET_AUDIO_PROTOCOLS.ARC_2809,
          NET_AUDIO_PROTOCOLS.ARC_280F,
        ],
  };
}

/**
 * Ordered transmit-flow inventory protocols for a device. Modern ARC devices
 * expose the segmented flow family directly; legacy devices are probed across
 * the observed flow protocol and 0x2809.
 */
export function transmitFlowInventoryProtocols(advertised: number, observed: number): number[] {
  const advertisedKnown = knownArcProtocol(advertised);
  const observedKnown = knownArcProtocol(observed);
  const observedFlow = isModernArcProtocol(observedKnown)
    ? observedKnown
    : observedKnown >= NET_AUDIO_PROTOCOLS.ARC_2801
      ? NET_AUDIO_PROTOCOLS.ARC_2801
      : NET_AUDIO_PROTOCOLS.ARC_2729;
  if (isModernArcProtocol(advertisedKnown)) return [advertisedKnown];
  if (isModernArcProtocol(observedKnown)) return [observedKnown];
  return [NET_AUDIO_PROTOCOLS.ARC_2809, observedFlow];
}

export interface NativeArcResponseEnvelope {
  protocolId: number;
  length: number;
  transactionId: number;
  opcode: number;
  resultCode: number;
  body: Uint8Array;
}

export type NativeArcEnvelopeFailureReason =
  | 'tooShort'
  | 'lengthMismatch'
  | 'unexpectedProtocol'
  | 'unexpectedOpcode'
  | 'rejectedResult';

export type NativeArcEnvelopeInspection =
  | {
      valid: true;
      envelope: NativeArcResponseEnvelope;
      result: ReturnType<typeof arcResultStatus>;
    }
  | {
      valid: false;
      reason: NativeArcEnvelopeFailureReason;
      envelope?: NativeArcResponseEnvelope;
      detail: string;
    };

function readU16Be(data: Uint8Array, offset: number): number {
  return (data[offset] << 8) | data[offset + 1];
}

/**
 * Validate a native ARC response envelope:
 * [protocol u16][declared length u16][transaction u16][opcode u16][result u16][body...]
 * The declared length must equal the complete datagram length.
 */
export function inspectNativeArcResponse(
  datagram: Uint8Array,
  expected: {
    protocols?: readonly number[];
    opcodes?: readonly number[];
    acceptedResults?: readonly number[];
  } = {}
): NativeArcEnvelopeInspection {
  if (datagram.length < 10) {
    return {
      valid: false,
      reason: 'tooShort',
      detail: `Native ARC response is ${datagram.length} bytes; at least 10 are required.`,
    };
  }
  const protocolId = readU16Be(datagram, 0);
  const declaredLength = readU16Be(datagram, 2);
  const transactionId = readU16Be(datagram, 4);
  const opcode = readU16Be(datagram, 6);
  const resultCode = readU16Be(datagram, 8);
  const envelope: NativeArcResponseEnvelope = {
    protocolId,
    length: declaredLength,
    transactionId,
    opcode,
    resultCode,
    body: datagram.subarray(10),
  };

  if (declaredLength !== datagram.length) {
    return {
      valid: false,
      reason: 'lengthMismatch',
      envelope,
      detail: `Declared length ${declaredLength} does not match datagram length ${datagram.length}.`,
    };
  }
  const protocols = expected.protocols ?? KNOWN_ARC_PROTOCOL_IDS;
  if (!(protocols as readonly number[]).includes(protocolId)) {
    return {
      valid: false,
      reason: 'unexpectedProtocol',
      envelope,
      detail: `Protocol 0x${protocolId.toString(16).padStart(4, '0')} is not expected for this response.`,
    };
  }
  if (expected.opcodes && !(expected.opcodes as readonly number[]).includes(opcode)) {
    return {
      valid: false,
      reason: 'unexpectedOpcode',
      envelope,
      detail: `Opcode 0x${opcode.toString(16).padStart(4, '0')} is not expected for protocol 0x${protocolId.toString(16).padStart(4, '0')}.`,
    };
  }
  const result = arcResultStatus(resultCode);
  const acceptedResults = expected.acceptedResults ?? [
    ARC_RESULT_CODES.Success,
    ARC_RESULT_CODES.MorePages,
  ];
  if (!(acceptedResults as readonly number[]).includes(resultCode)) {
    return {
      valid: false,
      reason: 'rejectedResult',
      envelope,
      detail: `Result 0x${resultCode.toString(16).padStart(4, '0')} (${result.name}) is not accepted.`,
    };
  }
  return { valid: true, envelope, result };
}

export type NativeConMonEnvelopeFailureReason =
  | 'tooShort'
  | 'wrongProtocol'
  | 'lengthMismatch'
  | 'wrongMagic'
  | 'unexpectedOpcode';

export type NativeConMonEnvelopeInspection =
  | { valid: true; opcode: number; protocolId: number; length: number }
  | { valid: false; reason: NativeConMonEnvelopeFailureReason; detail: string };

const CONMON_MAGIC = 'Audinate';

/**
 * Validate a native Audinate ConMon datagram, distinct from the local
 * `0xFFFF / 0x0010` loopback telemetry frame in `danteWire.ts`.
 */
export function inspectNativeConMonEnvelope(
  datagram: Uint8Array,
  expectedOpcode?: number
): NativeConMonEnvelopeInspection {
  if (datagram.length < 28) {
    return {
      valid: false,
      reason: 'tooShort',
      detail: `Native ConMon datagram is ${datagram.length} bytes; at least 28 are required.`,
    };
  }
  const protocolId = readU16Be(datagram, 0);
  const declaredLength = readU16Be(datagram, 2);
  if (protocolId !== NET_AUDIO_PROTOCOLS.SETTINGS) {
    return {
      valid: false,
      reason: 'wrongProtocol',
      detail: `Expected ConMon settings protocol 0xFFFF, received 0x${protocolId.toString(16).padStart(4, '0')}.`,
    };
  }
  if (declaredLength !== datagram.length) {
    return {
      valid: false,
      reason: 'lengthMismatch',
      detail: `Declared length ${declaredLength} does not match datagram length ${datagram.length}.`,
    };
  }
  for (let i = 0; i < CONMON_MAGIC.length; i++) {
    if (datagram[16 + i] !== CONMON_MAGIC.charCodeAt(i)) {
      return {
        valid: false,
        reason: 'wrongMagic',
        detail: 'ConMon magic "Audinate" is missing at offset 16.',
      };
    }
  }
  const opcode = readU16Be(datagram, 26);
  if (expectedOpcode !== undefined && opcode !== expectedOpcode) {
    return {
      valid: false,
      reason: 'unexpectedOpcode',
      detail: `ConMon opcode 0x${opcode.toString(16).padStart(4, '0')} does not match expected 0x${expectedOpcode.toString(16).padStart(4, '0')}.`,
    };
  }
  return { valid: true, opcode, protocolId, length: declaredLength };
}

export const FLOW_AUTHORING_SEGMENTED_BIT = 0x1000;
export const MAX_LEGACY_FLOW_ID = 32;

export interface FlowAuthoringCapabilities {
  transmitFlowAuthoring: {
    family: 'segmented' | 'fixed';
    opcode: number;
    identityField: 'media_local_flow_id' | 'global_flow_id';
    identifierMax: number;
    mediaModes: readonly ['native_dante', 'rtp_aes67'];
    supportsFlowOptions: boolean;
  };
  receiverFlowQueryFamily: 'segmented' | 'fixed';
}

/**
 * NetAudio selects the transmit-flow authoring family from bit 0x1000 of the
 * capability word returned by the native channel-count response.
 */
export function flowAuthoringCapabilities(capabilityWord: number): FlowAuthoringCapabilities {
  const segmented = (capabilityWord & FLOW_AUTHORING_SEGMENTED_BIT) !== 0;
  if (segmented) {
    return {
      transmitFlowAuthoring: {
        family: 'segmented',
        opcode: 0x2601,
        identityField: 'media_local_flow_id',
        identifierMax: 0xffff,
        mediaModes: ['native_dante', 'rtp_aes67'],
        supportsFlowOptions: true,
      },
      receiverFlowQueryFamily: 'segmented',
    };
  }
  return {
    transmitFlowAuthoring: {
      family: 'fixed',
      opcode: 0x2201,
      identityField: 'global_flow_id',
      identifierMax: MAX_LEGACY_FLOW_ID,
      mediaModes: ['native_dante', 'rtp_aes67'],
      supportsFlowOptions: true,
    },
    receiverFlowQueryFamily: 'fixed',
  };
}

export const PCM_CAPABILITY_BITS = {
  PCM16: 0x0002,
  PCM24: 0x0004,
  PCM32: 0x0008,
} as const;

export interface PcmEncodingCapabilities {
  bitmap: number;
  knownOnly: boolean;
  encodings: number[];
  includesCurrent: boolean;
  /** NetAudio only exposes the list when it is non-empty, PCM-only and contains the current encoding. */
  supportedEncodings: number[] | null;
}

/**
 * Decode the channel audio metadata encoding bitmap. Unknown (non-PCM) bits
 * cause the list to be withheld instead of reporting partial capabilities.
 */
export function pcmEncodingCapabilities(
  bitmap: number,
  currentEncoding: number
): PcmEncodingCapabilities {
  const masked = bitmap & 0xffff;
  const knownMask =
    PCM_CAPABILITY_BITS.PCM16 | PCM_CAPABILITY_BITS.PCM24 | PCM_CAPABILITY_BITS.PCM32;
  const encodings: number[] = [];
  if ((masked & PCM_CAPABILITY_BITS.PCM16) !== 0) encodings.push(16);
  if ((masked & PCM_CAPABILITY_BITS.PCM24) !== 0) encodings.push(24);
  if ((masked & PCM_CAPABILITY_BITS.PCM32) !== 0) encodings.push(32);
  const knownOnly = (masked & ~knownMask) === 0;
  const includesCurrent = encodings.includes(currentEncoding);
  return {
    bitmap: masked,
    knownOnly,
    encodings,
    includesCurrent,
    supportedEncodings:
      masked !== 0 && knownOnly && includesCurrent ? encodings : null,
  };
}
