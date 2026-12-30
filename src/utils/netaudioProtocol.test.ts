import test from 'node:test';
import assert from 'node:assert/strict';
import {
  ARC_RESULT_CODES,
  COMMON_ARC_PROTOCOL_IDS,
  DEVICE_SETTINGS_ARC_PROTOCOL_IDS,
  FLOW_FLAG_BITS,
  HEARTBEAT_HEADER_SIZE,
  HEARTBEAT_PROTOCOL,
  KNOWN_ARC_PROTOCOL_IDS,
  MEDIA_TYPE_CODES,
  MODERN_ARC_PROTOCOL_IDS,
  NET_AUDIO_OPCODES,
  NET_AUDIO_PROTOCOLS,
  NET_AUDIO_SETTING_IDS,
  FlowInventory,
  arcProtocolCapabilities,
  arcProtocolFromFirmware,
  arcResultStatus,
  audioCapabilityControl,
  availability,
  commonArcProtocolOpcodes,
  deviceSettingsArcProtocolOpcodes,
  flowAuthoringCapabilities,
  inspectNativeArcResponse,
  inspectNativeConMonEnvelope,
  isModernArcProtocol,
  isMulticastIpv4,
  knownArcProtocol,
  modernArcProtocolOpcodes,
  monitoringPayload,
  nextMessageId,
  parseHeartbeatDeviceExtendedUniqueIdentifier,
  parseHeartbeatIdentity,
  parseHeartbeatRecords,
  parseModernArcReceiverFlowStatusPage,
  parseReceiverFlowPage,
  parseTransmitterFlowStatusPage,
  parseTxFlowPage,
  parseTxFlowPageWithCapacity,
  pcmEncodingCapabilities,
  redundancyControl,
  redundancyFromFlags,
  reportedSource,
  sampleRatePullupChoices,
  settingsCapabilities,
  transmitFlowInventoryProtocols,
  validateFlowDestination,
  validateFlowSlots,
} from './netaudioProtocol.ts';

function arcDatagram(
  protocolId: number,
  opcode: number,
  resultCode: number,
  body: number[] = [],
  overrides: { length?: number; transactionId?: number } = {}
): Uint8Array {
  const bytes = new Uint8Array(10 + body.length);
  const view = new DataView(bytes.buffer);
  view.setUint16(0, protocolId, false);
  view.setUint16(2, overrides.length ?? bytes.length, false);
  view.setUint16(4, overrides.transactionId ?? 0x1234, false);
  view.setUint16(6, opcode, false);
  view.setUint16(8, resultCode, false);
  bytes.set(body, 10);
  return bytes;
}

function conmonDatagram(opcode: number, overrides: { magic?: string; length?: number } = {}): Uint8Array {
  const bytes = new Uint8Array(32);
  const view = new DataView(bytes.buffer);
  view.setUint16(0, 0xffff, false);
  view.setUint16(2, overrides.length ?? bytes.length, false);
  bytes.set(new TextEncoder().encode(overrides.magic ?? 'Audinate'), 16);
  view.setUint16(26, opcode, false);
  return bytes;
}

test('NetAudio catalog matches the six known ARC profiles and protocol groups', () => {
  assert.deepEqual([...KNOWN_ARC_PROTOCOL_IDS], [0x2729, 0x27ff, 0x2801, 0x2809, 0x280c, 0x280f]);
  assert.deepEqual([...COMMON_ARC_PROTOCOL_IDS], [0x27ff, 0x2729, 0x2809]);
  assert.deepEqual([...DEVICE_SETTINGS_ARC_PROTOCOL_IDS], [0x27ff, 0x2729, 0x2801, 0x2809]);
  assert.deepEqual([...MODERN_ARC_PROTOCOL_IDS], [0x2809, 0x280c, 0x280f]);
  assert.equal(NET_AUDIO_PROTOCOLS.CMC, 0x1200);
  assert.equal(NET_AUDIO_PROTOCOLS.SETTINGS, 0xffff);
});

test('knownArcProtocol clamps to the highest lower-or-equal profile with 0x27FF fallback', () => {
  assert.equal(knownArcProtocol(0x2729), 0x2729);
  assert.equal(knownArcProtocol(0x2801), 0x2801);
  assert.equal(knownArcProtocol(0x280c), 0x280c);
  assert.equal(knownArcProtocol(0x280f), 0x280f);
  assert.equal(knownArcProtocol(0x2810), 0x280f);
  assert.equal(knownArcProtocol(0x280b), 0x2809);
  assert.equal(knownArcProtocol(0x2808), 0x2801);
  assert.equal(knownArcProtocol(0x2800), 0x27ff);
  assert.equal(knownArcProtocol(0x2728), 0x27ff);
  assert.equal(knownArcProtocol(Number.NaN), 0x27ff);
});

test('firmware version mapping follows the nibble layout and clamps out-of-range fields', () => {
  assert.equal(arcProtocolFromFirmware('2.7.41'), 0x2729);
  assert.equal(arcProtocolFromFirmware('2.8.0'), 0x27ff);
  assert.equal(arcProtocolFromFirmware('2.8.1'), 0x2801);
  assert.equal(arcProtocolFromFirmware('2.8.9'), 0x2809);
  assert.equal(arcProtocolFromFirmware('2.8.12'), 0x280c);
  assert.equal(arcProtocolFromFirmware('2.8.15'), 0x280f);
  assert.equal(arcProtocolFromFirmware('2.9.0'), 0x280f);
  assert.equal(arcProtocolFromFirmware('4.2.9'), 0x280f);
  assert.equal(arcProtocolFromFirmware('4.2.1'), 0x280f);
  assert.equal(arcProtocolFromFirmware('4.2.12'), 0x280f);
  assert.equal(arcProtocolFromFirmware('4.2'), 0x280f);
  assert.equal(arcProtocolFromFirmware(' 4.2.1.7 '), 0x280f);
  assert.equal(arcProtocolFromFirmware('15.15.255'), 0x280f);
  assert.equal(arcProtocolFromFirmware('99.99.999'), 0x280f);
  assert.equal(arcProtocolFromFirmware('garbage'), 0x27ff);
  assert.equal(arcProtocolFromFirmware('4'), 0x27ff);
  assert.equal(arcProtocolFromFirmware(''), 0x27ff);
});

test('modern capability selection controls pagination, name probes and flow protocols', () => {
  const modern = arcProtocolCapabilities(0x280c);
  assert.equal(modern.protocolId, 0x280c);
  assert.equal(modern.modernChannelInventory, true);
  assert.equal(modern.subscriptionPage, true);
  assert.equal(modern.subscriptionBatchLimit, 32);
  assert.equal(modern.channelNameProbeProtocolId, 0x280c);
  assert.deepEqual(modern.flowQueryProtocolIds, [0x280c]);

  const legacyManaged = arcProtocolCapabilities(0x27ff, true);
  assert.equal(legacyManaged.modernChannelInventory, false);
  assert.equal(legacyManaged.subscriptionBatchLimit, 32);
  assert.equal(legacyManaged.channelNameProbeProtocolId, 0x2809);

  const legacyUnmanaged = arcProtocolCapabilities(0x2801);
  assert.equal(legacyUnmanaged.subscriptionBatchLimit, 16);
  assert.deepEqual(legacyUnmanaged.flowQueryProtocolIds, [0x2729, 0x2801, 0x2809, 0x280f]);

  assert.deepEqual(transmitFlowInventoryProtocols(0x2809, 0x2729), [0x2809]);
  assert.deepEqual(transmitFlowInventoryProtocols(0x2800, 0x280c), [0x280c]);
  assert.deepEqual(transmitFlowInventoryProtocols(0x2800, 0x2801), [0x2809, 0x2801]);
  assert.deepEqual(transmitFlowInventoryProtocols(0x2729, 0x2729), [0x2809, 0x2729]);
});

test('native ARC response validation distinguishes each failure cause and accepts pagination', () => {
  const body = [1, 2, 3, 4];
  const ok = inspectNativeArcResponse(arcDatagram(0x2809, 0x1003, ARC_RESULT_CODES.Success, body), {
    protocols: [0x2809],
    opcodes: [0x1003],
  });
  assert.equal(ok.valid, true);
  if (ok.valid) {
    assert.equal(ok.envelope.transactionId, 0x1234);
    assert.deepEqual([...ok.envelope.body], body);
    assert.equal(ok.result.accepted, true);
    assert.equal(ok.result.name, 'RESULT_CODE_SUCCESS');
  }

  const morePages = inspectNativeArcResponse(
    arcDatagram(0x280f, 0x2200, ARC_RESULT_CODES.MorePages)
  );
  assert.equal(morePages.valid, true);
  if (morePages.valid) {
    assert.equal(morePages.result.label, 'success (paginated)');
    assert.equal(morePages.envelope.body.length, 0);
  }

  const cases = [
    [{ bytes: new Uint8Array(9), expected: {}, reason: 'tooShort' }],
    [
      {
        bytes: arcDatagram(0x2809, 0x1003, 1, [], { length: 67 }),
        expected: {},
        reason: 'lengthMismatch',
      },
    ],
    [
      { bytes: arcDatagram(0x1200, 0x1003, 1), expected: { protocols: [0x2809] }, reason: 'unexpectedProtocol' },
    ],
    [
      { bytes: arcDatagram(0x2809, 0x2200, 1), expected: { protocols: [0x2809], opcodes: [0x1003] }, reason: 'unexpectedOpcode' },
    ],
    [
      { bytes: arcDatagram(0x2809, 0x1003, ARC_RESULT_CODES.Error), expected: {}, reason: 'rejectedResult' },
    ],
    [
      {
        bytes: arcDatagram(0x2809, 0x1003, ARC_RESULT_CODES.FrontendUnavailable),
        expected: {},
        reason: 'rejectedResult',
      },
    ],
  ] as const;
  for (const [{ bytes, expected, reason }] of cases) {
    const result = inspectNativeArcResponse(bytes, expected);
    assert.equal(result.valid, false);
    if (!result.valid) {
      assert.equal(result.reason, reason);
      assert.ok(result.detail.length > 0);
    }
  }

  assert.deepEqual(arcResultStatus(ARC_RESULT_CODES.Request), {
    code: 0x0000,
    name: 'Request',
    label: 'request',
    accepted: false,
  });
  assert.equal(arcResultStatus(0x1234).name, 'Unknown');
  assert.equal(arcResultStatus(0x1234).accepted, false);
});

test('native ConMon validation requires the Audinate magic and exact length', () => {
  const ok = inspectNativeConMonEnvelope(conmonDatagram(0x000d), 0x000d);
  assert.deepEqual(ok, { valid: true, opcode: 0x000d, protocolId: 0xffff, length: 32 });
  assert.equal(inspectNativeConMonEnvelope(conmonDatagram(0x000d)).valid, true);

  const failures = [
    { bytes: new Uint8Array(27), expected: undefined, reason: 'tooShort' },
    { bytes: conmonDatagram(1, { length: 40 }), expected: undefined, reason: 'lengthMismatch' },
    { bytes: conmonDatagram(1, { magic: 'AudinatX' }), expected: undefined, reason: 'wrongMagic' },
    { bytes: conmonDatagram(1), expected: 2, reason: 'unexpectedOpcode' },
  ] as const;
  for (const { bytes, expected, reason } of failures) {
    const result = inspectNativeConMonEnvelope(bytes, expected);
    assert.equal(result.valid, false);
    if (!result.valid) assert.equal(result.reason, reason);
  }
  const wrongProtocol = conmonDatagram(1);
  wrongProtocol[0] = 0x28;
  const result = inspectNativeConMonEnvelope(wrongProtocol);
  assert.equal(result.valid, false);
  if (!result.valid) assert.equal(result.reason, 'wrongProtocol');
});

test('flow authoring family is chosen from capability bit 0x1000', () => {
  const segmented = flowAuthoringCapabilities(0x1000);
  assert.equal(segmented.transmitFlowAuthoring.family, 'segmented');
  assert.equal(segmented.transmitFlowAuthoring.opcode, 0x2601);
  assert.equal(segmented.transmitFlowAuthoring.identityField, 'media_local_flow_id');
  assert.equal(segmented.transmitFlowAuthoring.identifierMax, 65535);
  assert.equal(segmented.transmitFlowAuthoring.supportsFlowOptions, true);
  assert.deepEqual([...segmented.transmitFlowAuthoring.mediaModes], ['native_dante', 'rtp_aes67']);
  assert.equal(segmented.receiverFlowQueryFamily, 'segmented');

  for (const word of [0x0fff, 0x2000, 0x2809]) {
    const fixed = flowAuthoringCapabilities(word);
    assert.equal(fixed.transmitFlowAuthoring.family, 'fixed');
    assert.equal(fixed.transmitFlowAuthoring.opcode, 0x2201);
    assert.equal(fixed.transmitFlowAuthoring.identityField, 'global_flow_id');
    assert.equal(fixed.transmitFlowAuthoring.identifierMax, 32);
    assert.equal(fixed.receiverFlowQueryFamily, 'fixed');
  }
});

test('PCM encoding bitmap exposes encodings only when complete and current', () => {
  assert.deepEqual(pcmEncodingCapabilities(0x000e, 24), {
    bitmap: 0x000e,
    knownOnly: true,
    encodings: [16, 24, 32],
    includesCurrent: true,
    supportedEncodings: [16, 24, 32],
  });
  assert.deepEqual(pcmEncodingCapabilities(0x0006, 24).supportedEncodings, [16, 24]);
  // Non-PCM/unknown bits or a missing current encoding suppress the list.
  assert.equal(pcmEncodingCapabilities(0x000e | 0x0010, 24).supportedEncodings, null);
  assert.equal(pcmEncodingCapabilities(0x000e | 0x0010, 24).knownOnly, false);
  assert.deepEqual(pcmEncodingCapabilities(0x0004, 24).supportedEncodings, [24]);
  assert.equal(pcmEncodingCapabilities(0x0006, 32).supportedEncodings, null);
  assert.equal(pcmEncodingCapabilities(0, 24).supportedEncodings, null);
});

class Packet {
  readonly bytes: Uint8Array;
  private readonly view: DataView;

  constructor(size: number) {
    this.bytes = new Uint8Array(size);
    this.view = new DataView(this.bytes.buffer);
  }

  u8(offset: number, value: number): this {
    this.bytes[offset] = value & 0xff;
    return this;
  }

  u16(offset: number, value: number): this {
    this.view.setUint16(offset, value & 0xffff, false);
    return this;
  }

  u32(offset: number, value: number): this {
    this.view.setUint32(offset, value >>> 0, false);
    return this;
  }

  u64(offset: number, value: bigint): this {
    this.view.setBigUint64(offset, value, false);
    return this;
  }

  raw(offset: number, values: readonly number[]): this {
    this.bytes.set(values, offset);
    return this;
  }

  ascii(offset: number, text: string): this {
    this.bytes.set(new TextEncoder().encode(text), offset);
    return this;
  }

  header(
    protocolId: number,
    opcode: number,
    resultCode: number,
    overrides: { length?: number; transactionId?: number } = {}
  ): this {
    this.u16(0, protocolId);
    this.u16(2, overrides.length ?? this.bytes.length);
    this.u16(4, overrides.transactionId ?? 0x1234);
    this.u16(6, opcode);
    this.u16(8, resultCode);
    return this;
  }
}

function toHex(bytes: Uint8Array): string {
  return Array.from(bytes, (byte) => byte.toString(16).padStart(2, '0')).join('');
}

test('native ARC envelope validation honours expected pairs, transaction ids and accepted results', () => {
  assert.equal(nextMessageId(0x1234), 0x1235);
  assert.equal(nextMessageId(0xffff), 1);
  assert.equal(nextMessageId(0), 1);
  assert.deepEqual(modernArcProtocolOpcodes(0x2600), [
    [0x2809, 0x2600],
    [0x280c, 0x2600],
    [0x280f, 0x2600],
  ]);
  assert.deepEqual(commonArcProtocolOpcodes(0x1002), [
    [0x27ff, 0x1002],
    [0x2729, 0x1002],
    [0x2809, 0x1002],
  ]);
  assert.deepEqual(deviceSettingsArcProtocolOpcodes(0x1100), [
    [0x27ff, 0x1100],
    [0x2729, 0x1100],
    [0x2801, 0x1100],
    [0x2809, 0x1100],
  ]);
  assert.equal(isModernArcProtocol(0x2809), true);
  assert.equal(isModernArcProtocol(0x280c), true);
  assert.equal(isModernArcProtocol(0x2801), false);

  const expected = {
    expectedPairs: modernArcProtocolOpcodes(NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809),
    transactionId: 0x1234,
    acceptedResults: [ARC_RESULT_CODES.Success],
  };
  const ok = inspectNativeArcResponse(arcDatagram(0x280f, 0x2600, ARC_RESULT_CODES.Success, [1, 2]), expected);
  assert.equal(ok.valid, true);
  if (ok.valid) {
    assert.equal(ok.envelope.protocolId, 0x280f);
    assert.equal(ok.envelope.opcode, 0x2600);
    assert.equal(ok.envelope.transactionId, 0x1234);
    assert.deepEqual([...ok.envelope.body], [1, 2]);
    assert.equal(ok.envelope.body.length, 2);
  }

  const wrongProtocol = inspectNativeArcResponse(arcDatagram(0x2801, 0x2600, ARC_RESULT_CODES.Success), expected);
  assert.equal(wrongProtocol.valid, false);
  if (!wrongProtocol.valid) assert.equal(wrongProtocol.reason, 'unexpectedProtocol');

  const wrongOpcode = inspectNativeArcResponse(arcDatagram(0x2809, 0x2200, ARC_RESULT_CODES.Success), expected);
  assert.equal(wrongOpcode.valid, false);
  if (!wrongOpcode.valid) assert.equal(wrongOpcode.reason, 'unexpectedOpcode');

  const wrongTransaction = inspectNativeArcResponse(arcDatagram(0x2809, 0x2600, ARC_RESULT_CODES.Success), {
    ...expected,
    transactionId: 0x4321,
  });
  assert.equal(wrongTransaction.valid, false);
  if (!wrongTransaction.valid) assert.equal(wrongTransaction.reason, 'unexpectedTransaction');

  const morePages = inspectNativeArcResponse(arcDatagram(0x2809, 0x2600, ARC_RESULT_CODES.MorePages), expected);
  assert.equal(morePages.valid, false);
  if (!morePages.valid) assert.equal(morePages.reason, 'rejectedResult');

  const lengthMismatch = inspectNativeArcResponse(
    arcDatagram(0x2809, 0x2600, ARC_RESULT_CODES.Success, [], { length: 99 }),
    expected
  );
  assert.equal(lengthMismatch.valid, false);
  if (!lengthMismatch.valid) {
    assert.equal(lengthMismatch.reason, 'lengthMismatch');
    assert.equal(lengthMismatch.envelope?.length, 99);
  }

  const tooShort = inspectNativeArcResponse(new Uint8Array(9));
  assert.equal(tooShort.valid, false);
  if (!tooShort.valid) assert.equal(tooShort.reason, 'tooShort');

  const opcodeOnly = inspectNativeArcResponse(arcDatagram(0x2729, 0x2200, ARC_RESULT_CODES.MorePages), {
    opcodes: [0x2200],
  });
  assert.equal(opcodeOnly.valid, true);

  const pairMismatch = inspectNativeArcResponse(arcDatagram(0x27ff, 0x2600, ARC_RESULT_CODES.Success), {
    expectedPairs: [[0x27ff, 0x2200]],
  });
  assert.equal(pairMismatch.valid, false);
  if (!pairMismatch.valid) assert.equal(pairMismatch.reason, 'unexpectedOpcode');

  const protocolOpcodesAlias = inspectNativeArcResponse(arcDatagram(0x2809, 0x3600, ARC_RESULT_CODES.Success), {
    protocolOpcodes: [[0x2809, 0x3600]],
  });
  assert.equal(protocolOpcodesAlias.valid, true);
});

test('reported sources, pull-up choices, settings and audio capability guards follow NetAudio rules', () => {
  assert.equal(reportedSource({ fresh: true, field_reported: true }), true);
  assert.equal(reportedSource({ fresh: true, field_reported: false }), false);
  assert.equal(reportedSource({ fresh: false, field_reported: true }), false);
  assert.equal(reportedSource({ fresh: true }), false);
  assert.equal(reportedSource({ field_reported: true }), false);
  assert.equal(reportedSource(null), false);

  const choices = sampleRatePullupChoices();
  assert.deepEqual(choices.map((choice) => choice.value), [0, 1, 2, 3, 4]);
  assert.deepEqual(choices.map((choice) => choice.label), ['none', '+4.1667%', '+0.1%', '-0.1%', '-4.0%']);
  assert.deepEqual([...choices[4].aliases], ['-4.0%', '-4%']);
  assert.deepEqual(choices, sampleRatePullupChoices());
  assert.notEqual(choices, sampleRatePullupChoices());

  assert.equal(settingsCapabilities({}).aes67_multicast_prefix, false);
  assert.equal(settingsCapabilities({ multicast_prefix: '' }).aes67_multicast_prefix, false);
  assert.equal(settingsCapabilities({ multicast_prefix: '239.69.0.0/16' }).aes67_multicast_prefix, true);
  assert.equal(
    settingsCapabilities({ properties: [{ property_id: NET_AUDIO_SETTING_IDS.AES67_MULTICAST_PREFIX }] })
      .aes67_multicast_prefix,
    true
  );
  assert.equal(settingsCapabilities({ properties: [null, { property_id: 1 }] }).aes67_multicast_prefix, false);

  assert.deepEqual(
    audioCapabilityControl({ update_mode: 1, available_values: [44100, 48000], requested_value: 48000 }),
    []
  );
  assert.deepEqual(audioCapabilityControl({ update_mode: 2 }), []);
  assert.deepEqual(
    audioCapabilityControl({ update_mode: 0, available_values: [48000], requested_value: 44100 }),
    ['fixed', 'value_not_advertised']
  );
  assert.deepEqual(audioCapabilityControl({}), ['update_mode_unknown']);
  assert.deepEqual(audioCapabilityControl({ update_mode: 3, host_disabled: true }), [
    'update_mode_unknown',
    'host_disabled',
  ]);
  // An empty table or an absent requested value does not count as a mismatch.
  assert.deepEqual(audioCapabilityControl({ update_mode: 1, available_values: [], requested_value: 44100 }), []);
  assert.deepEqual(audioCapabilityControl({ update_mode: 1, available_values: [48000], requested_value: null }), []);
});

test('redundancy control resolves switch choices, flag cohorts and readback confirmation', () => {
  const state = {
    current: 'switched',
    configured: 'switched',
    state_fresh: true,
    available_modes_fresh: true,
    available_modes_source: 'switch_configuration_choice_table',
    available_modes: [
      { mode: 'switched', code: 0 },
      { mode: 'redundant', code: 1 },
      { mode: 'split_redundant', code: 2 },
    ],
  };

  assert.deepEqual(redundancyControl({ state, mode: 'redundant' }), {
    reasons: [],
    serializer_cohort: 'switch_configuration_choice_table',
    switch_configuration_choice: 1,
    configuration_matched: false,
    readback: null,
  });

  const verified = redundancyControl({
    state: { ...state, configured: 'redundant' },
    mode: 'redundant',
    readback: {
      before_mode: 'switched',
      before_interfaces: [{ name: 'eth0', up: true }],
      after_interfaces: [{ name: 'eth0', up: true, extra: undefined }],
    },
  });
  assert.equal(verified.configuration_matched, true);
  assert.deepEqual(verified.reasons, []);
  assert.equal(verified.readback, 'verified');

  const networkChanged = redundancyControl({
    state: { ...state, configured: 'redundant' },
    mode: 'redundant',
    readback: { before_mode: 'switched', before_interfaces: [{ up: true }], after_interfaces: [{ up: false }] },
  });
  assert.equal(networkChanged.readback, 'network_changed');

  const currentMovedUnexpectedly = redundancyControl({
    state: { ...state, current: 'redundant', configured: 'redundant' },
    mode: 'redundant',
    readback: { before_mode: 'switched', before_interfaces: [], after_interfaces: [] },
  });
  assert.equal(currentMovedUnexpectedly.readback, 'verified');
  const currentMovedElsewhere = redundancyControl({
    state: { ...state, current: 'switched', configured: 'redundant' },
    mode: 'redundant',
    readback: { before_mode: 'split_redundant', before_interfaces: [], after_interfaces: [] },
  });
  assert.equal(currentMovedElsewhere.readback, 'network_changed');

  const unconfirmed = redundancyControl({
    state: { ...state, state_fresh: false },
    mode: 'redundant',
    readback: { before_mode: 'switched', before_interfaces: [], after_interfaces: [] },
  });
  assert.equal(unconfirmed.configuration_matched, false);
  assert.equal(unconfirmed.readback, 'configuration_unconfirmed');
  assert.deepEqual(unconfirmed.reasons, ['state_stale']);

  assert.deepEqual(redundancyControl({ state: null }).reasons, [
    'state_unavailable',
    'available_modes_unknown',
    'protocol_unsupported',
  ]);
  assert.equal(redundancyControl({ state: { current: 'bogus', configured: 'switched' } }).reasons[0], 'state_unavailable');
  assert.deepEqual(
    redundancyControl({ state: { ...state, state_fresh: false, available_modes_fresh: false } }).reasons,
    ['state_stale', 'available_modes_stale']
  );
  assert.deepEqual(
    redundancyControl({ state: { ...state, available_modes: [] }, mode: 'redundant' }).reasons,
    ['available_modes_empty', 'requested_mode_not_advertised', 'serializer_unavailable']
  );
  assert.deepEqual(
    redundancyControl({
      state: { ...state, available_modes: [{ mode: 'switched', code: 0 }] },
      mode: 'redundant',
    }).reasons,
    ['requested_mode_not_advertised', 'serializer_unavailable']
  );
  const missingCode = redundancyControl({
    state: { ...state, available_modes: [{ mode: 'switched' }, { mode: 'redundant' }] },
    mode: 'redundant',
  });
  assert.equal(missingCode.switch_configuration_choice, null);
  assert.deepEqual(missingCode.reasons, ['serializer_unavailable']);

  const missingOtherCode = redundancyControl({
    state: { ...state, available_modes: [{ mode: 'switched' }, { mode: 'redundant', code: 1 }] },
    mode: 'redundant',
  });
  assert.equal(missingOtherCode.switch_configuration_choice, 1);
  assert.deepEqual(missingOtherCode.reasons, []);

  const staleChoiceTable = redundancyControl({
    state: { ...state, available_modes_fresh: false },
    mode: 'redundant',
  });
  assert.equal(staleChoiceTable.serializer_cohort, 'switch_configuration_choice_table');
  assert.equal(staleChoiceTable.switch_configuration_choice, 1);
  assert.deepEqual(staleChoiceTable.reasons, ['available_modes_stale']);

  const flagCohort = redundancyControl({
    state: {
      current: 'redundant',
      configured: 'redundant',
      state_fresh: true,
      available_modes_fresh: true,
      available_modes_source: 'interface_status_flag_cohort',
      available_modes: [{ mode: 'switched' }, { mode: 'redundant' }],
    },
    mode: 'redundant',
  });
  assert.deepEqual(flagCohort, {
    reasons: [],
    serializer_cohort: 'interface_status_flags',
    switch_configuration_choice: null,
    configuration_matched: true,
    readback: null,
  });

  const splitUnsupported = redundancyControl({
    state: {
      current: 'redundant',
      configured: 'redundant',
      state_fresh: true,
      available_modes_fresh: true,
      available_modes_source: 'interface_status_flag_cohort',
      available_modes: [{ mode: 'switched' }, { mode: 'redundant' }, { mode: 'split_redundant' }],
    },
    mode: 'split_redundant',
  });
  assert.deepEqual(splitUnsupported.reasons, ['serializer_unavailable']);

  assert.deepEqual(redundancyFromFlags(0), {
    current: 'switched',
    configured: 'switched',
    supported: ['switched', 'redundant'],
    reboot_required: false,
  });
  assert.deepEqual(redundancyFromFlags(1), {
    current: 'redundant',
    configured: 'switched',
    supported: ['switched', 'redundant'],
    reboot_required: true,
  });
  assert.equal(redundancyFromFlags(2)?.configured, 'redundant');
  assert.equal(redundancyFromFlags(2)?.current, 'switched');
  assert.equal(redundancyFromFlags(3)?.reboot_required, false);
  assert.equal(redundancyFromFlags(4), null);
  assert.equal(redundancyFromFlags(-1), null);
  assert.equal(redundancyFromFlags(1.5), null);
  assert.equal(redundancyFromFlags(0x10000), null);
  assert.equal(redundancyFromFlags(Number.NaN), null);
});

test('availability combines capability, lock, transport and managed permission gates', () => {
  const base = { readable: true, transport_available: true, has_adapter: true, managed: false };
  const fresh = { fresh: true, field_reported: true };
  const redState = {
    current: 'switched',
    configured: 'switched',
    state_fresh: true,
    available_modes_fresh: true,
    available_modes_source: 'switch_configuration_choice_table',
    available_modes: [
      { mode: 'switched', code: 0 },
      { mode: 'redundant', code: 1 },
    ],
  };

  assert.deepEqual(availability({ ...base, operation: 'identify' }), {
    supported: null,
    read_only: null,
    readable: true,
    writable: false,
    write_permitted: true,
    reasons: ['capability_unknown'],
  });
  assert.equal(availability({ ...base, operation: 'identify', supported: true }).writable, true);

  const locked = availability({ ...base, operation: 'sample_rate', supported: true, locked: true, audio: { update_mode: 1 } });
  assert.deepEqual(locked.reasons, ['device_locked']);
  assert.equal(locked.writable, false);
  assert.equal(locked.write_permitted, false);

  const lockUnknown = availability({ ...base, operation: 'aes67', supported: true });
  assert.deepEqual(lockUnknown.reasons, ['lock_state_unknown']);
  assert.equal(lockUnknown.writable, false);
  assert.equal(lockUnknown.write_permitted, true);

  assert.equal(availability({ ...base, operation: 'locking', supported: true, locked: true, read_only: true }).writable, true);
  assert.deepEqual(availability({ ...base, operation: 'locking', supported: true }).reasons, ['lock_state_unknown']);

  assert.deepEqual(
    availability({ ...base, operation: 'identify', supported: true, managed: true, permission: false }).reasons,
    ['managed_permission_denied']
  );
  const permissionMissing = availability({ ...base, operation: 'identify', supported: true, managed: true });
  assert.deepEqual(permissionMissing.reasons, ['managed_permission_missing']);
  assert.equal(permissionMissing.write_permitted, true);
  assert.equal(availability({ ...base, operation: 'identify', supported: true, managed: true, permission: true }).writable, true);

  const noAdapter = availability({
    ...base,
    operation: 'codec_control',
    supported: true,
    locked: false,
    has_adapter: false,
  });
  assert.deepEqual(noAdapter.reasons, ['no_device_adapter']);
  assert.equal(noAdapter.write_permitted, false);

  assert.deepEqual(
    availability({ ...base, operation: 'static_ipv4', supported: false, read_only: false, locked: false }).reasons,
    ['unsupported']
  );
  assert.deepEqual(
    availability({ ...base, operation: 'static_ipv4', supported: true, read_only: true, locked: false }).reasons,
    ['read_only']
  );
  // Only redundancy treats an unreported read-only state as a blocker.
  assert.deepEqual(
    availability({ ...base, operation: 'static_ipv4', supported: true, read_only: null, locked: false }).reasons,
    []
  );
  // Lock state is still required even when the operation is unsupported.
  assert.deepEqual(availability({ ...base, operation: 'static_ipv4', supported: false, read_only: false }).reasons, [
    'unsupported',
    'lock_state_unknown',
  ]);
  assert.deepEqual(
    availability({
      ...base,
      operation: 'sample_rate',
      supported: true,
      locked: false,
      audio: { update_mode: 0, available_values: [48000], requested_value: 44100 },
    }).reasons,
    ['fixed', 'value_not_advertised']
  );

  const redundancyReady = availability({
    ...base,
    operation: 'redundancy',
    supported: true,
    supported_source: fresh,
    read_only: false,
    read_only_source: { fresh: true, field_reported: true },
    locked: false,
    redundancy: { state: redState },
  });
  assert.deepEqual(redundancyReady, {
    supported: true,
    read_only: false,
    readable: true,
    writable: true,
    write_permitted: true,
    reasons: [],
  });

  // Redundancy facts are only trusted when the source reports them fresh.
  const gated = availability({
    ...base,
    operation: 'redundancy',
    supported: true,
    read_only: false,
    locked: false,
    redundancy: { state: redState },
  });
  assert.equal(gated.supported, null);
  assert.equal(gated.read_only, null);
  assert.deepEqual(gated.reasons, ['capability_unknown', 'read_only_unknown']);
  assert.equal(gated.write_permitted, true);

  const notApplicable = availability({
    ...base,
    operation: 'redundancy',
    supported: true,
    supported_source: fresh,
    read_only: true,
    read_only_source: { fresh: false, field_reported: true, field_applicable: false },
    locked: false,
    redundancy: { state: { ...redState, state_fresh: false } },
  });
  assert.equal(notApplicable.supported, true);
  assert.equal(notApplicable.read_only, null);
  assert.deepEqual(notApplicable.reasons, ['state_stale']);

  assert.deepEqual(
    availability({
      ...base,
      operation: 'redundancy',
      supported: true,
      supported_source: fresh,
      read_only: false,
      read_only_source: fresh,
      locked: false,
      redundancy: { state: { ...redState, state_fresh: false, available_modes_fresh: false } },
    }).reasons,
    ['state_stale', 'available_modes_stale']
  );
  assert.deepEqual(
    availability({
      ...base,
      operation: 'redundancy',
      supported: true,
      supported_source: fresh,
      read_only: false,
      read_only_source: fresh,
      locked: false,
      transport_available: false,
      redundancy: { state: redState },
    }).reasons,
    ['transport_unavailable']
  );
  assert.deepEqual(
    availability({
      ...base,
      operation: 'redundancy',
      supported: false,
      supported_source: fresh,
      read_only: true,
      read_only_source: fresh,
      locked: false,
      redundancy: { state: redState },
    }).reasons,
    ['unsupported', 'read_only']
  );
  // Read-only reported as not applicable no longer blocks writes, but a reported
  // read-only flag is still trusted when its source is fresh.
  assert.deepEqual(
    availability({
      ...base,
      operation: 'redundancy',
      supported: true,
      supported_source: fresh,
      read_only: false,
      read_only_source: { fresh: true, field_reported: true, field_applicable: false },
      locked: false,
      redundancy: { state: redState },
    }).reasons,
    []
  );
  assert.deepEqual(
    availability({
      ...base,
      operation: 'redundancy',
      supported: true,
      supported_source: fresh,
      read_only: true,
      read_only_source: { fresh: true, field_reported: true, field_applicable: false },
      locked: false,
      redundancy: { state: redState },
    }).reasons,
    ['read_only']
  );
});

test('flow slot ordering and destination validation mirror NetAudio authoring rules', () => {
  assert.equal(validateFlowSlots([]), 'channel_slots must be a non-empty ordered list');
  assert.equal(validateFlowSlots(null as unknown as []), 'channel_slots must be a non-empty ordered list');
  assert.equal(
    validateFlowSlots([
      { slot: 1, transmitter_channel: 1 },
      { slot: 3, transmitter_channel: 2 },
    ]),
    null
  );
  assert.equal(
    validateFlowSlots([
      { slot: 1, transmitter_channel: 1 },
      { slot: 1, transmitter_channel: 2 },
    ]),
    'flow channel slots must be unique and strictly ascending'
  );
  assert.equal(
    validateFlowSlots([
      { slot: 2, transmitter_channel: 1 },
      { slot: 1, transmitter_channel: 2 },
    ]),
    'flow channel slots must be unique and strictly ascending'
  );
  assert.equal(
    validateFlowSlots([
      { slot: 1, transmitter_channel: 4 },
      { slot: 2, transmitter_channel: 4 },
    ]),
    'transmitter channels must not contain duplicates'
  );

  assert.equal(isMulticastIpv4('239.69.1.1'), true);
  assert.equal(isMulticastIpv4('224.0.0.1'), true);
  assert.equal(isMulticastIpv4('240.0.0.1'), false);
  assert.equal(isMulticastIpv4('192.168.1.1'), false);
  assert.equal(isMulticastIpv4('239.1.1'), false);
  assert.equal(isMulticastIpv4('239.01.1.1'), false);
  assert.equal(isMulticastIpv4('239.1.1.256'), false);
  assert.equal(isMulticastIpv4('239.1.1.-1'), false);

  assert.equal(validateFlowDestination({ address: '239.69.1.1', port: 4444 }, 'multicast'), null);
  assert.equal(validateFlowDestination({ address: '192.168.1.10', port: 4444, interface: 'eth0' }, 'unicast'), null);
  assert.equal(validateFlowDestination({ address: '192.168.1.10', port: 4444, interface: null }, 'unicast'), null);
  assert.equal(
    validateFlowDestination({ address: '0.0.0.0', port: 4444 }, 'unicast'),
    'flow destination must not be unspecified or limited broadcast'
  );
  assert.equal(
    validateFlowDestination({ address: '255.255.255.255', port: 4444 }, 'multicast'),
    'flow destination must not be unspecified or limited broadcast'
  );
  assert.equal(
    validateFlowDestination({ address: '192.168.1.10', port: 4444 }, 'multicast'),
    'flow destination does not match its unicast or multicast type'
  );
  assert.equal(
    validateFlowDestination({ address: '239.69.1.1', port: 4444 }, 'unicast'),
    'flow destination does not match its unicast or multicast type'
  );
  assert.equal(
    validateFlowDestination({ address: '192.168.1.10', port: 4444, interface: '' }, 'unicast'),
    'flow destination interface must not be empty'
  );
});

function ipv4Bytes(address: string): number[] {
  return address.split('.').map((part) => Number(part));
}

interface FixedTxFlowInput {
  flowNumber: number;
  channels: number[];
  flags?: number;
  sampleRate?: number;
  encoding?: number;
  destinations?: Array<{ address: string; port: number }>;
}

function buildFixedTxPage(
  flows: FixedTxFlowInput[],
  options: { protocolId?: number; opcode?: number; resultCode?: number; maxRecords?: number } = {}
): Uint8Array {
  const maxRecords = options.maxRecords ?? Math.max(flows.length, 1);
  let cursor = 10 + 2 + maxRecords * 2;
  const records = flows.map((flow) => {
    const destinations = flow.destinations ?? [];
    const start = cursor;
    cursor += 18 + (destinations.length + flow.channels.length) * 2;
    return { flow, destinations, start, socketPointers: [] as number[] };
  });
  for (const record of records) {
    record.socketPointers = record.destinations.map(() => {
      const pointer = cursor;
      cursor += 8;
      return pointer;
    });
  }
  const packet = new Packet(cursor);
  packet.header(
    options.protocolId ?? NET_AUDIO_PROTOCOLS.ARC_DEFAULT,
    options.opcode ?? NET_AUDIO_OPCODES.QUERY_TX_FLOWS,
    options.resultCode ?? ARC_RESULT_CODES.Success
  );
  packet.u8(10, maxRecords).u8(11, flows.length);
  records.forEach(({ flow, destinations, start, socketPointers }, index) => {
    packet.u16(12 + index * 2, start);
    const channelsStart = start + 16 + destinations.length * 2;
    packet
      .u16(start, flow.flowNumber)
      .u16(start + 2, flow.flags ?? 0x0002)
      .u32(start + 4, flow.sampleRate ?? 48000)
      .u16(start + 10, flow.encoding ?? 2)
      .u16(start + 12, destinations.length)
      .u16(start + 14, flow.channels.length);
    socketPointers.forEach((pointer, destinationIndex) => {
      const destination = destinations[destinationIndex];
      packet.u16(start + 16 + destinationIndex * 2, pointer);
      packet
        .raw(pointer, [8, 2])
        .u16(pointer + 2, destination.port)
        .raw(pointer + 4, ipv4Bytes(destination.address));
    });
    flow.channels.forEach((channel, channelIndex) => {
      packet.u16(channelsStart + channelIndex * 2, channel);
    });
    packet.u16(channelsStart + flow.channels.length * 2, 0);
  });
  return packet.bytes;
}

function buildModernTxStatusPage(): Packet {
  const packet = new Packet(103);
  packet
    .header(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809, ARC_RESULT_CODES.Success)
    .u8(16, 1)
    .u8(17, 1)
    .u16(18, 32)
    .u32(20, 48000)
    .u32(24, 2);
  // Segment 0: flow header at 32, next segment at 56 (12 words).
  packet
    .u8(32, 12)
    .u8(33, 1)
    .u16(34, 1)
    .u16(38, MEDIA_TYPE_CODES.AUDIO)
    .u16(40, 1)
    .u32(44, FLOW_FLAG_BITS.PERSISTENT)
    .u16(52, 94)
    .u16(54, 20);
  // Segment 1: subscriber information at 56, next segment at 66 (5 words).
  packet.u8(56, 5).u8(57, 1).u16(64, 1);
  // Segment 2: endpoint reference at 66, next segment at 74 (4 words).
  packet.u8(66, 4).u8(67, 1).u16(70, 86);
  // Segment 3: channel slot table at 74, next segment at 84 (5 words).
  // Expected size = 4 + count*2 + 2 = 10 bytes, so the header bytes are 5 and 7.
  packet.u8(74, 5).u8(75, 7).u16(76, 2).u16(78, 3).u16(80, 0);
  // Segment 4: terminal marker at 84.
  packet.u8(84, 2).u8(85, 0);
  packet.raw(86, [8, 2]).u16(88, 4444).raw(90, [239, 69, 5, 5]);
  packet.ascii(94, 'Audio TX\0');
  return packet;
}

function buildModernRxAudioPage(): Packet {
  const audio = new Packet(132);
  audio
    .header(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809, ARC_RESULT_CODES.Success)
    .u8(16, 2)
    .u8(17, 1)
    .u16(18, 48)
    .ascii(22, 'Audio RX\0')
    .u32(32, 48000)
    .u32(36, 2)
    .raw(40, [0, 1, 0, 2, 0, 3, 0, 4])
    .u16(48, 0x1422)
    .u16(50, 3)
    .u16(54, MEDIA_TYPE_CODES.AUDIO)
    .u16(56, 1)
    .u16(62, 0x0001)
    .u16(68, 22)
    .u16(70, 32)
    .u32(72, 500000)
    .u16(100, 2)
    .u16(102, 40)
    .u16(108, 0x0001)
    .u16(110, 0x0002)
    .raw(116, [8, 2])
    .u16(118, 4444)
    .raw(120, [239, 69, 3, 3]);
  return audio;
}

interface FixedRxFlowInput {
  flowNumber: number;
  flags?: number;
}

function buildFixedRx48Page(
  flows: FixedRxFlowInput[],
  options: { protocolId?: number; opcode?: number; resultCode?: number; maxRecords?: number } = {}
): Uint8Array {
  const maxRecords = options.maxRecords ?? Math.max(flows.length, 1);
  const firstRecordPointer = 10 + 2 + maxRecords * 2;
  const packet = new Packet(firstRecordPointer + flows.length * 48);
  packet.header(
    options.protocolId ?? NET_AUDIO_PROTOCOLS.ARC_2729,
    options.opcode ?? NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS,
    options.resultCode ?? ARC_RESULT_CODES.Success
  );
  packet.u8(10, maxRecords).u8(11, flows.length);
  flows.forEach((flow, index) => {
    const start = firstRecordPointer + index * 48;
    packet.u16(12 + index * 2, start);
    packet
      .u16(start, flow.flowNumber)
      .u16(start + 2, flow.flags ?? 0x4000)
      .u32(start + 4, 48000)
      .u16(start + 10, 2)
      .u16(start + 12, 0)
      .u16(start + 28, 0)
      .u16(start + 30, 0)
      .u32(start + 32, 1000000)
      .u16(start + 36, 1)
      .u16(start + 38, 0)
      .u16(start + 44, 0x0020)
      .u16(start + 46, 0x0001);
  });
  return packet.bytes;
}

test('fixed transmitter flow pages parse destinations, extensions and capacity limits', () => {
  const withExtension = new Packet(76);
  withExtension.header(NET_AUDIO_PROTOCOLS.ARC_DEFAULT, NET_AUDIO_OPCODES.QUERY_TX_FLOWS, ARC_RESULT_CODES.Success);
  withExtension.u8(10, 2).u8(11, 1).u16(12, 16).u16(14, 0);
  withExtension
    .u16(16, 1)
    .u16(18, 0x0002)
    .u32(20, 48000)
    .raw(24, [1, 2])
    .u16(26, 2)
    .u16(28, 1)
    .u16(30, 2)
    .u16(32, 40)
    .u16(34, 1)
    .u16(36, 2)
    .u16(38, 48);
  withExtension.raw(40, [8, 2]).u16(42, 4444).raw(44, [239, 69, 1, 1]);
  // Extension object at 48: word length 10 (20 bytes), frames at +8, name pointer
  // at +10 and media class at +16. The flow name lives right after the object.
  withExtension.u8(48, 10).u16(56, 1).u16(58, 68).u16(64, 1).ascii(68, 'Dante-1\0');

  const page = parseTxFlowPage(withExtension.bytes);
  assert.ok(page);
  assert.equal(page.max_flow_slots, 2);
  assert.equal(page.flows.length, 1);
  const [flow] = page.flows;
  assert.deepEqual(flow.channels, [1, 2]);
  assert.equal(flow.channel_count, 2);
  assert.equal(flow.configuration_flags, 0x0002);
  assert.equal(flow.encoding, 2);
  assert.equal(flow.flow_name, 'Dante-1');
  assert.equal(flow.flow_number, 1);
  assert.equal(flow.flow_type, 'multicast');
  assert.equal(flow.frames_per_packet, 1);
  assert.equal(flow.inventory_layout, 'fixed');
  assert.equal(flow.media_class, 1);
  assert.equal(flow.media_mode, 'native_dante');
  assert.deepEqual(flow.primary_destination, { address: '239.69.1.1', port: 4444, interface: null });
  assert.equal(flow.secondary_destination, null);
  assert.deepEqual(flow.destinations, [{ address: '239.69.1.1', port: 4444, interface: null }]);
  assert.equal(toHex(flow.raw_extension), toHex(withExtension.bytes.subarray(48, 68)));
  assert.deepEqual(flow.raw_format_metadata, [1, 2]);
  assert.equal(flow.sample_rate, 48000);

  const twoFlows = buildFixedTxPage(
    [
      { flowNumber: 2, channels: [3] },
      { flowNumber: 1, channels: [4], destinations: [{ address: '192.168.1.50', port: 4444 }] },
    ],
    { maxRecords: 2 }
  );
  const twoFlowPage = parseTxFlowPageWithCapacity(twoFlows, 2);
  assert.ok(twoFlowPage);
  assert.equal(twoFlowPage.max_flow_slots, 2);
  assert.deepEqual(
    twoFlowPage.flows.map((entry) => entry.flow_number),
    [2, 1]
  );
  assert.equal(twoFlowPage.flows[0].flow_type, 'unknown');
  assert.equal(twoFlowPage.flows[0].primary_destination, null);
  assert.equal(twoFlowPage.flows[0].flow_name, null);
  assert.equal(twoFlowPage.flows[0].frames_per_packet, null);
  assert.equal(twoFlowPage.flows[0].media_mode, null);
  assert.equal(twoFlowPage.flows[0].raw_extension.length, 0);
  assert.deepEqual(twoFlowPage.flows[0].channels, [3]);
  assert.equal(twoFlowPage.flows[1].flow_type, 'unicast');
  assert.deepEqual(twoFlowPage.flows[1].primary_destination, {
    address: '192.168.1.50',
    port: 4444,
    interface: null,
  });
  assert.equal(twoFlowPage.flows[1].secondary_destination, null);
  assert.deepEqual(twoFlowPage.flows[1].channels, [4]);

  assert.equal(parseTxFlowPageWithCapacity(twoFlows, 1), null);
  assert.equal(parseTxFlowPageWithCapacity(twoFlows, 0), null);
  assert.equal(parseTxFlowPage(twoFlows)?.flows.length, 2);
  assert.ok(
    parseTxFlowPage(buildFixedTxPage([{ flowNumber: 1, channels: [1] }], { resultCode: ARC_RESULT_CODES.MorePages }))
  );
  assert.equal(
    parseTxFlowPage(buildFixedTxPage([{ flowNumber: 1, channels: [1] }], { protocolId: 0x280c })),
    null
  );
  assert.equal(
    parseTxFlowPage(buildFixedTxPage([{ flowNumber: 1, channels: [1] }], { opcode: NET_AUDIO_OPCODES.CREATE_TX_FLOW })),
    null
  );
  assert.equal(parseTxFlowPage(twoFlows.subarray(0, 20)), null);
});

test('modern transmitter flow status pages decode segmented records and unparsed entries', () => {
  const packet = buildModernTxStatusPage();

  const page = parseTransmitterFlowStatusPage(packet.bytes);
  assert.ok(page);
  assert.equal(page.maximum_flow_slots, 1);
  assert.equal(page.reported_flow_count, 1);
  assert.deepEqual(page.unparsed_records, []);
  assert.equal(page.raw_body_hexadecimal, toHex(packet.bytes.subarray(10)));
  assert.equal(page.flows.length, 1);
  const [flow] = page.flows;
  assert.equal(flow.record_pointer, 32);
  assert.equal(flow.record_length_bytes, 54);
  assert.equal(flow.global_flow_id, 1);
  assert.equal(flow.media_type_code, MEDIA_TYPE_CODES.AUDIO);
  assert.equal(flow.media_local_flow_id, 1);
  assert.equal(flow.flow_name_pointer, 94);
  assert.equal(flow.flow_name, 'Audio TX');
  assert.equal(flow.configuration_flags, FLOW_FLAG_BITS.PERSISTENT);
  assert.equal(flow.automatically_allocated, false);
  assert.equal(flow.persistent, true);
  assert.equal(flow.advertised, true);
  assert.equal(flow.flow_type, 'multicast');
  assert.equal(flow.media_class, 1);
  assert.equal(flow.media_mode, 'native_dante');
  assert.equal(flow.format_pointer, 20);
  assert.equal(flow.format_descriptor_hexadecimal, '0000bb8000000002');
  assert.equal(flow.sample_rate, 48000);
  assert.equal(flow.encoding, 2);
  assert.equal(flow.channel_slot_segment_header, 0x0507);
  assert.equal(flow.channel_slot_count, 2);
  assert.deepEqual(flow.transmitter_channel_ids_by_slot, [3, 0]);
  assert.deepEqual(flow.populated_transmitter_channel_ids, [3]);
  assert.equal(flow.populated_slot_count, 1);
  assert.equal(flow.endpoint_descriptor_pointer, 86);
  assert.equal(flow.endpoint_descriptor_hexadecimal, '0802115cef450505');
  assert.equal(flow.destination_user_datagram_port, 4444);
  assert.equal(flow.destination_internet_protocol_version_four_address, '239.69.5.5');
  assert.equal(flow.subscriber_device_name_pointer, 0);
  assert.equal(flow.subscriber_device_name, null);
  assert.equal(flow.subscriber_flow_name_pointer, 0);
  assert.equal(flow.subscriber_flow_name, null);
  assert.equal(flow.raw_record_hexadecimal, toHex(packet.bytes.subarray(32, 86)));

  // A modern profile other than 0x2809 is accepted as long as the envelope matches.
  const extendedProfile = packet.bytes.slice();
  new DataView(extendedProfile.buffer).setUint16(0, NET_AUDIO_PROTOCOLS.ARC_280F, false);
  assert.ok(parseTransmitterFlowStatusPage(extendedProfile));

  // A record that cannot be decoded is reported rather than failing the whole page.
  const unparsedPacket = new Packet(22);
  unparsedPacket
    .header(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809, ARC_RESULT_CODES.Success)
    .u8(16, 1)
    .u8(17, 1)
    .u16(18, 20);
  const unparsedPage = parseTransmitterFlowStatusPage(unparsedPacket.bytes);
  assert.ok(unparsedPage);
  assert.deepEqual(unparsedPage.flows, []);
  assert.deepEqual(unparsedPage.unparsed_records, [{ raw_record_hexadecimal: '0000', record_pointer: 20 }]);
  assert.equal(unparsedPage.raw_body_hexadecimal, toHex(unparsedPacket.bytes.subarray(10)));

  const tooManyReported = unparsedPacket.bytes.slice();
  tooManyReported[17] = 2;
  assert.equal(parseTransmitterFlowStatusPage(tooManyReported), null);
  assert.equal(
    parseTransmitterFlowStatusPage(arcDatagram(0x2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS, ARC_RESULT_CODES.Success)),
    null
  );
  assert.equal(
    parseTransmitterFlowStatusPage(arcDatagram(0x2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809, ARC_RESULT_CODES.MorePages)),
    null
  );
  assert.equal(parseTransmitterFlowStatusPage(unparsedPacket.bytes.subarray(0, 20)), null);
});

test('modern ARC receiver status pages decode audio rows and video segmented rows', () => {
  const audio = buildModernRxAudioPage();

  const audioPage = parseModernArcReceiverFlowStatusPage(audio.bytes);
  assert.ok(audioPage);
  assert.equal(audioPage.protocol_id, NET_AUDIO_PROTOCOLS.ARC_2809);
  assert.equal(audioPage.transaction_id, 0x1234);
  assert.equal(audioPage.opcode, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809);
  assert.equal(audioPage.result_code, ARC_RESULT_CODES.Success);
  assert.equal(audioPage.page_disposition, 'complete');
  assert.equal(audioPage.maximum_flow_slots, 2);
  assert.equal(audioPage.reported_flow_count, 1);
  assert.equal(audioPage.raw_body_hexadecimal, toHex(audio.bytes.subarray(10)));
  const [audioFlow] = audioPage.flows;
  assert.equal(audioFlow.record_pointer, 48);
  assert.equal(audioFlow.record_length_bytes, 84);
  assert.equal(audioFlow.record_type_code, 0x1422);
  assert.equal(audioFlow.flow_number, 3);
  assert.equal(audioFlow.flow_type, null);
  assert.equal(audioFlow.media_type_code, MEDIA_TYPE_CODES.AUDIO);
  assert.equal(audioFlow.media_local_flow_id, 1);
  assert.equal(audioFlow.flow_type_code, 0x0001);
  assert.equal(audioFlow.flow_name_pointer, 22);
  assert.equal(audioFlow.flow_name, 'Audio RX');
  assert.equal(audioFlow.format_pointer, 32);
  assert.equal(audioFlow.format_descriptor_hexadecimal, '0000bb8000000002');
  assert.equal(audioFlow.sample_rate, 48000);
  assert.equal(audioFlow.encoding, 2);
  assert.equal(audioFlow.latency_nanoseconds, 500000);
  assert.equal(audioFlow.local_receiver_channel_count, 2);
  assert.equal(audioFlow.receiver_mapping_descriptor_pointer, 40);
  assert.equal(audioFlow.receiver_mapping_descriptor_hexadecimal, '0001000200030004');
  assert.equal(audioFlow.status_flags, 1);
  assert.equal(audioFlow.status_code, 2);
  assert.equal(audioFlow.endpoint_descriptor_hexadecimal, '0802115cef450303');
  assert.equal(audioFlow.destination_user_datagram_port, 4444);
  assert.equal(audioFlow.destination_internet_protocol_version_four_address, '239.69.3.3');
  assert.equal(audioFlow.raw_record_hexadecimal, toHex(audio.bytes.subarray(48, 132)));
  assert.equal(audioFlow.segmented, undefined);

  // A 0x280C/0x280F page carries 92-byte rows of type 0x1626.
  const extended = new Packet(140);
  extended
    .header(NET_AUDIO_PROTOCOLS.ARC_280F, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809, ARC_RESULT_CODES.MorePages)
    .u8(16, 2)
    .u8(17, 1)
    .u16(18, 48)
    .ascii(22, 'Ext RX\0')
    .u32(32, 44100)
    .u32(36, 3)
    .raw(40, [0, 1, 0, 2, 0, 3, 0, 4])
    .u16(48, 0x1626)
    .u16(50, 4)
    .u16(54, MEDIA_TYPE_CODES.AUDIO)
    .u16(56, 2)
    .u16(68, 22)
    .u16(70, 32)
    .u32(72, 750000)
    .u16(104, 2)
    .u16(106, 40)
    .u16(116, 1)
    .u16(118, 0)
    .raw(124, [8, 2])
    .u16(126, 4444)
    .raw(128, [10, 0, 0, 9]);

  const extendedPage = parseModernArcReceiverFlowStatusPage(extended.bytes);
  assert.ok(extendedPage);
  assert.equal(extendedPage.protocol_id, NET_AUDIO_PROTOCOLS.ARC_280F);
  assert.equal(extendedPage.page_disposition, 'more_pages');
  assert.equal(extendedPage.flows.length, 1);
  const [extendedFlow] = extendedPage.flows;
  assert.equal(extendedFlow.record_type_code, 0x1626);
  assert.equal(extendedFlow.record_length_bytes, 92);
  assert.equal(extendedFlow.flow_number, 4);
  assert.equal(extendedFlow.flow_name, 'Ext RX');
  assert.equal(extendedFlow.sample_rate, 44100);
  assert.equal(extendedFlow.encoding, 3);
  assert.equal(extendedFlow.status_flags, 1);
  assert.equal(extendedFlow.status_code, 0);
  assert.equal(extendedFlow.destination_user_datagram_port, 4444);
  assert.equal(extendedFlow.destination_internet_protocol_version_four_address, '10.0.0.9');

  // Video-segmented row (76 bytes at a 4-aligned pointer) with external objects.
  const video = new Packet(164);
  video
    .header(NET_AUDIO_PROTOCOLS.ARC_280C, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809, ARC_RESULT_CODES.Success)
    .u8(16, 4)
    .u8(17, 1)
    .u16(18, 28);
  video
    .u16(28, 0x1626)
    .u16(30, 5)
    .u16(34, MEDIA_TYPE_CODES.VIDEO)
    .u16(36, 1)
    .u32(40, 0x00000012)
    .u16(48, 104)
    .u16(50, 116)
    .u32(52, 0x00000034)
    .u8(62, 0x07)
    .u16(72, 0x0c10)
    .u16(80, 0x0100)
    .u16(82, 0)
    .u16(84, 2)
    .u16(86, 136)
    .u16(96, 0x0404)
    .u8(98, 1)
    .u8(99, 0x01)
    .u16(100, 156);
  video.ascii(104, 'Video RX\0');
  video.raw(116, [2, 8, 0, 0, 6, 6, 0, 0]).u32(124, 7).u32(128, 10);
  video.u16(136, 1).u16(138, 4).u16(140, 146).raw(142, [1, 0, 2, 2]);
  video.u16(146, 10).u16(148, 2).u16(150, 0).raw(152, [1, 1]);
  video.raw(156, [8, 2]).u16(158, 5004).raw(160, [239, 69, 7, 7]);

  const videoPage = parseModernArcReceiverFlowStatusPage(video.bytes);
  assert.ok(videoPage);
  assert.equal(videoPage.protocol_id, NET_AUDIO_PROTOCOLS.ARC_280C);
  assert.equal(videoPage.maximum_flow_slots, 4);
  assert.equal(videoPage.reported_flow_count, 1);
  assert.equal(videoPage.flows.length, 1);
  const [videoFlow] = videoPage.flows;
  assert.equal(videoFlow.record_pointer, 28);
  assert.equal(videoFlow.record_length_bytes, 76);
  assert.equal(videoFlow.record_type_code, 0x1626);
  assert.equal(videoFlow.flow_number, 5);
  assert.equal(videoFlow.flow_type, null);
  assert.equal(videoFlow.media_type_code, MEDIA_TYPE_CODES.VIDEO);
  assert.equal(videoFlow.media_local_flow_id, 1);
  assert.equal(videoFlow.flow_type_code, null);
  assert.equal(videoFlow.flow_name_pointer, 104);
  assert.equal(videoFlow.flow_name, 'Video RX');
  assert.equal(videoFlow.format_pointer, 116);
  assert.equal(videoFlow.format_descriptor_hexadecimal, '0208000006060000000000070000000a');
  assert.equal(videoFlow.sample_rate, null);
  assert.equal(videoFlow.encoding, null);
  assert.equal(videoFlow.latency_nanoseconds, null);
  assert.equal(videoFlow.local_receiver_channel_count, 5);
  assert.equal(videoFlow.receiver_mapping_descriptor_pointer, 136);
  assert.equal(videoFlow.receiver_mapping_descriptor_hexadecimal, '00010004009201000202');
  assert.equal(videoFlow.status_flags, null);
  assert.equal(videoFlow.status_code, null);
  assert.equal(videoFlow.endpoint_descriptor_hexadecimal, '0802138cef450707');
  assert.equal(videoFlow.destination_user_datagram_port, 5004);
  assert.equal(videoFlow.destination_internet_protocol_version_four_address, '239.69.7.7');
  assert.equal(videoFlow.raw_record_hexadecimal, toHex(video.bytes.subarray(28, 104)));
  assert.deepEqual(videoFlow.segmented, {
    record_layout: 'media4_segmented',
    media_type: 'video',
    raw_options: 0x12,
    raw_current_scalar: 0x34,
    raw_scheme: 0x07,
    format_subtype: 7,
    codec_identifier: 10,
    transport_description_selector: 0x0100,
    transport_description_reference: 0,
    flow_channel_slot_count: 2,
    channel_map_slices: [
      {
        pointer: 136,
        starting_receiver_channel: 1,
        byte_count: 4,
        next_pointer: 146,
        mapping_hexadecimal: '01000202',
      },
      {
        pointer: 146,
        starting_receiver_channel: 10,
        byte_count: 2,
        next_pointer: 0,
        mapping_hexadecimal: '0101',
      },
    ],
    receiver_channel_numbers_by_flow_channel: [
      [1, 10, 11],
      [3, 4],
    ],
    interface_endpoints: [
      {
        pointer: 156,
        descriptor_length_bytes: 8,
        kind: 2,
        udp_port: 5004,
        ipv4_address: '239.69.7.7',
        raw_descriptor_hexadecimal: '0802138cef450707',
      },
    ],
    raw_indexed_endpoint_state: 0x01,
    endpoint_decoding_complete: true,
    unsupported_fields: [],
  });

  // Rows that point inside another row or use an unsupported mapping are rejected.
  const overlapping = new Packet(164);
  overlapping.raw(0, Array.from(video.bytes.subarray(0, 10)));
  overlapping.raw(10, Array.from(video.bytes.subarray(10)));
  overlapping.u16(18, 28);
  overlapping.u16(30, 6);
  assert.ok(parseModernArcReceiverFlowStatusPage(overlapping.bytes));
  const misaligned = overlapping.bytes.slice();
  misaligned[18] = 0;
  misaligned[19] = 30;
  assert.equal(parseModernArcReceiverFlowStatusPage(misaligned), null);
  const badHeader = overlapping.bytes.slice();
  badHeader[116] = 3;
  assert.equal(parseModernArcReceiverFlowStatusPage(badHeader), null);
  assert.equal(
    parseModernArcReceiverFlowStatusPage(
      arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809, ARC_RESULT_CODES.MorePages)
    ),
    null
  );
});

test('fixed receiver flow pages decode 48-byte records, mappings and external RTP identities', () => {
  const packet = new Packet(128);
  packet
    .header(NET_AUDIO_PROTOCOLS.ARC_2801, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)
    .u8(10, 4)
    .u8(11, 1)
    .u16(12, 20);
  packet
    .u16(20, 7)
    .u16(22, 0x4000)
    .u32(24, 48000)
    .raw(28, [0xaa, 0xbb])
    .u16(30, 2)
    .u16(32, 2)
    .u16(38, 68)
    .u16(40, 76)
    .u16(48, 3)
    .u16(50, 98)
    .u32(52, 1000000)
    .u16(56, 2)
    .u16(58, 80)
    .u16(64, 0x0020)
    .u16(66, 0x0003);
  packet.raw(68, [8, 2]).u16(70, 4444).raw(72, [239, 69, 9, 9]);
  packet.raw(76, [4, 2]).u16(78, 5004);
  packet.u16(80, 1).u16(82, 4).u16(84, 90).raw(86, [1, 0, 2, 2]);
  packet.u16(90, 10).u16(92, 2).u16(94, 0).raw(96, [1, 1]);
  packet
    .u8(98, 15)
    .u8(99, 0)
    .u16(100, 0x001f)
    .raw(102, [10, 0, 0, 5])
    .u64(106, 0x0102030405060708n)
    .u64(114, 0x1122334455667788n)
    .u32(122, 1234)
    .u8(126, 0x42);

  const page = parseReceiverFlowPage(packet.bytes);
  assert.ok(page);
  assert.equal(page.protocol_id, NET_AUDIO_PROTOCOLS.ARC_2801);
  assert.equal(page.result_code, ARC_RESULT_CODES.Success);
  assert.equal(page.page_disposition, 'complete');
  assert.equal(page.maximum_flow_slots, 4);
  assert.equal(page.reported_flow_count, 1);
  assert.equal(page.flows.length, 1);
  const [flow] = page.flows;
  assert.equal(flow.record_layout, 'fixed_48_byte');
  assert.equal(flow.flow_number, 7);
  assert.equal(flow.flags, 0x4000);
  assert.equal(flow.flow_type, 'multicast');
  assert.equal(flow.sample_rate, 48000);
  assert.deepEqual(flow.format_metadata_hexadecimal, [0xaa, 0xbb]);
  assert.equal(flow.encoding, 2);
  assert.equal(flow.interface_count, 2);
  assert.equal(flow.flow_channel_slot_count, 2);
  assert.equal(flow.receiver_bitmap_word_count, null);
  assert.deepEqual(flow.interface_endpoints, [
    {
      pointer: 68,
      descriptor_length_bytes: 8,
      kind: 2,
      udp_port: 4444,
      ipv4_address: '239.69.9.9',
      raw_descriptor_hexadecimal: '0802115cef450909',
    },
    {
      pointer: 76,
      descriptor_length_bytes: 4,
      kind: 2,
      udp_port: 5004,
      ipv4_address: null,
      raw_descriptor_hexadecimal: '0402138c',
    },
  ]);
  assert.deepEqual(flow.unrecognized_endpoint_descriptors_hexadecimal, []);
  assert.equal(flow.endpoint_decoding_complete, true);
  assert.deepEqual(flow.receiver_bitmaps_hexadecimal, []);
  assert.deepEqual(flow.channel_map_slices, [
    {
      pointer: 80,
      starting_receiver_channel: 1,
      byte_count: 4,
      next_pointer: 90,
      mapping_hexadecimal: '01000202',
    },
    {
      pointer: 90,
      starting_receiver_channel: 10,
      byte_count: 2,
      next_pointer: 0,
      mapping_hexadecimal: '0101',
    },
  ]);
  assert.deepEqual(flow.receiver_channel_numbers_by_flow_channel, [
    [1, 10, 11],
    [3, 4],
  ]);
  assert.equal(flow.subscription_status_code, null);
  assert.equal(flow.interface_state_bitmap, null);
  assert.equal(flow.status_flags, null);
  assert.equal(flow.status_unknown, null);
  assert.equal(flow.flow_status_word, 0x0020);
  assert.equal(flow.interface_bitmap, 0x0003);
  assert.equal(flow.latency_nanoseconds, 1000000);
  assert.equal(flow.transport, 3);
  assert.equal(flow.external_identity_pointer, 98);
  assert.deepEqual(flow.external_identity, {
    pointer: 98,
    length_words: 15,
    reserved: 0,
    presence_mask: 0x001f,
    source_ipv4: '10.0.0.5',
    session_id: 0x0102030405060708n,
    unknown_optional_field_raw: 0x1122334455667788n,
    clock_offset: 1234,
    optional_code: 0x42,
    inconsistent_presence_mask: 0,
    raw_descriptor_hexadecimal: toHex(packet.bytes.subarray(98, 128)),
  });
  assert.equal(flow.effective_subscription_identities.length, 5);
  assert.deepEqual(
    flow.effective_subscription_identities.map((identity) => [identity.receiver_channel, identity.flow_slot]),
    [
      [1, 1],
      [10, 1],
      [11, 1],
      [3, 2],
      [4, 2],
    ]
  );
  for (const identity of flow.effective_subscription_identities) {
    assert.equal(identity.source_ipv4, '10.0.0.5');
    assert.equal(identity.session_id, 0x0102030405060708n);
    assert.deepEqual(identity.interface_endpoints, flow.interface_endpoints);
  }
  assert.equal(flow.status_descriptor_hexadecimal, null);
  assert.equal(flow.raw_record_hexadecimal, toHex(packet.bytes.subarray(20, 68)));

  // A 48-byte record whose mapping clashes or whose identity is malformed fails.
  const duplicateChannel = packet.bytes.slice();
  new DataView(duplicateChannel.buffer).setUint16(90, 3, false);
  assert.equal(parseReceiverFlowPage(duplicateChannel), null);
  const badMapping = packet.bytes.slice();
  new DataView(badMapping.buffer).setUint16(84, 80, false);
  assert.equal(parseReceiverFlowPage(badMapping), null);
  const badIdentityLength = packet.bytes.slice();
  badIdentityLength[98] = 1;
  assert.equal(parseReceiverFlowPage(badIdentityLength), null);
  const duplicatePointer = packet.bytes.slice();
  new DataView(duplicatePointer.buffer).setUint8(11, 2);
  new DataView(duplicatePointer.buffer).setUint16(14, 20, false);
  assert.equal(parseReceiverFlowPage(duplicatePointer), null);
  assert.equal(parseReceiverFlowPage(packet.bytes.subarray(0, 60)), null);
});

function buildFixedRxVariablePage(
  options: { resultCode?: number; protocolId?: number; flowNumber?: number } = {}
): Uint8Array {
  const packet = new Packet(100);
  packet
    .header(
      options.protocolId ?? NET_AUDIO_PROTOCOLS.ARC_2801,
      NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS,
      options.resultCode ?? ARC_RESULT_CODES.Success
    )
    .u8(10, 4)
    .u8(11, 1)
    .u16(12, 20)
    // Variable record at 20 (body 10): 18-byte header followed by three pointers.
    .u16(20, options.flowNumber ?? 7)
    .u16(22, 0x0002)
    .u32(24, 48000)
    .u32(28, 2)
    .u16(32, 1)
    .u16(34, 1)
    .u16(36, 1)
    .u16(38, 44)
    .u16(40, 52)
    .u16(42, 54)
    // Endpoint descriptor at 44, bitmap at 52, status descriptor at 54.
    .raw(44, [8, 2])
    .u16(46, 4444)
    .raw(48, [239, 69, 1, 5])
    .raw(52, [0x80, 0x05])
    .u16(54, 1)
    .u16(56, 0x0003)
    .u16(58, 0x0007)
    .u16(60, 0)
    .u32(62, 250000)
    .u16(66, 3)
    .u16(68, 70)
    // External RTP identity at 70: 15 words = 30 bytes.
    .u8(70, 15)
    .u8(71, 0)
    .u16(72, 0x001f)
    .raw(74, [10, 0, 0, 7])
    .u64(78, 0x0102030405060708n)
    .u64(86, 0x1122334455667788n)
    .u32(94, 1234)
    .u8(98, 0x42);
  return packet.bytes;
}

test('variable short receiver flow records decode endpoints, bitmaps, status and RTP identities', () => {
  const bytes = buildFixedRxVariablePage();
  const page = parseReceiverFlowPage(bytes);
  assert.ok(page);
  assert.equal(page.protocol_id, NET_AUDIO_PROTOCOLS.ARC_2801);
  assert.equal(page.result_code, ARC_RESULT_CODES.Success);
  assert.equal(page.page_disposition, 'complete');
  assert.equal(page.maximum_flow_slots, 4);
  assert.equal(page.reported_flow_count, 1);
  assert.equal(page.flows.length, 1);
  const [flow] = page.flows;
  assert.equal(flow.record_layout, 'fixed_20_byte');
  assert.equal(flow.flow_number, 7);
  assert.equal(flow.flags, 0x0002);
  assert.equal(flow.flow_type, 'multicast');
  assert.equal(flow.sample_rate, 48000);
  assert.equal(flow.format_metadata_hexadecimal, null);
  assert.equal(flow.encoding, 2);
  assert.equal(flow.interface_count, 1);
  assert.equal(flow.flow_channel_slot_count, 1);
  assert.equal(flow.receiver_bitmap_word_count, 1);
  const endpoint = {
    pointer: 44,
    descriptor_length_bytes: 8,
    kind: 2,
    udp_port: 4444,
    ipv4_address: '239.69.1.5',
    raw_descriptor_hexadecimal: '0802115cef450105',
  };
  assert.deepEqual(flow.interface_endpoints, [endpoint]);
  assert.deepEqual(flow.unrecognized_endpoint_descriptors_hexadecimal, []);
  assert.equal(flow.endpoint_decoding_complete, true);
  assert.deepEqual(flow.receiver_bitmaps_hexadecimal, ['8005']);
  assert.deepEqual(flow.channel_map_slices, []);
  assert.deepEqual(flow.receiver_channel_numbers_by_flow_channel, [[1, 3, 16]]);
  assert.equal(flow.subscription_status_code, 1);
  assert.equal(flow.interface_state_bitmap, 0x0003);
  assert.equal(flow.status_flags, 0x0007);
  assert.equal(flow.status_unknown, 0);
  assert.equal(flow.flow_status_word, null);
  assert.equal(flow.interface_bitmap, null);
  assert.equal(flow.latency_nanoseconds, 250000);
  assert.equal(flow.transport, 3);
  assert.equal(flow.external_identity_pointer, 70);
  assert.deepEqual(flow.external_identity, {
    pointer: 70,
    length_words: 15,
    reserved: 0,
    presence_mask: 0x001f,
    source_ipv4: '10.0.0.7',
    session_id: 0x0102030405060708n,
    unknown_optional_field_raw: 0x1122334455667788n,
    clock_offset: 1234,
    optional_code: 0x42,
    inconsistent_presence_mask: 0,
    raw_descriptor_hexadecimal: toHex(bytes.subarray(70, 100)),
  });
  assert.deepEqual(
    flow.effective_subscription_identities.map((identity) => [identity.receiver_channel, identity.flow_slot, identity.source_ipv4, identity.session_id]),
    [
      [1, 1, '10.0.0.7', 0x0102030405060708n],
      [3, 1, '10.0.0.7', 0x0102030405060708n],
      [16, 1, '10.0.0.7', 0x0102030405060708n],
    ]
  );
  for (const identity of flow.effective_subscription_identities) {
    assert.deepEqual(identity.interface_endpoints, [endpoint]);
  }
  assert.equal(flow.status_descriptor_hexadecimal, toHex(bytes.subarray(54, 70)));
  assert.equal(flow.raw_record_hexadecimal, toHex(bytes.subarray(20, 100)));

  const morePages = parseReceiverFlowPage(buildFixedRxVariablePage({ resultCode: ARC_RESULT_CODES.MorePages }));
  assert.ok(morePages);
  assert.equal(morePages.page_disposition, 'more_pages');
  assert.equal(morePages.result_code, ARC_RESULT_CODES.MorePages);

  // A 4-byte endpoint descriptor has no IPv4 address, so the flow type is unknown.
  const shortEndpoint = bytes.slice();
  shortEndpoint.set([4, 2, 0x11, 0x5c], 44);
  const shortPage = parseReceiverFlowPage(shortEndpoint);
  assert.ok(shortPage);
  assert.equal(shortPage.flows[0].flow_type, null);
  assert.deepEqual(shortPage.flows[0].interface_endpoints, [
    {
      pointer: 44,
      descriptor_length_bytes: 4,
      kind: 2,
      udp_port: 4444,
      ipv4_address: null,
      raw_descriptor_hexadecimal: '0402115c',
    },
  ]);
  assert.deepEqual(shortPage.flows[0].effective_subscription_identities.map((identity) => identity.receiver_channel), [1, 3, 16]);

  // A non-multicast endpoint marks the flow as unicast.
  const unicast = bytes.slice();
  unicast.set([8, 2, 0x11, 0x5c, 10, 0, 0, 9], 44);
  const unicastPage = parseReceiverFlowPage(unicast);
  assert.ok(unicastPage);
  assert.equal(unicastPage.flows[0].flow_type, 'unicast');
  assert.equal(unicastPage.flows[0].interface_endpoints[0].ipv4_address, '10.0.0.9');

  // A transport other than 3 keeps the external identity pointer without decoding it.
  const legacyTransport = bytes.slice();
  new DataView(legacyTransport.buffer).setUint16(66, 2, false);
  const legacyPage = parseReceiverFlowPage(legacyTransport);
  assert.ok(legacyPage);
  assert.equal(legacyPage.flows[0].transport, 2);
  assert.equal(legacyPage.flows[0].external_identity_pointer, 70);
  assert.equal(legacyPage.flows[0].external_identity, null);
  assert.deepEqual(legacyPage.flows[0].effective_subscription_identities, []);

  // A declared presence bit that does not fit the descriptor is reported and ignored.
  const inconsistent = bytes.slice();
  inconsistent[70] = 4;
  const inconsistentPage = parseReceiverFlowPage(inconsistent);
  assert.ok(inconsistentPage);
  assert.deepEqual(inconsistentPage.flows[0].external_identity, {
    pointer: 70,
    length_words: 4,
    reserved: 0,
    presence_mask: 0x001f,
    source_ipv4: '10.0.0.7',
    session_id: null,
    unknown_optional_field_raw: null,
    clock_offset: null,
    optional_code: null,
    inconsistent_presence_mask: 0x001e,
    raw_descriptor_hexadecimal: toHex(inconsistent.subarray(70, 78)),
  });
  assert.deepEqual(inconsistentPage.flows[0].effective_subscription_identities, []);

  // Malformed records are rejected.
  const overlap = bytes.slice();
  new DataView(overlap.buffer).setUint16(40, 54, false);
  assert.equal(parseReceiverFlowPage(overlap), null);
  const badDescriptorLength = bytes.slice();
  badDescriptorLength[44] = 6;
  assert.equal(parseReceiverFlowPage(badDescriptorLength), null);
  const badDescriptorKind = bytes.slice();
  badDescriptorKind[45] = 3;
  assert.equal(parseReceiverFlowPage(badDescriptorKind), null);
  const endpointInHeader = bytes.slice();
  new DataView(endpointInHeader.buffer).setUint16(38, 20, false);
  assert.equal(parseReceiverFlowPage(endpointInHeader), null);
  const bitmapTooWide = bytes.slice();
  new DataView(bitmapTooWide.buffer).setUint16(36, 256, false);
  assert.equal(parseReceiverFlowPage(bitmapTooWide), null);
  const statusOverflow = bytes.slice();
  new DataView(statusOverflow.buffer).setUint16(42, 90, false);
  assert.equal(parseReceiverFlowPage(statusOverflow), null);
  const zeroStatus = bytes.slice();
  new DataView(zeroStatus.buffer).setUint16(42, 0, false);
  assert.equal(parseReceiverFlowPage(zeroStatus), null);
  const identityOutOfRecord = bytes.slice();
  new DataView(identityOutOfRecord.buffer).setUint16(68, 0, false);
  assert.equal(parseReceiverFlowPage(identityOutOfRecord), null);
  const badIdentityLength = bytes.slice();
  badIdentityLength[70] = 1;
  assert.equal(parseReceiverFlowPage(badIdentityLength), null);
});
test('fixed receiver flow pages order flows and reject malformed directories', () => {
  const ordered = buildFixedRx48Page([{ flowNumber: 5 }, { flowNumber: 2 }]);
  const page = parseReceiverFlowPage(ordered);
  assert.ok(page);
  assert.deepEqual(page.flows.map((flow) => flow.flow_number), [2, 5]);
  assert.equal(page.page_disposition, 'complete');

  const morePages = parseReceiverFlowPage(buildFixedRx48Page([{ flowNumber: 1 }], { resultCode: ARC_RESULT_CODES.MorePages }));
  assert.ok(morePages);
  assert.equal(morePages.page_disposition, 'more_pages');
  assert.equal(morePages.result_code, ARC_RESULT_CODES.MorePages);

  const empty = parseReceiverFlowPage(buildFixedRx48Page([]));
  assert.ok(empty);
  assert.deepEqual(empty.flows, []);
  assert.equal(empty.reported_flow_count, 0);

  assert.equal(parseReceiverFlowPage(buildFixedRx48Page([{ flowNumber: 5 }, { flowNumber: 5 }])), null);
  assert.equal(parseReceiverFlowPage(buildFixedRx48Page([{ flowNumber: 0 }])), null);
  assert.equal(parseReceiverFlowPage(buildFixedRx48Page([{ flowNumber: 1 }]).subarray(0, 40)), null);

  // Default ARC profile is not a receiver flow family; 0x27FF must be normalized first.
  assert.equal(parseReceiverFlowPage(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_DEFAULT, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success, [0, 0])), null);
  assert.equal(parseReceiverFlowPage(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)), null);
  assert.equal(parseReceiverFlowPage(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_TX_FLOWS, ARC_RESULT_CODES.Success, [0, 0])), null);
  assert.equal(parseReceiverFlowPage(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Error, [0, 0])), null);

  // Record pointer aimed inside the response header.
  const headerPointer = new Packet(40)
    .header(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)
    .u8(10, 1)
    .u8(11, 1)
    .u16(12, 10);
  assert.equal(parseReceiverFlowPage(headerPointer.bytes), null);

  // Duplicate record pointers and a count larger than the directory allows.
  const duplicatePointer = new Packet(64)
    .header(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)
    .u8(10, 2)
    .u8(11, 2)
    .u16(12, 24)
    .u16(14, 24);
  assert.equal(parseReceiverFlowPage(duplicatePointer.bytes), null);

  const directoryOverflow = new Packet(20)
    .header(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)
    .u8(10, 8)
    .u8(11, 0);
  assert.equal(parseReceiverFlowPage(directoryOverflow.bytes), null);
});

test('heartbeat datagrams expose framed records and the device EUI-64 identity', () => {
  const emptyHeader = new Packet(32).u16(0, HEARTBEAT_PROTOCOL).u16(2, 32);
  assert.deepEqual(parseHeartbeatRecords(emptyHeader.bytes), []);

  const framed = new Packet(44)
    .u16(0, HEARTBEAT_PROTOCOL)
    .u16(2, 44)
    .u16(0x20, 8)
    .u16(0x22, 1)
    .raw(0x24, [1, 2, 3, 4])
    .u16(0x28, 4)
    .u16(0x2a, 2);
  const records = parseHeartbeatRecords(framed.bytes);
  assert.ok(records);
  assert.equal(records.length, 2);
  assert.equal(records[0].recordType, 1);
  assert.deepEqual(records[0].bytes, framed.bytes.subarray(0x20, 0x28));
  assert.equal(records[1].recordType, 2);
  assert.deepEqual(records[1].bytes, framed.bytes.subarray(0x28, 0x2c));

  assert.equal(parseHeartbeatRecords(new Uint8Array(16)), null);
  assert.equal(parseHeartbeatRecords(new Packet(32).u16(0, 0xffff).u16(2, 32).bytes), null);
  assert.equal(parseHeartbeatRecords(new Packet(32).u16(0, HEARTBEAT_PROTOCOL).u16(2, 36).bytes), null);
  assert.equal(parseHeartbeatRecords(new Packet(37).u16(0, HEARTBEAT_PROTOCOL).u16(2, 37).u16(0x20, 5).bytes), null);
  assert.equal(parseHeartbeatRecords(new Packet(34).u16(0, HEARTBEAT_PROTOCOL).u16(2, 34).u16(0x20, 2).bytes), null);
  assert.equal(parseHeartbeatRecords(new Packet(40).u16(0, HEARTBEAT_PROTOCOL).u16(2, 40).u16(0x20, 12).bytes), null);
  assert.equal(parseHeartbeatRecords(new Packet(34).u16(0, HEARTBEAT_PROTOCOL).u16(2, 34).bytes), null);
  const single = new Packet(40).u16(0, HEARTBEAT_PROTOCOL).u16(2, 40).u16(0x20, 8).u16(0x22, 1);
  assert.deepEqual(parseHeartbeatRecords(single.bytes), [{ recordType: 1, bytes: single.bytes.subarray(0x20, 0x28) }]);

  const identity = new Packet(32)
    .u16(0, HEARTBEAT_PROTOCOL)
    .u16(2, 32)
    .raw(8, [0x00, 0x1d, 0xc1, 0x00, 0x00, 0x00, 0x00, 0x01]);
  assert.equal(parseHeartbeatDeviceExtendedUniqueIdentifier(identity.bytes), '001dc10000000001');
  assert.deepEqual(parseHeartbeatIdentity(identity.bytes), { device_extended_unique_identifier: '001dc10000000001' });

  const allZero = new Packet(32).u16(0, HEARTBEAT_PROTOCOL).u16(2, 32);
  assert.equal(parseHeartbeatDeviceExtendedUniqueIdentifier(allZero.bytes), null);
  assert.equal(parseHeartbeatIdentity(allZero.bytes), null);
  const allOnes = new Packet(32).u16(0, HEARTBEAT_PROTOCOL).u16(2, 32).raw(8, Array(8).fill(0xff));
  assert.equal(parseHeartbeatDeviceExtendedUniqueIdentifier(allOnes.bytes), null);
  const withBrokenRecord = new Packet(37)
    .u16(0, HEARTBEAT_PROTOCOL)
    .u16(2, 37)
    .raw(8, [0x00, 0x1d, 0xc1, 0x00, 0x00, 0x00, 0x00, 0x01])
    .u16(0x20, 5);
  assert.equal(parseHeartbeatDeviceExtendedUniqueIdentifier(withBrokenRecord.bytes), null);
  assert.equal(parseHeartbeatIdentity(framed.bytes), null);
  assert.equal(parseHeartbeatDeviceExtendedUniqueIdentifier(new Uint8Array(0)), null);
});

test('monitoring payload offsets respect total length, subheader and minimum size', () => {
  const record = new Packet(16).u16(0, 16).u16(4, 4).u16(6, 4);
  assert.equal(monitoringPayload(record.bytes, 4), 12);
  assert.equal(monitoringPayload(record.bytes, 5), null);
  assert.equal(monitoringPayload(new Packet(6).bytes, 0), null);
  assert.equal(monitoringPayload(new Packet(16).u16(0, 14).u16(4, 4).u16(6, 4).bytes, 4), null);
  assert.equal(monitoringPayload(new Packet(16).u16(0, 16).u16(4, 0).u16(6, 4).bytes, 4), null);
  assert.equal(monitoringPayload(new Packet(16).u16(0, 16).u16(4, 1).u16(6, 4).bytes, 4), null);
  assert.equal(monitoringPayload(new Packet(16).u16(0, 16).u16(4, 4).u16(6, 6).bytes, 4), null);
  assert.equal(monitoringPayload(new Packet(16).u16(0, 16).u16(4, 2).u16(6, 6).bytes, 6), 10);
});
test('flow inventory validates construction choices, page limits and initial commands', () => {
  assert.throws(() => FlowInventory.create('receiver', NET_AUDIO_PROTOCOLS.ARC_2801, 4), /unsupported flow inventory protocol/);
  assert.throws(() => FlowInventory.create('receiver', NET_AUDIO_PROTOCOLS.ARC_DEFAULT, 4), /unsupported flow inventory protocol/);
  assert.throws(() => FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.CMC, 4), /unsupported flow inventory protocol/);
  assert.throws(() => FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.CMC, 4), /unsupported flow inventory protocol/);
  assert.equal(FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_280C, 4).snapshot().protocol_id, NET_AUDIO_PROTOCOLS.ARC_280C);
  assert.throws(() => FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2729, 4), /unsupported flow inventory protocol/);
  assert.throws(() => FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2801, 4), /unsupported flow inventory protocol/);

  const transmitter = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2801, 4);
  assert.deepEqual(transmitter.snapshot(), {
    direction: 'transmitter',
    receiver_family: 'fixed',
    protocol_id: NET_AUDIO_PROTOCOLS.ARC_2801,
    maximum_pages: 4,
    pages: 0,
    starting_flow: 1,
    complete: false,
  });
  assert.equal(transmitter.isComplete, false);
  assert.deepEqual(transmitter.state(), {
    status: 'pending',
    next_command: { command: 'query_tx_flows', starting_flow: 1, flow_protocol_id: NET_AUDIO_PROTOCOLS.ARC_2801 },
  });

  const modernTransmitter = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_280F, 4);
  assert.equal(modernTransmitter.snapshot().receiver_family, 'segmented');
  assert.equal(modernTransmitter.state().status, 'pending');

  const normalized = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_DEFAULT, 4);
  assert.equal(normalized.snapshot().protocol_id, NET_AUDIO_PROTOCOLS.ARC_2729);
  assert.equal(normalized.snapshot().direction, 'receiver');
  assert.deepEqual(normalized.state(), {
    status: 'pending',
    next_command: { command: 'query_receiver_flows', starting_flow: 1, protocol_id: NET_AUDIO_PROTOCOLS.ARC_2729 },
  });

  const fixed280f = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_280F, 4);
  assert.equal(fixed280f.snapshot().receiver_family, 'fixed');
  assert.equal(fixed280f.snapshot().protocol_id, NET_AUDIO_PROTOCOLS.ARC_280F);

  const segmented = FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  assert.deepEqual(segmented.snapshot(), {
    direction: 'receiver',
    receiver_family: 'segmented',
    protocol_id: NET_AUDIO_PROTOCOLS.ARC_2809,
    maximum_pages: 4,
    pages: 0,
    starting_flow: 1,
    complete: false,
  });
  assert.deepEqual(segmented.state(), {
    status: 'pending',
    next_command: { command: 'query_modern_arc_receiver_flow_status', starting_flow: 1, protocol_id: NET_AUDIO_PROTOCOLS.ARC_2809 },
  });

  for (const limit of [0, 257, 1.5, -1]) {
    assert.throws(() => FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, limit), /flow inventory page limit must be between 1 and 256/);
    assert.throws(() => FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2729, limit), /flow inventory page limit must be between 1 and 256/);
  }
  assert.equal(FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 1).snapshot().maximum_pages, 1);
  assert.equal(FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 256).snapshot().maximum_pages, 256);
});

test('flow inventory paginates transmitter flow pages and completes on a single modern page', () => {
  const fixed = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  const firstPage = buildFixedTxPage([{ flowNumber: 1, channels: [1] }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2729,
    opcode: NET_AUDIO_OPCODES.QUERY_TX_FLOWS,
    resultCode: ARC_RESULT_CODES.MorePages,
    maxRecords: 4,
  });
  fixed.accept(firstPage);
  assert.equal(fixed.isComplete, false);
  assert.equal(fixed.snapshot().pages, 1);
  assert.equal(fixed.snapshot().starting_flow, 2);
  const pending = fixed.state();
  assert.ok(pending.status === 'pending');
  assert.deepEqual(pending.next_command, {
    command: 'query_tx_flows',
    starting_flow: 2,
    flow_protocol_id: NET_AUDIO_PROTOCOLS.ARC_2729,
    inventory_layout: 'fixed',
  });
  assert.equal(pending.partial_inventory, undefined);

  const secondPage = buildFixedTxPage([{ flowNumber: 2, channels: [1, 2] }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2729,
    opcode: NET_AUDIO_OPCODES.QUERY_TX_FLOWS,
    resultCode: ARC_RESULT_CODES.Success,
    maxRecords: 4,
  });
  fixed.accept(secondPage);
  assert.equal(fixed.isComplete, true);
  const completed = fixed.state();
  assert.ok(completed.status === 'complete');
  const parsedFirst = parseTxFlowPage(firstPage);
  const parsedSecond = parseTxFlowPage(secondPage);
  assert.ok(parsedFirst && parsedSecond);
  assert.deepEqual(completed.inventory, {
    maximum_flow_slots: 4,
    reported_flow_count: 2,
    flows: [...parsedFirst.flows, ...parsedSecond.flows],
  });
  assert.deepEqual(fixed.snapshot(), {
    direction: 'transmitter',
    receiver_family: 'fixed',
    protocol_id: NET_AUDIO_PROTOCOLS.ARC_2729,
    maximum_pages: 4,
    pages: 2,
    starting_flow: 2,
    complete: true,
  });
  assert.throws(() => fixed.accept(secondPage), /flow inventory is already complete/);

  const modern = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  const modernBytes = buildModernTxStatusPage().bytes;
  modern.accept(modernBytes);
  assert.equal(modern.isComplete, true);
  assert.equal(modern.snapshot().pages, 1);
  const modernState = modern.state();
  assert.ok(modernState.status === 'complete');
  assert.deepEqual(modernState.inventory, parseTransmitterFlowStatusPage(modernBytes));
  assert.throws(() => modern.accept(modernBytes), /flow inventory is already complete/);
});

test('flow inventory merges receiver pages for fixed and segmented families', () => {
  const fixed = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2801, 4);
  const page1Bytes = buildFixedRx48Page([{ flowNumber: 1 }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2801,
    resultCode: ARC_RESULT_CODES.MorePages,
    maxRecords: 4,
  });
  const page2Bytes = buildFixedRx48Page([{ flowNumber: 2 }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2801,
    resultCode: ARC_RESULT_CODES.Success,
    maxRecords: 4,
  });
  const page1 = parseReceiverFlowPage(page1Bytes);
  const page2 = parseReceiverFlowPage(page2Bytes);
  assert.ok(page1 && page2);

  fixed.accept(page1Bytes);
  assert.equal(fixed.isComplete, false);
  assert.equal(fixed.snapshot().pages, 1);
  assert.equal(fixed.snapshot().starting_flow, 2);
  const pending = fixed.state();
  assert.ok(pending.status === 'pending');
  assert.deepEqual(pending.next_command, {
    command: 'query_receiver_flows',
    starting_flow: 2,
    protocol_id: NET_AUDIO_PROTOCOLS.ARC_2801,
  });
  assert.deepEqual(pending.partial_inventory, {
    complete: false,
    flows: page1.flows,
    pages: [page1],
    raw_pages: [page1Bytes],
  });

  fixed.accept(page2Bytes);
  assert.equal(fixed.isComplete, true);
  const completed = fixed.state();
  assert.ok(completed.status === 'complete');
  assert.deepEqual(completed.inventory, {
    ...page2,
    reported_flow_count: 2,
    flows: [...page1.flows, ...page2.flows],
    pages: [page1, page2],
    raw_pages: [page1Bytes, page2Bytes],
    complete: true,
  });

  // A fixed receiver may downgrade from the highest legacy profile but never upgrade mid-pagination.
  const downgrading = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  downgrading.accept(buildFixedRx48Page([{ flowNumber: 1 }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2729,
    resultCode: ARC_RESULT_CODES.MorePages,
    maxRecords: 4,
  }));
  downgrading.accept(buildFixedRx48Page([{ flowNumber: 2 }], {
    protocolId: NET_AUDIO_PROTOCOLS.ARC_2729,
    resultCode: ARC_RESULT_CODES.Success,
    maxRecords: 4,
  }));
  assert.equal(downgrading.isComplete, true);

  const segmented = FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  const modernBytes = buildModernRxAudioPage().bytes;
  const modernPage = parseModernArcReceiverFlowStatusPage(modernBytes);
  assert.ok(modernPage);
  segmented.accept(modernBytes);
  assert.equal(segmented.isComplete, true);
  const segmentedState = segmented.state();
  assert.ok(segmentedState.status === 'complete');
  assert.deepEqual(segmentedState.inventory, {
    ...modernPage,
    reported_flow_count: modernPage.flows.length,
    flows: modernPage.flows,
    pages: [modernPage],
    raw_pages: [modernBytes],
    complete: true,
  });
});

test('flow inventory rejects page limit, envelope, protocol, layout, capacity and progress violations', () => {
  const txPage = (flowNumber: number, options: { protocolId?: number; opcode?: number; resultCode?: number; maxRecords?: number } = {}) =>
    buildFixedTxPage([{ flowNumber, channels: [1] }], {
      protocolId: NET_AUDIO_PROTOCOLS.ARC_2729,
      opcode: NET_AUDIO_OPCODES.QUERY_TX_FLOWS,
      resultCode: ARC_RESULT_CODES.MorePages,
      ...options,
    });

  const limited = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 1);
  limited.accept(txPage(1, { maxRecords: 4 }));
  assert.throws(() => limited.accept(txPage(2, { maxRecords: 4 })), /flow inventory exceeded its page limit/);

  const malformed = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => malformed.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success).subarray(0, 8)), /malformed flow page envelope/);
  assert.throws(() => malformed.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success, [], { length: 999 })), /malformed flow page envelope/);
  assert.equal(malformed.snapshot().pages, 0);

  const txProtocol = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => txProtocol.accept(txPage(1, { protocolId: NET_AUDIO_PROTOCOLS.ARC_DEFAULT })), /flow page protocol changed during pagination/);

  const rxProtocol = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  rxProtocol.accept(buildFixedRx48Page([{ flowNumber: 1 }], { protocolId: NET_AUDIO_PROTOCOLS.ARC_2729, resultCode: ARC_RESULT_CODES.MorePages, maxRecords: 4 }));
  assert.throws(() => rxProtocol.accept(buildFixedRx48Page([{ flowNumber: 2 }], { protocolId: NET_AUDIO_PROTOCOLS.ARC_2801, maxRecords: 4 })), /flow page protocol changed during pagination/);
  assert.equal(rxProtocol.snapshot().pages, 1);

  const rxUpgrade = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => rxUpgrade.accept(buildFixedRx48Page([{ flowNumber: 1 }], { protocolId: NET_AUDIO_PROTOCOLS.ARC_2801 })), /flow page protocol changed during pagination/);

  const segmentedProtocol = FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  const otherProtocol = buildModernRxAudioPage().bytes.slice();
  otherProtocol[0] = 0x0c;
  otherProtocol[1] = 0x0c;
  assert.throws(() => segmentedProtocol.accept(otherProtocol), /flow page protocol changed during pagination/);

  const layout = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  layout.accept(txPage(1, { maxRecords: 4 }));
  assert.throws(() => layout.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809, ARC_RESULT_CODES.MorePages)), /flow inventory layout changed during pagination/);

  const rejected = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => rejected.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Error)), /device rejected flow inventory request/);
  assert.throws(() => rejected.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.FrontendUnavailable)), /device rejected flow inventory request/);

  const txMalformed = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => txMalformed.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_TX_FLOWS, ARC_RESULT_CODES.Success)), /malformed transmitter flow page/);
  const txModernMalformed = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  assert.throws(() => txModernMalformed.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_TX_FLOWS_2809, ARC_RESULT_CODES.Success)), /malformed transmitter flow status page/);
  assert.throws(() => rejected.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2729, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOWS, ARC_RESULT_CODES.Success)), /malformed receiver flow page/);
  const segmentedMalformed = FlowInventory.newReceiver('segmented', NET_AUDIO_PROTOCOLS.ARC_2809, 4);
  assert.throws(() => segmentedMalformed.accept(arcDatagram(NET_AUDIO_PROTOCOLS.ARC_2809, NET_AUDIO_OPCODES.QUERY_RECEIVER_FLOW_STATUS_2809, ARC_RESULT_CODES.Success)), /malformed receiver flow status page/);

  const capacity = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  capacity.accept(txPage(1, { maxRecords: 2 }));
  assert.throws(() => capacity.accept(txPage(2, { maxRecords: 3, resultCode: ARC_RESULT_CODES.Success })), /flow page capacity changed during pagination/);

  const outOfRange = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => outOfRange.accept(txPage(5, { maxRecords: 4 })), /flow page has an invalid or repeated flow identifier/);

  const repeated = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  repeated.accept(buildFixedRx48Page([{ flowNumber: 1 }], { resultCode: ARC_RESULT_CODES.MorePages, maxRecords: 4 }));
  assert.throws(() => repeated.accept(buildFixedRx48Page([{ flowNumber: 1 }], { resultCode: ARC_RESULT_CODES.Success, maxRecords: 4 })), /flow page has an invalid or repeated flow identifier/);

  const emptyMorePages = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => emptyMorePages.accept(buildFixedTxPage([], { protocolId: NET_AUDIO_PROTOCOLS.ARC_2729, maxRecords: 2, resultCode: ARC_RESULT_CODES.MorePages })), /flow page made no progress/);

  const exhausted = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => exhausted.accept(txPage(4, { maxRecords: 4 })), /flow page made no progress/);

  const overflow = FlowInventory.newReceiver('fixed', NET_AUDIO_PROTOCOLS.ARC_2801, 4);
  assert.throws(() => overflow.accept(buildFixedRx48Page([{ flowNumber: 0xffff }], { protocolId: NET_AUDIO_PROTOCOLS.ARC_2801, resultCode: ARC_RESULT_CODES.MorePages })), /flow identifier overflow/);

  // A failed page never advances the inventory, so a valid page can still be accepted afterwards.
  assert.equal(capacity.snapshot().pages, 1);
  assert.equal(capacity.snapshot().complete, false);
  const recovery = FlowInventory.create('transmitter', NET_AUDIO_PROTOCOLS.ARC_2729, 4);
  assert.throws(() => recovery.accept(txPage(5, { maxRecords: 4 })), /flow page has an invalid or repeated flow identifier/);
  recovery.accept(txPage(1, { maxRecords: 4 }));
  recovery.accept(txPage(2, { maxRecords: 4, resultCode: ARC_RESULT_CODES.Success }));
  assert.equal(recovery.isComplete, true);
});