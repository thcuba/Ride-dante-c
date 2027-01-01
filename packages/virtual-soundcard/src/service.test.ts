import test from 'node:test';
import assert from 'node:assert/strict';
import dgram from 'node:dgram';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { ARC_OPCODES } from './internal/danteWireLite.ts';
import {
  createDefaultVirtualSoundcardConfig,
  decodeRtpAudioPacket,
  decodeRtpPayloadToFloat32,
  encodeRtpAudioPacket,
} from './aes67Engine.ts';
import {
  resolveSoundcardDataDir,
  validateVirtualSoundcardConfig,
  virtualSoundcardManager,
} from './service.ts';

function arcRequest(seq: number, opcode: number, payload: Buffer = Buffer.alloc(0), version = 0x2809): Buffer {
  const buf = Buffer.alloc(10 + payload.length);
  buf.writeUInt16BE(version, 0);
  buf.writeUInt16BE(buf.length, 2);
  buf.writeUInt16BE(seq, 4);
  buf.writeUInt16BE(opcode, 6);
  buf.writeUInt16BE(0, 8);
  payload.copy(buf, 10);
  return buf;
}

function udpExchange(port: number, request: Buffer, timeoutMs = 800): Promise<Buffer> {
  return new Promise((resolve, reject) => {
    const sock = dgram.createSocket('udp4');
    const timer = setTimeout(() => {
      sock.close();
      reject(new Error(`timeout waiting for ARC reply on ${port}`));
    }, timeoutMs);
    sock.on('message', (msg) => {
      clearTimeout(timer);
      sock.close();
      resolve(msg);
    });
    sock.send(request, port, '127.0.0.1');
  });
}

test('validator: default bridge ON, automatic PTP clock, native ASIO driver, Windows adapter names', () => {
  const res = validateVirtualSoundcardConfig({
    deviceName: 'Studio-VSC',
    bindIp: '127.0.0.1',
    sampleRate: 48000,
    encoding: 'L24',
    packetTimeMs: 1,
    interfaceName: 'Connessione alla rete locale (LAN)',
  });
  assert.equal(res.ok, true);
  if (!res.ok) return;
  assert.equal(res.config.danteArcBridge, true);
  assert.equal(res.config.interfaceName, 'Connessione alla rete locale (LAN)');
  assert.equal(res.config.asio?.bridgeMode, 'native_dante_vs');
  assert.equal(res.config.asio?.driverName, 'Dante Virtual Soundcard ASIO');
  assert.equal(createDefaultVirtualSoundcardConfig().txStreams[0]?.signalSource, 'native_driver');
  assert.equal(res.config.asio?.clockSource, 'ptp_aes67');
  assert.equal(res.config.asio?.preferredLeader, false);
  assert.equal(res.config.asio?.syncToExternal, false);
  assert.equal(res.config.asio?.bufferSizeSamples, 128);
  assert.equal(res.config.asio.enabled, true);

  const explicitOff = validateVirtualSoundcardConfig({
    deviceName: 'Studio-VSC',
    bindIp: '127.0.0.1',
    sampleRate: 48000,
    encoding: 'L24',
    packetTimeMs: 1,
    danteArcBridge: false,
    interfaceName: 'eth0; rm -rf /',
    asio: {
      driverName: 'FlexASIO',
      bridgeMode: 'flexasio_wasapi',
      preferredLeader: true,
      syncToExternal: true,
      clockSource: 'internal_asio',
    },
  });
  assert.equal(explicitOff.ok, true);
  if (!explicitOff.ok) return;
  assert.equal(explicitOff.config.danteArcBridge, false);
  assert.equal(explicitOff.config.interfaceName, 'lo');
  assert.equal(explicitOff.config.asio?.preferredLeader, true);
  assert.equal(explicitOff.config.asio?.syncToExternal, true);
  assert.equal(explicitOff.config.asio?.bridgeMode, 'flexasio_wasapi');
  assert.equal(explicitOff.config.asio?.driverName, 'FlexASIO');
  // Il clock di rete resta sempre automatico: il valore legacy non e' selezionabile.
  assert.equal(explicitOff.config.asio?.clockSource, 'ptp_aes67');

  const nativeTx = validateVirtualSoundcardConfig({
    deviceName: 'Studio-VSC',
    bindIp: '127.0.0.1',
    sampleRate: 48000,
    encoding: 'L24',
    packetTimeMs: 1,
    txStreams: [
      { id: 'tx-1', name: 'DAW', address: '239.69.1.10', port: 5004, channels: 8, signalSource: 'native_driver' },
    ],
  });
  assert.equal(nativeTx.ok, true);
  if (nativeTx.ok) {
    assert.equal(nativeTx.config.txStreams[0]?.signalSource, 'native_driver');
  }
  const badTx = validateVirtualSoundcardConfig({
    deviceName: 'Studio-VSC',
    bindIp: '127.0.0.1',
    sampleRate: 48000,
    encoding: 'L24',
    packetTimeMs: 1,
    txStreams: [{ id: 'tx-1', name: 'DAW', address: '239.69.1.10', port: 5004, channels: 8, signalSource: 'bogus' }],
  });
  assert.equal(badTx.ok, false);
});

test('resolveSoundcardDataDir honors VSOUNDCARD_DATA_DIR and falls back to a per-user folder', () => {
  const prev = process.env.VSOUNDCARD_DATA_DIR;
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vsoundcard-dir-'));
  try {
    process.env.VSOUNDCARD_DATA_DIR = tmp;
    assert.equal(resolveSoundcardDataDir(), tmp);
    delete process.env.VSOUNDCARD_DATA_DIR;
    const fallback = resolveSoundcardDataDir();
    assert.ok(path.isAbsolute(fallback));
    if (process.platform === 'win32') {
      assert.match(fallback, /AES67VirtualSoundcard/i);
    } else {
      assert.match(fallback, /aes67-virtual-soundcard/i);
    }
  } finally {
    if (prev === undefined) delete process.env.VSOUNDCARD_DATA_DIR;
    else process.env.VSOUNDCARD_DATA_DIR = prev;
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('manager: ARC SET_CLOCK_CONFIG, protocol echo, NACK unknown opcode, persistence across restart', async () => {
  const envKeys = [
    'VSOUNDCARD_DATA_DIR',
    'VSOUNDCARD_AUTOSTART',
    'DANTE_ASIO_CONFIG',
    'VSOUNDCARD_ASIO_RENDER_PORT',
    'VSOUNDCARD_ASIO_CAPTURE_PORT',
    'VSOUNDCARD_MDNS_PORT',
  ] as const;
  const prevEnv = new Map<string, string | undefined>();
  for (const k of envKeys) prevEnv.set(k, process.env[k]);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vsoundcard-state-'));
  const base = 25000 + Math.floor(Math.random() * 20000);
  const arcPort = base;
  const conmonPort = base + 1;
  // Use ephemeral bridge ports and config file so the test does not collide with an installed/running Virtual Soundcard.
  const bridgeFile = path.join(tmp, 'asio-bridge.json');
  process.env.VSOUNDCARD_DATA_DIR = tmp;
  process.env.VSOUNDCARD_AUTOSTART = '0';
  process.env.DANTE_ASIO_CONFIG = bridgeFile;
  process.env.VSOUNDCARD_MDNS_PORT = '0';
  process.env.VSOUNDCARD_ASIO_RENDER_PORT = String(base + 2);
  process.env.VSOUNDCARD_ASIO_CAPTURE_PORT = String(base + 3);
  try {
    const initial = await virtualSoundcardManager.initialize();
    assert.equal(initial.running, false);
    assert.equal(initial.clockState.mode, 'automatic_ptp_network');
    assert.equal(initial.clockState.preferredLeader, false);
    assert.equal(initial.clockState.syncToExternal, false);
    assert.equal(initial.asioDiagnostics.audioBridgeImplemented, true);
    assert.equal(initial.asioDiagnostics.bridgeMode, 'native_dante_vs');
    assert.equal(initial.asioDiagnostics.driverName, 'Dante Virtual Soundcard ASIO');
    assert.equal(initial.asioDiagnostics.bridgeActive, false);
    assert.equal(initial.persistedStatePath, path.join(tmp, 'state.json'));

    const validated = validateVirtualSoundcardConfig({
      deviceName: 'Unit-VSC',
      bindIp: '127.0.0.1',
      sampleRate: 48000,
      encoding: 'L24',
      packetTimeMs: 1,
      txChannels: 4,
      rxChannels: 2,
      danteArcBridge: true,
      danteArcPort: arcPort,
      danteConmonPort: conmonPort,
    });
    assert.equal(validated.ok, true);
    if (!validated.ok) return;
    const started = await virtualSoundcardManager.start(validated.config);
    assert.equal(started.running, true);
    assert.equal(started.asioDiagnostics.bridgeActive, true);
    const bridgeFile = path.join(tmp, 'asio-bridge.json');
    assert.equal(started.asioDiagnostics.bridgeConfigPath, bridgeFile);
    const bridgeCfg = JSON.parse(fs.readFileSync(bridgeFile, 'utf8'));
    assert.equal(bridgeCfg.backend, 'aes67');
    assert.equal(bridgeCfg.tx_host, '127.0.0.1');
    assert.equal(bridgeCfg.input_channels, 2);
    assert.equal(bridgeCfg.output_channels, 4);
    assert.equal(bridgeCfg.payload, 'l24');
    assert.equal(started.arcBridgeActive, true);
    assert.equal(started.arcChannels?.deviceName, 'Unit-VSC');
    assert.equal(started.arcChannels?.txLabels.length, 4);
    assert.equal(started.arcChannels?.rxLabels.length, 2);
    assert.equal(started.mdnsListening, true);
    assert.equal(started.mdnsInstanceName, 'Unit-VSC._netaudio-arc._udp.local');

    // ARC GET_DEVICE_NAME must echo the request protocol version
    const nameReply = await udpExchange(arcPort, arcRequest(0x1234, ARC_OPCODES.GET_DEVICE_NAME));
    assert.equal(nameReply.readUInt16BE(0), 0x2809);
    assert.equal(nameReply.readUInt16BE(4), 0x1234);
    assert.equal(nameReply.readUInt16BE(6), ARC_OPCODES.GET_DEVICE_NAME);
    assert.equal(nameReply.readUInt16BE(8), 0x0001);
    assert.equal(nameReply.toString('utf8', 10).replace(/\0+$/, ''), 'Unit-VSC');

    // SET_CLOCK_CONFIG wire layout identico a encodeArcSetClockConfig del controller
    // (danteWire.ts): header 8 byte + payload [0x00, 0x00, flags, domain, priority1, 0x00].
    // flags@10 bit0 Preferred Leader, bit1 Sync to External; domain@11; priority1@12.
    const controllerClockFrame = Buffer.from([0x27, 0xff, 0x00, 14, 0x00, 0x07, 0x12, 0x00, 0x00, 0x00, 0x03, 5, 100, 0]);
    const clockReply = await udpExchange(arcPort, controllerClockFrame);
    assert.equal(clockReply.readUInt16BE(0), 0x27ff, 'reply must echo the controller protocol version');
    assert.equal(clockReply.readUInt16BE(4), 7);
    assert.equal(clockReply.readUInt16BE(6), ARC_OPCODES.SET_CLOCK_CONFIG);
    assert.equal(clockReply.readUInt16BE(8), 0x0001);

    const afterClock = await virtualSoundcardManager.getStatus();
    assert.equal(afterClock.clockState.mode, 'automatic_ptp_network');
    assert.equal(afterClock.clockState.preferredLeader, true);
    assert.equal(afterClock.clockState.syncToExternal, true);
    assert.equal(afterClock.clockState.ptpDomain, 5);
    assert.equal(afterClock.clockState.priority1, 100);
    assert.equal(afterClock.config.ptpDomain, 5);
    assert.equal(afterClock.config.asio?.preferredLeader, true);
    assert.equal(afterClock.config.asio?.syncToExternal, true);
    assert.equal(afterClock.config.asio?.clockSource, 'ptp_aes67');

    // Domain > 127 must be rejected with NACK 0x0002
    const badDomain = Buffer.from([0x03, 0xC8, 100, 0]);
    const badDomainReply = await udpExchange(arcPort, arcRequest(8, ARC_OPCODES.SET_CLOCK_CONFIG, badDomain));
    assert.equal(badDomainReply.readUInt16BE(8), 0x0002);
    // Short frame (< 13 byte: manca priority1) must be rejected with NACK 0x0002
    const shortReply = await udpExchange(arcPort, arcRequest(9, ARC_OPCODES.SET_CLOCK_CONFIG, Buffer.from([0x03])));
    assert.equal(shortReply.readUInt16BE(8), 0x0002);
    // without an explicit asio block, restarting must keep the clock preferences instead of resetting them
    const preservedRaw = virtualSoundcardManager.withPreservedClockPreferences({
      deviceName: 'Unit-VSC',
      bindIp: '127.0.0.1',
      sampleRate: 48000,
      encoding: 'L24',
      packetTimeMs: 1,
      txChannels: 4,
      rxChannels: 2,
      danteArcBridge: true,
      danteArcPort: arcPort,
      danteConmonPort: conmonPort,
    }) as Record<string, unknown>;
    const preserved = validateVirtualSoundcardConfig(preservedRaw);
    assert.equal(preserved.ok, true);
    if (!preserved.ok) return;
    assert.equal(preserved.config.asio?.preferredLeader, true);
    assert.equal(preserved.config.asio?.syncToExternal, true);
    assert.equal(preserved.config.asio?.clockSource, 'ptp_aes67');
    const explicitAsioRaw = virtualSoundcardManager.withPreservedClockPreferences({
      deviceName: 'Unit-VSC',
      asio: { driverName: 'FlexASIO', preferredLeader: false, syncToExternal: false },
    }) as Record<string, unknown>;
    assert.equal((explicitAsioRaw.asio as Record<string, unknown>).preferredLeader, false);
    // the persisted file keeps clockPriority1 for the crash-restart
    const persistedMid = JSON.parse(fs.readFileSync(path.join(tmp, 'state.json'), 'utf8'));
    assert.equal(persistedMid.clockPriority1, 100);

    // Unknown opcode must be answered with NACK 0x0002 (not silence)
    const unknownReply = await udpExchange(arcPort, arcRequest(10, 0x7f01));
    assert.equal(unknownReply.readUInt16BE(6), 0x7f01);
    assert.equal(unknownReply.readUInt16BE(8), 0x0002);

    // Rename a Tx channel so persistence covers ARC labels too
    const renamePayload = Buffer.alloc(2 + 5);
    renamePayload.writeUInt16BE(1, 0);
    renamePayload.write('Main\0', 2, 'utf8');
    const renameReply = await udpExchange(
      arcPort,
      arcRequest(11, ARC_OPCODES.SET_TX_CHANNEL_NAME, renamePayload)
    );
    assert.equal(renameReply.readUInt16BE(8), 0x0001);

    // ARC SET_DEVICE_NAME must also update the instance advertised over mDNS
    const renameDevice = await udpExchange(
      arcPort,
      arcRequest(12, ARC_OPCODES.SET_DEVICE_NAME, Buffer.from('Studio-VSC\0', 'utf8'))
    );
    assert.equal(renameDevice.readUInt16BE(8), 0x0001);
    const afterRename = await virtualSoundcardManager.getStatus();
    assert.equal(afterRename.mdnsListening, true);
    assert.equal(afterRename.mdnsInstanceName, 'Studio-VSC._netaudio-arc._udp.local');
    assert.equal(afterRename.arcChannels?.deviceName, 'Studio-VSC');
    const restoreName = await udpExchange(
      arcPort,
      arcRequest(13, ARC_OPCODES.SET_DEVICE_NAME, Buffer.from(`${'Unit-VSC'}\0`, 'utf8'))
    );
    assert.equal(restoreName.readUInt16BE(8), 0x0001);

    // Final clock preferences before the restart: PL on, External on, domain 7, priority1 128
    const finalClock = await udpExchange(
      arcPort,
      Buffer.from([0x27, 0xff, 0x00, 14, 0x00, 0x0a, 0x12, 0x00, 0x00, 0x00, 0x03, 7, 128, 0])
    );
    assert.equal(finalClock.readUInt16BE(8), 0x0001);
    const stopped = await virtualSoundcardManager.stop();
    assert.equal(stopped.running, false);
    assert.equal(stopped.asioDiagnostics.bridgeActive, false);
    assert.equal(stopped.mdnsListening, false);
    assert.equal(stopped.mdnsInstanceName, null);
    assert.equal(fs.existsSync(bridgeFile), false, 'bridge config must be removed on stop');
    const persistedFile = path.join(tmp, 'state.json');
    assert.equal(fs.existsSync(persistedFile), true);
    const persisted = JSON.parse(fs.readFileSync(persistedFile, 'utf8'));
    assert.equal(persisted.wasRunning, false);
    assert.equal(persisted.config.danteArcBridge, true);

    // Simulate a process restart: with autostart enabled the card comes back automatically
    delete process.env.VSOUNDCARD_AUTOSTART;
    const restored = await virtualSoundcardManager.initialize();
    assert.equal(restored.running, false, 'wasRunning=false must be respected');
    assert.equal(restored.config.deviceName, 'Unit-VSC');
    assert.equal(restored.config.danteArcPort, arcPort);

    // Start again and ensure the saved flags/labels survive an automatic restart
    await virtualSoundcardManager.start(restored.config);
    const stopped2 = await virtualSoundcardManager.stop();
    assert.equal(stopped2.running, false);
    // Mark as running in the persisted file as a hard crash would leave it
    const crashState = JSON.parse(fs.readFileSync(persistedFile, 'utf8'));
    crashState.wasRunning = true;
    fs.writeFileSync(persistedFile, JSON.stringify(crashState), 'utf8');
    const auto = await virtualSoundcardManager.initialize();
    assert.equal(auto.running, true, 'auto-start must restore a card that was running');
    assert.equal(auto.arcBridgeActive, true);
    assert.equal(auto.mdnsListening, true);
    assert.equal(auto.config.asio?.preferredLeader, true);
    assert.equal(auto.config.asio?.syncToExternal, true);
    assert.equal(auto.clockState.ptpDomain, 7);
    assert.equal(auto.clockState.priority1, 128);
    assert.equal(auto.arcChannels?.txLabels[0], 'Main');
    await virtualSoundcardManager.stop();
  } finally {
    try {
      await virtualSoundcardManager.stop();
    } catch {
      // ignore
    }
    for (const k of envKeys) {
      const v = prevEnv.get(k);
      if (v === undefined) delete process.env[k];
      else process.env[k] = v;
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

function rtpPacket(
  samples: Float32Array,
  encoding: 'L24' | 'L16',
  seq: number,
  ts: number,
  ssrc = 0x12345678
): Uint8Array {
  return encodeRtpAudioPacket({
    payloadType: 96,
    sequenceNumber: seq,
    timestamp: ts,
    ssrc,
    encoding,
    samples,
  });
}

function waitForUdpPacket(sock: dgram.Socket, timeoutMs = 1500): Promise<Buffer> {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('timeout waiting for UDP packet')), timeoutMs);
    sock.once('message', (msg) => {
      clearTimeout(timer);
      resolve(msg);
    });
  });
}

test('native ASIO bridge: relay DAW render -> AES67 Tx and AES67 Rx -> DAW capture', async () => {
  const envKeys = [
    'VSOUNDCARD_DATA_DIR',
    'VSOUNDCARD_AUTOSTART',
    'DANTE_ASIO_CONFIG',
    'VSOUNDCARD_ASIO_RENDER_PORT',
    'VSOUNDCARD_ASIO_CAPTURE_PORT',
    'VSOUNDCARD_MDNS_PORT',
  ] as const;
  const prevEnv = new Map<string, string | undefined>();
  for (const k of envKeys) prevEnv.set(k, process.env[k]);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vsoundcard-bridge-'));
  const base = 30000 + Math.floor(Math.random() * 15000);
  const renderPort = base;
  const capturePort = base + 1;
  const txPort = base + 2;
  const rxPort = base + 3;
  const arcPort = base + 4;
  const conmonPort = base + 5;
  const bridgeFile = path.join(tmp, 'custom-asio-bridge.json');
  process.env.VSOUNDCARD_DATA_DIR = tmp;
  process.env.VSOUNDCARD_AUTOSTART = '0';
  process.env.DANTE_ASIO_CONFIG = bridgeFile;
  process.env.VSOUNDCARD_MDNS_PORT = '0';
  process.env.VSOUNDCARD_ASIO_RENDER_PORT = String(renderPort);
  process.env.VSOUNDCARD_ASIO_CAPTURE_PORT = String(capturePort);

  const txSink = dgram.createSocket('udp4');
  const captureSink = dgram.createSocket('udp4');
  const rxSender = dgram.createSocket('udp4');
  try {
    await Promise.all([
      new Promise<void>((resolve) => txSink.bind(txPort, '127.0.0.1', () => resolve())),
      new Promise<void>((resolve) => captureSink.bind(capturePort, '127.0.0.1', () => resolve())),
    ]);

    const validated = validateVirtualSoundcardConfig({
      deviceName: 'Bridge-VSC',
      bindIp: '127.0.0.1',
      sampleRate: 48000,
      encoding: 'L24',
      packetTimeMs: 1,
      txChannels: 2,
      rxChannels: 2,
      danteArcBridge: true,
      danteArcPort: arcPort,
      danteConmonPort: conmonPort,
      txStreams: [
        {
          id: 'tx-daw',
          name: 'DAW-Out',
          address: '127.0.0.1',
          port: txPort,
          channels: 2,
          encoding: 'L24',
          sampleRate: 48000,
          packetTimeMs: 1,
          payloadType: 96,
          signalSource: 'native_driver',
        },
      ],
      rxStreams: [
        {
          id: 'rx-net',
          name: 'Net-In',
          address: '127.0.0.1',
          port: rxPort,
          channels: 2,
          encoding: 'L24',
          payloadType: 96,
        },
      ],
      asio: {
        driverName: 'Dante Virtual Soundcard ASIO',
        bridgeMode: 'native_dante_vs',
        inputChannels: 4,
        outputChannels: 4,
        bufferSizeSamples: 256,
        sampleFormat: 'ASIOSTInt24LSB',
      },
    });
    assert.equal(validated.ok, true);
    if (!validated.ok) return;

    const started = await virtualSoundcardManager.start(validated.config);
    assert.equal(started.running, true);
    assert.equal(started.asioDiagnostics.bridgeActive, true);
    assert.equal(started.asioDiagnostics.bridgeConfigPath, bridgeFile);
    const bridgeCfg = JSON.parse(fs.readFileSync(bridgeFile, 'utf8'));
    assert.equal(bridgeCfg.tx_port, renderPort);
    assert.equal(bridgeCfg.rx_port, capturePort);
    assert.equal(bridgeCfg.output_channels, 4);
    assert.equal(bridgeCfg.input_channels, 4);
    assert.equal(bridgeCfg.format, 'int24');
    assert.equal(bridgeCfg.buffer_size, 256);
    assert.equal(bridgeCfg.sample_rate, 48000);

    // --- Direzione render: la DAW invia 4 canali L24 su renderPort; il flusso Tx li trasmette ---
    const renderFrames = 16;
    const renderBlock = new Float32Array(renderFrames * 4);
    for (let f = 0; f < renderFrames; f++) {
      renderBlock[f * 4] = 0.25;
      renderBlock[f * 4 + 1] = -0.5;
      renderBlock[f * 4 + 2] = 0.75;
      renderBlock[f * 4 + 3] = -0.125;
    }
    let txSamples: Float32Array | null = null;
    const txReady = new Promise<void>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('nessun segnale render transitato sul flusso Tx')), 2500);
      txSink.on('message', (msg) => {
        const decodedTx = decodeRtpAudioPacket(msg);
        if (!decodedTx || decodedTx.header.payloadType !== 96) return;
        const samples = decodeRtpPayloadToFloat32(decodedTx.payload, 2, 'L24');
        if (samples.some((v) => Math.abs(v) > 1e-3)) {
          clearTimeout(timer);
          txSamples = samples;
          resolve();
        }
      });
    });
    for (let i = 0; i < 8; i++) {
      const pkt = rtpPacket(renderBlock, 'L24', i, i * renderFrames);
      await new Promise<void>((resolve, reject) =>
        rxSender.send(pkt, renderPort, '127.0.0.1', (err) => (err ? reject(err) : resolve()))
      );
    }
    await txReady;
    assert.ok(txSamples);
    const txOut = txSamples as Float32Array;
    assert.ok(txOut.length >= 2 * 48, 'un pacchetto Tx da 1 ms a 48 kHz contiene 48 frame');
    assert.ok(Math.abs(txOut[0] - 0.25) < 1e-3, `canale 0 render atteso 0.25, ricevuto ${txOut[0]}`);
    assert.ok(Math.abs(txOut[1] - -0.5) < 1e-3, `canale 1 render atteso -0.5, ricevuto ${txOut[1]}`);

    // --- Direzione capture: un pacchetto RTP sul flusso Rx arriva alla DAW su capturePort ---
    const rxFrames = 12;
    const rxBlock = new Float32Array(rxFrames * 2);
    for (let f = 0; f < rxFrames; f++) {
      rxBlock[f * 2] = 0.5;
      rxBlock[f * 2 + 1] = -0.125;
    }
    const capturePromise = waitForUdpPacket(captureSink, 1500);
    const rxPkt = rtpPacket(rxBlock, 'L24', 1, 0, 0xabcdef01);
    await new Promise<void>((resolve, reject) =>
      rxSender.send(rxPkt, rxPort, '127.0.0.1', (err) => (err ? reject(err) : resolve()))
    );
    const captureMsg = await capturePromise;
    const captureDecoded = decodeRtpAudioPacket(captureMsg);
    assert.ok(captureDecoded);
    assert.equal(captureDecoded.header.payloadType, 96);
    assert.equal(captureDecoded.payload.length, rxFrames * 4 * 3);
    const captureSamples = decodeRtpPayloadToFloat32(captureDecoded.payload, 4, 'L24');
    assert.ok(Math.abs(captureSamples[0] - 0.5) < 1e-3);
    assert.ok(Math.abs(captureSamples[1] - -0.125) < 1e-3);
    assert.equal(captureSamples[2], 0);
    assert.equal(captureSamples[3], 0);
    const lastFrame = (rxFrames - 1) * 4;
    assert.ok(Math.abs(captureSamples[lastFrame] - 0.5) < 1e-3);
    assert.ok(Math.abs(captureSamples[lastFrame + 1] - -0.125) < 1e-3);

    const stopped = await virtualSoundcardManager.stop();
    assert.equal(stopped.running, false);
    assert.equal(stopped.asioDiagnostics.bridgeActive, false);
    assert.equal(fs.existsSync(bridgeFile), false);
  } finally {
    try {
      await virtualSoundcardManager.stop();
    } catch {
      // ignore
    }
    for (const s of [txSink, captureSink, rxSender]) {
      try {
        s.close();
      } catch {
        // ignore
      }
    }
    for (const k of envKeys) {
      const v = prevEnv.get(k);
      if (v === undefined) delete process.env[k];
      else process.env[k] = v;
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('migration: legacy default FlexASIO profile moves to the native ASIO driver, explicit profiles are preserved', async () => {
  const prevDataDir = process.env.VSOUNDCARD_DATA_DIR;
  const prevAutostart = process.env.VSOUNDCARD_AUTOSTART;
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vsoundcard-migrate-'));
  process.env.VSOUNDCARD_DATA_DIR = tmp;
  process.env.VSOUNDCARD_AUTOSTART = '0';
  const writeState = (asio: Record<string, unknown>, txSource: string) => {
    const config = createDefaultVirtualSoundcardConfig('127.0.0.1', 'lo');
    config.txStreams[0].signalSource = txSource as never;
    fs.writeFileSync(
      path.join(tmp, 'state.json'),
      JSON.stringify({
        schemaVersion: 1,
        config: { ...config, asio: { ...config.asio, ...asio } },
        wasRunning: false,
        arcDeviceName: config.deviceName,
        arcTxLabels: [],
        arcRxLabels: [],
        arcSubscriptions: [],
      }),
      'utf8'
    );
  };
  try {
    writeState({ driverName: 'FlexASIO', bridgeMode: 'flexasio_wasapi' }, 'silence');
    const migrated = await virtualSoundcardManager.initialize();
    assert.equal(migrated.config.asio?.driverName, 'Dante Virtual Soundcard ASIO');
    assert.equal(migrated.config.asio?.bridgeMode, 'native_dante_vs');
    assert.equal(migrated.config.txStreams[0]?.signalSource, 'native_driver');
    assert.equal(migrated.asioDiagnostics.audioBridgeImplemented, true);

    writeState({ driverName: 'Studio-ASIO', bridgeMode: 'flexasio_wasapi' }, 'sine_1khz_minus20');
    const preserved = await virtualSoundcardManager.initialize();
    assert.equal(preserved.config.asio?.driverName, 'Studio-ASIO');
    assert.equal(preserved.config.asio?.bridgeMode, 'flexasio_wasapi');
    assert.equal(preserved.config.txStreams[0]?.signalSource, 'sine_1khz_minus20');
    assert.equal(preserved.asioDiagnostics.audioBridgeImplemented, false);
  } finally {
    try {
      await virtualSoundcardManager.stop();
    } catch {
      // ignore
    }
    if (prevDataDir === undefined) delete process.env.VSOUNDCARD_DATA_DIR;
    else process.env.VSOUNDCARD_DATA_DIR = prevDataDir;
    if (prevAutostart === undefined) delete process.env.VSOUNDCARD_AUTOSTART;
    else process.env.VSOUNDCARD_AUTOSTART = prevAutostart;
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
