import test from 'node:test';
import assert from 'node:assert/strict';
import {
  calculateAsioLatency,
  createDefaultAsioConfig,
  createDefaultVirtualSoundcardConfig,
  decodeRtpAudioPacket,
  decodeSapAnnouncementPacket,
  encodeRtpAudioPacket,
  encodeSapAnnouncementPacket,
  estimatedAes67BitrateMbps,
  generateAes67DaemonJson,
  generateAes67PtpCommands,
  generateAes67SessionSdp,
  generateAsioBridgeProfileJson,
  generateFlexAsioTomlConfig,
  generatePipeWireAes67Config,
  generatePcmFrameSamples,
  generateWineAsioSetupScript,
  hashStringToMsgId,
  isAllowedAes67StreamIp,
  isValidAes67SessionName,
  isValidAsioDriverName,
  isValidRtpPort,
  decodeRtpPayloadToFloat32,
  measurePcmPayloadLevels,
  parseAes67Sdp,
  rtpPacketIpSizeBytes,
  rtpSequenceDelta,
  rtpTimestampDelta,
  sanitizeLinuxIface,
  updateRfc3550JitterUs,
} from './aes67Engine.ts';

test('RTP L24 encode/decode round-trip preserves header and measures -20 dBFS sine accurately', () => {
  const state = { phase: 0, b0: 0, b1: 0, b2: 0, seed: 12345 };
  const samples = generatePcmFrameSamples(48, 2, 48000, 'sine_1khz_minus20', state);
  const packet = encodeRtpAudioPacket({
    payloadType: 96,
    sequenceNumber: 65535,
    timestamp: 48000,
    ssrc: 0x12345678,
    encoding: 'L24',
    samples,
  });

  assert.equal(packet.length, 12 + 48 * 2 * 3);
  const decoded = decodeRtpAudioPacket(packet);
  assert.ok(decoded);
  assert.equal(decoded.header.version, 2);
  assert.equal(decoded.header.payloadType, 96);
  assert.equal(decoded.header.sequenceNumber, 65535);
  assert.equal(decoded.header.timestamp, 48000);
  assert.equal(decoded.header.ssrc, 0x12345678);

  const levels = measurePcmPayloadLevels(decoded.payload, 2, 'L24');
  assert.equal(levels.length, 2);
  assert.ok(levels[0].peakDbfs > -20.3 && levels[0].peakDbfs < -19.7, `Unexpected peak ${levels[0].peakDbfs}`);
  assert.ok(levels[0].rmsDbfs > -23.5 && levels[0].rmsDbfs < -22.5, `Unexpected rms ${levels[0].rmsDbfs}`);
});

test('RTP L16 silence encodes to exact -96 dBFS floor', () => {
  const state = { phase: 0, b0: 0, b1: 0, b2: 0, seed: 1 };
  const samples = generatePcmFrameSamples(48, 4, 48000, 'silence', state);
  const packet = encodeRtpAudioPacket({
    payloadType: 97,
    sequenceNumber: 42,
    timestamp: 960,
    ssrc: 0xdeadbeef,
    encoding: 'L16',
    samples,
  });

  assert.equal(packet.length, 12 + 48 * 4 * 2);
  const decoded = decodeRtpAudioPacket(packet);
  assert.ok(decoded);
  const levels = measurePcmPayloadLevels(decoded.payload, 4, 'L16');
  assert.equal(levels.length, 4);
  for (const m of levels) {
    assert.equal(m.peakDbfs, -96);
    assert.equal(m.rmsDbfs, -96);
  }
});

test('RTP decoder handles CSRC, extension, padding, and truncated optional headers', () => {
  const backing = new Uint8Array(32);
  const packet = backing.subarray(2, 30);
  const view = new DataView(packet.buffer, packet.byteOffset, packet.byteLength);
  packet[0] = 0xb1; // Version 2, padding, extension, one CSRC
  packet[1] = 0xe0; // Marker and payload type 96
  view.setUint16(2, 17, false);
  view.setUint32(4, 480, false);
  view.setUint32(8, 0x12345678, false);
  view.setUint32(12, 0xabcdef01, false);
  view.setUint16(16, 0xbede, false);
  view.setUint16(18, 1, false);
  packet.set([1, 2, 3, 4], 20);
  packet.set([0xaa, 0xbb, 0, 2], 24);

  const decoded = decodeRtpAudioPacket(packet);
  assert.ok(decoded);
  assert.equal(decoded.header.csrcCount, 1);
  assert.equal(decoded.header.extension, true);
  assert.equal(decoded.header.padding, true);
  assert.equal(decoded.header.marker, true);
  assert.equal(decoded.header.payloadType, 96);
  assert.equal(decoded.header.headerLength, 24);
  assert.deepEqual([...decoded.payload], [0xaa, 0xbb]);

  const zeroPadding = packet.slice();
  zeroPadding[zeroPadding.length - 1] = 0;
  assert.equal(decodeRtpAudioPacket(zeroPadding), null);

  const truncatedExtension = packet.slice(0, 20);
  assert.equal(decodeRtpAudioPacket(truncatedExtension), null);
});

test('RTP sequence wraparound delta and RFC-3550 jitter estimation work accurately', () => {
  assert.equal(rtpSequenceDelta(0, 65535), 1);
  assert.equal(rtpSequenceDelta(2, 65535), 3);
  assert.equal(rtpSequenceDelta(65535, 0), -1);

  const first = updateRfc3550JitterUs(0, null, 1000, 48000, 48000);
  assert.equal(first.jitterUs, 0);
  const second = updateRfc3550JitterUs(first.jitterSamples, first.transitSamples, 1001.5, 48048, 48000);
  assert.ok(second.jitterUs > 0);
  assert.ok(Math.abs(second.jitterUs - 31.3) < 0.2, `Expected ~31.3 us, got ${second.jitterUs}`);
});

test('AES67 SDP generate/parse round-trip and SAP announce/delete packets decode cleanly', () => {
  const sdp = generateAes67SessionSdp({
    sessionName: 'Linux-VSC-Main',
    originIp: '192.168.10.50',
    sessionId: '17000001',
    sessionVersion: '1',
    address: '239.69.1.10',
    ttl: 32,
    port: 5004,
    payloadType: 96,
    encoding: 'L24',
    sampleRate: 48000,
    channels: 8,
    packetTimeMs: 1,
    ptpDomain: 0,
    grandmasterId: '00-1D-C1-FF-FE-00-01-02',
    direction: 'sendonly',
  });

  const parsedSdp = parseAes67Sdp(sdp);
  assert.ok(parsedSdp);
  assert.equal(parsedSdp.sessionName, 'Linux-VSC-Main');
  assert.equal(parsedSdp.address, '239.69.1.10');
  assert.equal(parsedSdp.port, 5004);
  assert.equal(parsedSdp.encoding, 'L24');
  assert.equal(parsedSdp.sampleRate, 48000);
  assert.equal(parsedSdp.channels, 8);
  assert.equal(parsedSdp.packetTimeMs, 1);
  assert.equal(parsedSdp.ptpDomain, 0);
  assert.equal(parsedSdp.direction, 'sendonly');

  const sapTx = encodeSapAnnouncementPacket({
    originIp: '192.168.10.50',
    msgIdHash: hashStringToMsgId('tx-aes67-1'),
    sdp,
    isDelete: false,
  });
  const sapRx = decodeSapAnnouncementPacket(sapTx);
  assert.ok(sapRx);
  assert.equal(sapRx.isDelete, false);
  assert.equal(sapRx.originIp, '192.168.10.50');
  assert.equal(sapRx.mimeType, 'application/sdp');
  assert.equal(sapRx.sdp?.address, '239.69.1.10');

  const sapDel = encodeSapAnnouncementPacket({
    originIp: '192.168.10.50',
    msgIdHash: hashStringToMsgId('tx-aes67-1'),
    sdp,
    isDelete: true,
  });
  const sapDelRx = decodeSapAnnouncementPacket(sapDel);
  assert.ok(sapDelRx);
  assert.equal(sapDelRx.isDelete, true);
});

test('AES67 validators and Linux config generators sanitize inputs strictly', () => {
  assert.equal(isAllowedAes67StreamIp('239.69.1.10'), true);
  assert.equal(isAllowedAes67StreamIp('127.0.0.1'), true);
  assert.equal(isAllowedAes67StreamIp('192.168.1.25'), true);
  assert.equal(isAllowedAes67StreamIp('169.254.169.254'), false);
  assert.equal(isAllowedAes67StreamIp('8.8.8.8'), false);
  assert.equal(isAllowedAes67StreamIp('224.0.0.1'), false);

  assert.equal(isValidRtpPort(5004), true);
  assert.equal(isValidRtpPort(80), false);
  assert.equal(isValidRtpPort(70000), false);

  assert.equal(isValidAes67SessionName('VSC-Out-1-8'), true);
  assert.equal(isValidAes67SessionName('bad\nname;rm'), false);
  assert.equal(sanitizeLinuxIface('eth0; rm -rf /'), 'eth0');

  const cfg = createDefaultVirtualSoundcardConfig('192.168.10.50', 'enp3s0');
  const pw = generatePipeWireAes67Config(cfg);
  assert.match(pw, /libpipewire-module-rtp-sink/);
  assert.match(pw, /local\.ifname = "enp3s0"/);
  assert.match(pw, /destination\.ip = "239\.69\.1\.10"/);

  const daemonJson = JSON.parse(generateAes67DaemonJson(cfg));
  assert.equal(daemonJson.interface_name, 'enp3s0');
  assert.equal(daemonJson.sample_rate, 48000);
  assert.equal(daemonJson.sap_mcast_addr, '239.255.255.255');

  const ptp = generateAes67PtpCommands(cfg);
  assert.match(ptp, /ptp4l -i enp3s0/);
  assert.ok(estimatedAes67BitrateMbps(48000, 8, 'L24', 1) > 9);
});

test('ASIO config defaults, latency math, validators, and bridge config exporters work accurately', () => {
  assert.equal(isValidAsioDriverName('DanteVSC-ASIO'), true);
  assert.equal(isValidAsioDriverName('Bad;rm -rf'), false);
  assert.equal(isValidAsioDriverName(''), false);

  const latency = calculateAsioLatency(48000, 128, 1);
  assert.equal(latency.oneWayBufferMs, 2.67);
  assert.equal(latency.roundTripBufferMs, 5.33);
  assert.equal(latency.aes67NetworkMs, 1);
  assert.equal(latency.totalRoundTripMs, 6.33);

  const latency96 = calculateAsioLatency(96000, 64, 0.25);
  assert.equal(latency96.oneWayBufferMs, 0.67);
  assert.equal(latency96.totalRoundTripMs, 1.58);

  const cfg = createDefaultVirtualSoundcardConfig('192.168.10.50', 'enp3s0');
  cfg.asio = {
    ...createDefaultAsioConfig(8, 8),
    driverName: 'Studio-ASIO',
    bufferSizeSamples: 256,
    sampleFormat: 'ASIOSTFloat32LSB',
  };

  const wine = generateWineAsioSetupScript(cfg);
  assert.match(wine, /clock\.force-quantum 256/);
  assert.match(wine, /PIPEWIRE_LATENCY="256\/48000"/);
  assert.match(wine, /WINEASIO_NUMBER_INPUTS=8/);

  const flex = generateFlexAsioTomlConfig(cfg);
  assert.match(flex, /backend = "Windows WASAPI"/);
  assert.match(flex, /bufferSizeSamples = 256/);
  assert.match(flex, /wasapiExclusiveMode = true/);

  const profile = JSON.parse(generateAsioBridgeProfileJson(cfg));
  assert.equal(profile.asioDriver.name, 'Studio-ASIO');
  assert.equal(profile.asioDriver.sampleFormat, 'ASIOSTFloat32LSB');
  assert.equal(profile.asioDriver.latencyEstimateMs.oneWayBufferMs, 5.33);
  assert.equal(profile.aes67Transport.interfaceName, 'enp3s0');
});

test('MTU sizing, uint32 RTP timestamp wraparound, a=framecount SDP, PipeWire 16ch RX, and daemon rtp_mcast_base', () => {
  // IPv4 (20B) + UDP (8B) + RTP (12B) + PCM payload
  assert.equal(rtpPacketIpSizeBytes(48000, 8, 'L24', 1), 1192);
  assert.equal(rtpPacketIpSizeBytes(48000, 16, 'L24', 1), 2344);
  assert.equal(rtpPacketIpSizeBytes(96000, 8, 'L24', 1), 2344);
  assert.equal(rtpPacketIpSizeBytes(96000, 16, 'L24', 0.25), 1192);

  // Signed 32-bit wraparound delta across uint32 boundary
  assert.equal(rtpTimestampDelta(0, 0xffffffd0), 48);
  assert.equal(rtpTimestampDelta(0xffffffd0, 0), -48);

  const beforeWrap = updateRfc3550JitterUs(0, null, 1000, 0xffffffd0, 48000, null);
  const afterWrap = updateRfc3550JitterUs(
    beforeWrap.jitterSamples,
    beforeWrap.transitSamples,
    1001,
    0,
    48000,
    0xffffffd0
  );
  assert.equal(afterWrap.jitterUs, 0);

  // SDP without a=ptime but with a=framecount:12 at 48 kHz -> 0.25 ms packetTime
  const framecountOnlySdp = [
    'v=0',
    'o=- 123 1 IN IP4 192.168.10.20',
    's=Lawo-Node',
    'c=IN IP4 239.69.2.20/32',
    't=0 0',
    'm=audio 5004 RTP/AVP 96',
    'a=rtpmap:96 L24/48000/8',
    'a=framecount:12',
    'a=sendonly',
  ].join('\r\n');
  const parsedFramecount = parseAes67Sdp(framecountOnlySdp);
  assert.ok(parsedFramecount);
  assert.equal(parsedFramecount.packetTimeMs, 0.25);

  // Generated SDP emits explicit a=framecount matching sampleRate * packetTimeMs
  const genSdp = generateAes67SessionSdp({
    sessionName: 'VSC-96k',
    originIp: '192.168.10.50',
    sessionId: '1',
    sessionVersion: '1',
    address: '239.69.8.10',
    ttl: 32,
    port: 5004,
    payloadType: 96,
    encoding: 'L24',
    sampleRate: 96000,
    channels: 8,
    packetTimeMs: 0.25,
    ptpDomain: 0,
    grandmasterId: '00-1D-C1-FF-FE-00-01-02',
  });
  assert.match(genSdp, /a=framecount:24/);

  // PipeWire config preserves 16 RX channels and warns on MTU > 1500 B
  const cfg = createDefaultVirtualSoundcardConfig('192.168.10.50', 'enp3s0');
  cfg.sampleRate = 96000;
  cfg.rxChannels = 16;
  cfg.txStreams[0].sampleRate = 96000;
  cfg.txStreams[0].channels = 8;
  cfg.txStreams[0].packetTimeMs = 1;
  cfg.txStreams[0].address = '239.69.8.10';
  cfg.rxStreams = [];
  const pw = generatePipeWireAes67Config(cfg);
  assert.match(pw, /ATTENZIONE MTU/);
  assert.match(pw, /audio\.channels = 16/);

  // Daemon JSON derives rtp_mcast_base from first multicast TX stream
  const daemonJson = JSON.parse(generateAes67DaemonJson(cfg));
  assert.equal(daemonJson.rtp_mcast_base, '239.69.8.10');
});


test('native ASIO defaults: driver Dante Virtual Soundcard ASIO, bridge native_dante_vs, Tx source native_driver', () => {
  const asio = createDefaultAsioConfig(4, 6);
  assert.equal(asio.driverName, 'Dante Virtual Soundcard ASIO');
  assert.equal(asio.bridgeMode, 'native_dante_vs');
  assert.equal(asio.inputChannels, 4);
  assert.equal(asio.outputChannels, 6);

  const cfg = createDefaultVirtualSoundcardConfig('192.168.10.50', 'enp3s0');
  assert.equal(cfg.txStreams[0]?.signalSource, 'native_driver');
  assert.equal(cfg.asio?.bridgeMode, 'native_dante_vs');

  // native_driver non sintetizza nulla: il silenzio e' il default finche' la DAW non invia audio.
  const state = { phase: 0, b0: 0, b1: 0, b2: 0, seed: 1 };
  const samples = generatePcmFrameSamples(32, 2, 48000, 'native_driver', state);
  assert.equal(samples.length, 64);
  assert.ok(samples.every((v) => v === 0));
});

test('decodeRtpPayloadToFloat32 decodes L24 and L16 big-endian including negative values', () => {
  const source = new Float32Array([0.25, -0.5, -1, 0.999, 0, 0.125]);
  for (const encoding of ['L24', 'L16'] as const) {
    // encodeRtpAudioPacket scrive il payload in big-endian; estraiamo il payload puro dopo l'header RTP.
    const packet = encodeRtpAudioPacket({ payloadType: 96, sequenceNumber: 1, timestamp: 0, ssrc: 7, encoding, samples: source });
    const payload = packet.subarray(12);
    const decoded = decodeRtpPayloadToFloat32(payload, 2, encoding);
    assert.equal(decoded.length, source.length);
    const tolerance = encoding === 'L16' ? 2 / 32768 : 2 / 8388608;
    for (let i = 0; i < source.length; i++) {
      assert.ok(Math.abs(decoded[i] - source[i]) <= tolerance);
    }
  }
  // Canali mancanti nel payload: nessun crash, vettore vuoto.
  assert.equal(decodeRtpPayloadToFloat32(new Uint8Array(2), 2, 'L24').length, 0);
});
