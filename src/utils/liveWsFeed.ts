/** Pure helpers for separating periodic /ws/live telemetry from significant events. */

export const MAX_WS_EVENT_LOG = 32;

export interface WsEventEntry {
  id: number;
  timestamp: string;
  type: string;
  summary: string;
}

export interface LiveTelemetryStatus {
  timestamp: string;
  sequence: number | string;
  bridgeActive: boolean | null;
  bridgeBackend: string | null;
  activeModules: number | null;
  totalModules: number | null;
  wsClients: number | null;
}

export type LiveWsFrameResult =
  | { kind: 'ignored' }
  | {
      kind: 'telemetry';
      telemetry: LiveTelemetryStatus;
      eventId: number | null;
    }
  | { kind: 'event'; eventId: number; event: WsEventEntry };

/**
 * Periodic `telemetry` frames refresh the compact status snapshot only.
 * Every other frame type is appended to the retained event log.
 */
export function processLiveWsFrame(
  raw: unknown,
  timestamp: string,
  nextEventId: () => number
): LiveWsFrameResult {
  let msg: Record<string, unknown>;
  try {
    const parsed = typeof raw === 'string' ? JSON.parse(raw) : raw;
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) return { kind: 'ignored' };
    msg = parsed as Record<string, unknown>;
  } catch {
    return { kind: 'ignored' };
  }

  const type = typeof msg.type === 'string' && msg.type ? msg.type : 'telemetry';
  const bridge = (msg.audioBridge && typeof msg.audioBridge === 'object'
    ? msg.audioBridge
    : null) as Record<string, unknown> | null;
  const modules = (msg.activatorModules && typeof msg.activatorModules === 'object'
    ? msg.activatorModules
    : null) as Record<string, unknown> | null;
  const numberOrNull = (value: unknown) =>
    typeof value === 'number' && Number.isFinite(value) ? value : null;

  if (type === 'telemetry') {
    const activeModules = modules
      ? (numberOrNull(modules.compiledIn) ?? 0) + (numberOrNull(modules.runtimeSoPresent) ?? 0)
      : null;
    return {
      kind: 'telemetry',
      telemetry: {
        timestamp,
        sequence: typeof msg.seq === 'number' || typeof msg.seq === 'string' ? msg.seq : '?',
        bridgeActive: bridge && typeof bridge.active === 'boolean' ? bridge.active : null,
        bridgeBackend: bridge && typeof bridge.backend === 'string' ? bridge.backend : null,
        activeModules: modules ? activeModules : null,
        totalModules: modules ? numberOrNull(modules.total) : null,
        wsClients: numberOrNull(msg.wsClients),
      },
      eventId: null,
    };
  }

  let summary = `Frame #${typeof msg.seq === 'number' || typeof msg.seq === 'string' ? msg.seq : '?'}`;
  if (bridge) {
    summary += ` · Bridge ${bridge.active ? 'attivo' : 'in attesa'} (${String(bridge.backend ?? 'sconosciuto')})`;
  }
  if (modules) {
    const active = numberOrNull(modules.compiledIn) ?? 0;
    const runtime = numberOrNull(modules.runtimeSoPresent) ?? 0;
    summary += ` · ${active + runtime}/${numberOrNull(modules.total) ?? 10} moduli attivi`;
  }
  if (type === 'diagnostics' && typeof msg.targetIp === 'string') {
    const result = (msg.summary && typeof msg.summary === 'object'
      ? msg.summary
      : {}) as Record<string, unknown>;
    summary = `Diagnostica ${msg.targetIp} · ${numberOrNull(result.pass) ?? 0} OK / ${numberOrNull(result.warn) ?? 0} avvisi`;
  }
  if (type === 'audio_bridge') {
    summary = `Bridge ${String(msg.backend ?? '')} → ${msg.active ? 'applicato' : 'fermato'}`;
  }

  const eventId = nextEventId();
  return {
    kind: 'event',
    eventId,
    event: { id: eventId, timestamp, type, summary },
  };
}

export function appendWsEvent(events: readonly WsEventEntry[], entry: WsEventEntry): WsEventEntry[] {
  return [entry, ...events].slice(0, MAX_WS_EVENT_LOG);
}
