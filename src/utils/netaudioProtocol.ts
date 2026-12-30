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

export const HEARTBEAT_PROTOCOL = 0xfffe;
export const HEARTBEAT_HEADER_SIZE = 0x20;
export const DANTE_NAME_MAX_LENGTH = 31;
export const RESPONSE_HEADER_SIZE = 10;

export const NET_AUDIO_SERVICE_NAMES = {
  ARC: '_netaudio-arc._udp.local.',
  CHANNEL: '_netaudio-chan._udp.local.',
  CMC: '_netaudio-cmc._udp.local.',
  DBC: '_netaudio-dbc._udp.local.',
  VIDEO: '_dantevideo._udp.local.',
} as const;

export const NET_AUDIO_MULTICAST_ADDRESSES = {
  HEARTBEAT: '224.0.0.233',
  CONTROL_MONITORING: '224.0.0.231',
} as const;

export const NET_AUDIO_SETTING_IDS = {
  AES67_CONFIGURED: 0x0063,
  AES67_MULTICAST_PREFIX: 0x8060,
  DEVICE_SETTINGS_INFO_SAMPLE_RATE: 0x8020,
  DEFAULT_LATENCY_NS: 0x8204,
  CONFIGURED_LATENCY_NS: 0x8205,
  ACTIVE_LATENCY_NS: 0x8301,
  MAX_LATENCY_NS: 0x8302,
  MIN_LATENCY_NS: 0x8306,
} as const;

export const NET_AUDIO_OPCODES = {
  CMC_REGISTER: 0x1001,
  DEVICE_NAME: 0x1002,
  DEVICE_INFO: 0x1003,
  DEVICE_SETTINGS: 0x1100,
  DEVICE_SETTINGS_SET: 0x1101,
  PROPERTY_DIRECTORY: 0x1102,
  STORE_CURRENT_CONFIGURATION: 0x1f01,
  TX_CHANNEL_NAME_SET: 0x2013,
  RX_CHANNEL_NAME_SET: 0x3001,
  SUBSCRIPTION_ADD: 0x3010,
  SUBSCRIPTION_REMOVE: 0x3014,
  QUERY_TX_FLOWS: 0x2200,
  QUERY_TX_FLOW_LABELS: 0x2204,
  QUERY_TRANSMIT_CHANNEL_CAPABILITIES: 0x2032,
  QUERY_RECEIVER_FLOWS: 0x3200,
  QUERY_RECEIVER_PORT_RANGES: 0x3300,
  QUERY_TRANSMIT_AVAILABILITY: 0x2320,
  QUERY_RECEIVE_AVAILABILITY: 0x3320,
  CREATE_TX_FLOW: 0x2201,
  DELETE_TX_FLOW: 0x2202,
  QUERY_TX_FLOWS_2809: 0x2600,
  CREATE_TX_FLOW_2809: 0x2601,
  DELETE_TX_FLOW_2809: 0x2602,
  QUERY_TRANSMITTER_CHANNEL_STATUS_2809: 0x2400,
  RECONCILE_TRANSMITTER_CHANNEL_NAMES_2809: 0x2438,
  QUERY_RECEIVER_CHANNEL_STATUS_2809: 0x3400,
  QUERY_RECEIVER_FLOW_STATUS_2809: 0x3600,
  SUBSCRIPTION_ADD_2809: 0x3410,
  SET_RECEIVER_CHANNEL_NAME_2809: 0x3401,
} as const;

export const MEDIA_TYPE_CODES = {
  AUDIO: 3,
  VIDEO: 4,
} as const;

export const FLOW_FLAG_BITS = {
  AUTOMATIC: 0x0001,
  PERSISTENT: 0x0002,
  DESTINATION: 0x0004,
  UNADVERTISED: 0x0010,
} as const;

export const FIXED_RECEIVER_FLOW_PROTOCOL_IDS = [
  NET_AUDIO_PROTOCOLS.ARC_2729,
  NET_AUDIO_PROTOCOLS.ARC_2801,
  NET_AUDIO_PROTOCOLS.ARC_2809,
  NET_AUDIO_PROTOCOLS.ARC_280C,
  NET_AUDIO_PROTOCOLS.ARC_280F,
] as const;

export const MODERN_ARC_POINTER_TABLE_OFFSET = 18;

/** NetAudio request-id rollover: wraps at 0xFFFF and never reuses 0. */
export function nextMessageId(previous: number): number {
  return ((previous + 1) & 0xffff) || 1;
}

export function commonArcProtocolOpcodes(opcode: number): Array<[number, number]> {
  return COMMON_ARC_PROTOCOL_IDS.map((protocolId) => [protocolId, opcode] as [number, number]);
}

export function deviceSettingsArcProtocolOpcodes(opcode: number): Array<[number, number]> {
  return DEVICE_SETTINGS_ARC_PROTOCOL_IDS.map(
    (protocolId) => [protocolId, opcode] as [number, number]
  );
}

export function modernArcProtocolOpcodes(opcode: number): Array<[number, number]> {
  return MODERN_ARC_PROTOCOL_IDS.map((protocolId) => [protocolId, opcode] as [number, number]);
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
  | 'unexpectedTransaction'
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
    /** Exact (protocol, opcode) pairs accepted together, mirroring NetAudio's validate_response_envelope. */
    expectedPairs?: readonly (readonly [number, number])[];
    /** Alias for `expectedPairs`. */
    protocolOpcodes?: readonly (readonly [number, number])[];
    transactionId?: number;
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
  const expectedPairs = expected.expectedPairs ?? expected.protocolOpcodes;
  if (expectedPairs) {
    if (!expectedPairs.some(([p]) => p === protocolId)) {
      return {
        valid: false,
        reason: 'unexpectedProtocol',
        envelope,
        detail: `Protocol 0x${protocolId.toString(16).padStart(4, '0')} is not expected for this response.`,
      };
    }
    if (!expectedPairs.some(([p, o]) => p === protocolId && o === opcode)) {
      return {
        valid: false,
        reason: 'unexpectedOpcode',
        envelope,
        detail: `Opcode 0x${opcode.toString(16).padStart(4, '0')} is not expected for protocol 0x${protocolId.toString(16).padStart(4, '0')}.`,
      };
    }
  } else {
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
  }
  if (expected.transactionId !== undefined && transactionId !== expected.transactionId) {
    return {
      valid: false,
      reason: 'unexpectedTransaction',
      envelope,
      detail: `Transaction id 0x${transactionId.toString(16).padStart(4, '0')} does not match expected 0x${expected.transactionId.toString(16).padStart(4, '0')}.`,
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

export type AvailabilityOperation =
  | 'identify'
  | 'sample_rate'
  | 'encoding'
  | 'sample_rate_pullup'
  | 'aes67'
  | 'static_ipv4'
  | 'redundancy'
  | 'codec_control'
  | 'locking';

export interface ReportedSource {
  fresh?: boolean | null;
  field_reported?: boolean | null;
  field_applicable?: boolean | null;
}

export function reportedSource(source: ReportedSource | null | undefined): boolean {
  return source?.fresh === true && source?.field_reported === true;
}

export interface AudioValueChoice {
  value: number;
  label: string;
  aliases: readonly string[];
}

export function sampleRatePullupChoices(): AudioValueChoice[] {
  return [
    { value: 0, label: 'none', aliases: ['none'] },
    { value: 1, label: '+4.1667%', aliases: ['+4.1667%', '4.1667%'] },
    { value: 2, label: '+0.1%', aliases: ['+0.1%', '0.1%'] },
    { value: 3, label: '-0.1%', aliases: ['-0.1%'] },
    { value: 4, label: '-4.0%', aliases: ['-4.0%', '-4%'] },
  ];
}

export interface SettingsCapabilityFacts {
  multicast_prefix?: string | null;
  properties?: readonly unknown[] | null;
}

export function settingsCapabilities(facts: SettingsCapabilityFacts): {
  aes67_multicast_prefix: boolean;
} {
  const prefixObserved =
    typeof facts.multicast_prefix === 'string' && facts.multicast_prefix.length > 0;
  const prefixAdvertised = (facts.properties ?? []).some((entry) => {
    if (entry === null || typeof entry !== 'object') return false;
    return (entry as { property_id?: unknown }).property_id === NET_AUDIO_SETTING_IDS.AES67_MULTICAST_PREFIX;
  });
  return { aes67_multicast_prefix: prefixObserved || prefixAdvertised };
}

export type AudioCapabilityReason =
  | 'fixed'
  | 'update_mode_unknown'
  | 'value_not_advertised'
  | 'host_disabled';

export interface AudioCapabilityControlRequest {
  update_mode?: number | null;
  available_values?: readonly number[] | null;
  requested_value?: number | null;
  host_disabled?: boolean | null;
}

export function audioCapabilityControl(
  control: AudioCapabilityControlRequest
): AudioCapabilityReason[] {
  const reasons: AudioCapabilityReason[] = [];
  const mode = control.update_mode;
  if (mode === 0) reasons.push('fixed');
  else if (mode !== 1 && mode !== 2) reasons.push('update_mode_unknown');

  if (Array.isArray(control.available_values) && control.requested_value != null) {
    if (
      control.available_values.length > 0 &&
      !control.available_values.includes(control.requested_value)
    ) {
      reasons.push('value_not_advertised');
    }
  }
  if (control.host_disabled === true) reasons.push('host_disabled');
  return reasons;
}

export type DanteRedundancyMode = 'switched' | 'redundant' | 'split_redundant';

export type RedundancyReason =
  | 'state_unavailable'
  | 'state_stale'
  | 'available_modes_stale'
  | 'available_modes_empty'
  | 'requested_mode_not_advertised'
  | 'available_modes_unknown'
  | 'protocol_unsupported'
  | 'serializer_unavailable';

export type RedundancyConfirmation =
  | 'configuration_unconfirmed'
  | 'network_changed'
  | 'verified';

export interface RedundancyReadbackObservation {
  before_mode: DanteRedundancyMode;
  before_interfaces: readonly unknown[];
  after_interfaces: readonly unknown[];
}

export interface RedundancyControlRequest {
  state: unknown;
  mode?: DanteRedundancyMode | null;
  readback?: RedundancyReadbackObservation | null;
}

export interface RedundancyControlResult {
  reasons: RedundancyReason[];
  serializer_cohort: 'switch_configuration_choice_table' | 'interface_status_flags' | null;
  switch_configuration_choice: number | null;
  configuration_matched: boolean;
  readback: RedundancyConfirmation | null;
}

function parseRedundancyMode(value: unknown): DanteRedundancyMode | null {
  return value === 'switched' || value === 'redundant' || value === 'split_redundant'
    ? value
    : null;
}

function jsonEqual(a: unknown, b: unknown): boolean {
  if (a === b) return true;
  if (typeof a !== typeof b || a === null || b === null) return false;
  if (Array.isArray(a) && Array.isArray(b)) {
    return a.length === b.length && a.every((item, index) => jsonEqual(item, b[index]));
  }
  if (Array.isArray(a) || Array.isArray(b)) return false;
  if (typeof a === 'object' && typeof b === 'object') {
    const left = a as Record<string, unknown>;
    const right = b as Record<string, unknown>;
    const leftKeys = Object.keys(left).filter((key) => left[key] !== undefined);
    const rightKeys = Object.keys(right).filter((key) => right[key] !== undefined);
    return (
      leftKeys.length === rightKeys.length &&
      leftKeys.every((key) => jsonEqual(left[key], right[key]))
    );
  }
  return false;
}

export function redundancyControl(
  request: RedundancyControlRequest
): RedundancyControlResult {
  const state = (request.state ?? {}) as Record<string, unknown>;
  const current = parseRedundancyMode(state.current);
  const configured = parseRedundancyMode(state.configured);
  const reasons: RedundancyReason[] = [];

  if (!current || !configured) reasons.push('state_unavailable');
  else if (state.state_fresh !== true) reasons.push('state_stale');

  const choices = Array.isArray(state.available_modes) ? state.available_modes : null;
  if (choices) {
    if (state.available_modes_fresh !== true) {
      reasons.push('available_modes_stale');
    } else {
      const modes: DanteRedundancyMode[] = [];
      for (const choice of choices) {
        const mode = parseRedundancyMode((choice as { mode?: unknown } | null)?.mode);
        if (mode) modes.push(mode);
      }
      if (modes.length === 0) reasons.push('available_modes_empty');
      if (request.mode != null && !modes.includes(request.mode)) {
        reasons.push('requested_mode_not_advertised');
      }
    }
  } else {
    reasons.push('available_modes_unknown');
  }

  const source = state.available_modes_source;
  const serializer_cohort =
    source === 'switch_configuration_choice_table'
      ? 'switch_configuration_choice_table'
      : source === 'interface_status_flag_cohort'
        ? 'interface_status_flags'
        : null;
  const choiceTable = serializer_cohort === 'switch_configuration_choice_table';
  let switchConfigurationChoice: number | null = null;
  if (choiceTable && request.mode != null && choices) {
    const choice = choices.find(
      (entry) => parseRedundancyMode((entry as { mode?: unknown } | null)?.mode) === request.mode
    ) as { code?: unknown } | undefined;
    if (
      choice &&
      typeof choice.code === 'number' &&
      Number.isInteger(choice.code) &&
      choice.code >= 0 &&
      choice.code <= 0xffff
    ) {
      switchConfigurationChoice = choice.code;
    }
  }

  if (serializer_cohort === null) reasons.push('protocol_unsupported');
  else if (request.mode != null) {
    if (
      (choiceTable && switchConfigurationChoice === null) ||
      (!choiceTable && request.mode === 'split_redundant')
    ) {
      reasons.push('serializer_unavailable');
    }
  }

  const configurationMatched =
    request.mode != null && configured === request.mode && state.state_fresh === true;
  let readback: RedundancyConfirmation | null = null;
  if (request.readback) {
    if (!configurationMatched) readback = 'configuration_unconfirmed';
    else if (
      !jsonEqual(request.readback.before_interfaces, request.readback.after_interfaces) ||
      (current !== request.readback.before_mode && current !== request.mode)
    ) {
      readback = 'network_changed';
    } else {
      readback = 'verified';
    }
  }

  return {
    reasons,
    serializer_cohort,
    switch_configuration_choice: switchConfigurationChoice,
    configuration_matched: configurationMatched,
    readback,
  };
}

export interface RedundancyStatus {
  current: 'switched' | 'redundant';
  configured: 'switched' | 'redundant';
  supported: Array<'switched' | 'redundant'>;
  reboot_required: boolean;
}

export function redundancyFromFlags(flags: number): RedundancyStatus | null {
  if (!Number.isInteger(flags) || flags < 0 || flags > 0xffff || (flags & ~0x0003) !== 0) {
    return null;
  }
  const current = (flags & 0x0001) !== 0 ? 'redundant' : 'switched';
  const configured = (flags & 0x0002) !== 0 ? 'redundant' : 'switched';
  return {
    current,
    configured,
    supported: ['switched', 'redundant'],
    reboot_required: current !== configured,
  };
}

export interface AvailabilityRequest {
  operation: AvailabilityOperation;
  supported?: boolean | null;
  supported_source?: ReportedSource | null;
  readable: boolean;
  read_only?: boolean | null;
  read_only_source?: ReportedSource | null;
  locked?: boolean | null;
  audio?: AudioCapabilityControlRequest | null;
  redundancy?: RedundancyControlRequest | null;
  transport_available: boolean;
  has_adapter: boolean;
  managed: boolean;
  permission?: boolean | null;
}

export interface Availability {
  supported: boolean | null;
  read_only: boolean | null;
  readable: boolean;
  writable: boolean;
  write_permitted: boolean;
  reasons: string[];
}

const WRITE_PERMITTED_REASONS = new Set([
  'available_modes_stale',
  'available_modes_unknown',
  'capability_unknown',
  'lock_state_unknown',
  'managed_permission_missing',
  'read_only_unknown',
  'state_stale',
  'state_unavailable',
  'update_mode_unknown',
]);

export function availability(request: AvailabilityRequest): Availability {
  const reasons: string[] = [];
  const supported =
    request.operation === 'redundancy' && !reportedSource(request.supported_source)
      ? null
      : (request.supported ?? null);
  const readOnly =
    request.operation === 'redundancy' && !reportedSource(request.read_only_source)
      ? null
      : (request.read_only ?? null);
  const readOnlyRequired =
    request.operation === 'redundancy' &&
    (request.read_only_source == null || request.read_only_source.field_applicable !== false);

  if (supported === true) {
    // writable
  } else if (supported === false) {
    reasons.push('unsupported');
  } else {
    reasons.push('capability_unknown');
  }

  if (request.operation === 'static_ipv4' || request.operation === 'redundancy') {
    if (readOnly === true) reasons.push('read_only');
    else if (readOnly === null && readOnlyRequired) reasons.push('read_only_unknown');
  }

  if (request.operation === 'redundancy') {
    reasons.push(...redundancyControl(request.redundancy ?? { state: null }).reasons);
    if (!request.transport_available) reasons.push('transport_unavailable');
  }

  if (
    request.operation === 'sample_rate' ||
    request.operation === 'encoding' ||
    request.operation === 'sample_rate_pullup'
  ) {
    reasons.push(...audioCapabilityControl(request.audio ?? {}));
  }

  if (request.operation === 'codec_control' && !request.has_adapter) {
    reasons.push('no_device_adapter');
  }

  if (request.operation === 'identify' || (request.operation === 'locking' && request.locked != null)) {
    // no lock reason
  } else if (request.locked === true) {
    reasons.push('device_locked');
  } else if (request.locked == null) {
    reasons.push('lock_state_unknown');
  }

  if (request.managed) {
    if (request.permission === true) {
      // permitted
    } else if (request.permission === false) {
      reasons.push('managed_permission_denied');
    } else {
      reasons.push('managed_permission_missing');
    }
  }

  return {
    supported,
    read_only: readOnly,
    readable: request.readable,
    writable: reasons.length === 0,
    write_permitted: reasons.every((reason) => WRITE_PERMITTED_REASONS.has(reason)),
    reasons,
  };
}

export function validateFlowSlots(
  slots: readonly { slot: number; transmitter_channel: number }[]
): string | null {
  if (!Array.isArray(slots) || slots.length === 0) {
    return 'channel_slots must be a non-empty ordered list';
  }
  for (let index = 0; index < slots.length; index += 1) {
    const entry = slots[index];
    if (index > 0 && entry.slot <= slots[index - 1].slot) {
      return 'flow channel slots must be unique and strictly ascending';
    }
    const channel = entry.transmitter_channel;
    for (let prior = 0; prior < index; prior += 1) {
      if (slots[prior].transmitter_channel === channel) {
        return 'transmitter channels must not contain duplicates';
      }
    }
  }
  return null;
}

export function isMulticastIpv4(address: string): boolean {
  const octets = parseIpv4(address);
  return octets !== null && octets[0] >= 224 && octets[0] <= 239;
}

function parseIpv4(address: string): [number, number, number, number] | null {
  const parts = address.split('.');
  if (parts.length !== 4) return null;
  const octets: number[] = [];
  for (const part of parts) {
    if (!/^\d{1,3}$/.test(part)) return null;
    const value = Number(part);
    if (value > 255 || (part.length > 1 && part.startsWith('0'))) return null;
    octets.push(value);
  }
  return octets as [number, number, number, number];
}

export function validateFlowDestination(
  destination: { address: string; port: number; interface?: string | null },
  flowType: 'unicast' | 'multicast'
): string | null {
  const octets = parseIpv4(destination.address);
  if (octets && ((octets[0] | octets[1] | octets[2] | octets[3]) === 0 ||
      (octets[0] & octets[1] & octets[2] & octets[3]) === 255)) {
    return 'flow destination must not be unspecified or limited broadcast';
  }
  if ((flowType === 'multicast') !== isMulticastIpv4(destination.address)) {
    return 'flow destination does not match its unicast or multicast type';
  }
  if (destination.interface === '') {
    return 'flow destination interface must not be empty';
  }
  return null;
}

export interface TxFlowDestination {
  address: string;
  port: number;
  interface: string | null;
}

export interface TxFlow {
  channel_count: number;
  channels: number[];
  configuration_flags: number;
  encoding: number;
  flow_name: string | null;
  flow_number: number;
  flow_type: 'unicast' | 'multicast' | 'unknown';
  frames_per_packet: number | null;
  inventory_layout: 'fixed';
  media_class: number | null;
  media_mode: 'native_dante' | 'rtp_aes67' | null;
  primary_destination: TxFlowDestination | null;
  raw_extension: Uint8Array;
  raw_format_metadata: [number, number];
  sample_rate: number;
  secondary_destination: TxFlowDestination | null;
  destinations: TxFlowDestination[];
}

export interface TxFlowPage {
  max_flow_slots: number;
  flows: TxFlow[];
}

function readU32Be(data: Uint8Array, offset: number): number | undefined {
  if (offset < 0 || offset + 4 > data.length) return undefined;
  return (
    ((data[offset] << 24) >>> 0) +
    (data[offset + 1] << 16) +
    (data[offset + 2] << 8) +
    data[offset + 3]
  );
}

function ipv4At(data: Uint8Array, offset: number): string | null {
  if (offset < 0 || offset + 4 > data.length) return null;
  return `${data[offset]}.${data[offset + 1]}.${data[offset + 2]}.${data[offset + 3]}`;
}

function bytesToHex(bytes: Uint8Array): string {
  let text = '';
  for (const byte of bytes) text += byte.toString(16).padStart(2, '0');
  return text;
}

const strictUtf8 = new TextDecoder('utf-8', { fatal: true });

function nulTerminatedString(data: Uint8Array, pointer: number): string | null {
  if (pointer <= 0 || pointer >= data.length) return null;
  let end = pointer;
  while (end < data.length && data[end] !== 0) end += 1;
  if (end >= data.length) return null;
  try {
    return strictUtf8.decode(data.subarray(pointer, end));
  } catch {
    return null;
  }
}

function nulTerminatedStringLengthBytes(data: Uint8Array, pointer: number): number | null {
  if (pointer <= 0 || pointer >= data.length) return null;
  let end = pointer;
  while (end < data.length && data[end] !== 0) end += 1;
  if (end >= data.length) return null;
  return end - pointer + 1;
}

function receiverFlowType(address: string | null): 'multicast' | 'unicast' | null {
  if (!address) return null;
  const first = Number(address.split('.')[0]);
  if (!Number.isInteger(first) || first < 0 || first > 255) return null;
  return first >= 224 && first <= 239 ? 'multicast' : 'unicast';
}

function mediaMode(mediaClass: number | null): 'native_dante' | 'rtp_aes67' | null {
  if (mediaClass === 1) return 'native_dante';
  if (mediaClass === 3) return 'rtp_aes67';
  return null;
}

function rangesOverlap(aStart: number, aEnd: number, bStart: number, bEnd: number): boolean {
  return aStart < bEnd && bStart < aEnd;
}

function inspectTxFlowPageEnvelope(response: Uint8Array) {
  const inspection = inspectNativeArcResponse(response, {
    expectedPairs: [
      [NET_AUDIO_PROTOCOLS.ARC_DEFAULT, NET_AUDIO_OPCODES.QUERY_TX_FLOWS],
      [NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_TX_FLOWS],
      [NET_AUDIO_PROTOCOLS.ARC_2801, NET_AUDIO_OPCODES.QUERY_TX_FLOWS],
      [NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS],
    ],
    acceptedResults: [ARC_RESULT_CODES.Success, ARC_RESULT_CODES.MorePages],
  });
  return inspection.valid ? inspection : null;
}

export function parseTxFlowPageWithCapacity(
  response: Uint8Array,
  maximumFlowIdentifier = 0xffff
): TxFlowPage | null {
  if (!Number.isInteger(maximumFlowIdentifier) || maximumFlowIdentifier < 1 || maximumFlowIdentifier > 0xffff) {
    return null;
  }
  if (!inspectTxFlowPageEnvelope(response)) return null;
  const body = response.subarray(RESPONSE_HEADER_SIZE);
  if (body.length < 2) return null;
  const maximumRecords = body[0];
  const activeCount = body[1];
  if (maximumRecords < 1 || maximumRecords > 32 || activeCount > maximumRecords) return null;
  const recordsStart = 2 + maximumRecords * 2;
  if (body.length < recordsStart) return null;

  const recordOffsets: number[] = [];
  for (let index = 0; index < maximumRecords; index += 1) {
    const pointer = readU16Be(body, 2 + index * 2);
    if (pointer === 0) continue;
    const recordOffset = pointer - RESPONSE_HEADER_SIZE;
    if (recordOffset < recordsStart) return null;
    if (recordOffsets.length > 0 && recordOffset <= recordOffsets[recordOffsets.length - 1]) {
      return null;
    }
    recordOffsets.push(recordOffset);
  }
  if (recordOffsets.length !== activeCount) return null;

  const recordRegions: Array<[number, number]> = [[0, recordsStart + RESPONSE_HEADER_SIZE]];
  for (const offset of recordOffsets) {
    const start = offset + RESPONSE_HEADER_SIZE;
    const destinations = readU16Be(response, start + 12);
    const channels = readU16Be(response, start + 14);
    if (destinations === undefined || channels === undefined) return null;
    const end = start + 18 + (destinations + channels) * 2;
    if (end > response.length) return null;
    if (recordRegions.some(([a, b]) => rangesOverlap(start, end, a, b))) return null;
    recordRegions.push([start, end]);
  }

  const flows: TxFlow[] = [];
  const flowNumbers = new Set<number>();
  for (let index = 0; index < recordOffsets.length; index += 1) {
    const bodyEnd = index + 1 < recordOffsets.length ? recordOffsets[index + 1] : body.length;
    const flow = parseTxFlowRecord(
      response,
      recordOffsets[index] + RESPONSE_HEADER_SIZE,
      bodyEnd + RESPONSE_HEADER_SIZE,
      recordRegions
    );
    if (!flow) return null;
    if (flow.flow_number < 1 || flow.flow_number > maximumFlowIdentifier) return null;
    if (flowNumbers.has(flow.flow_number)) return null;
    flowNumbers.add(flow.flow_number);
    flows.push(flow);
  }
  return { max_flow_slots: maximumRecords, flows };
}

export function parseTxFlowPage(response: Uint8Array): TxFlowPage | null {
  return parseTxFlowPageWithCapacity(response, 0xffff);
}

function parseTxFlowRecord(
  response: Uint8Array,
  start: number,
  recordEnd: number,
  recordRegions: Array<[number, number]>
): TxFlow | null {
  const object = (objectStart: number, length: number): Uint8Array | null => {
    const end = objectStart + length;
    if (recordRegions.some(([a, b]) => rangesOverlap(objectStart, end, a, b))) return null;
    if (objectStart < 0 || end > response.length) return null;
    return response.subarray(objectStart, end);
  };
  if (start + 16 > recordEnd || start > response.length || recordEnd > response.length) return null;
  const flowNumber = readU16Be(response, start);
  const configurationFlags = readU16Be(response, start + 2);
  const sampleRate = readU32Be(response, start + 4);
  if (flowNumber === undefined || configurationFlags === undefined || sampleRate === undefined) {
    return null;
  }
  if (start + 8 >= response.length || start + 10 >= response.length) return null;
  const rawFormatMetadata: [number, number] = [response[start + 8], response[start + 9]];
  const encoding = readU16Be(response, start + 10);
  const destinationCount = readU16Be(response, start + 12);
  const channelCount = readU16Be(response, start + 14);
  if (encoding === undefined || destinationCount === undefined || channelCount === undefined) return null;
  if (channelCount === 0) return null;

  const channelsStart = start + 16 + destinationCount * 2;
  const channelsEnd = channelsStart + channelCount * 2;
  if (channelsEnd > recordEnd) return null;
  const channels: number[] = [];
  const seenChannels = new Set<number>();
  for (let offset = channelsStart; offset < channelsEnd; offset += 2) {
    const channel = readU16Be(response, offset);
    if (channel === undefined) return null;
    if (channel !== 0) {
      if (seenChannels.has(channel)) return null;
      seenChannels.add(channel);
    }
    channels.push(channel);
  }

  const extensionPointerOffset = channelsEnd;
  if (extensionPointerOffset + 2 > recordEnd) return null;
  const extensionPointer = readU16Be(response, extensionPointerOffset);
  if (extensionPointer === undefined) return null;
  let rawExtension = new Uint8Array(0);
  let framesPerPacket: number | null = null;
  let mediaClass: number | null = null;
  let flowName: string | null = null;
  if (extensionPointer !== 0) {
    if (extensionPointer >= response.length) return null;
    const length = response[extensionPointer] * 2;
    if (length < 2) return null;
    const extension = object(extensionPointer, length);
    if (!extension) return null;
    rawExtension = extension.slice();
    const frames = readU16Be(extension, 8);
    framesPerPacket = frames === undefined || frames === 0 ? null : frames;
    mediaClass = extension.length >= 18 ? readU16Be(extension, 16) ?? null : null;
    const namePointer = readU16Be(extension, 10);
    if (namePointer !== undefined && namePointer !== 0) {
      const name = nulTerminatedString(response, namePointer);
      const nameByteLength = nulTerminatedStringLengthBytes(response, namePointer);
      if (name === null || nameByteLength === null) return null;
      if (!object(namePointer, nameByteLength)) return null;
      flowName = name;
    }
  }

  const destinations: TxFlowDestination[] = [];
  let allMulticast = true;
  let allUnicast = true;
  for (let index = 0; index < destinationCount; index += 1) {
    const pointer = readU16Be(response, start + 16 + index * 2);
    if (pointer === undefined) return null;
    const socket = object(pointer, 8);
    if (!socket) return null;
    if (socket[0] < 8 || socket[1] !== 2) return null;
    if (!object(pointer, socket[0])) return null;
    const address = ipv4At(socket, 4);
    const port = readU16Be(socket, 2);
    if (address === null || port === undefined) return null;
    const multicast = isMulticastIpv4(address);
    allMulticast = allMulticast && multicast;
    allUnicast = allUnicast && !multicast;
    destinations.push({ address, port, interface: null });
  }
  const flowType = destinations.length === 0 ? 'unknown' : allMulticast ? 'multicast' : allUnicast ? 'unicast' : 'unknown';

  return {
    channel_count: channelCount,
    channels,
    configuration_flags: configurationFlags,
    encoding,
    flow_name: flowName,
    flow_number: flowNumber,
    flow_type: flowType,
    frames_per_packet: framesPerPacket,
    inventory_layout: 'fixed',
    media_class: mediaClass,
    media_mode: mediaMode(mediaClass),
    primary_destination: destinations[0] ?? null,
    raw_extension: rawExtension,
    raw_format_metadata: rawFormatMetadata,
    sample_rate: sampleRate,
    secondary_destination: destinations[1] ?? null,
    destinations,
  };
}

export interface TransmitterFlowStatusRecord {
  record_pointer: number;
  record_length_bytes: number;
  global_flow_id: number;
  media_type_code: number;
  media_local_flow_id: number;
  flow_name_pointer: number;
  flow_name: string;
  configuration_flags: number;
  automatically_allocated: boolean;
  persistent: boolean;
  advertised: boolean;
  flow_type: 'unicast' | 'multicast' | null;
  media_class: number | null;
  media_mode: 'native_dante' | 'rtp_aes67' | null;
  format_pointer: number;
  format_descriptor_hexadecimal: string;
  sample_rate: number | null;
  encoding: number | null;
  channel_slot_segment_header: number | null;
  channel_slot_count: number | null;
  transmitter_channel_ids_by_slot: number[];
  populated_transmitter_channel_ids: number[];
  populated_slot_count: number;
  endpoint_descriptor_pointer: number;
  endpoint_descriptor_hexadecimal: string;
  destination_user_datagram_port: number | null;
  destination_internet_protocol_version_four_address: string | null;
  subscriber_device_name_pointer: number;
  subscriber_device_name: string | null;
  subscriber_flow_name_pointer: number;
  subscriber_flow_name: string | null;
  raw_record_hexadecimal: string;
}

export interface TransmitterFlowStatusPage {
  maximum_flow_slots: number;
  reported_flow_count: number;
  flows: TransmitterFlowStatusRecord[];
  unparsed_records: Array<{ raw_record_hexadecimal: string; record_pointer: number }>;
  raw_body_hexadecimal: string;
}

function transmitterRecordGeometry(
  response: Uint8Array,
  recordOffset: number
): { recordEnd: number; segments: number[] } | null {
  const segments: number[] = [];
  let segment = recordOffset;
  for (;;) {
    if (segment + 2 > response.length) return null;
    const distance = response[segment];
    if (distance === 0) return null;
    segments.push(segment);
    if (response[segment + 1] === 0) {
      return { recordEnd: segment + 2, segments };
    }
    const next = segment + distance * 2;
    if (next <= segment || next > response.length) return null;
    if (segments.length >= 32) return null;
    segment = next;
  }
}

function parseTransmitterFlowStatusRecord(
  response: Uint8Array,
  recordPointer: number
): TransmitterFlowStatusRecord | null {
  const geometry = transmitterRecordGeometry(response, recordPointer);
  if (!geometry || geometry.segments.length < 3) return null;
  const { recordEnd, segments } = geometry;
  const record = response.subarray(recordPointer, recordEnd);
  const firstSegmentEnd = segments[1];
  const firstSegmentU16 = (offset: number): number | undefined =>
    recordPointer + offset + 2 <= firstSegmentEnd ? readU16Be(record, offset) : undefined;
  const globalFlowId = firstSegmentU16(2);
  const mediaTypeCode = firstSegmentU16(6);
  const mediaLocalFlowId = firstSegmentU16(8);
  if (globalFlowId === undefined || mediaTypeCode === undefined || mediaLocalFlowId === undefined) return null;
  if (globalFlowId === 0 || mediaTypeCode === 0 || mediaLocalFlowId === 0) return null;
  const configurationFlags =
    recordPointer + 12 + 4 <= firstSegmentEnd ? readU32Be(record, 12) : undefined;
  const flowNamePointer = firstSegmentU16(20);
  const formatPointer = firstSegmentU16(22);
  if (configurationFlags === undefined || flowNamePointer === undefined || formatPointer === undefined) return null;
  const flowName = nulTerminatedString(response, flowNamePointer);
  if (flowName === null) return null;
  const formatSize = mediaTypeCode === MEDIA_TYPE_CODES.AUDIO ? 8 : mediaTypeCode === MEDIA_TYPE_CODES.VIDEO ? 16 : 0;
  if (formatSize === 0) return null;
  const formatOffset = formatPointer;
  if (formatOffset + formatSize > response.length || formatOffset + formatSize > recordPointer) return null;
  const formatDescriptor = response.subarray(formatOffset, formatOffset + formatSize);
  let sampleRate: number | null = null;
  let encoding: number | null = null;
  if (mediaTypeCode === MEDIA_TYPE_CODES.AUDIO) {
    sampleRate = readU32Be(formatDescriptor, 0) ?? null;
    encoding = readU32Be(formatDescriptor, 4) ?? null;
    if (!sampleRate || !encoding) return null;
  }

  const subscriber = segments[1];
  const subscriberEnd = segments[2];
  if (subscriber + 10 > subscriberEnd) return null;
  const subscriberDeviceNamePointer = readU16Be(response, subscriber + 4);
  const subscriberFlowNamePointer = readU16Be(response, subscriber + 6);
  const mediaClassRaw = readU16Be(response, subscriber + 8);
  if (subscriberDeviceNamePointer === undefined || subscriberFlowNamePointer === undefined || mediaClassRaw === undefined) return null;
  let subscriberDeviceName: string | null = null;
  if (subscriberDeviceNamePointer !== 0) {
    subscriberDeviceName = nulTerminatedString(response, subscriberDeviceNamePointer);
    if (subscriberDeviceName === null) return null;
  }
  let subscriberFlowName: string | null = null;
  if (subscriberFlowNamePointer !== 0) {
    subscriberFlowName = nulTerminatedString(response, subscriberFlowNamePointer);
    if (subscriberFlowName === null) return null;
  }

  const endpointSegment = segments[2];
  const endpointSegmentEnd = segments[3];
  if (endpointSegmentEnd === undefined || endpointSegment + 6 > endpointSegmentEnd) return null;
  const endpointPointer = readU16Be(response, endpointSegment + 4);
  if (endpointPointer === undefined) return null;
  if (endpointPointer + 8 > response.length) return null;
  const endpoint = response.subarray(endpointPointer, endpointPointer + 8);
  let port: number | null = null;
  let address: string | null = null;
  if (endpoint[0] === 0x08 && endpoint[1] === 0x02) {
    port = readU16Be(endpoint, 2) ?? null;
    address = ipv4At(endpoint, 4);
  }
  let flowType: 'unicast' | 'multicast' | null = null;
  if (address !== null && address !== '0.0.0.0') flowType = receiverFlowType(address);

  let channelSlotHeader: number | null = null;
  let channelSlotCount: number | null = null;
  let channelIds: number[] = [];
  let populatedIds: number[] = [];
  let populatedSlotCount = 0;
  if (mediaTypeCode === MEDIA_TYPE_CODES.AUDIO) {
    let matches = 0;
    for (let index = 0; index < segments.length; index += 1) {
      const segmentStart = segments[index];
      const segmentEnd = index + 1 < segments.length ? segments[index + 1] : recordEnd;
      const count = readU16Be(response, segmentStart + 2);
      if (count === undefined || segmentStart + 4 > segmentEnd) continue;
      const expectedSize = 4 + count * 2 + 2;
      if (expectedSize > 510) continue;
      const expectedNextWords = expectedSize >> 1;
      const expectedTerminalWords = expectedNextWords + 2;
      if (segmentEnd - segmentStart === expectedSize &&
          response[segmentStart] === expectedNextWords &&
          response[segmentStart + 1] === expectedTerminalWords) {
        matches += 1;
        if (matches > 1) return null;
        channelSlotHeader = readU16Be(response, segmentStart) ?? null;
        channelSlotCount = count;
        channelIds = [];
        for (let slot = 0; slot < count; slot += 1) {
          channelIds.push(readU16Be(response, segmentStart + 4 + slot * 2) ?? 0);
        }
        populatedIds = channelIds.filter((id) => id !== 0);
        populatedSlotCount = populatedIds.length;
      }
    }
  }

  return {
    record_pointer: recordPointer,
    record_length_bytes: recordEnd - recordPointer,
    global_flow_id: globalFlowId,
    media_type_code: mediaTypeCode,
    media_local_flow_id: mediaLocalFlowId,
    flow_name_pointer: flowNamePointer,
    flow_name: flowName,
    configuration_flags: configurationFlags,
    automatically_allocated: (configurationFlags & FLOW_FLAG_BITS.AUTOMATIC) !== 0,
    persistent: (configurationFlags & FLOW_FLAG_BITS.PERSISTENT) !== 0,
    advertised: (configurationFlags & FLOW_FLAG_BITS.UNADVERTISED) === 0,
    flow_type: flowType,
    media_class: mediaClassRaw,
    media_mode: mediaMode(mediaClassRaw),
    format_pointer: formatPointer,
    format_descriptor_hexadecimal: bytesToHex(formatDescriptor),
    sample_rate: sampleRate,
    encoding,
    channel_slot_segment_header: channelSlotHeader,
    channel_slot_count: channelSlotCount,
    transmitter_channel_ids_by_slot: channelIds,
    populated_transmitter_channel_ids: populatedIds,
    populated_slot_count: populatedSlotCount,
    endpoint_descriptor_pointer: endpointPointer,
    endpoint_descriptor_hexadecimal: bytesToHex(endpoint),
    destination_user_datagram_port: port,
    destination_internet_protocol_version_four_address: address,
    subscriber_device_name_pointer: subscriberDeviceNamePointer,
    subscriber_device_name: subscriberDeviceName,
    subscriber_flow_name_pointer: subscriberFlowNamePointer,
    subscriber_flow_name: subscriberFlowName,
    raw_record_hexadecimal: bytesToHex(record),
  };
}

export function parseTransmitterFlowStatusPage(
  response: Uint8Array
): TransmitterFlowStatusPage | null {
  const inspection = inspectNativeArcResponse(response, {
    expectedPairs: modernArcProtocolOpcodes(NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809),
    acceptedResults: [ARC_RESULT_CODES.Success],
  });
  if (!inspection.valid) return null;
  const body = inspection.envelope.body;
  if (body.length < 12) return null;
  const maximumFlowSlots = body[6];
  const reportedFlowCount = body[7];
  if (maximumFlowSlots < 1 || maximumFlowSlots > 32 || reportedFlowCount > maximumFlowSlots) return null;
  const tableEnd = MODERN_ARC_POINTER_TABLE_OFFSET + reportedFlowCount * 2;
  if (tableEnd > response.length) return null;
  const pointers: number[] = [];
  for (let index = 0; index < reportedFlowCount; index += 1) {
    const pointer = readU16Be(response, MODERN_ARC_POINTER_TABLE_OFFSET + index * 2);
    if (pointer === undefined || pointer < tableEnd || pointer >= response.length || pointers.includes(pointer)) {
      return null;
    }
    pointers.push(pointer);
  }
  const flows: TransmitterFlowStatusRecord[] = [];
  const unparsed: Array<{ raw_record_hexadecimal: string; record_pointer: number }> = [];
  for (const pointer of pointers) {
    const record = parseTransmitterFlowStatusRecord(response, pointer);
    if (record) {
      flows.push(record);
    } else {
      const next = pointers.filter((candidate) => candidate > pointer).sort((a, b) => a - b)[0] ?? response.length;
      unparsed.push({ raw_record_hexadecimal: bytesToHex(response.subarray(pointer, next)), record_pointer: pointer });
    }
  }
  const ranges = flows
    .map((flow) => [flow.record_pointer, flow.record_pointer + flow.record_length_bytes] as [number, number])
    .sort((a, b) => a[0] - b[0]);
  for (let index = 1; index < ranges.length; index += 1) {
    if (ranges[index - 1][1] > ranges[index][0]) return null;
  }
  const flowIds = new Set<number>();
  const mediaIds = new Set<string>();
  for (const flow of flows) {
    const mediaKey = `${flow.media_type_code}:${flow.media_local_flow_id}`;
    if (flow.global_flow_id > maximumFlowSlots || flowIds.has(flow.global_flow_id) || mediaIds.has(mediaKey)) {
      return null;
    }
    flowIds.add(flow.global_flow_id);
    mediaIds.add(mediaKey);
  }
  return {
    maximum_flow_slots: maximumFlowSlots,
    reported_flow_count: reportedFlowCount,
    flows,
    unparsed_records: unparsed,
    raw_body_hexadecimal: bytesToHex(body),
  };
}

export interface ReceiverFlowInterfaceEndpoint {
  pointer: number;
  descriptor_length_bytes: number;
  kind: number;
  udp_port: number;
  ipv4_address: string | null;
  raw_descriptor_hexadecimal: string;
}

export interface ReceiverFlowChannelMapSlice {
  pointer: number;
  starting_receiver_channel: number;
  byte_count: number;
  next_pointer: number;
  mapping_hexadecimal: string;
}

export interface ExternalRtpFlowIdentity {
  pointer: number;
  length_words: number;
  reserved: number;
  presence_mask: number;
  source_ipv4: string | null;
  session_id: bigint | null;
  unknown_optional_field_raw: bigint | null;
  clock_offset: number | null;
  optional_code: number | null;
  inconsistent_presence_mask: number;
  raw_descriptor_hexadecimal: string;
}

export interface SegmentedReceiverFlowEndpoint {
  pointer: number;
  descriptor_length_bytes: number;
  kind: number;
  udp_port: number | null;
  ipv4_address: string | null;
  raw_descriptor_hexadecimal: string;
}

export interface SegmentedReceiverFlowStatus {
  record_layout: 'media4_segmented';
  media_type: 'video';
  raw_options: number;
  raw_current_scalar: number;
  raw_scheme: number;
  format_subtype: number | null;
  codec_identifier: number | null;
  transport_description_selector: number;
  transport_description_reference: number;
  flow_channel_slot_count: number;
  channel_map_slices: ReceiverFlowChannelMapSlice[];
  receiver_channel_numbers_by_flow_channel: number[][];
  interface_endpoints: Array<SegmentedReceiverFlowEndpoint | null>;
  raw_indexed_endpoint_state: number;
  endpoint_decoding_complete: boolean;
  unsupported_fields: string[];
}

export interface ModernArcReceiverFlowStatus {
  record_pointer: number;
  record_length_bytes: number;
  record_type_code: number;
  flow_number: number;
  flow_type: string | null;
  media_type_code: number;
  media_local_flow_id: number;
  flow_type_code: number | null;
  flow_name_pointer: number;
  flow_name: string;
  format_pointer: number;
  format_descriptor_hexadecimal: string;
  sample_rate: number | null;
  encoding: number | null;
  latency_nanoseconds: number | null;
  local_receiver_channel_count: number;
  receiver_mapping_descriptor_pointer: number;
  receiver_mapping_descriptor_hexadecimal: string;
  status_flags: number | null;
  status_code: number | null;
  endpoint_descriptor_hexadecimal: string;
  destination_user_datagram_port: number | null;
  destination_internet_protocol_version_four_address: string | null;
  raw_record_hexadecimal: string;
  segmented?: SegmentedReceiverFlowStatus | null;
}

export interface ModernArcReceiverFlowStatusPage {
  protocol_id: number;
  transaction_id: number;
  opcode: number;
  result_code: number;
  page_disposition: 'complete' | 'more_pages';
  maximum_flow_slots: number;
  reported_flow_count: number;
  flows: ModernArcReceiverFlowStatus[];
  raw_body_hexadecimal: string;
}

export interface ReceiverFlow {
  record_layout: 'fixed_20_byte' | 'fixed_48_byte';
  flow_number: number;
  flags: number;
  flow_type: 'unicast' | 'multicast' | null;
  sample_rate: number;
  format_metadata_hexadecimal: number[] | null;
  encoding: number;
  interface_count: number;
  flow_channel_slot_count: number;
  receiver_bitmap_word_count: number | null;
  interface_endpoints: ReceiverFlowInterfaceEndpoint[];
  unrecognized_endpoint_descriptors_hexadecimal: string[];
  endpoint_decoding_complete: boolean;
  receiver_bitmaps_hexadecimal: string[];
  channel_map_slices: ReceiverFlowChannelMapSlice[];
  receiver_channel_numbers_by_flow_channel: number[][];
  subscription_status_code: number | null;
  interface_state_bitmap: number | null;
  status_flags: number | null;
  status_unknown: number | null;
  flow_status_word: number | null;
  interface_bitmap: number | null;
  latency_nanoseconds: number | null;
  transport: number;
  external_identity_pointer: number;
  external_identity: ExternalRtpFlowIdentity | null;
  effective_subscription_identities: ReceiverFlowSubscriptionIdentity[];
  status_descriptor_hexadecimal: string | null;
  raw_record_hexadecimal: string;
}

export interface ReceiverFlowSubscriptionIdentity {
  receiver_channel: number;
  flow_slot: number;
  source_ipv4: string;
  session_id: bigint;
  interface_endpoints: ReceiverFlowInterfaceEndpoint[];
}

export interface ReceiverFlowPage {
  protocol_id: number;
  result_code: number;
  page_disposition: 'complete' | 'more_pages';
  maximum_flow_slots: number;
  reported_flow_count: number;
  flows: ReceiverFlow[];
}

function readU64Be(data: Uint8Array, offset: number): bigint | null {
  if (offset < 0 || offset + 8 > data.length) return null;
  let value = 0n;
  for (let index = 0; index < 8; index += 1) {
    value = (value << 8n) | BigInt(data[offset + index]);
  }
  return value;
}

function bodyOffset(pointer: number): number | null {
  const offset = pointer - RESPONSE_HEADER_SIZE;
  return offset >= 0 ? offset : null;
}

function effectiveSubscriptionIdentities(
  identity: ExternalRtpFlowIdentity | null,
  channelsByFlowChannel: number[][],
  endpoints: ReceiverFlowInterfaceEndpoint[]
): ReceiverFlowSubscriptionIdentity[] {
  const identities: ReceiverFlowSubscriptionIdentity[] = [];
  if (!identity || identity.source_ipv4 === null || identity.session_id === null) return identities;
  channelsByFlowChannel.forEach((channels, slotIndex) => {
    const flowSlot = slotIndex + 1;
    for (const receiverChannel of channels) {
      identities.push({
        receiver_channel: receiverChannel,
        flow_slot: flowSlot,
        source_ipv4: identity.source_ipv4 as string,
        session_id: identity.session_id as bigint,
        interface_endpoints: endpoints.map((endpoint) => ({ ...endpoint })),
      });
    }
  });
  return identities;
}
function parseExternalRtpIdentity(body: Uint8Array, pointer: number): ExternalRtpFlowIdentity | null {
  const offset = bodyOffset(pointer);
  if (offset === null || offset >= body.length) return null;
  const lengthWords = body[offset];
  if (lengthWords < 2) return null;
  const descriptorEnd = offset + lengthWords * 2;
  if (descriptorEnd > body.length) return null;
  const descriptor = body.subarray(offset, descriptorEnd);
  const presenceMask = readU16Be(descriptor, 2);
  if (presenceMask === undefined) return null;
  let inconsistent = 0;
  const present = (bit: number, minimumWords: number): boolean => {
    if ((presenceMask & bit) === 0) return false;
    if (lengthWords < minimumWords) {
      inconsistent |= bit;
      return false;
    }
    return true;
  };
  const hasSource = present(0x0001, 4);
  const hasSession = present(0x0002, 8);
  const hasUnknown = present(0x0004, 12);
  const hasClock = present(0x0008, 14);
  const hasOptional = present(0x0010, 15);
  const sourceIpv4 = hasSource ? ipv4At(descriptor, 4) : null;
  if (hasSource && sourceIpv4 === null) return null;
  return {
    pointer,
    length_words: lengthWords,
    reserved: descriptor[1],
    presence_mask: presenceMask,
    source_ipv4: sourceIpv4,
    session_id: hasSession ? readU64Be(descriptor, 8) : null,
    unknown_optional_field_raw: hasUnknown ? readU64Be(descriptor, 16) : null,
    clock_offset: hasClock ? readU32Be(descriptor, 24) ?? null : null,
    optional_code: hasOptional ? descriptor[28] : null,
    inconsistent_presence_mask: inconsistent,
    raw_descriptor_hexadecimal: bytesToHex(descriptor),
  };
}

function receiverChannelNumbers(bitmap: Uint8Array): number[] | null {
  if (bitmap.length === 0 || bitmap.length % 2 !== 0) return null;
  const numbers: number[] = [];
  for (let wordIndex = 0; wordIndex < bitmap.length / 2; wordIndex += 1) {
    const word = readU16Be(bitmap, wordIndex * 2);
    if (word === undefined) return null;
    for (let bit = 0; bit < 16; bit += 1) {
      if ((word & (1 << bit)) !== 0) numbers.push(wordIndex * 16 + bit + 1);
    }
  }
  return numbers;
}

function receiverFlowTypeFromEndpoints(endpoints: ReceiverFlowInterfaceEndpoint[]): 'unicast' | 'multicast' | null {
  const address = endpoints.find((endpoint) => endpoint.ipv4_address !== null)?.ipv4_address ?? null;
  return receiverFlowType(address);
}

function isVideoSegmentedRow(response: Uint8Array, pointer: number): boolean {
  return (
    readU16Be(response, pointer) === 0x1626 &&
    readU16Be(response, pointer + 6) === MEDIA_TYPE_CODES.VIDEO &&
    readU16Be(response, pointer + 68) === 0x0404
  );
}

const VIDEO_SEGMENTED_ROW_BYTES = 76;
const VIDEO_SEGMENTED_FORMAT_BYTES = 16;
const VIDEO_SEGMENTED_FORMAT_HEADER = [2, 8, 0, 0, 6, 6, 0, 0] as const;
const VIDEO_SEGMENTED_RECEIVER_SEGMENT = 44;
const VIDEO_SEGMENTED_ENDPOINT_SEGMENT = 68;
const VIDEO_SEGMENTED_MAXIMUM_ENDPOINTS = 2;

/**
 * Tracks the objects referenced by a video-segmented modern ARC receiver row.
 * Every referenced object must live outside every row of the page.
 */
class VideoSegmentedObjects {
  readonly spans: Array<[number, number]> = [];

  constructor(
    private readonly packet: Uint8Array,
    private readonly directoryEnd: number,
    private readonly rowStart: number,
    private readonly rowEnd: number
  ) {}

  object(pointer: number, length: number, alignment: number): Uint8Array | null {
    const start = pointer;
    const end = start + length;
    if (start < this.directoryEnd || start % alignment !== 0) return null;
    if (rangesOverlap(start, end, this.rowStart, this.rowEnd)) return null;
    if (start < 0 || end > this.packet.length) return null;
    this.spans.push([start, end]);
    return this.packet.subarray(start, end);
  }

  name(pointer: number): string | null {
    const start = pointer;
    if (start < 0 || start > this.packet.length) return null;
    let terminator = -1;
    for (let index = start; index < this.packet.length; index += 1) {
      if (this.packet[index] === 0) {
        terminator = index;
        break;
      }
    }
    if (terminator < 0) return null;
    const length = terminator - start + 1;
    const bytes = this.object(pointer, length, 1);
    if (bytes === null || length === 1) return null;
    try {
      return strictUtf8.decode(bytes.subarray(0, length - 1));
    } catch {
      return null;
    }
  }

  mapping(
    head: number,
    slotCount: number
  ): { slices: ReceiverFlowChannelMapSlice[]; slots: number[][] } | null {
    let pointer = head;
    const visited = new Set<number>();
    const channels = new Map<number, number>();
    const slices: ReceiverFlowChannelMapSlice[] = [];
    const slots: number[][] = [];
    const nodes: Array<[number, number]> = [];

    while (pointer !== 0) {
      if (visited.has(pointer)) return null;
      visited.add(pointer);
      const offset = pointer;
      const first = readU16Be(this.packet, offset);
      const span = readU16Be(this.packet, offset + 2);
      const next = readU16Be(this.packet, offset + 4);
      if (first === undefined || span === undefined || next === undefined) return null;
      if (first === 0 || span < 2 || span % 2 !== 0) return null;
      const length = 6 + span;
      const range: [number, number] = [offset, offset + length];
      if (nodes.some(([nodeStart, nodeEnd]) => rangesOverlap(nodeStart, nodeEnd, range[0], range[1]))) {
        return null;
      }
      const bytes = this.object(pointer, length, 2);
      if (bytes === null) return null;
      nodes.push(range);
      const mapping = bytes.subarray(6);
      for (let index = 0; index < mapping.length; index += 1) {
        const slot = mapping[index];
        if (slot === 0) continue;
        if (slot > slotCount) return null;
        const channel = first + index;
        if (channel > 0xffff) return null;
        if (channels.has(channel)) return null;
        channels.set(channel, slot);
        while (slots.length < slot) slots.push([]);
        slots[slot - 1].push(channel);
      }
      slices.push({
        pointer,
        starting_receiver_channel: first,
        byte_count: span,
        next_pointer: next,
        mapping_hexadecimal: bytesToHex(mapping),
      });
      pointer = next;
    }
    return { slices, slots };
  }

  endpoint(pointer: number): SegmentedReceiverFlowEndpoint | null {
    const start = pointer;
    if (start < 0 || start >= this.packet.length) return null;
    const length = this.packet[start];
    if (length < 2) return null;
    const bytes = this.object(pointer, length, 4);
    if (bytes === null) return null;
    const kind = bytes[1];
    let port: number | null = null;
    let address: string | null = null;
    if (kind === 2) {
      if (length !== 8) return null;
      const parsedPort = readU16Be(bytes, 2);
      const parsedAddress = ipv4At(bytes, 4);
      if (parsedPort === undefined || parsedAddress === null) return null;
      port = parsedPort;
      address = parsedAddress;
    }
    return {
      pointer,
      descriptor_length_bytes: length,
      kind,
      udp_port: port,
      ipv4_address: address,
      raw_descriptor_hexadecimal: bytesToHex(bytes),
    };
  }
}

function parseVideoSegmentedReceiverRecord(
  packet: Uint8Array,
  pointer: number,
  directoryEnd: number
): { flow: ModernArcReceiverFlowStatus; referencedRanges: Array<[number, number]> } | null {
  const start = pointer;
  const rowEnd = start + VIDEO_SEGMENTED_ROW_BYTES;
  if (rowEnd > packet.length) return null;
  const row = packet.subarray(start, rowEnd);
  if (
    start % 4 !== 0 ||
    readU16Be(row, 0) !== 0x1626 ||
    readU16Be(row, VIDEO_SEGMENTED_RECEIVER_SEGMENT) !== 0x0c10 ||
    readU16Be(row, VIDEO_SEGMENTED_ENDPOINT_SEGMENT) !== 0x0404
  ) {
    return null;
  }
  const globalFlowId = readU16Be(row, 2);
  const localFlowId = readU16Be(row, 8);
  const endpointCount = row[VIDEO_SEGMENTED_ENDPOINT_SEGMENT + 2];
  if (
    globalFlowId === undefined ||
    localFlowId === undefined ||
    endpointCount === undefined ||
    globalFlowId === 0 ||
    localFlowId === 0 ||
    endpointCount > VIDEO_SEGMENTED_MAXIMUM_ENDPOINTS
  ) {
    return null;
  }

  const objects = new VideoSegmentedObjects(packet, directoryEnd, start, rowEnd);
  const namePointer = readU16Be(row, 20);
  if (namePointer === undefined) return null;
  const name = objects.name(namePointer);
  if (name === null) return null;
  const formatPointer = readU16Be(row, 22);
  if (formatPointer === undefined) return null;
  let format: Uint8Array | null = null;
  if (formatPointer !== 0) {
    const bytes = objects.object(formatPointer, VIDEO_SEGMENTED_FORMAT_BYTES, 4);
    if (bytes === null) return null;
    if (!VIDEO_SEGMENTED_FORMAT_HEADER.every((byte, index) => bytes[index] === byte)) {
      return null;
    }
    format = bytes;
  }
  const slots = readU16Be(row, VIDEO_SEGMENTED_RECEIVER_SEGMENT + 12);
  const mappingHead = readU16Be(row, VIDEO_SEGMENTED_RECEIVER_SEGMENT + 14);
  if (slots === undefined || mappingHead === undefined) return null;
  const mapping = objects.mapping(mappingHead, slots);
  if (mapping === null) return null;
  const endpoints: Array<SegmentedReceiverFlowEndpoint | null> = [];
  const unsupported: string[] = [];
  for (let index = 0; index < endpointCount; index += 1) {
    const endpointPointer = readU16Be(row, VIDEO_SEGMENTED_ENDPOINT_SEGMENT + 4 + index * 2);
    if (endpointPointer === undefined) return null;
    const endpoint = endpointPointer === 0 ? null : objects.endpoint(endpointPointer);
    if (endpointPointer !== 0 && endpoint === null) return null;
    if (endpoint !== null && endpoint.kind !== 2) unsupported.push('endpoint_address_family');
    endpoints.push(endpoint);
  }
  const selector = readU16Be(row, VIDEO_SEGMENTED_RECEIVER_SEGMENT + 8);
  const description = readU16Be(row, VIDEO_SEGMENTED_RECEIVER_SEGMENT + 10);
  const rawOptions = readU32Be(row, 12);
  const rawCurrentScalar = readU32Be(row, 24);
  const rawScheme = row[34];
  const rawIndexedEndpointState = row[VIDEO_SEGMENTED_ENDPOINT_SEGMENT + 3];
  if (
    selector === undefined ||
    description === undefined ||
    rawOptions === undefined ||
    rawCurrentScalar === undefined ||
    rawScheme === undefined ||
    rawIndexedEndpointState === undefined
  ) {
    return null;
  }
  if (description !== 0) unsupported.push('transport_description');

  const primary = endpoints.length > 0 ? endpoints[0] : null;
  const endpointDecodingComplete = !unsupported.includes('endpoint_address_family');
  const formatHex = format === null ? '' : bytesToHex(format);
  const subtype = format === null ? null : readU32Be(format, 8) ?? null;
  const codec = format === null ? null : readU32Be(format, 12) ?? null;
  const channelCount = mapping.slots.reduce((total, channels) => total + channels.length, 0);
  if (channelCount > 0xffff) return null;
  const firstSlice = mapping.slices[0];
  const mappingHex =
    firstSlice === undefined
      ? ''
      : bytesToHex(
          packet.subarray(firstSlice.pointer, firstSlice.pointer + 6 + firstSlice.byte_count)
        );

  const flow: ModernArcReceiverFlowStatus = {
    record_pointer: pointer,
    record_length_bytes: VIDEO_SEGMENTED_ROW_BYTES,
    record_type_code: 0x1626,
    flow_number: globalFlowId,
    flow_type: null,
    media_type_code: MEDIA_TYPE_CODES.VIDEO,
    media_local_flow_id: localFlowId,
    flow_type_code: null,
    flow_name_pointer: namePointer,
    flow_name: name,
    format_pointer: formatPointer,
    format_descriptor_hexadecimal: formatHex,
    sample_rate: null,
    encoding: null,
    latency_nanoseconds: null,
    local_receiver_channel_count: channelCount,
    receiver_mapping_descriptor_pointer: mappingHead,
    receiver_mapping_descriptor_hexadecimal: mappingHex,
    status_flags: null,
    status_code: null,
    endpoint_descriptor_hexadecimal: primary?.raw_descriptor_hexadecimal ?? '',
    destination_user_datagram_port: primary?.udp_port ?? null,
    destination_internet_protocol_version_four_address: primary?.ipv4_address ?? null,
    raw_record_hexadecimal: bytesToHex(row),
    segmented: {
      record_layout: 'media4_segmented',
      media_type: 'video',
      raw_options: rawOptions,
      raw_current_scalar: rawCurrentScalar,
      raw_scheme: rawScheme,
      format_subtype: subtype,
      codec_identifier: codec,
      transport_description_selector: selector,
      transport_description_reference: description,
      flow_channel_slot_count: slots,
      channel_map_slices: mapping.slices,
      receiver_channel_numbers_by_flow_channel: mapping.slots,
      interface_endpoints: endpoints,
      raw_indexed_endpoint_state: rawIndexedEndpointState,
      endpoint_decoding_complete: endpointDecodingComplete,
      unsupported_fields: unsupported,
    },
  };
  return { flow, referencedRanges: objects.spans };
}

function parseModernReceiverRecord(
  response: Uint8Array,
  recordPointer: number,
  minimumPointer: number,
  protocolId: number
): ModernArcReceiverFlowStatus | null {
  let recordSize: number;
  let localReceiverCountOffset: number;
  let mappingPointerOffset: number;
  let statusFlagsOffset: number;
  let statusCodeOffset: number;
  let endpointOffset: number;
  let expectedType: number;
  if (protocolId === NET_AUDIO_PROTOCOLS.ARC_2809) {
    [recordSize, localReceiverCountOffset, mappingPointerOffset, statusFlagsOffset, statusCodeOffset, endpointOffset, expectedType] = [84, 52, 54, 60, 62, 68, 0x1422];
  } else if (protocolId === NET_AUDIO_PROTOCOLS.ARC_280C || protocolId === NET_AUDIO_PROTOCOLS.ARC_280F) {
    [recordSize, localReceiverCountOffset, mappingPointerOffset, statusFlagsOffset, statusCodeOffset, endpointOffset, expectedType] = [92, 56, 58, 68, 70, 76, 0x1626];
  } else {
    return null;
  }
  const recordEnd = recordPointer + recordSize;
  if (recordEnd > response.length) return null;
  const record = response.subarray(recordPointer, recordEnd);
  if (readU16Be(record, 0) !== expectedType) return null;
  const flowNumber = readU16Be(record, 2);
  const mediaTypeCode = readU16Be(record, 6);
  const mediaLocalFlowId = readU16Be(record, 8);
  const localReceiverCount = readU16Be(record, localReceiverCountOffset);
  if (flowNumber === undefined || flowNumber === 0 || mediaTypeCode === undefined ||
      (mediaTypeCode !== MEDIA_TYPE_CODES.AUDIO && mediaTypeCode !== MEDIA_TYPE_CODES.VIDEO) ||
      mediaLocalFlowId === undefined || mediaLocalFlowId === 0 ||
      localReceiverCount === undefined || localReceiverCount === 0) {
    return null;
  }
  const flowNamePointer = readU16Be(record, 20);
  const formatPointer = readU16Be(record, 22);
  if (flowNamePointer === undefined || flowNamePointer < minimumPointer) return null;
  const flowName = nulTerminatedString(response, flowNamePointer);
  if (flowName === null) return null;
  if (formatPointer === undefined) return null;
  const formatOffset = formatPointer;
  if (formatOffset < minimumPointer) return null;
  const formatSize = mediaTypeCode === MEDIA_TYPE_CODES.AUDIO ? 8 : 16;
  if (formatOffset + formatSize > response.length || formatOffset + formatSize > recordPointer) return null;
  const formatDescriptor = response.subarray(formatOffset, formatOffset + formatSize);
  let sampleRate: number | null = null;
  let encoding: number | null = null;
  let latency: number | null = null;
  if (mediaTypeCode === MEDIA_TYPE_CODES.AUDIO) {
    sampleRate = readU32Be(formatDescriptor, 0) ?? null;
    encoding = readU32Be(formatDescriptor, 4) ?? null;
    if (!sampleRate || !encoding) return null;
    latency = readU32Be(record, 24) ?? null;
  }
  const mappingPointer = readU16Be(record, mappingPointerOffset);
  if (mappingPointer === undefined || mappingPointer < minimumPointer) return null;
  if (mappingPointer + 8 > response.length) return null;
  const mappingDescriptor = response.subarray(mappingPointer, mappingPointer + 8);
  const endpointDescriptor = record.subarray(endpointOffset, endpointOffset + 8);
  let port: number | null = null;
  let address: string | null = null;
  if (endpointDescriptor[0] === 0x08 && endpointDescriptor[1] === 0x02) {
    port = readU16Be(endpointDescriptor, 2) ?? null;
    address = ipv4At(endpointDescriptor, 4);
  }
  return {
    record_pointer: recordPointer,
    record_length_bytes: recordSize,
    record_type_code: expectedType,
    flow_number: flowNumber,
    flow_type: null,
    media_type_code: mediaTypeCode,
    media_local_flow_id: mediaLocalFlowId,
    flow_type_code: readU16Be(record, 14) ?? null,
    flow_name_pointer: flowNamePointer,
    flow_name: flowName,
    format_pointer: formatPointer,
    format_descriptor_hexadecimal: bytesToHex(formatDescriptor),
    sample_rate: sampleRate,
    encoding,
    latency_nanoseconds: latency,
    local_receiver_channel_count: localReceiverCount,
    receiver_mapping_descriptor_pointer: mappingPointer,
    receiver_mapping_descriptor_hexadecimal: bytesToHex(mappingDescriptor),
    status_flags: readU16Be(record, statusFlagsOffset) ?? null,
    status_code: readU16Be(record, statusCodeOffset) ?? null,
    endpoint_descriptor_hexadecimal: bytesToHex(endpointDescriptor),
    destination_user_datagram_port: port,
    destination_internet_protocol_version_four_address: address,
    raw_record_hexadecimal: bytesToHex(record),
  };
}

export function parseModernArcReceiverFlowStatusPage(
  response: Uint8Array
): ModernArcReceiverFlowStatusPage | null {
  const inspection = inspectNativeArcResponse(response, {
    expectedPairs: modernArcProtocolOpcodes(NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809),
    acceptedResults: [ARC_RESULT_CODES.Success, ARC_RESULT_CODES.MorePages],
  });
  if (!inspection.valid) return null;
  const { envelope, result } = inspection;
  const body = envelope.body;
  if (body.length < 8) return null;
  const maximumFlowSlots = body[6];
  const reportedFlowCount = body[7];
  if (reportedFlowCount > maximumFlowSlots) return null;
  if (reportedFlowCount === 0 && envelope.resultCode !== ARC_RESULT_CODES.Success) return null;
  const directoryEnd = MODERN_ARC_POINTER_TABLE_OFFSET + maximumFlowSlots * 2;
  if (directoryEnd > response.length) return null;
  const tableEnd = MODERN_ARC_POINTER_TABLE_OFFSET + reportedFlowCount * 2;
  if (tableEnd > response.length) return null;
  const pointers: number[] = [];
  const seen = new Set<number>();
  for (let index = 0; index < reportedFlowCount; index += 1) {
    const pointer = readU16Be(response, MODERN_ARC_POINTER_TABLE_OFFSET + index * 2);
    if (pointer === undefined || pointer < tableEnd || seen.has(pointer)) return null;
    seen.add(pointer);
    pointers.push(pointer);
  }
  const flows: ModernArcReceiverFlowStatus[] = [];
  const ranges: Array<[number, number]> = [];
  const referencedRanges: Array<[number, number]> = [];
  for (const pointer of pointers) {
    if (pointer < directoryEnd) return null;
    let flow: ModernArcReceiverFlowStatus | null;
    if (isVideoSegmentedRow(response, pointer)) {
      const video = parseVideoSegmentedReceiverRecord(response, pointer, directoryEnd);
      flow = video?.flow ?? null;
      if (video) referencedRanges.push(...video.referencedRanges);
    } else {
      flow = parseModernReceiverRecord(response, pointer, directoryEnd, envelope.protocolId);
    }
    if (!flow) return null;
    const end = pointer + flow.record_length_bytes;
    if (end > response.length) return null;
    ranges.push([pointer, end]);
    flows.push(flow);
  }
  ranges.sort((a, b) => a[0] - b[0]);
  for (let index = 1; index < ranges.length; index += 1) {
    if (ranges[index - 1][1] > ranges[index][0]) return null;
  }
  for (const [objectStart, objectEnd] of referencedRanges) {
    if (ranges.some(([rowStart, rowEnd]) => rangesOverlap(objectStart, objectEnd, rowStart, rowEnd))) {
      return null;
    }
  }
  const numbers = new Set<number>();
  for (const flow of flows) {
    if (numbers.has(flow.flow_number)) return null;
    numbers.add(flow.flow_number);
  }
  return {
    protocol_id: envelope.protocolId,
    transaction_id: envelope.transactionId,
    opcode: envelope.opcode,
    result_code: envelope.resultCode,
    page_disposition: envelope.resultCode === ARC_RESULT_CODES.Success ? 'complete' : 'more_pages',
    maximum_flow_slots: maximumFlowSlots,
    reported_flow_count: reportedFlowCount,
    flows,
    raw_body_hexadecimal: bytesToHex(body),
  };
}

function parseReceiverFlowRecord48(body: Uint8Array, recordOffset: number): ReceiverFlow | null {
  const header = body.subarray(recordOffset, recordOffset + 48);
  if (header.length !== 48) return null;
  const flowNumber = readU16Be(header, 0);
  const flags = readU16Be(header, 2);
  const sampleRate = readU32Be(header, 4);
  const encoding = readU16Be(header, 10);
  const interfaceCount = readU16Be(header, 12);
  const transport = readU16Be(header, 28);
  const externalIdentityPointer = readU16Be(header, 30);
  const latency = readU32Be(header, 32);
  const flowChannelSlotCount = readU16Be(header, 36);
  const flowStatusWord = readU16Be(header, 44);
  const interfaceBitmap = readU16Be(header, 46);
  if ([flowNumber, flags, sampleRate, encoding, interfaceCount, transport, externalIdentityPointer, latency, flowChannelSlotCount, flowStatusWord, interfaceBitmap].some((value) => value === undefined)) {
    return null;
  }
  const endpoints: ReceiverFlowInterfaceEndpoint[] = [];
  const unrecognized: string[] = [];
  let decodingComplete = (interfaceCount as number) <= 2;
  for (const field of [18, 20]) {
    const pointer = readU16Be(header, field);
    if (pointer === undefined) return null;
    if (pointer === 0) continue;
    const offset = bodyOffset(pointer);
    if (offset === null || offset >= body.length) return null;
    const length = body[offset];
    if (offset + length > body.length || length < 2) return null;
    const descriptor = body.subarray(offset, offset + length);
    const kind = descriptor[1];
    if ((length === 8 || length === 4) && kind === 2) {
      const port = readU16Be(descriptor, 2);
      const address = length === 8 ? ipv4At(descriptor, 4) : null;
      if (port === undefined || (length === 8 && address === null)) return null;
      endpoints.push({
        pointer,
        descriptor_length_bytes: length,
        kind,
        udp_port: port,
        ipv4_address: address,
        raw_descriptor_hexadecimal: bytesToHex(descriptor),
      });
    } else {
      decodingComplete = false;
      unrecognized.push(bytesToHex(descriptor));
    }
  }
  const slices: ReceiverFlowChannelMapSlice[] = [];
  const flowSlotsByChannel = new Map<number, number>();
  const visited = new Set<number>();
  let pointer = readU16Be(header, 38);
  if (pointer === undefined) return null;
  while (pointer !== 0) {
    if (visited.has(pointer) || visited.size >= 256) return null;
    visited.add(pointer);
    const offset = bodyOffset(pointer);
    if (offset === null || offset + 8 > body.length) return null;
    const startingChannel = readU16Be(body, offset);
    const byteCount = readU16Be(body, offset + 2);
    const nextPointer = readU16Be(body, offset + 4);
    if (startingChannel === undefined || byteCount === undefined || nextPointer === undefined) return null;
    if (startingChannel === 0 && byteCount === 0) break;
    if (byteCount % 2 !== 0) return null;
    if (offset + 6 + byteCount > body.length) return null;
    const mapping = body.subarray(offset + 6, offset + 6 + byteCount);
    if (byteCount !== 0 && startingChannel === 0) return null;
    for (let index = 0; index < mapping.length; index += 1) {
      const flowSlot = mapping[index];
      if (flowSlot === 0) continue;
      const receiverChannel = startingChannel + index;
      if (receiverChannel > 0xffff || flowSlot > (flowChannelSlotCount as number)) return null;
      const previous = flowSlotsByChannel.get(receiverChannel);
      if (previous !== undefined && previous !== flowSlot) return null;
      flowSlotsByChannel.set(receiverChannel, flowSlot);
    }
    slices.push({
      pointer,
      starting_receiver_channel: startingChannel,
      byte_count: byteCount,
      next_pointer: nextPointer,
      mapping_hexadecimal: bytesToHex(mapping),
    });
    pointer = nextPointer;
  }
  const channelsBySlot: number[][] = Array.from({ length: flowChannelSlotCount as number }, () => []);
  for (const [channel, slot] of [...flowSlotsByChannel.entries()].sort((a, b) => a[0] - b[0])) {
    if (slot < 1 || slot > channelsBySlot.length) return null;
    channelsBySlot[slot - 1].push(channel);
  }
  const externalIdentity =
    transport === 3 && externalIdentityPointer !== 0
      ? parseExternalRtpIdentity(body, externalIdentityPointer)
      : null;
  if (transport === 3 && externalIdentityPointer !== 0 && !externalIdentity) return null;
  return {
    record_layout: 'fixed_48_byte',
    flow_number: flowNumber as number,
    flags: flags as number,
    flow_type: receiverFlowTypeFromEndpoints(endpoints),
    sample_rate: sampleRate as number,
    format_metadata_hexadecimal: [header[8], header[9]],
    encoding: encoding as number,
    interface_count: interfaceCount as number,
    flow_channel_slot_count: flowChannelSlotCount as number,
    receiver_bitmap_word_count: null,
    interface_endpoints: endpoints,
    unrecognized_endpoint_descriptors_hexadecimal: unrecognized,
    endpoint_decoding_complete: decodingComplete,
    receiver_bitmaps_hexadecimal: [],
    channel_map_slices: slices,
    receiver_channel_numbers_by_flow_channel: channelsBySlot,
    subscription_status_code: null,
    interface_state_bitmap: null,
    status_flags: null,
    status_unknown: null,
    flow_status_word: flowStatusWord as number,
    interface_bitmap: interfaceBitmap as number,
    latency_nanoseconds: latency as number,
    transport: transport as number,
    external_identity_pointer: externalIdentityPointer as number,
    external_identity: externalIdentity,
    effective_subscription_identities: effectiveSubscriptionIdentities(
      externalIdentity,
      channelsBySlot,
      endpoints
    ),
    status_descriptor_hexadecimal: null,
    raw_record_hexadecimal: bytesToHex(header),
  };
}

function parseReceiverFlowRecord(
  body: Uint8Array,
  recordOffset: number,
  recordEnd: number
): ReceiverFlow | null {
  const flags = readU16Be(body, recordOffset + 2);
  if (flags === undefined || (flags & 0x4000) !== 0) return null;
  const interfaceCount = readU16Be(body, recordOffset + 12);
  const flowChannelSlotCount = readU16Be(body, recordOffset + 14);
  const receiverBitmapWordCount = readU16Be(body, recordOffset + 16);
  if (!interfaceCount || !flowChannelSlotCount || !receiverBitmapWordCount) return null;
  const pointerCount = interfaceCount + flowChannelSlotCount + 1;
  const pointerTableStart = recordOffset + 18;
  const recordDataStart = pointerTableStart + pointerCount * 2;
  if (recordDataStart > recordEnd) return null;
  const absolutePointer = (position: number): { pointer: number; offset: number } | null => {
    const pointer = readU16Be(body, position);
    if (pointer === undefined) return null;
    const offset = bodyOffset(pointer);
    if (offset === null || offset < recordDataStart || offset >= recordEnd) return null;
    return { pointer, offset };
  };
  const occupied: Array<[number, number]> = [];
  const endpoints: ReceiverFlowInterfaceEndpoint[] = [];
  for (let index = 0; index < interfaceCount; index += 1) {
    const located = absolutePointer(pointerTableStart + index * 2);
    if (!located) return null;
    const descriptorLength = body[located.offset];
    if (descriptorLength !== 4 && descriptorLength !== 8) return null;
    const end = located.offset + descriptorLength;
    if (end > recordEnd || body[located.offset + 1] !== 2) return null;
    const descriptor = body.subarray(located.offset, end);
    const port = readU16Be(descriptor, 2);
    const address = descriptorLength === 8 ? ipv4At(descriptor, 4) : null;
    if (port === undefined || (descriptorLength === 8 && address === null)) return null;
    occupied.push([located.offset, end]);
    endpoints.push({
      pointer: located.pointer,
      descriptor_length_bytes: descriptorLength,
      kind: 2,
      udp_port: port,
      ipv4_address: address,
      raw_descriptor_hexadecimal: bytesToHex(descriptor),
    });
  }
  const bitmapSize = receiverBitmapWordCount * 2;
  const bitmapsHex: string[] = [];
  const channelsBySlot: number[][] = [];
  for (let index = 0; index < flowChannelSlotCount; index += 1) {
    const located = absolutePointer(pointerTableStart + (interfaceCount + index) * 2);
    if (!located) return null;
    const bitmapEnd = located.offset + bitmapSize;
    if (bitmapEnd > recordEnd) return null;
    const bitmap = body.subarray(located.offset, bitmapEnd);
    occupied.push([located.offset, bitmapEnd]);
    bitmapsHex.push(bytesToHex(bitmap));
    const numbers = receiverChannelNumbers(bitmap);
    if (!numbers) return null;
    channelsBySlot.push(numbers);
  }
  const statusLocated = absolutePointer(pointerTableStart + (interfaceCount + flowChannelSlotCount) * 2);
  if (!statusLocated) return null;
  const statusEnd = statusLocated.offset + 16;
  if (statusEnd > recordEnd) return null;
  const statusDescriptor = body.subarray(statusLocated.offset, statusEnd);
  occupied.push([statusLocated.offset, statusEnd]);
  const transport = readU16Be(statusDescriptor, 12);
  const externalIdentityPointer = readU16Be(statusDescriptor, 14);
  if (transport === undefined || externalIdentityPointer === undefined) return null;
  let externalIdentity: ExternalRtpFlowIdentity | null = null;
  if (transport === 3) {
    const identityOffset = bodyOffset(externalIdentityPointer);
    if (identityOffset === null || identityOffset < recordDataStart || identityOffset >= recordEnd) return null;
    externalIdentity = parseExternalRtpIdentity(body, externalIdentityPointer);
    if (!externalIdentity) return null;
    const identityEnd = identityOffset + externalIdentity.length_words * 2;
    if (identityEnd > recordEnd) return null;
    occupied.push([identityOffset, identityEnd]);
  }
  occupied.sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  for (let index = 0; index < occupied.length; index += 1) {
    const [start, end] = occupied[index];
    if (start < recordDataStart || end > recordEnd || start >= end) return null;
    if (index > 0 && occupied[index - 1][1] > start) return null;
  }
  return {
    record_layout: 'fixed_20_byte',
    flow_number: readU16Be(body, recordOffset) as number,
    flags,
    flow_type: receiverFlowTypeFromEndpoints(endpoints),
    sample_rate: readU32Be(body, recordOffset + 4) as number,
    format_metadata_hexadecimal: null,
    encoding: readU32Be(body, recordOffset + 8) as number,
    interface_count: interfaceCount,
    flow_channel_slot_count: flowChannelSlotCount,
    receiver_bitmap_word_count: receiverBitmapWordCount,
    interface_endpoints: endpoints,
    unrecognized_endpoint_descriptors_hexadecimal: [],
    endpoint_decoding_complete: true,
    receiver_bitmaps_hexadecimal: bitmapsHex,
    channel_map_slices: [],
    receiver_channel_numbers_by_flow_channel: channelsBySlot,
    subscription_status_code: readU16Be(statusDescriptor, 0) ?? null,
    interface_state_bitmap: readU16Be(statusDescriptor, 2) ?? null,
    status_flags: readU16Be(statusDescriptor, 4) ?? null,
    status_unknown: readU16Be(statusDescriptor, 6) ?? null,
    flow_status_word: null,
    interface_bitmap: null,
    latency_nanoseconds: readU32Be(statusDescriptor, 8) ?? null,
    transport,
    external_identity_pointer: externalIdentityPointer,
    external_identity: externalIdentity,
    effective_subscription_identities: effectiveSubscriptionIdentities(
      externalIdentity,
      channelsBySlot,
      endpoints
    ),
    status_descriptor_hexadecimal: bytesToHex(statusDescriptor),
    raw_record_hexadecimal: bytesToHex(body.subarray(recordOffset, recordEnd)),
  };
}

export function parseReceiverFlowPage(response: Uint8Array): ReceiverFlowPage | null {
  const inspection = inspectNativeArcResponse(response, {
    expectedPairs: FIXED_RECEIVER_FLOW_PROTOCOL_IDS.map((protocol) => [protocol, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS] as [number, number]),
    acceptedResults: [ARC_RESULT_CODES.Success, ARC_RESULT_CODES.MorePages],
  });
  if (!inspection.valid) return null;
  const { envelope } = inspection;
  const body = envelope.body;
  if (body.length < 2) return null;
  const allocation = body[0];
  const reportedCount = body[1];
  const recordsStart = 2 + Math.max(allocation, reportedCount) * 2;
  if (body.length < recordsStart) return null;
  const recordOffsets: number[] = [];
  for (let index = 0; index < reportedCount; index += 1) {
    const pointer = readU16Be(body, 2 + index * 2);
    if (pointer === undefined) return null;
    if (pointer === 0) continue;
    const recordOffset = pointer - RESPONSE_HEADER_SIZE;
    if (recordOffset < recordsStart || recordOffset >= body.length || recordOffsets.includes(recordOffset)) {
      return null;
    }
    recordOffsets.push(recordOffset);
  }
  const flows: ReceiverFlow[] = [];
  const flowNumbers = new Set<number>();
  for (const recordOffset of recordOffsets) {
    const flags = readU16Be(body, recordOffset + 2);
    if (flags === undefined) return null;
    let flow: ReceiverFlow | null;
    if ((flags & 0x4000) !== 0) {
      flow = parseReceiverFlowRecord48(body, recordOffset);
    } else {
      const recordEnd = recordOffsets.filter((candidate) => candidate > recordOffset).sort((a, b) => a - b)[0] ?? body.length;
      flow = parseReceiverFlowRecord(body, recordOffset, recordEnd);
    }
    if (!flow || flow.flow_number === 0 || flowNumbers.has(flow.flow_number)) return null;
    flowNumbers.add(flow.flow_number);
    flows.push(flow);
  }
  flows.sort((a, b) => a.flow_number - b.flow_number);
  return {
    protocol_id: envelope.protocolId,
    result_code: envelope.resultCode,
    page_disposition: envelope.resultCode === ARC_RESULT_CODES.Success ? 'complete' : 'more_pages',
    maximum_flow_slots: allocation,
    reported_flow_count: reportedCount,
    flows,
  };
}

export interface HeartbeatRecord {
  recordType: number;
  bytes: Uint8Array;
}

export interface HeartbeatIdentity {
  device_extended_unique_identifier: string;
}

export function monitoringPayload(record: Uint8Array, minimum: number): number | null {
  if (record.length < 8) return null;
  const total = readU16Be(record, 0) as number;
  const subheader = readU16Be(record, 4) as number;
  const length = readU16Be(record, 6) as number;
  const payload = 8 + subheader;
  if (total !== record.length || subheader < 2 || length < minimum || payload + length > total) {
    return null;
  }
  return payload;
}

export function parseHeartbeatRecords(data: Uint8Array): HeartbeatRecord[] | null {
  if (data.length < HEARTBEAT_HEADER_SIZE || readU16Be(data, 0) !== HEARTBEAT_PROTOCOL || readU16Be(data, 2) !== data.length) {
    return null;
  }
  const records: HeartbeatRecord[] = [];
  let offset = HEARTBEAT_HEADER_SIZE;
  while (offset < data.length) {
    if (offset + 4 > data.length) return null;
    const recordLength = readU16Be(data, offset) as number;
    if (recordLength < 4 || recordLength % 4 !== 0) return null;
    const recordEnd = offset + recordLength;
    if (recordEnd > data.length) return null;
    const record = data.subarray(offset, recordEnd);
    records.push({ recordType: readU16Be(record, 2) as number, bytes: record });
    offset = recordEnd;
  }
  return records;
}

export function parseHeartbeatDeviceExtendedUniqueIdentifier(data: Uint8Array): string | null {
  if (!parseHeartbeatRecords(data)) return null;
  if (data.length < 16) return null;
  const identifier = data.subarray(8, 16);
  if (identifier.every((byte) => byte === 0) || identifier.every((byte) => byte === 0xff)) {
    return null;
  }
  return bytesToHex(identifier);
}

export function parseHeartbeatIdentity(data: Uint8Array): HeartbeatIdentity | null {
  const identifier = parseHeartbeatDeviceExtendedUniqueIdentifier(data);
  if (identifier === null) return null;
  return { device_extended_unique_identifier: identifier };
}

export type FlowInventoryDirection = 'transmitter' | 'receiver';
export type ReceiverFlowFamily = 'fixed' | 'segmented';
export type FlowInventoryState =
  | { status: 'complete'; inventory: Record<string, unknown> }
  | {
      status: 'pending';
      next_command: Record<string, unknown>;
      inventory_layout?: 'fixed';
      partial_inventory?: {
        complete: false;
        flows: unknown[];
        pages: unknown[];
        raw_pages: Uint8Array[];
      };
    };

export interface FlowInventorySnapshot {
  direction: FlowInventoryDirection;
  receiver_family: ReceiverFlowFamily;
  protocol_id: number;
  maximum_pages: number;
  pages: number;
  starting_flow: number;
  complete: boolean;
}

export class FlowInventory {
  private readonly direction: FlowInventoryDirection;
  private readonly receiverFamily: ReceiverFlowFamily;
  private readonly protocolId: number;
  private observedProtocolId: number | null = null;
  private observedOpcode: number | null = null;
  private readonly maximumPages: number;
  private pageCount = 0;
  private startingFlow = 1;
  private capacity: number | null = null;
  private readonly identifiers = new Set<number>();
  private records: unknown[] = [];
  private receiverPages: unknown[] = [];
  private rawPages: Uint8Array[] = [];
  private completed: Record<string, unknown> | null = null;

  private constructor(
    direction: FlowInventoryDirection,
    receiverFamily: ReceiverFlowFamily,
    protocolId: number,
    maximumPages: number
  ) {
    if (!Number.isInteger(maximumPages) || maximumPages < 1 || maximumPages > 256) {
      throw new Error('flow inventory page limit must be between 1 and 256');
    }
    this.direction = direction;
    this.receiverFamily = receiverFamily;
    this.protocolId = protocolId;
    this.maximumPages = maximumPages;
  }

  static create(
    direction: FlowInventoryDirection,
    protocolId: number,
    maximumPages: number
  ): FlowInventory {
    const supportedLegacy =
      protocolId === NET_AUDIO_PROTOCOLS.ARC_2729 ||
      (direction === 'transmitter' && protocolId === NET_AUDIO_PROTOCOLS.ARC_2801);
    const modern = (MODERN_ARC_PROTOCOL_IDS as readonly number[]).includes(protocolId);
    if (!supportedLegacy && !modern) {
      throw new Error('unsupported flow inventory protocol');
    }
    return new FlowInventory(direction, modern ? 'segmented' : 'fixed', protocolId, maximumPages);
  }

  static newReceiver(
    family: ReceiverFlowFamily,
    protocolId: number,
    maximumPages: number
  ): FlowInventory {
    const normalized =
      family === 'fixed' && protocolId === NET_AUDIO_PROTOCOLS.ARC_DEFAULT
        ? NET_AUDIO_PROTOCOLS.ARC_2729
        : protocolId;
    const supported =
      family === 'fixed'
        ? (FIXED_RECEIVER_FLOW_PROTOCOL_IDS as readonly number[]).includes(normalized)
        : (MODERN_ARC_PROTOCOL_IDS as readonly number[]).includes(normalized);
    if (!supported) throw new Error('unsupported flow inventory protocol');
    return new FlowInventory('receiver', family, normalized, maximumPages);
  }

  private fixedReceiver(): boolean {
    return this.direction === 'receiver' && this.receiverFamily === 'fixed';
  }

  get isComplete(): boolean {
    return this.completed !== null;
  }

  snapshot(): FlowInventorySnapshot {
    return {
      direction: this.direction,
      receiver_family: this.receiverFamily,
      protocol_id: this.protocolId,
      maximum_pages: this.maximumPages,
      pages: this.pageCount,
      starting_flow: this.startingFlow,
      complete: this.completed !== null,
    };
  }

  accept(response: Uint8Array): void {
    if (this.completed !== null) throw new Error('flow inventory is already complete');
    if (this.pageCount >= this.maximumPages) throw new Error('flow inventory exceeded its page limit');
    if (response.length < RESPONSE_HEADER_SIZE || readU16Be(response, 2) !== response.length) {
      throw new Error('malformed flow page envelope');
    }
    const protocolId = readU16Be(response, 0) as number;
    const opcode = readU16Be(response, 6) as number;
    const resultCode = readU16Be(response, 8) as number;
    if (this.fixedReceiver()) {
      if (
        !(FIXED_RECEIVER_FLOW_PROTOCOL_IDS as readonly number[]).includes(protocolId) ||
        protocolId > this.protocolId ||
        (this.observedProtocolId !== null && this.observedProtocolId !== protocolId)
      ) {
        throw new Error('flow page protocol changed during pagination');
      }
    } else if (protocolId !== this.protocolId) {
      throw new Error('flow page protocol changed during pagination');
    }
    if (this.observedOpcode !== null && this.observedOpcode !== opcode) {
      throw new Error('flow inventory layout changed during pagination');
    }
    if (resultCode !== ARC_RESULT_CODES.Success && resultCode !== ARC_RESULT_CODES.MorePages) {
      throw new Error('device rejected flow inventory request');
    }
    if (this.direction === 'transmitter' && opcode === NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809) {
      const page = parseTransmitterFlowStatusPage(response);
      if (!page) throw new Error('malformed transmitter flow status page');
      this.completed = page as unknown as Record<string, unknown>;
      this.pageCount += 1;
      return;
    }
    let capacity: number;
    let identifiers: number[];
    let records: unknown[];
    let receiverPage: Record<string, unknown> | null = null;
    if (this.direction === 'transmitter') {
      const page = parseTxFlowPage(response);
      if (!page) throw new Error('malformed transmitter flow page');
      capacity = page.max_flow_slots;
      identifiers = page.flows.map((flow) => flow.flow_number);
      records = page.flows;
    } else if (this.receiverFamily === 'segmented') {
      const page = parseModernArcReceiverFlowStatusPage(response);
      if (!page) throw new Error('malformed receiver flow status page');
      capacity = page.maximum_flow_slots;
      identifiers = page.flows.map((flow) => flow.flow_number);
      records = page.flows;
      receiverPage = page as unknown as Record<string, unknown>;
    } else {
      const page = parseReceiverFlowPage(response);
      if (!page) throw new Error('malformed receiver flow page');
      capacity = page.maximum_flow_slots;
      identifiers = page.flows.map((flow) => flow.flow_number);
      records = page.flows;
      receiverPage = page as unknown as Record<string, unknown>;
    }
    if (this.capacity !== null && this.capacity !== capacity) {
      throw new Error('flow page capacity changed during pagination');
    }
    const numbers = new Set<number>();
    const boundedByCapacity = this.direction === 'transmitter';
    for (const number of identifiers) {
      if (
        number === 0 ||
        (boundedByCapacity && number > capacity) ||
        (this.direction === 'receiver' && number < this.startingFlow) ||
        this.identifiers.has(number) ||
        numbers.has(number)
      ) {
        throw new Error('flow page has an invalid or repeated flow identifier');
      }
      numbers.add(number);
    }
    let next: number | null = null;
    if (resultCode === ARC_RESULT_CODES.MorePages) {
      if (numbers.size === 0) throw new Error('flow page made no progress');
      const maximum = Math.max(...numbers);
      if (maximum >= 0xffff) throw new Error('flow identifier overflow');
      next = maximum + 1;
      if (next <= this.startingFlow || (boundedByCapacity && next > capacity)) {
        throw new Error('flow page made no progress');
      }
    }
    this.capacity = capacity;
    this.observedOpcode = opcode;
    this.observedProtocolId = protocolId;
    for (const number of numbers) this.identifiers.add(number);
    this.records.push(...records);
    this.pageCount += 1;
    this.rawPages.push(response.slice());
    if (receiverPage) this.receiverPages.push(receiverPage);
    if (next !== null) {
      this.startingFlow = next;
    } else if (this.receiverPages.length > 0) {
      const finalPage = { ...(this.receiverPages[this.receiverPages.length - 1] as Record<string, unknown>) };
      finalPage.reported_flow_count = this.records.length;
      finalPage.flows = [...this.records];
      finalPage.pages = [...this.receiverPages];
      finalPage.raw_pages = [...this.rawPages];
      finalPage.complete = true;
      this.completed = finalPage;
    } else {
      this.completed = {
        maximum_flow_slots: capacity,
        reported_flow_count: this.records.length,
        flows: [...this.records],
      };
    }
  }

  state(): FlowInventoryState {
    if (this.completed !== null) {
      return { status: 'complete', inventory: this.completed };
    }
    const command: Record<string, unknown> = {
      command:
        this.direction === 'transmitter'
          ? 'query_tx_flows'
          : this.receiverFamily === 'segmented'
            ? 'query_modern_arc_receiver_flow_status'
            : 'query_receiver_flows',
      starting_flow: this.startingFlow,
      [this.direction === 'transmitter' ? 'flow_protocol_id' : 'protocol_id']: this.protocolId,
    };
    if (this.direction === 'transmitter' && this.observedOpcode === NET_AUDIO_OPCODES.QUERY_TX_FLOWS) {
      command.inventory_layout = 'fixed';
    }
    if (this.direction === 'receiver' && this.pageCount > 0) {
      return {
        status: 'pending',
        next_command: command,
        partial_inventory: {
          complete: false,
          flows: [...this.records],
          pages: [...this.receiverPages],
          raw_pages: [...this.rawPages],
        },
      };
    }
    return { status: 'pending', next_command: command };
  }
}
