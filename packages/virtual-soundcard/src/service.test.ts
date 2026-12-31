import test from 'node:test';
import assert from 'node:assert/strict';
import dgram from 'node:dgram';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { ARC_OPCODES } from './internal/danteWireLite.ts';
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

test('validator: default bridge ON, automatic PTP clock, FlexASIO, Windows adapter names', () => {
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
  assert.equal(res.config.asio?.bridgeMode, 'flexasio_wasapi');
  assert.equal(res.config.asio?.driverName, 'FlexASIO');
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
  // Il clock di rete resta sempre automatico: il valore legacy non e' selezionabile.
  assert.equal(explicitOff.config.asio?.clockSource, 'ptp_aes67');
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
  const prevDataDir = process.env.VSOUNDCARD_DATA_DIR;
  const prevAutostart = process.env.VSOUNDCARD_AUTOSTART;
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vsoundcard-state-'));
  const base = 25000 + Math.floor(Math.random() * 20000);
  const arcPort = base;
  const conmonPort = base + 1;
  process.env.VSOUNDCARD_DATA_DIR = tmp;
  process.env.VSOUNDCARD_AUTOSTART = '0';
  try {
    const initial = await virtualSoundcardManager.initialize();
    assert.equal(initial.running, false);
    assert.equal(initial.clockState.mode, 'automatic_ptp_network');
    assert.equal(initial.clockState.preferredLeader, false);
    assert.equal(initial.clockState.syncToExternal, false);
    assert.equal(initial.asioDiagnostics.audioBridgeImplemented, false);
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
    assert.equal(started.arcBridgeActive, true);
    assert.equal(started.arcChannels?.deviceName, 'Unit-VSC');
    assert.equal(started.arcChannels?.txLabels.length, 4);
    assert.equal(started.arcChannels?.rxLabels.length, 2);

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

    // Final clock preferences before the restart: PL on, External on, domain 7, priority1 128
    const finalClock = await udpExchange(
      arcPort,
      Buffer.from([0x27, 0xff, 0x00, 14, 0x00, 0x0a, 0x12, 0x00, 0x00, 0x00, 0x03, 7, 128, 0])
    );
    assert.equal(finalClock.readUInt16BE(8), 0x0001);
    const stopped = await virtualSoundcardManager.stop();
    assert.equal(stopped.running, false);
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
    if (prevDataDir === undefined) delete process.env.VSOUNDCARD_DATA_DIR;
    else process.env.VSOUNDCARD_DATA_DIR = prevDataDir;
    if (prevAutostart === undefined) delete process.env.VSOUNDCARD_AUTOSTART;
    else process.env.VSOUNDCARD_AUTOSTART = prevAutostart;
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
