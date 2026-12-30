import test from 'node:test';
import assert from 'node:assert/strict';
import {
  CONMON_HEADER,
  CONMON_TELEMETRY_OPCODE,
  decodeArcHeader,
  encodeConMonTelemetryReply,
  isAllowedDanteTargetIp,
  isAllowedMulticastIpv4,
  isStrictIpv4,
  isValidDanteLabel,
  resolveArcLayout,
  resolveConMonLayout,
} from './danteWireLite.ts';
import {
  canInspectProcModules,
  commandLookupTool,
  isSafeCommandName,
  isWindowsPlatform,
} from './platformLite.ts';

test('danteWireLite validates IPv4, target allowlist, multicast, and labels', () => {
  assert.equal(isStrictIpv4('192.168.1.10'), true);
  assert.equal(isStrictIpv4('256.0.0.1'), false);
  assert.equal(isAllowedDanteTargetIp('127.0.0.1'), true);
  assert.equal(isAllowedDanteTargetIp('192.168.10.20'), true);
  assert.equal(isAllowedDanteTargetIp('169.254.169.254'), false);
  assert.equal(isAllowedDanteTargetIp('8.8.8.8'), false);
  assert.equal(isAllowedMulticastIpv4('239.69.1.10'), true);
  assert.equal(isAllowedMulticastIpv4('224.0.0.251'), false);
  assert.equal(isValidDanteLabel('Linux-AES67-VSC'), true);
  assert.equal(isValidDanteLabel('bad@label'), false);
  assert.equal(isValidDanteLabel(''), false);
});

test('danteWireLite decodes ARC header and encodes ConMon telemetry reply', () => {
  const arc = new Uint8Array([0x27, 0xff, 0x00, 0x0a, 0x00, 0x05, 0x10, 0x02, 0x00, 0x00]);
  const hdr = decodeArcHeader(arc);
  assert.equal(hdr.valid, true);
  assert.equal(hdr.sequenceId, 5);
  assert.equal(hdr.opcode, 0x1002);
  assert.equal(hdr.statusCode, 0x0000);

  const cm = encodeConMonTelemetryReply(7, {
    temperatureC: 36.5,
    uptimeHours: 1.5,
    offsetUs: 0.25,
    jitterUs: 0.5,
    frequencyOffsetPpm: -0.1,
    primaryLinkUp: true,
    secondaryLinkUp: false,
    primarySpeedMbps: 1000,
    secondarySpeedMbps: 0,
    rxErrors: 0,
    txErrors: 0,
    crcErrors: 0,
    droppedPackets: 0,
    latencyHistogram: [80, 15, 5, 0, 0, 0],
    txLevelsDb: [-20, -24],
    rxLevelsDb: [-96, -96],
  });
  const view = new DataView(cm.buffer, cm.byteOffset, cm.byteLength);
  assert.equal(view.getUint16(0, false), CONMON_HEADER);
  assert.equal(view.getUint16(6, false), CONMON_TELEMETRY_OPCODE);
  assert.equal(cm[66], 2);
  assert.equal(cm[67], 2);
  assert.equal(view.getInt8(68), -20);
});

test('danteWireLite resolves ARC/ConMon layout profiles and nearest-lower fallback', () => {
  assert.equal(resolveArcLayout(0x2729)?.profile.id, 'arc-legacy-2729');
  assert.equal(resolveArcLayout(0x2729)?.fallback, false);
  assert.equal(resolveArcLayout(0x272a)?.profile.id, 'arc-legacy-2729');
  assert.equal(resolveArcLayout(0x272a)?.fallback, true);
  assert.equal(resolveArcLayout(0x27ff)?.profile.id, 'arc-27ff');
  assert.equal(resolveArcLayout(0x2800)?.profile.id, 'arc-27ff');
  assert.equal(resolveArcLayout(0x2800)?.fallback, true);
  assert.equal(resolveArcLayout(0x2801)?.profile.id, 'arc-2801');
  assert.equal(resolveArcLayout(0x2801)?.exact, true);
  assert.equal(resolveArcLayout(0x2808)?.profile.id, 'arc-2801');
  assert.equal(resolveArcLayout(0x2808)?.fallback, true);
  assert.equal(resolveArcLayout(0x2809)?.profile.id, 'arc-2809');
  assert.equal(resolveArcLayout(0x2809)?.exact, true);
  assert.equal(resolveArcLayout(0x280c)?.profile.id, 'arc-280c');
  assert.equal(resolveArcLayout(0x280c)?.exact, true);
  assert.equal(resolveArcLayout(0x280e)?.profile.id, 'arc-280c');
  assert.equal(resolveArcLayout(0x280e)?.fallback, true);
  assert.equal(resolveArcLayout(0x280f)?.profile.id, 'arc-280f');
  assert.equal(resolveArcLayout(0x280f)?.exact, true);
  assert.equal(resolveArcLayout(0x2810)?.profile.id, 'arc-280f');
  assert.equal(resolveArcLayout(0x2810)?.fallback, true);
  assert.equal(resolveArcLayout(0x28ff)?.profile.id, 'arc-280f');
  assert.equal(resolveArcLayout(0x28ff)?.fallback, true);
  assert.equal(resolveArcLayout(0x2700), undefined);
  assert.equal(resolveArcLayout(0x2728), undefined);
  assert.equal(resolveArcLayout(0x2900), undefined);
  assert.equal(resolveArcLayout(0x4e4f), undefined);

  const fallbackHdr = decodeArcHeader(new Uint8Array([0x28, 0x0e, 0x00, 0x0a, 0x00, 0x09, 0x10, 0x02, 0x00, 0x00]));
  assert.equal(fallbackHdr.valid, true);
  assert.equal(fallbackHdr.layoutId, 'arc-280c');
  assert.equal(fallbackHdr.layoutFallback, true);
  assert.equal(fallbackHdr.protocolVersion, 0x280e);

  assert.equal(resolveConMonLayout(CONMON_HEADER)?.profile.id, 'conmon-dcl-ffff');
  assert.equal(resolveConMonLayout(0x1234), undefined);
  for (const bad of [NaN, Infinity, -1, 0x27ff + 0.5, 0x1ffff]) {
    assert.equal(resolveArcLayout(bad), undefined);
    assert.equal(resolveConMonLayout(bad), undefined);
  }

  const nanCm = encodeConMonTelemetryReply(8, {
    temperatureC: 35,
    uptimeHours: 1,
    offsetUs: 0,
    jitterUs: 0,
    frequencyOffsetPpm: 0,
    primaryLinkUp: true,
    secondaryLinkUp: false,
    primarySpeedMbps: 1000,
    secondarySpeedMbps: 0,
    rxErrors: 0,
    txErrors: 0,
    crcErrors: 0,
    droppedPackets: 0,
    latencyHistogram: [100, 0, 0, 0, 0, 0],
    txLevelsDb: [Number.NaN],
    rxLevelsDb: [Number.NEGATIVE_INFINITY],
  });
  const nanView = new DataView(nanCm.buffer, nanCm.byteOffset, nanCm.byteLength);
  assert.equal(nanView.getInt8(68), -96);
  assert.equal(nanView.getInt8(69), -96);
});

test('platformLite detects platform tools safely', () => {
  assert.equal(isWindowsPlatform('win32'), true);
  assert.equal(isWindowsPlatform('linux'), false);
  assert.equal(commandLookupTool('win32'), 'where');
  assert.equal(commandLookupTool('linux'), 'which');
  assert.equal(canInspectProcModules('linux'), true);
  assert.equal(canInspectProcModules('win32'), false);
  assert.equal(isSafeCommandName('pw-cli'), true);
  assert.equal(isSafeCommandName('bad;cmd'), false);
});
