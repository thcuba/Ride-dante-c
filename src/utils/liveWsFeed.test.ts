import test from 'node:test';
import assert from 'node:assert/strict';
import { MAX_WS_EVENT_LOG, appendWsEvent, processLiveWsFrame, type WsEventEntry } from './liveWsFeed.ts';
import { LIVE_WS_CLIENT_TIMEOUT_MS, LIVE_WS_PING_INTERVAL_MS, shouldPingLiveClient } from '../server/systemRoutes.ts';

test('periodic telemetry refreshes status without entering the event log', () => {
  let nextId = 0;
  const frames = Array.from({ length: 10 }, (_, index) =>
    processLiveWsFrame(
      JSON.stringify({
        type: 'telemetry',
        seq: index + 1,
        wsClients: 2,
        audioBridge: { active: true, backend: 'pipewire' },
        activatorModules: { compiledIn: 7, runtimeSoPresent: 2, total: 10 },
      }),
      `10:00:${String(index).padStart(2, '0')}`,
      () => ++nextId
    )
  );
  assert.ok(frames.every((frame) => frame.kind === 'telemetry'));
  const last = frames[frames.length - 1];
  assert.equal(last.kind, 'telemetry');
  if (last.kind === 'telemetry') {
    assert.equal(last.telemetry.sequence, 10);
    assert.equal(last.telemetry.bridgeActive, true);
    assert.equal(last.telemetry.bridgeBackend, 'pipewire');
    assert.equal(last.telemetry.activeModules, 9);
    assert.equal(last.telemetry.totalModules, 10);
    assert.equal(last.telemetry.wsClients, 2);
  }
  assert.equal(nextId, 0);
});

test('missing frame type defaults to telemetry; malformed or non-object frames are ignored', () => {
  let nextId = 0;
  const defaulted = processLiveWsFrame('{"seq":3,"audioBridge":{"active":false,"backend":"jack"}}', '10:01', () => ++nextId);
  assert.equal(defaulted.kind, 'telemetry');
  if (defaulted.kind === 'telemetry') {
    assert.equal(defaulted.telemetry.bridgeBackend, 'jack');
    assert.equal(defaulted.telemetry.bridgeActive, false);
    assert.equal(defaulted.telemetry.activeModules, null);
  }
  for (const raw of ['not json', 'null', '[]', '42', '"text"']) {
    assert.deepEqual(processLiveWsFrame(raw, '10:01', () => ++nextId), { kind: 'ignored' });
  }
  assert.equal(nextId, 0);
});

test('diagnostics and bridge events stay in the log beyond periodic telemetry and earlier events', () => {
  let nextId = 0;
  let events: WsEventEntry[] = [];
  const accept = (payload: unknown) => {
    const result = processLiveWsFrame(JSON.stringify(payload), '10:02', () => ++nextId);
    if (result.kind === 'event') events = appendWsEvent(events, result.event);
    return result;
  };
  const diag = accept({ type: 'diagnostics', targetIp: '192.168.1.50', summary: { pass: 5, warn: 1 } });
  const bridge = accept({ type: 'audio_bridge', backend: 'pipewire', active: true });
  for (let i = 0; i < 20; i++) accept({ type: 'telemetry', seq: 100 + i });
  assert.equal(events.length, 2);
  assert.equal(events[0].summary, 'Bridge pipewire → applicato');
  assert.equal(events[1].summary, 'Diagnostica 192.168.1.50 · 5 OK / 1 avvisi');
  assert.equal(diag.kind, 'event');
  assert.equal(bridge.kind, 'event');

  for (let i = 0; i < MAX_WS_EVENT_LOG + 10; i++) {
    accept({ type: 'custom', seq: i });
  }
  assert.equal(events.length, MAX_WS_EVENT_LOG);
  assert.ok(MAX_WS_EVENT_LOG > 8);
  assert.equal(new Set(events.map((event) => event.id)).size, events.length);
  assert.equal(events[0].summary, `Frame #${MAX_WS_EVENT_LOG + 9}`);
});

test('live WebSocket heartbeat pings silent clients then drops unresponsive ones', () => {
  const start = 1_000_000;
  const idle = { lastActivityAt: start, lastPingAt: 0 };
  assert.equal(shouldPingLiveClient(start + 5_000, idle), 'none');
  assert.equal(shouldPingLiveClient(start + LIVE_WS_PING_INTERVAL_MS, idle), 'ping');
  const afterPing = { lastActivityAt: start, lastPingAt: start + LIVE_WS_PING_INTERVAL_MS };
  // No pong yet: do not re-ping immediately, and drop after the inactivity timeout.
  assert.equal(shouldPingLiveClient(start + LIVE_WS_PING_INTERVAL_MS + 5_000, afterPing), 'none');
  assert.equal(shouldPingLiveClient(start + LIVE_WS_CLIENT_TIMEOUT_MS, afterPing), 'drop');
  // Any inbound frame (pong or data) refreshes liveness so active clients are kept.
  const afterPong = {
    lastActivityAt: start + LIVE_WS_PING_INTERVAL_MS,
    lastPingAt: start + LIVE_WS_PING_INTERVAL_MS,
  };
  assert.equal(shouldPingLiveClient(start + LIVE_WS_PING_INTERVAL_MS + 5_000, afterPong), 'none');
  assert.equal(shouldPingLiveClient(start + LIVE_WS_PING_INTERVAL_MS + LIVE_WS_PING_INTERVAL_MS, afterPong), 'ping');
});
