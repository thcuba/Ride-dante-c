/**
 * End-to-end integration test verifying real interoperability between the two
 * decoupled modules over loopback HTTP and real UDP sockets (AES67 RTP, ARC, ConMon).
 *
 * Requires Node.js >= 22.18.0 and built frontend bundles in `dist/` and
 * `packages/virtual-soundcard/dist/` (run `npm run build && npm run build:vsoundcard`).
 */

import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const ROOT_DIR = path.resolve(__dirname, '..');

const MAIN_PORT = Number(process.env.E2E_MAIN_PORT || 3020);
const VSC_PORT = Number(process.env.E2E_VSC_PORT || 3021);
const RTP_PORT = Number(process.env.E2E_RTP_PORT || 5008);
const ARC_PORT = Number(process.env.E2E_ARC_PORT || 4444);
const CONMON_PORT = Number(process.env.E2E_CONMON_PORT || 8704);
const DEVICE_NAME = 'E2E-VSC-01';

const MAIN_URL = `http://127.0.0.1:${MAIN_PORT}`;
const VSC_URL = `http://127.0.0.1:${VSC_PORT}`;

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function startProcess(label, entry, env) {
  const logs = [];
  const child = spawn(process.execPath, [entry], {
    cwd: ROOT_DIR,
    env: { ...process.env, ...env },
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  const pushLog = (chunk) => {
    const text = chunk.toString('utf8');
    logs.push(text);
    if (logs.length > 80) logs.shift();
  };
  child.stdout.on('data', pushLog);
  child.stderr.on('data', pushLog);
  return {
    label,
    child,
    getLogs: () => logs.join(''),
  };
}

async function stopProcess(proc) {
  if (!proc || proc.child.exitCode !== null || proc.child.killed) return;
  await new Promise((resolve) => {
    const timer = setTimeout(() => {
      try {
        proc.child.kill('SIGKILL');
      } catch {
        // ignore
      }
      resolve();
    }, 3000);
    proc.child.once('exit', () => {
      clearTimeout(timer);
      resolve();
    });
    try {
      proc.child.kill('SIGTERM');
    } catch {
      clearTimeout(timer);
      resolve();
    }
  });
}

async function crashProcess(proc) {
  if (!proc || proc.child.exitCode !== null || proc.child.killed) return;
  await new Promise((resolve) => {
    const timer = setTimeout(resolve, 3000);
    proc.child.once('exit', () => {
      clearTimeout(timer);
      resolve();
    });
    try {
      proc.child.kill('SIGKILL');
    } catch {
      clearTimeout(timer);
      resolve();
    }
  });
}

async function waitForJson(url, predicate, timeoutMs = 10_000) {
  const deadline = Date.now() + timeoutMs;
  let lastError = null;
  while (Date.now() < deadline) {
    try {
      const res = await fetch(url);
      if (res.ok) {
        const data = await res.json();
        if (predicate(data)) return data;
      }
    } catch (err) {
      lastError = err;
    }
    await sleep(200);
  }
  throw new Error(`Timed out waiting for ${url}${lastError ? `: ${lastError.message}` : ''}`);
}

async function postJson(url, body) {
  const res = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const text = await res.text();
  let json;
  try {
    json = JSON.parse(text);
  } catch {
    throw new Error(`Non-JSON response (${res.status}) from ${url}: ${text.slice(0, 200)}`);
  }
  if (!res.ok) {
    throw new Error(`HTTP ${res.status} from ${url}: ${JSON.stringify(json)}`);
  }
  return json;
}

async function run() {
  const [maj, min] = process.versions.node.split('.').map(Number);
  assert.ok(maj > 22 || (maj === 22 && min >= 18), `Node >= 22.18.0 required, got ${process.version}`);

  const tempDataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'dante-e2e-'));
  let mainProc = null;
  let vscProc = null;

  try {
    console.log('[E2E] Starting Dante Control Linux and standalone AES67 Virtual Soundcard...');
    const vscDataDir = path.join(tempDataDir, 'vsc');
    mainProc = startProcess('DanteControlLinux', 'server.ts', {
      NODE_ENV: 'production',
      PORT: String(MAIN_PORT),
      DANTE_DATA_DIR: tempDataDir,
      VSOUNDCARD_URL: VSC_URL,
    });
    vscProc = startProcess('VirtualSoundcard', 'packages/virtual-soundcard/src/standaloneServer.ts', {
      VSOUNDCARD_PORT: String(VSC_PORT),
      PORT: String(VSC_PORT),
      VSOUNDCARD_HOST: '127.0.0.1',
      VSOUNDCARD_DATA_DIR: vscDataDir,
      VSOUNDCARD_AUTOSTART: '0',
    });

    const mainHealth = await waitForJson(`${MAIN_URL}/api/health`, (d) => d.ok === true);
    assert.equal(mainHealth.ok, true);

    const vscHealth = await waitForJson(
      `${VSC_URL}/api/health`,
      (d) => d.ok === true && d.module === 'aes67-virtual-soundcard'
    );
    assert.equal(vscHealth.module, 'aes67-virtual-soundcard');
    assert.equal(vscHealth.uiAvailable, true, 'Standalone Virtual Soundcard dist/ UI must be built');

    // Confirm strict decoupling: main server does not expose /api/vsoundcard/*
    const decoupledRes = await fetch(`${MAIN_URL}/api/vsoundcard/status`);
    assert.equal(
      decoupledRes.status,
      404,
      `Expected main server to return 404 for /api/vsoundcard/status, got ${decoupledRes.status}`
    );
    const decoupledBody = await decoupledRes.json();
    assert.ok(decoupledBody.error, '404 response must return JSON error');

    // Local soundcard HTTP probe: before start the installed card is found but reported as stopped
    const beforeStart = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(beforeStart.ok, true, beforeStart.note);
    assert.equal(beforeStart.status, 'found');
    assert.equal(beforeStart.running, false);
    assert.equal(beforeStart.arcBridgeActive, false);
    assert.equal(beforeStart.device.id, 'local-vsoundcard');
    assert.equal(beforeStart.device.discoveredVia, 'local-http');
    assert.equal(beforeStart.device.lastSyncStatus, 'nack');

    // Confirm both built web UIs serve HTML
    const mainHtml = await (await fetch(`${MAIN_URL}/`)).text();
    assert.match(mainHtml, /Dante Control Linux/);
    const vscHtml = await (await fetch(`${VSC_URL}/`)).text();
    assert.match(vscHtml, /AES67 Virtual Soundcard/);
    console.log('[E2E] Health, UI, and decoupling checks passed.');

    // Start real AES67 RTP loopback + Dante ARC/ConMon bridge
    await postJson(`${VSC_URL}/api/vsoundcard/start`, {
      deviceName: DEVICE_NAME,
      bindIp: '127.0.0.1',
      sampleRate: 48000,
      encoding: 'L24',
      packetTimeMs: 1,
      ptpDomain: 0,
      txChannels: 4,
      rxChannels: 4,
      sapAnnounceIntervalSec: 5,
      danteArcBridge: true,
      danteArcPort: ARC_PORT,
      danteConmonPort: CONMON_PORT,
      interfaceName: 'Connessione alla rete locale (LAN)',
      txStreams: [
        {
          id: 'e2e-tx-1',
          name: 'E2E-Sine-4ch',
          address: '127.0.0.1',
          port: RTP_PORT,
          channels: 4,
          encoding: 'L24',
          sampleRate: 48000,
          packetTimeMs: 1,
          payloadType: 96,
          ptpDomain: 0,
          signalSource: 'sine_1khz_minus20',
          enabled: true,
        },
      ],
      rxStreams: [
        {
          id: 'e2e-rx-1',
          name: 'E2E-Loopback-4ch',
          address: '127.0.0.1',
          port: RTP_PORT,
          channels: 4,
          encoding: 'L24',
          sampleRate: 48000,
          payloadType: 96,
          enabled: true,
        },
      ],
    });

    await sleep(1250);

    const status = await (await fetch(`${VSC_URL}/api/vsoundcard/status`)).json();
    assert.equal(status.running, true);
    assert.equal(status.arcBridgeActive, true);
    assert.equal(status.conmonBridgeActive, true);
    assert.equal(status.txStats.length, 1);
    assert.equal(status.rxStats.length, 1);

    const tx = status.txStats[0];
    const rx = status.rxStats[0];
    assert.ok(tx.packets >= 300, `Expected >= 300 Tx RTP packets, got ${tx.packets}`);
    assert.ok(rx.packets >= 300, `Expected >= 300 Rx RTP packets, got ${rx.packets}`);
    assert.ok(tx.bitrateMbps > 0, `Expected positive Tx bitrate, got ${tx.bitrateMbps}`);
    assert.ok(rx.bitrateMbps > 0, `Expected positive Rx bitrate, got ${rx.bitrateMbps}`);
    assert.ok(tx.lastPacketAt, 'Expected Tx lastPacketAt ISO timestamp');
    assert.ok(rx.lastPacketAt, 'Expected Rx lastPacketAt ISO timestamp');
    assert.ok(
      tx.levels[0].peakDbfs >= -22 && tx.levels[0].peakDbfs <= -18,
      `Expected Tx ch1 peak near -20 dBFS, got ${tx.levels[0].peakDbfs}`
    );
    assert.ok(
      rx.levels[0].peakDbfs >= -22 && rx.levels[0].peakDbfs <= -18,
      `Expected Rx ch1 peak near -20 dBFS, got ${rx.levels[0].peakDbfs}`
    );
    console.log(
      `[E2E] RTP loopback OK (Tx=${tx.packets} pkts/${tx.bitrateMbps} Mbps, Rx=${rx.packets} pkts/${rx.lostPackets} lost, peak=${rx.levels[0].peakDbfs} dBFS).`
    );

    // Real UDP probe from Dante Control Linux -> Virtual Soundcard bridge
    const probe = await postJson(`${MAIN_URL}/api/dante/probe`, {
      ip: '127.0.0.1',
      port: ARC_PORT,
    });
    assert.equal(probe.status, 'reply');
    assert.equal(probe.decodedName, DEVICE_NAME);

    // Initial full sync (ARC + ConMon)
    const initialSync = await postJson(`${MAIN_URL}/api/dante/sync-device`, {
      ip: '127.0.0.1',
      port: ARC_PORT,
      conmonPort: CONMON_PORT,
    });
    assert.equal(initialSync.status, 'reply');
    assert.equal(initialSync.device.name, DEVICE_NAME);
    assert.equal(initialSync.device.txChannels.length, 4);
    assert.equal(initialSync.device.rxChannels.length, 4);

    // Controller auto-detects the local AES67 Virtual Soundcard over localhost HTTP (no mDNS needed)
    const localFound = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(localFound.ok, true, localFound.note);
    assert.equal(localFound.status, 'found');
    assert.equal(localFound.running, true);
    assert.equal(localFound.arcBridgeActive, true);
    assert.equal(localFound.conmonBridgeActive, true);
    assert.equal(localFound.device.discoveredVia, 'local-http');
    assert.equal(localFound.device.name, DEVICE_NAME);
    assert.equal(localFound.device.txChannels.length, 4);
    assert.equal(localFound.device.rxChannels.length, 4);
    assert.equal(localFound.device.lastSyncStatus, 'ack');
    assert.equal(localFound.device.clock.preferredLeader, false);
    assert.equal(localFound.device.clock.syncToExternal, false);
    assert.equal(localFound.device.clock.domain, 0);
    assert.equal(localFound.device.localSoundcard.clockState.mode, 'automatic_ptp_network');
    assert.equal(localFound.device.localSoundcard.asioDiagnostics.driverName, 'Dante Virtual Soundcard ASIO');
    assert.equal(localFound.device.localSoundcard.asioDiagnostics.audioBridgeImplemented, true);

    const discover = await postJson(`${MAIN_URL}/api/dante/discover`, {});
    assert.equal(discover.localSoundcardDetected, true);
    const localDiscovered = discover.devices.find((d) => d.discoveredVia === 'local-http');
    assert.ok(localDiscovered, 'discover must include the local Virtual Soundcard');
    assert.equal(localDiscovered.id, 'local-vsoundcard');
    assert.equal(localDiscovered.name, DEVICE_NAME);

    // sync-device on loopback resolves via local HTTP instead of timing out on UDP
    const localSync = await postJson(`${MAIN_URL}/api/dante/sync-device`, {
      ip: '127.0.0.1',
      port: ARC_PORT,
      conmonPort: CONMON_PORT,
    });
    assert.equal(localSync.status, 'reply');
    assert.equal(localSync.device.discoveredVia, 'local-http');
    assert.equal(localSync.device.arcPort, ARC_PORT);
    assert.equal(localSync.device.conmonPort, CONMON_PORT);
    assert.equal(localSync.device.name, DEVICE_NAME);

    // Dante-style clock preferences: automatic network clock, only Preferred Leader / Sync to External are toggles
    const clockOn = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: { type: 'set_clock_config', preferredLeader: true, syncToExternal: true, domain: 7, priority1: 90 },
    });
    assert.equal(clockOn.status, 'ack');
    const afterClockOn = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(afterClockOn.device.clock.preferredLeader, true);
    assert.equal(afterClockOn.device.clock.syncToExternal, true);
    assert.equal(afterClockOn.device.clock.domain, 7);
    assert.equal(afterClockOn.device.clock.priority1, 90);
    assert.equal(afterClockOn.device.localSoundcard.clockState.mode, 'automatic_ptp_network');
    assert.equal(afterClockOn.device.localSoundcard.clockState.ptpLocked, false);

    const clockOff = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: { type: 'set_clock_config', preferredLeader: false, syncToExternal: true, domain: 7, priority1: 90 },
    });
    assert.equal(clockOff.status, 'ack');
    const afterClockOff = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(afterClockOff.device.clock.preferredLeader, false);
    assert.equal(afterClockOff.device.clock.syncToExternal, true);

    // Out-of-range PTP domain must be rejected with HTTP 400 and leave the config untouched
    const badClockRes = await fetch(`${MAIN_URL}/api/dante/arc-send`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        targetIp: '127.0.0.1',
        port: ARC_PORT,
        command: { type: 'set_clock_config', preferredLeader: true, syncToExternal: false, domain: 400 },
      }),
    });
    assert.equal(badClockRes.status, 400);
    const badClock = await badClockRes.json();
    assert.ok(badClock.error, 'invalid clock config must return a JSON error');
    const afterBadClock = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(afterBadClock.device.clock.domain, 7);
    assert.equal(afterBadClock.device.clock.preferredLeader, false);
    assert.equal(afterBadClock.device.clock.syncToExternal, true);
    console.log('[E2E] Local HTTP detection + Dante-style clock config checks passed.');

    // Real ConMon telemetry check
    const telemetry = await postJson(`${MAIN_URL}/api/dante/telemetry`, {
      ip: '127.0.0.1',
      port: CONMON_PORT,
    });
    assert.equal(telemetry.status, 'ok');
    assert.equal(telemetry.telemetry.txLevelsDb.length, 4);
    assert.equal(telemetry.telemetry.rxLevelsDb.length, 4);
    assert.ok(
      telemetry.telemetry.txLevelsDb[0] >= -22 && telemetry.telemetry.txLevelsDb[0] <= -18,
      `Expected ConMon Tx level near -20 dBFS, got ${telemetry.telemetry.txLevelsDb[0]}`
    );

    // Real ARC write operations: rename Tx/Rx, subscribe, verify, clear, verify
    const renameTx = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: { type: 'set_tx_channel_name', channelId: 1, newLabel: 'Main-L' },
    });
    assert.equal(renameTx.status, 'ack');

    const renameRx = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: { type: 'set_rx_channel_name', channelId: 1, newLabel: 'Mon-L' },
    });
    assert.equal(renameRx.status, 'ack');

    const addSub = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: {
        type: 'add_subscription',
        rxChannelId: 1,
        txChannelLabel: 'Main-L',
        txDeviceName: DEVICE_NAME,
      },
    });
    assert.equal(addSub.status, 'ack');

    const syncedAfterWrite = await postJson(`${MAIN_URL}/api/dante/sync-device`, {
      ip: '127.0.0.1',
      port: ARC_PORT,
      conmonPort: CONMON_PORT,
    });
    assert.equal(syncedAfterWrite.device.txChannels[0].label, 'Main-L');
    assert.equal(syncedAfterWrite.device.rxChannels[0].label, 'Mon-L');
    assert.equal(syncedAfterWrite.device.subscriptions.length, 1);
    assert.equal(syncedAfterWrite.device.subscriptions[0].txChannelLabel, 'Main-L');
    assert.equal(syncedAfterWrite.device.subscriptions[0].txDeviceName, DEVICE_NAME);

    const clearSub = await postJson(`${MAIN_URL}/api/dante/arc-send`, {
      targetIp: '127.0.0.1',
      port: ARC_PORT,
      command: { type: 'clear_subscription', rxChannelId: 1 },
    });
    assert.equal(clearSub.status, 'ack');

    const syncedAfterClear = await postJson(`${MAIN_URL}/api/dante/sync-device`, {
      ip: '127.0.0.1',
      port: ARC_PORT,
      conmonPort: CONMON_PORT,
    });
    assert.equal(syncedAfterClear.device.subscriptions.length, 0);

    // Stop Virtual Soundcard cleanly
    const stopped = await postJson(`${VSC_URL}/api/vsoundcard/stop`, {});
    assert.equal(stopped.running, false);
    assert.equal(stopped.arcBridgeActive, false);
    assert.equal(stopped.conmonBridgeActive, false);
    const stoppedProbe = await postJson(`${MAIN_URL}/api/dante/local-soundcard`, {});
    assert.equal(stoppedProbe.ok, true);
    assert.equal(stoppedProbe.running, false);
    assert.equal(stoppedProbe.device.lastSyncStatus, 'nack');

    // Persistence: after an unclean shutdown (card running) the service must auto-start and restore labels/config
    const restarted = await postJson(`${VSC_URL}/api/vsoundcard/start`, {
      deviceName: DEVICE_NAME,
      bindIp: '127.0.0.1',
      interfaceName: 'Connessione alla rete locale (LAN)',
      sampleRate: 48000,
      encoding: 'L24',
      packetTimeMs: 1,
      ptpDomain: 7,
      txChannels: 4,
      rxChannels: 4,
      danteArcBridge: true,
      danteArcPort: ARC_PORT,
      danteConmonPort: CONMON_PORT,
    });
    assert.equal(restarted.running, true);
    assert.equal(restarted.arcChannels.txLabels[0], 'Main-L');
    assert.equal(restarted.arcChannels.rxLabels[0], 'Mon-L');
    // Simulate a crash: SIGKILL the standalone server so no graceful /stop handler persists wasRunning=false
    await crashProcess(vscProc);
    vscProc = startProcess('VirtualSoundcard', 'packages/virtual-soundcard/src/standaloneServer.ts', {
      VSOUNDCARD_PORT: String(VSC_PORT),
      PORT: String(VSC_PORT),
      VSOUNDCARD_HOST: '127.0.0.1',
      VSOUNDCARD_DATA_DIR: vscDataDir,
    });
    const vscHealth2 = await waitForJson(
      `${VSC_URL}/api/health`,
      (d) => d.ok === true && d.arcBridgeActive === true,
      10_000
    );
    assert.equal(vscHealth2.ok, true);
    const restoredStatus = await (await fetch(`${VSC_URL}/api/vsoundcard/status`)).json();
    assert.equal(restoredStatus.running, true, 'auto-start must restore a previously running soundcard');
    assert.equal(restoredStatus.arcBridgeActive, true);
    assert.equal(restoredStatus.conmonBridgeActive, true);
    assert.equal(restoredStatus.config.deviceName, DEVICE_NAME);
    assert.equal(restoredStatus.config.danteArcPort, ARC_PORT);
    assert.equal(restoredStatus.config.danteArcBridge, true);
    assert.equal(restoredStatus.arcChannels.txLabels[0], 'Main-L');
    assert.equal(restoredStatus.arcChannels.rxLabels[0], 'Mon-L');
    assert.equal(restoredStatus.clockState.preferredLeader, false);
    assert.equal(restoredStatus.clockState.syncToExternal, true);
    assert.equal(restoredStatus.clockState.ptpDomain, 7);
    assert.ok(restoredStatus.persistedStatePath, 'persistedStatePath must be exposed');
    assert.equal(fs.existsSync(restoredStatus.persistedStatePath), true);
    console.log('[E2E] Persistence + auto-start after crash checks passed.');

    console.log('[E2E] All real UDP ARC/ConMon/RTP integration checks passed.');
  } catch (err) {
    console.error('[E2E] Failure:', err);
    if (mainProc) console.error('[E2E] --- Dante Control Linux logs ---\n' + mainProc.getLogs());
    if (vscProc) console.error('[E2E] --- Virtual Soundcard logs ---\n' + vscProc.getLogs());
    process.exitCode = 1;
  } finally {
    await Promise.all([stopProcess(mainProc), stopProcess(vscProc)]);
    fs.rmSync(tempDataDir, { recursive: true, force: true });
  }
}

run();
