import test from 'node:test';
import assert from 'node:assert/strict';
import {
  ARC_RESULT_CODES,
  COMMON_ARC_PROTOCOL_IDS,
  DEVICE_SETTINGS_ARC_PROTOCOL_IDS,
  KNOWN_ARC_PROTOCOL_IDS,
  MODERN_ARC_PROTOCOL_IDS,
  NET_AUDIO_PROTOCOLS,
  arcProtocolCapabilities,
  arcProtocolFromFirmware,
  arcResultStatus,
  flowAuthoringCapabilities,
  inspectNativeArcResponse,
  inspectNativeConMonEnvelope,
  knownArcProtocol,
  pcmEncodingCapabilities,
  transmitFlowInventoryProtocols,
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
