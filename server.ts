import express from 'express';
import fs from 'fs';
import os from 'os';
import path from 'path';
import { execFile } from 'child_process';
import dgram from 'dgram';
import { promisify } from 'util';
import { fileURLToPath } from 'url';
import { DeviceRequestQueue, type DeviceRequestPriority } from './src/server/deviceRequestQueue.ts';
import {
  ALLOWED_ENCODINGS,
  ALLOWED_LATENCIES_MS,
  ALLOWED_SAMPLE_RATES,
  buildMdnsPtrQueryBytes,
  decodeArcChannelCountReply,
  decodeArcDeviceNameReply,
  decodeArcHeader,
  decodeArcRxChannelsReply,
  decodeArcTxChannelsReply,
  decodeConMonTelemetryReply,
  encodeArcAddMulticastFlow,
  encodeArcAddSubscription,
  encodeArcClearSubscription,
  encodeArcDeleteMulticastFlow,
  encodeArcGetChannelCount,
  encodeArcGetDeviceName,
  encodeArcGetRxChannels,
  encodeArcGetTxChannels,
  encodeArcSetAes67Config,
  encodeArcSetClockConfig,
  encodeArcSetDeviceLock,
  encodeArcSetDeviceName,
  encodeArcSetEncoding,
  encodeArcSetIdentify,
  encodeArcSetLatency,
  encodeArcSetNetworkConfig,
  encodeArcSetRxChannelName,
  encodeArcSetSampleRate,
  encodeArcSetSwitchMode,
  encodeArcSetTxChannelName,
  encodeConMonTelemetryRequest,
  formatWireHexDump,
  isAllowedAes67Prefix,
  isAllowedDanteTargetIp,
  isAllowedMulticastIpv4,
  isStrictIpv4,
  isValidDanteLabel,
  isValidPin,
  parseAvahiBrowseOutput,
  parseMdnsResponseBytes,
  type DiscoveredMdnsService,
} from './src/utils/danteWire.ts';
import {
  commandExistsOnPlatform,
  formatMissingHostToolNotes,
  isWindowsPlatform,
  resolveDataDir,
} from './src/server/platform.ts';
import {
  expandAllowedSubnetTargets,
  sortDiscoveryResults,
  type SubnetDiscoveryRecord,
} from './src/utils/subnetScanner.ts';
import {
  CONTROLLER_ASSET_MATCHERS,
  createUpdateRouter,
  createUpdateService,
  readInstalledVersion,
} from './src/server/update.ts';
import {
  attachLiveWebSocket,
  createSystemRouter,
  type LiveWsHub,
} from './src/server/systemRoutes.ts';

const execFileAsync = promisify(execFile);
const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);

const PORT = Number(process.env.PORT || 3000);
const isProduction = process.env.NODE_ENV === 'production';

const app = express();
app.use(express.json({ limit: '2mb' }));

// Persistent preset store (Linux: .data, Windows: %LOCALAPPDATA%\DanteControlLinux)
const DATA_DIR = resolveDataDir(__dirname);
const PRESETS_FILE = path.join(DATA_DIR, 'presets.json');

const APP_VERSION = readInstalledVersion(__dirname, 'DANTE_APP_VERSION');
let controllerHttpServer: { close: (cb?: (err?: Error) => void) => void; closeAllConnections?: () => void } | null = null;
const updateService = createUpdateService({
  appDir: __dirname,
  entryRelative: 'server.ts',
  port: PORT,
  envVarVersion: 'DANTE_APP_VERSION',
  matchers: CONTROLLER_ASSET_MATCHERS,
  windowsVbsName: 'start-dante-control.vbs',
  logDir: DATA_DIR,
  shutdown: async (exitCode: number) => {
    const server = controllerHttpServer;
    if (!server) {
      process.exit(exitCode);
      return;
    }
    server.close(() => process.exit(exitCode));
    server.closeAllConnections?.();
  },
});
app.use('/api/update', createUpdateRouter(updateService));
let liveWsHub: LiveWsHub | null = null;
app.use('/api', createSystemRouter({ sendArcExchange }, () => liveWsHub));

interface PresetRecord {
  id: string;
  name: string;
  updatedAt: string;
  deviceCount: number;
  subscriptionCount: number;
  xml: string;
}

function readPresets(): PresetRecord[] {
  try {
    if (!fs.existsSync(PRESETS_FILE)) return [];
    const raw = fs.readFileSync(PRESETS_FILE, 'utf8');
    const parsed = JSON.parse(raw);
    return Array.isArray(parsed) ? parsed : [];
  } catch {
    return [];
  }
}

function writePresets(presets: PresetRecord[]): void {
  if (!fs.existsSync(DATA_DIR)) {
    fs.mkdirSync(DATA_DIR, { recursive: true });
  }
  fs.writeFileSync(PRESETS_FILE, JSON.stringify(presets, null, 2), 'utf8');
}

async function commandExists(cmd: string): Promise<boolean> {
  return commandExistsOnPlatform(cmd, 1500);
}

interface ArcExchangeResult {
  status: 'reply' | 'timeout' | 'error';
  rttMs?: number;
  txHex: string;
  rxBuf?: Buffer;
  rxHex?: string;
  errorMessage?: string;
}

interface PacketTrace {
  id: string;
  timestamp: string;
  direction: 'TX' | 'RX';
  protocol: 'ARC' | 'ConMon' | 'mDNS' | 'SAP/SDP';
  port: number;
  target: string;
  opcodeName: string;
  length: number;
  summary: string;
  hexDump: string;
}

function makePacketTrace(
  direction: 'TX' | 'RX',
  protocol: PacketTrace['protocol'],
  port: number,
  target: string,
  opcodeName: string,
  bytes: Uint8Array,
  summary: string
): PacketTrace {
  return {
    id: `pkt-${Date.now()}-${Math.random().toString(36).slice(2, 7)}`,
    timestamp: new Date().toISOString(),
    direction,
    protocol,
    port,
    target,
    opcodeName,
    length: bytes.length,
    summary,
    hexDump: formatWireHexDump(bytes),
  };
}

const deviceRequestQueue = new DeviceRequestQueue();

function clampPort(raw: unknown, fallback = 4440): number {
  const n = Number(raw);
  if (!Number.isInteger(n) || n < 1024 || n > 65535) return fallback;
  return n;
}

function clampTimeout(raw: unknown, fallback = 900): number {
  const n = Number(raw);
  if (!Number.isFinite(n)) return fallback;
  return Math.min(2500, Math.max(200, Math.round(n)));
}

function sendArcExchange(
  ip: string,
  port: number,
  frame: Uint8Array,
  timeoutMs = 800,
  priority: DeviceRequestPriority = 'high'
): Promise<ArcExchangeResult> {
  return deviceRequestQueue
    .enqueue(`${ip}:${port}`, () => sendArcExchangeRaw(ip, port, frame, timeoutMs), { priority })
    .catch((err: unknown) => ({
      status: 'error' as const,
      txHex: formatWireHexDump(Buffer.from(frame)),
      errorMessage: err instanceof Error ? err.message : 'Coda richieste dispositivo piena',
    }));
}

function sendArcExchangeRaw(
  ip: string,
  port: number,
  frame: Uint8Array,
  timeoutMs: number
): Promise<ArcExchangeResult> {
  const txBuf = Buffer.from(frame);
  const txHex = formatWireHexDump(txBuf);
  const startedAt = Date.now();

  return new Promise((resolve) => {
    let settled = false;
    const socket = dgram.createSocket('udp4');
    let timer: NodeJS.Timeout | undefined;

    const finish = (result: ArcExchangeResult) => {
      if (settled) return;
      settled = true;
      if (timer) clearTimeout(timer);
      try {
        socket.close();
      } catch {
        // already closed
      }
      resolve(result);
    };

    socket.on('error', (err) => {
      finish({ status: 'error', txHex, errorMessage: err.message });
    });

    socket.on('message', (msg) => {
      finish({
        status: 'reply',
        rttMs: Date.now() - startedAt,
        txHex,
        rxBuf: msg,
        rxHex: formatWireHexDump(msg),
      });
    });

    timer = setTimeout(() => {
      finish({ status: 'timeout', txHex });
    }, timeoutMs);

    try {
      socket.send(txBuf, 0, txBuf.length, port, ip, (err) => {
        if (err) {
          finish({ status: 'error', txHex, errorMessage: err.message });
        }
      });
    } catch (err) {
      finish({
        status: 'error',
        txHex,
        errorMessage: err instanceof Error ? err.message : 'Errore invio UDP',
      });
    }
  });
}

function browseMdnsRaw(
  serviceName: string,
  listenMs = 1100
): Promise<{
  status: 'ok' | 'sandbox';
  queryBytes: Uint8Array;
  queryHex: string;
  responses: Array<{ fromIp: string; size: number; textPreview: string }>;
  services: DiscoveredMdnsService[];
  note: string;
}> {
  const queryBytes = buildMdnsPtrQueryBytes(serviceName);
  const queryHex = formatWireHexDump(queryBytes);
  const queryBuf = Buffer.from(queryBytes);
  const responses: Array<{ fromIp: string; size: number; textPreview: string }> = [];
  const discovered: DiscoveredMdnsService[] = [];
  const seenPackets = new Set<string>();
  const seenServices = new Set<string>();

  return new Promise((resolve) => {
    let settled = false;
    const socket = dgram.createSocket({ type: 'udp4', reuseAddr: true });
    let timer: NodeJS.Timeout | undefined;

    const finish = (status: 'ok' | 'sandbox', note: string) => {
      if (settled) return;
      settled = true;
      if (timer) clearTimeout(timer);
      try {
        socket.close();
      } catch {
        // already closed
      }
      resolve({ status, queryBytes, queryHex, responses, services: discovered, note });
    };

    socket.on('error', (err) => {
      finish(
        'sandbox',
        `Multicast mDNS (224.0.0.251:5353) non disponibile in questo ambiente (${err.message}). Query binaria RFC-6762 pronta per l'ispezione.`
      );
    });

    socket.on('message', (msg, rinfo) => {
      if (responses.length >= 32) return;
      const key = `${rinfo.address}:${msg.length}`;
      if (!seenPackets.has(key)) {
        seenPackets.add(key);
        const preview = msg
          .toString('latin1')
          .replace(/[^\x20-\x7E]+/g, ' ')
          .trim()
          .slice(0, 120);
        responses.push({
          fromIp: rinfo.address,
          size: msg.length,
          textPreview: preview || '(risposta binaria)',
        });
      }

      const parsed = parseMdnsResponseBytes(msg);
      for (const svc of parsed) {
        const ip = svc.ip || (isAllowedDanteTargetIp(rinfo.address) ? rinfo.address : undefined);
        const sKey = `${ip ?? ''}:${svc.instanceName.toLowerCase()}`;
        if (!seenServices.has(sKey)) {
          seenServices.add(sKey);
          discovered.push({ ...svc, ip });
        }
      }
    });

    socket.bind(0, () => {
      try {
        socket.setMulticastTTL(255);
      } catch {
        // ignore if restricted
      }

      timer = setTimeout(() => {
        const note =
          responses.length > 0
            ? `Rilevate ${responses.length} risposte mDNS (${discovered.length} servizi _netaudio-arc._udp decodificati).`
            : 'Query mDNS multicast inviata a 224.0.0.251:5353: nessun dispositivo Dante ha risposto su questo segmento LAN.';
        finish(responses.length > 0 ? 'ok' : 'sandbox', note);
      }, listenMs);

      socket.send(queryBuf, 0, queryBuf.length, 5353, '224.0.0.251', (err) => {
        if (err) {
          finish(
            'sandbox',
            `Invio multicast mDNS limitato dall'host (${err.message}). Frame RFC-6762 catturato.`
          );
        }
      });
    });
  });
}

function parseSampleRate(raw?: string): 44100 | 48000 | 88200 | 96000 | 176400 | 192000 {
  const n = Number(raw);
  if ((ALLOWED_SAMPLE_RATES as readonly number[]).includes(n)) {
    return n as 44100 | 48000 | 88200 | 96000 | 176400 | 192000;
  }
  return 48000;
}

interface LocalSoundcardHttpStatus {
  running?: boolean;
  startedAt?: string | null;
  config?: {
    deviceName?: string;
    bindIp?: string;
    interfaceName?: string;
    sampleRate?: number;
    encoding?: string;
    packetTimeMs?: number;
    ptpDomain?: number;
    txChannels?: number;
    rxChannels?: number;
    sapAnnounceIntervalSec?: number;
    danteArcBridge?: boolean;
    danteArcPort?: number;
    danteConmonPort?: number;
    txStreams?: Array<{ id?: string; name?: string; address?: string; port?: number; channels?: number; enabled?: boolean; signalSource?: string }>;
    rxStreams?: Array<{ id?: string; name?: string; address?: string; port?: number; channels?: number; enabled?: boolean }>;
    asio?: {
      enabled?: boolean;
      driverName?: string;
      bufferSizeSamples?: number;
      sampleFormat?: string;
      bridgeMode?: string;
      preferredLeader?: boolean;
      syncToExternal?: boolean;
      clockSource?: string;
    };
  };
  sapListening?: boolean;
  arcBridgeActive?: boolean;
  conmonBridgeActive?: boolean;
  txStats?: Array<{ id?: string; name?: string; address?: string; port?: number; channels?: number; packets?: number; bitrateMbps?: number; active?: boolean; lastPacketAt?: string; levels?: Array<{ channel?: number; peakDbfs?: number; rmsDbfs?: number }> }>;
  rxStats?: Array<{ id?: string; name?: string; address?: string; port?: number; channels?: number; packets?: number; bitrateMbps?: number; active?: boolean; lastPacketAt?: string; levels?: Array<{ channel?: number; peakDbfs?: number; rmsDbfs?: number }> }>;
  warnings?: string[];
  clockState?: {
    mode?: string;
    ptpDomain?: number;
    preferredLeader?: boolean;
    syncToExternal?: boolean;
    priority1?: number;
    ptpStackAvailable?: boolean;
    ptpLocked?: boolean;
    grandmasterId?: string | null;
    offsetUs?: number | null;
    note?: string;
  };
  asioDiagnostics?: {
    bridgeMode?: string;
    driverName?: string;
    driverInstalled?: boolean;
    detectedDrivers?: string[];
    audioBridgeImplemented?: boolean;
    note?: string;
  };
  persistedStatePath?: string | null;
  arcChannels?: {
    deviceName?: string;
    txLabels?: string[];
    rxLabels?: string[];
    subscriptions?: Array<{ rxId?: number; txChannelLabel?: string; txDeviceName?: string }>;
  };
  linuxTools?: { windowsAsioDrivers?: string[]; ptp4l?: boolean; pipewire?: boolean };
}

/**
 * The AES67 Virtual Soundcard runs as a separate local service. When its Dante ARC/ConMon
 * bridge is active it answers UDP :4440/:8700 exactly like a Dante device, but discovery also
 * needs to work when the bridge is off or the soundcard is stopped, so we query its local
 * HTTP API directly (never proxying /api/vsoundcard/* through this server).
 */
function resolveSoundcardHttpBaseUrls(): string[] {
  const urls: string[] = [];
  const override = process.env.VSOUNDCARD_URL?.trim();
  if (override) urls.push(override.replace(/\/+$/, ''));
  if (!urls.includes('http://127.0.0.1:3001')) urls.push('http://127.0.0.1:3001');
  return urls;
}

async function fetchJsonWithTimeout(url: string, timeoutMs: number): Promise<unknown | null> {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const res = await fetch(url, { signal: controller.signal, headers: { Accept: 'application/json' } });
    if (!res.ok) return null;
    return (await res.json()) as unknown;
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

interface LocalSoundcardProbeResult {
  ok: boolean;
  baseUrl?: string;
  version?: string;
  status?: LocalSoundcardHttpStatus;
  note: string;
}

async function probeLocalVirtualSoundcard(timeoutMs = 900): Promise<LocalSoundcardProbeResult> {
  const bases = resolveSoundcardHttpBaseUrls();
  for (const base of bases) {
    const health = (await fetchJsonWithTimeout(base + '/api/health', timeoutMs)) as
      | { ok?: boolean; module?: string; version?: string }
      | null;
    if (!health || health.ok !== true || health.module !== 'aes67-virtual-soundcard') continue;
    const status = (await fetchJsonWithTimeout(base + '/api/vsoundcard/status', timeoutMs)) as LocalSoundcardHttpStatus | null;
    if (!status) continue;
    return {
      ok: true,
      baseUrl: base,
      version: typeof health.version === 'string' ? health.version : undefined,
      status,
      note: 'Virtual Soundcard locale rilevata via HTTP su ' + base + '.',
    };
  }
  return {
    ok: false,
    note:
      bases.length > 0
        ? 'Virtual Soundcard locale non raggiungibile su ' + bases.join(', ') + ' (servizio non avviato?).'
        : 'Virtual Soundcard locale non raggiungibile.',
  };
}

function findLocalInterfaceByIp(ip: string): { mac: string; subnetMask: string } {
  const nets = os.networkInterfaces();
  for (const entries of Object.values(nets)) {
    for (const entry of entries ?? []) {
      if (entry.family === 'IPv4' && entry.address === ip) {
        const prefixFromNetmask = (entry.netmask ?? '').split('.').reduce((acc, part) => acc + (Number(part) >>> 0).toString(2).replace(/0/g, '').length, 0);
        const mask = prefixFromNetmask > 0 ? '255.255.255.0' : (entry.netmask || '255.255.255.0');
        return { mac: entry.mac || '00:00:00:00:00:00', subnetMask: mask };
      }
    }
  }
  return { mac: '00:00:00:00:00:00', subnetMask: '255.255.255.0' };
}

function buildLocalSoundcardDevice(
  probe: LocalSoundcardProbeResult,
  packets: PacketTrace[]
): { running: boolean; device: Record<string, unknown>; note: string } {
  const st = probe.status ?? {};
  const cfg = st.config ?? {};
  const nowIso = new Date().toISOString();
  const running = st.running === true;
  const target = probe.baseUrl ?? 'http://127.0.0.1:3001';
  const source = 'Virtual Soundcard locale (' + target + ')';
  packets.push(
    makePacketTrace('TX', 'ARC', 3001, target, 'HTTP_GET', Buffer.from('GET /api/vsoundcard/status'), 'Richiesta stato ' + source)
  );
  packets.push(
    makePacketTrace(
      'RX',
      'ARC',
      3001,
      target,
      'SOUNDCARD_STATUS',
      Buffer.from(JSON.stringify({ running, arcBridgeActive: st.arcBridgeActive, deviceName: cfg.deviceName })),
      source + ': ' + (running ? 'motore attivo' : 'motore arrestato') + ', bridge ARC ' + (st.arcBridgeActive ? 'attivo' : 'inattivo')
    )
  );

  const deviceName = (st.arcChannels?.deviceName || cfg.deviceName || 'AES67-Virtual-Soundcard').trim() || 'AES67-Virtual-Soundcard';
  const sampleRate = parseSampleRate(String(cfg.sampleRate ?? 48000));
  const encoding = cfg.encoding === 'L16' ? 'PCM16' : 'PCM24';
  const txCount = Math.max(1, Math.min(64, Number(cfg.txChannels) || 8));
  const rxCount = Math.max(1, Math.min(64, Number(cfg.rxChannels) || 8));
  const txLabels = Array.isArray(st.arcChannels?.txLabels) ? st.arcChannels!.txLabels! : [];
  const rxLabels = Array.isArray(st.arcChannels?.rxLabels) ? st.arcChannels!.rxLabels! : [];
  const txStat = (st.txStats ?? []).find((s) => s.active) ?? (st.txStats ?? [])[0];
  const rxStat = (st.rxStats ?? []).find((s) => s.active) ?? (st.rxStats ?? [])[0];
  const levelFor = (stat: typeof txStat, idx: number): number | undefined => {
    const lv = stat?.levels?.find((l) => l.channel === idx + 1) ?? stat?.levels?.[idx];
    return typeof lv?.peakDbfs === 'number' ? lv.peakDbfs : undefined;
  };
  const txChannels = Array.from({ length: txCount }, (_, idx) => ({
    id: idx + 1,
    label: (txLabels[idx] || String(idx + 1).padStart(2, '0')).slice(0, 31),
    ...(levelFor(txStat, idx) !== undefined ? { signalDb: levelFor(txStat, idx) } : {}),
  }));
  const rxChannels = Array.from({ length: rxCount }, (_, idx) => ({
    id: idx + 1,
    label: (rxLabels[idx] || String(idx + 1).padStart(2, '0')).slice(0, 31),
    ...(levelFor(rxStat, idx) !== undefined ? { signalDb: levelFor(rxStat, idx) } : {}),
  }));
  const subscriptions = (st.arcChannels?.subscriptions ?? [])
    .filter((s) => typeof s.rxId === 'number' && typeof s.txChannelLabel === 'string' && typeof s.txDeviceName === 'string')
    .map((s) => ({
      rxChannelId: Number(s.rxId),
      txDeviceName: String(s.txDeviceName),
      txChannelLabel: String(s.txChannelLabel),
      createdAt: nowIso,
    }));
  const multicastFlows = (cfg.txStreams ?? [])
    .filter((s) => s.enabled !== false && typeof s.address === 'string' && /^239\./.test(s.address))
    .map((s, i) => ({
      id: String(s.id || 'tx-mcast-' + (i + 1)),
      address: String(s.address),
      port: Number(s.port) || 5004,
      channelIds: Array.from({ length: Math.max(1, Math.min(8, Number(s.channels) || 1)) }, (_, c) => c + 1),
      createdAt: nowIso,
      isAes67: true,
    }));
  const bindIp = typeof cfg.bindIp === 'string' && isStrictIpv4(cfg.bindIp) ? cfg.bindIp : '127.0.0.1';
  const ifaceInfo = findLocalInterfaceByIp(bindIp);
  const ca = st.clockState;
  const tx = st.txStats ?? [];
  const rx = st.rxStats ?? [];
  const firstMcast = multicastFlows[0]?.address ?? '239.69.1.10';
  const octalPrefix = firstMcast.split('.').slice(0, 2).join('.');
  const startedAtMs = st.startedAt ? Date.parse(st.startedAt) : NaN;
  const uptimeHours = running && Number.isFinite(startedAtMs) ? Math.max(0, (Date.now() - startedAtMs) / 3_600_000) : 0;
  const bridgeOff = !st.arcBridgeActive;
  const warnings = Array.isArray(st.warnings) ? st.warnings.filter((w): w is string => typeof w === 'string') : [];

  const device: Record<string, unknown> = {
    id: 'local-vsoundcard',
    name: deviceName,
    manufacturer: 'AES67 Virtual Soundcard',
    model: 'Virtual Soundcard software (AES67 / RTP)',
    productVersion: probe.version || '1.0.0',
    danteVersion: 'ARC bridge software',
    firmwareVersion: 'N/D (software)',
    switchMode: 'Switched',
    sampleRate,
    encoding,
    latencyMs: cfg.packetTimeMs === 0.25 || cfg.packetTimeMs === 1 ? cfg.packetTimeMs : 1.0,
    maxTxFlows: Math.max(8, Math.ceil(Math.max(txCount, 4) / 2)),
    maxRxFlows: Math.max(8, Math.ceil(Math.max(rxCount, 4) / 2)),
    txChannels,
    rxChannels,
    subscriptions,
    multicastFlows,
    primaryNet: {
      mode: 'Static',
      ip: bindIp,
      subnetMask: bindIp.startsWith('127.') ? '255.0.0.0' : ifaceInfo.subnetMask,
      gateway: '',
      mac: ifaceInfo.mac,
      linkUp: running,
      linkSpeedMbps: 1000,
      duplex: running ? 'Full' : 'None',
      rxErrors: 0,
      txErrors: 0,
      crcErrors: 0,
      droppedPackets: 0,
    },
    secondaryNet: {
      mode: 'DHCP',
      ip: '',
      subnetMask: '',
      gateway: '',
      mac: '00:00:00:00:00:00',
      linkUp: false,
      linkSpeedMbps: 0,
      duplex: 'None',
      rxErrors: 0,
      txErrors: 0,
      crcErrors: 0,
      droppedPackets: 0,
    },
    clock: {
      preferredLeader: Boolean(ca?.preferredLeader),
      syncToExternal: Boolean(ca?.syncToExternal),
      domain: typeof ca?.ptpDomain === 'number' ? ca.ptpDomain : typeof cfg.ptpDomain === 'number' ? cfg.ptpDomain : 0,
      ptpVersion: 'PTPv2',
      priority1: typeof ca?.priority1 === 'number' ? ca.priority1 : 128,
      priority2: 128,
      offsetUs: typeof ca?.offsetUs === 'number' ? ca.offsetUs : 0,
      jitterUs: 0,
      frequencyOffsetPpm: 0,
      grandmasterChanges: 0,
    },
    aes67: {
      supported: true,
      enabled: true,
      prefix: /^239\.\d+$/.test(octalPrefix) ? octalPrefix : '239.69',
      sapIntervalSec: Number(cfg.sapAnnounceIntervalSec) || 5,
    },
    security: {
      locked: false,
      pin: '0000',
    },
    identifying: false,
    uptimeHours: Math.round(uptimeHours * 100) / 100,
    temperatureC: 0,
    latencyHistogram: [0, 0, 0, 0, 0, 0],
    arcPort: Number(cfg.danteArcPort) || 4440,
    conmonPort: Number(cfg.danteConmonPort) || 8700,
    lastSyncAt: nowIso,
    lastSyncStatus: running && !bridgeOff ? 'ack' : 'nack',
    discoveredVia: 'local-http',
    localSoundcard: {
      running,
      arcBridgeActive: Boolean(st.arcBridgeActive),
      conmonBridgeActive: Boolean(st.conmonBridgeActive),
      sapListening: Boolean(st.sapListening),
      warnings,
      asioDiagnostics: st.asioDiagnostics ?? null,
      clockState: st.clockState ?? null,
      persistedStatePath: st.persistedStatePath ?? null,
      baseUrl: target,
      txStats: tx.map((s) => ({ id: s.id, name: s.name, packets: s.packets ?? 0, bitrateMbps: s.bitrateMbps ?? 0, active: Boolean(s.active), lastPacketAt: s.lastPacketAt })),
      rxStats: rx.map((s) => ({ id: s.id, name: s.name, packets: s.packets ?? 0, bitrateMbps: s.bitrateMbps ?? 0, active: Boolean(s.active), lastPacketAt: s.lastPacketAt })),
    },
  };

  let note: string;
  if (!running) {
    note =
      'Virtual Soundcard locale "' + deviceName + '" trovata su ' + target + ' ma il motore è arrestato: avviala dalla schermata Virtual Soundcard per usare ARC/ConMon/RTP.';
  } else if (bridgeOff) {
    note =
      'Virtual Soundcard locale "' + deviceName + '" attiva su ' + target + ' ma il bridge Dante ARC è disattivato (nessuna risposta UDP ' + (cfg.danteArcPort ?? 4440) + '): abilita "Compatibilità Dante" nelle opzioni.';
  } else {
    note =
      'Virtual Soundcard locale "' + deviceName + '" rilevata su ' + target + ' — bridge ARC UDP ' + (cfg.danteArcPort ?? 4440) + ' / ConMon ' + (cfg.danteConmonPort ?? 8700) + ' attivo, ' + txCount + ' Tx / ' + rxCount + ' Rx, ' + sampleRate + ' Hz ' + encoding + '.';
  }
  if (warnings.length > 0) note += ' Avvisi: ' + warnings.join(' | ');
  return { running, device, note };
}

async function interrogateDanteDevice(
  ip: string,
  port: number,
  meta?: Partial<DiscoveredMdnsService>,
  discoveredVia: 'avahi' | 'mdns-raw' | 'udp-ip' | 'subnet-arc' = 'udp-ip',
  conmonPort = 8700,
  priority: DeviceRequestPriority = 'high'
): Promise<{
  ok: boolean;
  status: 'reply' | 'timeout' | 'error';
  rttMs?: number;
  device?: Record<string, unknown>;
  packets: PacketTrace[];
  note: string;
}> {
  const packets: PacketTrace[] = [];
  const target = `${ip}:${port}`;
  let seq = Math.floor(Math.random() * 60000) + 1;

  // 1) GetDeviceName (0x1002)
  const nameFrame = encodeArcGetDeviceName(seq++);
  packets.push(makePacketTrace('TX', 'ARC', port, target, 'GET_DEVICE_NAME', nameFrame, `GET_DEVICE_NAME → ${target}`));
  const nameRes = await sendArcExchange(ip, port, nameFrame, 750, priority);
  if (nameRes.status !== 'reply' || !nameRes.rxBuf) {
    return {
      ok: false,
      status: nameRes.status,
      packets,
      note:
        nameRes.status === 'timeout'
          ? `Nessuna risposta ARC da ${target} entro 750 ms.`
          : `Errore UDP verso ${target}: ${nameRes.errorMessage || 'errore socket'}.`,
    };
  }
  const resolvedName = decodeArcDeviceNameReply(nameRes.rxBuf) || meta?.instanceName || `Dante-${ip.split('.').pop()}`;
  packets.push(
    makePacketTrace('RX', 'ARC', port, target, 'GET_DEVICE_NAME_REPLY', nameRes.rxBuf, `DEVICE_NAME "${resolvedName}" (${nameRes.rttMs ?? 0} ms)`)
  );

  // 2) GetChannelCount (0x1000)
  const countFrame = encodeArcGetChannelCount(seq++);
  packets.push(makePacketTrace('TX', 'ARC', port, target, 'GET_CHANNEL_COUNT', countFrame, `GET_CHANNEL_COUNT → ${target}`));
  const countRes = await sendArcExchange(ip, port, countFrame, 600, priority);
  let txCount = 0;
  let rxCount = 0;
  if (countRes.status === 'reply' && countRes.rxBuf) {
    const parsedCount = decodeArcChannelCountReply(countRes.rxBuf);
    if (parsedCount) {
      txCount = parsedCount.txCount;
      rxCount = parsedCount.rxCount;
    }
    packets.push(
      makePacketTrace(
        'RX',
        'ARC',
        port,
        target,
        'GET_CHANNEL_COUNT_REPLY',
        countRes.rxBuf,
        parsedCount ? `CHANNELS Tx=${txCount} / Rx=${rxCount}` : 'Risposta conteggio canali non standard'
      )
    );
  }

  // 3) Read Tx channels (0x2000), paginated up to 64
  const txChannels: Array<{ id: number; label: string }> = [];
  const txLimit = Math.min(64, txCount > 0 ? txCount : 16);
  for (let start = 1; start <= txLimit; start += 16) {
    const f = encodeArcGetTxChannels(seq++, start);
    const res = await sendArcExchange(ip, port, f, 550, priority);
    if (res.status !== 'reply' || !res.rxBuf) break;
    const batch = decodeArcTxChannelsReply(res.rxBuf);
    if (batch.length === 0) break;
    for (const ch of batch) {
      if (!txChannels.some((existing) => existing.id === ch.id)) txChannels.push(ch);
    }
    if (batch.length < 16) break;
  }
  if (txChannels.length === 0 && txCount > 0) {
    for (let i = 1; i <= Math.min(64, txCount); i++) {
      txChannels.push({ id: i, label: String(i).padStart(2, '0') });
    }
  }

  // 4) Read Rx channels + active subscriptions (0x3000), paginated up to 64
  const rxChannels: Array<{ id: number; label: string }> = [];
  const subscriptions: Array<{
    rxChannelId: number;
    txDeviceName: string;
    txChannelLabel: string;
    createdAt: string;
  }> = [];
  const nowIso = new Date().toISOString();
  const rxLimit = Math.min(64, rxCount > 0 ? rxCount : 16);
  for (let start = 1; start <= rxLimit; start += 16) {
    const f = encodeArcGetRxChannels(seq++, start);
    const res = await sendArcExchange(ip, port, f, 550, priority);
    if (res.status !== 'reply' || !res.rxBuf) break;
    const batch = decodeArcRxChannelsReply(res.rxBuf);
    if (batch.length === 0) break;
    for (const ch of batch) {
      if (!rxChannels.some((existing) => existing.id === ch.id)) {
        rxChannels.push({ id: ch.id, label: ch.label });
      }
      if (ch.txChannelLabel && ch.txDeviceName) {
        subscriptions.push({
          rxChannelId: ch.id,
          txDeviceName: ch.txDeviceName,
          txChannelLabel: ch.txChannelLabel,
          createdAt: nowIso,
        });
      }
    }
    if (batch.length < 16) break;
  }
  if (rxChannels.length === 0 && rxCount > 0) {
    for (let i = 1; i <= Math.min(64, rxCount); i++) {
      rxChannels.push({ id: i, label: String(i).padStart(2, '0') });
    }
  }

  // 5) Best-effort live ConMon telemetry poll (UDP 8700)
  const cmFrame = encodeConMonTelemetryRequest(seq++);
  const cmRes = await sendArcExchange(ip, conmonPort, cmFrame, 450, priority);
  const telemetry =
    cmRes.status === 'reply' && cmRes.rxBuf ? decodeConMonTelemetryReply(cmRes.rxBuf) : undefined;
  if (telemetry && cmRes.rxBuf) {
    packets.push(
      makePacketTrace(
        'RX',
        'ConMon',
        conmonPort,
        `${ip}:${conmonPort}`,
        'TELEMETRY_REPLY',
        cmRes.rxBuf,
        `Temp ${telemetry.temperatureC.toFixed(1)}°C · Offset ${telemetry.offsetUs.toFixed(2)} µs · Jitter ${telemetry.jitterUs.toFixed(2)} µs`
      )
    );
  }

  const txWithLevels = txChannels
    .sort((a, b) => a.id - b.id)
    .map((ch, idx) =>
      telemetry && typeof telemetry.txLevelsDb[idx] === 'number'
        ? { ...ch, signalDb: telemetry.txLevelsDb[idx] }
        : ch
    );
  const rxWithLevels = rxChannels
    .sort((a, b) => a.id - b.id)
    .map((ch, idx) =>
      telemetry && typeof telemetry.rxLevelsDb[idx] === 'number'
        ? { ...ch, signalDb: telemetry.rxLevelsDb[idx] }
        : ch
    );

  const txt = meta?.txt ?? {};
  const device = {
    id: `lan-${ip.replaceAll('.', '-')}`,
    name: resolvedName,
    manufacturer: txt.mf || 'Dante Hardware',
    model: txt.model || txt.prod_name || 'ARC Device',
    productVersion: txt.router_vers || txt.version || 'N/D',
    danteVersion: txt.arcp_vers || txt.router_vers || 'ARC',
    firmwareVersion: txt.router_vers || 'N/D',
    switchMode: telemetry?.secondaryLinkUp ? 'Redundant' : 'Switched',
    sampleRate: parseSampleRate(txt.rate),
    encoding: 'PCM24',
    latencyMs: 1.0,
    maxTxFlows: Math.max(8, Math.ceil(Math.max(txChannels.length, 4) / 2)),
    maxRxFlows: Math.max(8, Math.ceil(Math.max(rxChannels.length, 4) / 2)),
    txChannels: txWithLevels,
    rxChannels: rxWithLevels,
    subscriptions,
    multicastFlows: [],
    primaryNet: {
      mode: ip.startsWith('169.254.') ? 'DHCP' : 'Static',
      ip,
      subnetMask: ip.startsWith('169.254.') ? '255.255.0.0' : '255.255.255.0',
      gateway: '',
      mac: '00:00:00:00:00:00',
      linkUp: telemetry ? telemetry.primaryLinkUp : true,
      linkSpeedMbps: telemetry ? telemetry.primarySpeedMbps : 1000,
      duplex: telemetry && !telemetry.primaryLinkUp ? 'None' : 'Full',
      rxErrors: telemetry?.rxErrors ?? 0,
      txErrors: telemetry?.txErrors ?? 0,
      crcErrors: telemetry?.crcErrors ?? 0,
      droppedPackets: telemetry?.droppedPackets ?? 0,
    },
    secondaryNet: {
      mode: 'DHCP',
      ip: '',
      subnetMask: '',
      gateway: '',
      mac: '00:00:00:00:00:00',
      linkUp: telemetry?.secondaryLinkUp ?? false,
      linkSpeedMbps: telemetry?.secondarySpeedMbps ?? 0,
      duplex: telemetry?.secondaryLinkUp ? 'Full' : 'None',
      rxErrors: 0,
      txErrors: 0,
      crcErrors: 0,
      droppedPackets: 0,
    },
    clock: {
      preferredLeader: false,
      syncToExternal: false,
      domain: 0,
      ptpVersion: 'PTPv2',
      priority1: 128,
      priority2: 128,
      offsetUs: telemetry?.offsetUs ?? 0,
      jitterUs: telemetry?.jitterUs ?? 0,
      frequencyOffsetPpm: telemetry?.frequencyOffsetPpm ?? 0,
      grandmasterChanges: 0,
    },
    aes67: {
      supported: true,
      enabled: false,
      prefix: '239.69',
      sapIntervalSec: 30,
    },
    security: {
      locked: false,
      pin: '0000',
    },
    identifying: false,
    uptimeHours: telemetry?.uptimeHours ?? 0,
    temperatureC: telemetry?.temperatureC ?? 0,
    latencyHistogram: telemetry?.latencyHistogram ?? [0, 0, 0, 0, 0, 0],
    arcPort: port,
    conmonPort,
    lastSyncAt: nowIso,
    lastSyncStatus: 'ack',
    discoveredVia,
  };

  return {
    ok: true,
    status: 'reply',
    rttMs: nameRes.rttMs,
    device,
    packets,
    note: `Sincronizzato "${resolvedName}" (${ip}) — ${txChannels.length} Tx / ${rxChannels.length} Rx, ${subscriptions.length} sottoscrizioni attive${telemetry ? `, ConMon OK (${telemetry.temperatureC.toFixed(1)}°C)` : ''}.`,
  };
}

app.get('/api/health', (_req, res) => {
  res.json({
    ok: true,
    module: 'dante-control-linux',
    version: APP_VERSION,
    platform: os.platform(),
    arch: os.arch(),
    hostname: os.hostname(),
    release: os.release(),
  });
});

app.get('/api/network/interfaces', (_req, res) => {
  const raw = os.networkInterfaces();
  const interfaces: {
    name: string;
    address: string;
    netmask: string;
    mac: string;
    cidr: string | null;
    family: string;
    internal: boolean;
  }[] = [];

  for (const [name, entries] of Object.entries(raw)) {
    if (!entries) continue;
    for (const entry of entries) {
      if (entry.family === 'IPv4') {
        interfaces.push({
          name,
          address: entry.address,
          netmask: entry.netmask,
          mac: entry.mac,
          cidr: entry.cidr,
          family: entry.family,
          internal: entry.internal,
        });
      }
    }
  }

  res.json({
    hostname: os.hostname(),
    platform: `${os.type()} ${os.release()}`,
    interfaces,
  });
});

app.post('/api/network/scan', async (req, res) => {
  const ifaceRaw = typeof req.body?.interfaceName === 'string' ? req.body.interfaceName : 'eth0';
  const interfaceName = /^[A-Za-z0-9_.:-]{1,20}$/.test(ifaceRaw) ? ifaceRaw : 'eth0';

  const [avahiAvailable, ptp4lAvailable, pipewireAvailable] = await Promise.all([
    commandExists('avahi-browse'),
    commandExists('ptp4l'),
    commandExists('pw-cli'),
  ]);

  const notes: string[] = [];
  let discoveredCount = 0;
  let rawOutput = '';
  let mode: 'live' | 'sandbox' = 'sandbox';

  if (avahiAvailable) {
    try {
      const { stdout } = await execFileAsync(
        'avahi-browse',
        ['-t', '-p', '_netaudio-arc._udp'],
        { timeout: 2500 }
      );
      mode = 'live';
      rawOutput = stdout.trim();
      const lines = rawOutput.split('\n').filter((l) => l.startsWith('+') || l.startsWith('='));
      discoveredCount = lines.length;
      notes.push(
        discoveredCount > 0
          ? `Trovati ${discoveredCount} annunci mDNS _netaudio-arc._udp sulla rete locale.`
          : 'Scansione Avahi completata: nessun dispositivo hardware Dante rilevato su questo segmento LAN.'
      );
    } catch {
      notes.push('Demone Avahi presente ma non attivo o inaccessibile in questo ambiente.');
    }
  } else {
    notes.push(formatMissingHostToolNotes('avahi'));
  }

  if (!ptp4lAvailable) {
    notes.push(formatMissingHostToolNotes('ptp4l'));
  } else {
    notes.push('linuxptp (ptp4l) disponibile per clock sync PTPv2 su Linux.');
  }

  if (!pipewireAvailable) {
    notes.push(formatMissingHostToolNotes('pipewire'));
  } else {
    notes.push('PipeWire rilevato: pronto per bridge AES67 / SAP.');
  }

  res.json({
    mode,
    timestamp: new Date().toISOString(),
    interfaceUsed: interfaceName,
    avahiAvailable,
    ptp4lAvailable,
    pipewireAvailable,
    discoveredCount,
    notes,
    rawOutput: rawOutput || undefined,
  });
});

app.get('/api/presets', (_req, res) => {
  res.json({ presets: readPresets() });
});

app.post('/api/presets', (req, res) => {
  const { name, xml, deviceCount, subscriptionCount } = req.body ?? {};
  if (typeof name !== 'string' || name.trim().length === 0 || name.trim().length > 64) {
    res.status(400).json({ error: 'Nome preset non valido (1-64 caratteri).' });
    return;
  }
  if (typeof xml !== 'string' || !xml.includes('<preset')) {
    res.status(400).json({ error: 'Contenuto XML preset non valido.' });
    return;
  }

  const presets = readPresets();
  const record: PresetRecord = {
    id: `preset-${Date.now()}`,
    name: name.trim(),
    updatedAt: new Date().toISOString(),
    deviceCount: Number.isFinite(Number(deviceCount)) ? Number(deviceCount) : 0,
    subscriptionCount: Number.isFinite(Number(subscriptionCount)) ? Number(subscriptionCount) : 0,
    xml,
  };

  presets.unshift(record);
  writePresets(presets.slice(0, 30));
  res.status(201).json({ preset: record });
});

app.delete('/api/presets/:id', (req, res) => {
  const id = req.params.id;
  const presets = readPresets();
  const next = presets.filter((p) => p.id !== id);
  if (next.length === presets.length) {
    res.status(404).json({ error: 'Preset non trovato.' });
    return;
  }
  writePresets(next);
  res.json({ ok: true });
});

app.post('/api/dante/probe', async (req, res) => {
  const ipRaw = typeof req.body?.ip === 'string' ? req.body.ip.trim() : '';
  if (!isAllowedDanteTargetIp(ipRaw)) {
    res.status(400).json({
      error: 'Indirizzo IPv4 non valido o non consentito (usare LAN privata, link-local 169.254.x.x o 127.0.0.1).',
    });
    return;
  }

  const timeoutMs = clampTimeout(req.body?.timeoutMs, 900);
  const port = clampPort(req.body?.port, 4440);
  const seq = Math.floor(Math.random() * 65535);
  const frame = encodeArcGetDeviceName(seq);
  const result = await sendArcExchange(ipRaw, port, frame, timeoutMs);

  if (result.status === 'reply' && result.rxBuf) {
    const decodedName = decodeArcDeviceNameReply(result.rxBuf);
    res.json({
      status: 'reply',
      targetIp: ipRaw,
      port,
      rttMs: result.rttMs,
      txHex: result.txHex,
      rxHex: result.rxHex,
      decodedName,
      note: decodedName
        ? `Risposta ARC ricevuta da "${decodedName}" in ${result.rttMs ?? 0} ms.`
        : `Risposta UDP ricevuta (${result.rxBuf.length} byte) in ${result.rttMs ?? 0} ms.`,
    });
    return;
  }

  if (result.status === 'timeout') {
    res.json({
      status: 'timeout',
      targetIp: ipRaw,
      port,
      txHex: result.txHex,
      note: `Nessuna risposta ARC su UDP ${ipRaw}:${port} entro ${timeoutMs} ms (nessun hardware Dante raggiungibile da questo host).`,
    });
    return;
  }

  res.json({
    status: 'error',
    targetIp: ipRaw,
    port,
    txHex: result.txHex,
    note: `Errore socket UDP verso ${ipRaw}:${port} (${result.errorMessage || 'errore sconosciuto'}).`,
  });
});

app.post('/api/dante/mdns-browse', async (_req, res) => {
  const result = await browseMdnsRaw('_netaudio-arc._udp.local', 1100);
  res.json({
    status: result.status,
    service: '_netaudio-arc._udp.local',
    multicastAddress: '224.0.0.251:5353',
    queryHex: result.queryHex,
    responses: result.responses,
    discoveredServices: result.services,
    note: result.note,
  });
});

app.post('/api/dante/discover', async (req, res) => {
  const ifaceRaw = typeof req.body?.interfaceName === 'string' ? req.body.interfaceName : 'eth0';
  const interfaceName = /^[A-Za-z0-9_.:-]{1,20}$/.test(ifaceRaw) ? ifaceRaw : 'eth0';

  const [avahiAvailable, ptp4lAvailable, pipewireAvailable] = await Promise.all([
    commandExists('avahi-browse'),
    commandExists('ptp4l'),
    commandExists('pw-cli'),
  ]);

  const notes: string[] = [];
  const packets: PacketTrace[] = [];
  const candidates = new Map<string, { svc: DiscoveredMdnsService; via: 'avahi' | 'mdns-raw' }>();
  let rawOutput = '';
  let mode: 'live' | 'sandbox' = 'sandbox';

  if (avahiAvailable) {
    try {
      const { stdout } = await execFileAsync(
        'avahi-browse',
        ['-rt', '-p', '_netaudio-arc._udp'],
        { timeout: 3000 }
      );
      mode = 'live';
      rawOutput = stdout.trim();
      const parsed = parseAvahiBrowseOutput(rawOutput);
      for (const svc of parsed) {
        if (svc.ip && isAllowedDanteTargetIp(svc.ip)) {
          candidates.set(svc.ip, { svc, via: 'avahi' });
        }
      }
      notes.push(
        parsed.length > 0
          ? `Avahi ha rilevato ${parsed.length} servizi _netaudio-arc._udp.`
          : 'Avahi attivo: nessun annuncio Dante ricevuto su questa LAN.'
      );
    } catch {
      notes.push('Demone Avahi non attivo o non accessibile in questo ambiente.');
    }
  } else {
    notes.push(
      isWindowsPlatform()
        ? formatMissingHostToolNotes('avahi')
        : 'avahi-utils non installato: eseguita query multicast mDNS raw RFC-6762 su 224.0.0.251:5353.'
    );
  }

  // Always run raw mDNS query too (works even without avahi-daemon)
  const rawMdns = await browseMdnsRaw('_netaudio-arc._udp.local', 1100);
  packets.push(
    makePacketTrace(
      'TX',
      'mDNS',
      5353,
      '224.0.0.251:5353',
      'PTR_QUERY',
      rawMdns.queryBytes,
      `Query mDNS PTR _netaudio-arc._udp.local (${rawMdns.services.length} nodi decodificati)`
    )
  );
  if (rawMdns.status === 'ok') mode = 'live';
  for (const svc of rawMdns.services) {
    if (svc.ip && isAllowedDanteTargetIp(svc.ip) && !candidates.has(svc.ip)) {
      candidates.set(svc.ip, { svc, via: 'mdns-raw' });
    }
  }
  notes.push(rawMdns.note);

  // Local AES67 Virtual Soundcard discovery (HTTP, works even if its ARC bridge is off)
  const devices: Array<Record<string, unknown>> = [];
  const localProbe = await probeLocalVirtualSoundcard(750);
  let localSoundcardDetected = false;
  if (localProbe.ok && localProbe.status) {
    const localBuilt = buildLocalSoundcardDevice(localProbe, packets);
    devices.push(localBuilt.device);
    notes.push(localBuilt.note);
    localSoundcardDetected = true;
  } else {
    notes.push(localProbe.note);
  }

  // Interrogate up to 24 discovered devices over UDP 4440
  const entries = Array.from(candidates.entries())
    .filter(([ip]) => !(localSoundcardDetected && ip.startsWith('127.')))
    .slice(0, 24);
  for (const [ip, entry] of entries) {
    const port = clampPort(entry.svc.port, 4440);
    const sync = await interrogateDanteDevice(ip, port, entry.svc, entry.via, 8700, 'low');
    packets.push(...sync.packets);
    if (sync.ok && sync.device) {
      devices.push(sync.device);
      notes.push(sync.note);
    } else {
      notes.push(sync.note);
    }
  }

  res.json({
    mode,
    timestamp: new Date().toISOString(),
    interfaceUsed: interfaceName,
    avahiAvailable,
    ptp4lAvailable,
    pipewireAvailable,
    discoveredCount: devices.length,
    localSoundcardDetected,
    devices,
    packets,
    notes,
    rawOutput: rawOutput || undefined,
  });
});

app.post('/api/dante/local-soundcard', async (_req, res) => {
  const packets: PacketTrace[] = [];
  const probe = await probeLocalVirtualSoundcard(900);
  if (!probe.ok || !probe.status) {
    res.json({
      ok: false,
      status: 'not-found',
      packets,
      note: probe.note,
    });
    return;
  }
  const built = buildLocalSoundcardDevice(probe, packets);
  res.json({
    ok: true,
    status: 'found',
    baseUrl: probe.baseUrl,
    version: probe.version,
    running: built.running,
    arcBridgeActive: Boolean(probe.status.arcBridgeActive),
    conmonBridgeActive: Boolean(probe.status.conmonBridgeActive),
    device: built.device,
    packets,
    note: built.note,
  });
});

app.post('/api/dante/subnet-scan', async (req, res) => {
  const cidrRaw = typeof req.body?.cidr === 'string' ? req.body.cidr.trim() : '';
  const expanded = expandAllowedSubnetTargets(cidrRaw);
  if (!expanded.ok) {
    res.status(400).json({ error: expanded.error });
    return;
  }

  const port = clampPort(req.body?.port, 4440);
  const conmonPort = clampPort(req.body?.conmonPort, 8700);
  const rawTimeout = Number(req.body?.timeoutMs);
  const timeoutMs = Number.isFinite(rawTimeout)
    ? Math.min(1000, Math.max(80, Math.round(rawTimeout)))
    : 220;
  const includeMdns = req.body?.includeMdns !== false;
  const includeUnresponsive = req.body?.includeUnresponsive === true;

  const startedAt = Date.now();
  const notes: string[] = [];
  const packets: PacketTrace[] = [];
  const MAX_PACKET_TRACES = 60;
  const pushTrace = (trace: PacketTrace) => {
    if (packets.length < MAX_PACKET_TRACES) packets.push(trace);
  };

  const mdnsByIp = new Map<string, { svc: DiscoveredMdnsService; via: 'avahi' | 'mdns-raw' }>();

  if (includeMdns) {
    const avahiAvailable = await commandExists('avahi-browse');
    const [avahiRes, rawMdns] = await Promise.all([
      avahiAvailable
        ? execFileAsync('avahi-browse', ['-rt', '-p', '_netaudio-arc._udp'], { timeout: 2200 })
            .then(({ stdout }) => ({ ok: true as const, services: parseAvahiBrowseOutput(stdout.trim()) }))
            .catch(() => ({ ok: false as const, services: [] as DiscoveredMdnsService[] }))
        : Promise.resolve({ ok: false as const, services: [] as DiscoveredMdnsService[] }),
      browseMdnsRaw('_netaudio-arc._udp.local', 900),
    ]);

    if (avahiRes.ok) {
      for (const svc of avahiRes.services) {
        if (svc.ip && isAllowedDanteTargetIp(svc.ip)) {
          mdnsByIp.set(svc.ip, { svc, via: 'avahi' });
        }
      }
      notes.push(`Avahi: ${avahiRes.services.length} annunci _netaudio-arc._udp rilevati.`);
    } else if (!avahiAvailable) {
      notes.push(
        isWindowsPlatform()
          ? formatMissingHostToolNotes('avahi')
          : 'avahi-utils non installato: usata query multicast mDNS raw RFC-6762 (224.0.0.251:5353).'
      );
    } else {
      notes.push('Demone Avahi non raggiungibile durante la scansione subnet.');
    }

    pushTrace(
      makePacketTrace(
        'TX',
        'mDNS',
        5353,
        '224.0.0.251:5353',
        'PTR_QUERY',
        rawMdns.queryBytes,
        `Subnet scan mDNS PTR _netaudio-arc._udp.local (${rawMdns.services.length} nodi)`
      )
    );
    for (const svc of rawMdns.services) {
      if (svc.ip && isAllowedDanteTargetIp(svc.ip) && !mdnsByIp.has(svc.ip)) {
        mdnsByIp.set(svc.ip, { svc, via: 'mdns-raw' });
      }
    }
    if (rawMdns.services.length > 0) {
      notes.push(`mDNS raw: ${rawMdns.services.length} servizi decodificati.`);
    }
  }

  const targets = expanded.targets;
  const targetSet = new Set(targets);
  const results: SubnetDiscoveryRecord[] = [];
  const CONCURRENCY = 24;
  let nextIndex = 0;
  let seqCounter = Math.floor(Math.random() * 50000) + 1;
  const allocSeq = () => {
    seqCounter = (seqCounter + 1) & 0xffff;
    return seqCounter === 0 ? 1 : seqCounter;
  };

  const probeHost = async (ip: string) => {
    const mdnsEntry = mdnsByIp.get(ip);
    const arcTargetPort = mdnsEntry ? clampPort(mdnsEntry.svc.port, port) : port;
    const targetLabel = `${ip}:${arcTargetPort}`;
    const frame = encodeArcGetDeviceName(allocSeq());
    const exchange = await sendArcExchange(ip, arcTargetPort, frame, timeoutMs, 'low');
    const nowIso = new Date().toISOString();

    if (exchange.status === 'reply' && exchange.rxBuf) {
      const header = decodeArcHeader(exchange.rxBuf);
      if (header.valid) {
        const isAck = header.statusCode === 0x0000 || header.statusCode === 0x0001;
        const decodedName = decodeArcDeviceNameReply(exchange.rxBuf);
        const deviceName =
          decodedName ||
          mdnsEntry?.svc.instanceName ||
          `Dante-${ip.split('.').pop() || 'Node'}`;

        let txCount: number | undefined;
        let rxCount: number | undefined;
        let conmonOnline: boolean | undefined;

        if (isAck) {
          const secondaryTimeout = Math.min(350, Math.max(180, timeoutMs));
          const [countExchange, conmonExchange] = await Promise.all([
            sendArcExchange(ip, arcTargetPort, encodeArcGetChannelCount(allocSeq()), secondaryTimeout, 'low'),
            sendArcExchange(ip, conmonPort, encodeConMonTelemetryRequest(allocSeq()), 200, 'low'),
          ]);

          if (countExchange.status === 'reply' && countExchange.rxBuf) {
            const counts = decodeArcChannelCountReply(countExchange.rxBuf);
            if (counts) {
              txCount = counts.txCount;
              rxCount = counts.rxCount;
            }
          }

          if (conmonExchange.status === 'reply' && conmonExchange.rxBuf) {
            conmonOnline = Boolean(decodeConMonTelemetryReply(conmonExchange.rxBuf));
          } else {
            conmonOnline = false;
          }
        }

        pushTrace(
          makePacketTrace(
            'TX',
            'ARC',
            arcTargetPort,
            targetLabel,
            'GET_DEVICE_NAME',
            frame,
            `Subnet probe GET_DEVICE_NAME → ${targetLabel}`
          )
        );
        pushTrace(
          makePacketTrace(
            'RX',
            'ARC',
            arcTargetPort,
            targetLabel,
            isAck ? 'GET_DEVICE_NAME_REPLY' : 'ARC_NACK',
            exchange.rxBuf,
            isAck
              ? `${deviceName} (${exchange.rttMs ?? 0} ms)`
              : `Risposta ARC NACK 0x${header.statusCode.toString(16).padStart(4, '0')}`
          )
        );

        results.push({
          ip,
          deviceName,
          status: isAck ? 'online' : 'nack',
          discoveredVia: mdnsEntry?.via ?? 'subnet-arc',
          rttMs: exchange.rttMs,
          arcPort: arcTargetPort,
          conmonOnline,
          txCount,
          rxCount,
          manufacturer: mdnsEntry?.svc.txt.mf,
          model: mdnsEntry?.svc.txt.model || mdnsEntry?.svc.txt.prod_name,
          lastSeenAt: nowIso,
          detail: isAck
            ? `Risposta ARC ACK${conmonOnline ? ' · ConMon attivo' : ''}`
            : `Risposta ARC non-ACK (0x${header.statusCode.toString(16).padStart(4, '0')})`,
        });
        return;
      }
    }

    if (mdnsEntry) {
      results.push({
        ip,
        deviceName: mdnsEntry.svc.instanceName || `Dante-${ip.split('.').pop() || 'Node'}`,
        status: 'mdns_only',
        discoveredVia: mdnsEntry.via,
        arcPort: arcTargetPort,
        conmonOnline: false,
        manufacturer: mdnsEntry.svc.txt.mf,
        model: mdnsEntry.svc.txt.model || mdnsEntry.svc.txt.prod_name,
        lastSeenAt: nowIso,
        detail: `Annunciato via ${mdnsEntry.via}, nessuna risposta ARC su UDP ${arcTargetPort}.`,
      });
      return;
    }

    if (includeUnresponsive) {
      const isErr = exchange.status === 'error';
      results.push({
        ip,
        deviceName: '—',
        status: isErr ? 'error' : 'timeout',
        discoveredVia: 'subnet-arc',
        arcPort: arcTargetPort,
        lastSeenAt: nowIso,
        detail: isErr
          ? exchange.errorMessage || 'Errore socket UDP'
          : `Nessuna risposta ARC entro ${timeoutMs} ms`,
      });
    }
  };

  const workers = Array.from({ length: Math.min(CONCURRENCY, targets.length) }, async () => {
    while (nextIndex < targets.length) {
      const idx = nextIndex++;
      await probeHost(targets[idx]);
    }
  });
  await Promise.all(workers);

  // Append note if mDNS reported devices outside the scanned CIDR
  const outsideMdnsIps = Array.from(mdnsByIp.keys()).filter((ip) => !targetSet.has(ip));
  if (outsideMdnsIps.length > 0) {
    notes.push(
      `mDNS ha visto ${outsideMdnsIps.length} nodi fuori da ${expanded.cidr}: ${outsideMdnsIps.slice(0, 6).join(', ')}.`
    );
  }

  const sorted = sortDiscoveryResults(results);
  const onlineCount = sorted.filter((r) => r.status === 'online').length;
  const mdnsCount = sorted.filter((r) => r.status === 'mdns_only').length;
  const durationMs = Date.now() - startedAt;

  notes.unshift(
    `Scansionati ${targets.length} host in ${expanded.cidr} (UDP ${port}) in ${durationMs} ms: ${onlineCount} online, ${mdnsCount} solo mDNS.`
  );

  res.json({
    cidr: expanded.cidr,
    scannedHosts: targets.length,
    onlineCount,
    mdnsCount,
    durationMs,
    timestamp: new Date().toISOString(),
    results: sorted,
    packets,
    notes,
  });
});

app.post('/api/dante/sync-device', async (req, res) => {
  const ipRaw = typeof req.body?.ip === 'string' ? req.body.ip.trim() : '';
  if (!isAllowedDanteTargetIp(ipRaw)) {
    res.status(400).json({
      error: 'Indirizzo IPv4 non valido o non consentito (LAN privata, link-local 169.254.x.x o 127.0.0.1).',
    });
    return;
  }
  const port = clampPort(req.body?.port, 4440);
  const conmonPort = clampPort(req.body?.conmonPort, 8700);
  if (ipRaw.startsWith('127.')) {
    const packets: PacketTrace[] = [];
    const probe = await probeLocalVirtualSoundcard(900);
    if (probe.ok && probe.status) {
      const built = buildLocalSoundcardDevice(probe, packets);
      const device = built.device as Record<string, unknown>;
      device.arcPort = port;
      device.conmonPort = conmonPort;
      res.json({
        ok: true,
        status: 'reply',
        rttMs: 0,
        device,
        packets,
        note: built.note,
      });
      return;
    }
  }
  const result = await interrogateDanteDevice(ipRaw, port, undefined, 'udp-ip', conmonPort);
  res.json(result);
});

app.post('/api/dante/telemetry', async (req, res) => {
  const ipRaw = typeof req.body?.ip === 'string' ? req.body.ip.trim() : '';
  if (!isAllowedDanteTargetIp(ipRaw)) {
    res.status(400).json({
      error: 'Indirizzo IPv4 non valido o non consentito per telemetria ConMon.',
    });
    return;
  }
  const port = clampPort(req.body?.port ?? req.body?.conmonPort, 8700);
  const timeoutMs = clampTimeout(req.body?.timeoutMs, 550);
  const seq = Math.floor(Math.random() * 65535);
  const frame = encodeConMonTelemetryRequest(seq);
  const result = await sendArcExchange(ipRaw, port, frame, timeoutMs, 'low');

  if (result.status === 'reply' && result.rxBuf) {
    const telemetry = decodeConMonTelemetryReply(result.rxBuf);
    if (!telemetry) {
      res.json({
        status: 'invalid',
        targetIp: ipRaw,
        port,
        rttMs: result.rttMs,
        rxHex: result.rxHex,
        note: `Risposta UDP ricevuta su ${ipRaw}:${port} ma formato ConMon non riconosciuto.`,
      });
      return;
    }
    res.json({
      status: 'ok',
      targetIp: ipRaw,
      port,
      rttMs: result.rttMs,
      telemetry,
      rxHex: result.rxHex,
      note: `Telemetria ConMon ricevuta da ${ipRaw}:${port} (${result.rttMs ?? 0} ms).`,
    });
    return;
  }

  res.json({
    status: result.status,
    targetIp: ipRaw,
    port,
    note:
      result.status === 'timeout'
        ? `Nessuna risposta ConMon su ${ipRaw}:${port} entro ${timeoutMs} ms.`
        : `Errore socket ConMon verso ${ipRaw}:${port}: ${result.errorMessage || 'errore'}.`,
  });
});

app.post('/api/dante/arc-send', async (req, res) => {
  const ipRaw = typeof req.body?.targetIp === 'string' ? req.body.targetIp.trim() : '';
  if (!isAllowedDanteTargetIp(ipRaw)) {
    res.status(400).json({
      error: 'Indirizzo IPv4 destinazione non valido o non consentito.',
    });
    return;
  }

  const port = clampPort(req.body?.port, 4440);
  const timeoutMs = clampTimeout(req.body?.timeoutMs, 800);
  const seq = Number.isInteger(req.body?.sequenceId)
    ? Number(req.body.sequenceId) & 0xffff
    : Math.floor(Math.random() * 65535);
  const cmd = req.body?.command;
  if (!cmd || typeof cmd !== 'object' || typeof cmd.type !== 'string') {
    res.status(400).json({ error: 'Comando ARC mancante o non valido.' });
    return;
  }

  let frame: Uint8Array;
  let opcodeName: string;
  let summary: string;

  switch (cmd.type) {
    case 'add_subscription': {
      const rxCh = Number(cmd.rxChannelId);
      const txLabel = typeof cmd.txChannelLabel === 'string' ? cmd.txChannelLabel.trim() : '';
      const txDev = typeof cmd.txDeviceName === 'string' ? cmd.txDeviceName.trim() : '';
      if (!Number.isInteger(rxCh) || rxCh < 1 || rxCh > 512) {
        res.status(400).json({ error: 'Canale Rx non valido (1–512).' });
        return;
      }
      if (!isValidDanteLabel(txLabel) || !isValidDanteLabel(txDev)) {
        res.status(400).json({ error: 'Etichetta canale o nome dispositivo non valido (1–31 caratteri, senza @).' });
        return;
      }
      frame = encodeArcAddSubscription(seq, rxCh, txLabel, txDev);
      opcodeName = 'ADD_SUBSCRIPTION';
      summary = `ADD_SUBSCRIPTION Rx#${rxCh} ← ${txLabel}@${txDev}`;
      break;
    }
    case 'clear_subscription': {
      const rxCh = Number(cmd.rxChannelId);
      if (!Number.isInteger(rxCh) || rxCh < 1 || rxCh > 512) {
        res.status(400).json({ error: 'Canale Rx non valido (1–512).' });
        return;
      }
      frame = encodeArcClearSubscription(seq, rxCh);
      opcodeName = 'CLEAR_SUBSCRIPTION';
      summary = `CLEAR_SUBSCRIPTION Rx#${rxCh}`;
      break;
    }
    case 'set_device_name': {
      const newName = typeof cmd.newName === 'string' ? cmd.newName.trim() : '';
      if (!isValidDanteLabel(newName) || newName.includes('.')) {
        res.status(400).json({ error: 'Nome dispositivo non valido (1–31 caratteri, senza @ o punti).' });
        return;
      }
      frame = encodeArcSetDeviceName(seq, newName);
      opcodeName = 'SET_DEVICE_NAME';
      summary = `SET_DEVICE_NAME "${newName}"`;
      break;
    }
    case 'set_tx_channel_name': {
      const chId = Number(cmd.channelId);
      const newLabel = typeof cmd.newLabel === 'string' ? cmd.newLabel.trim() : '';
      if (!Number.isInteger(chId) || chId < 1 || chId > 512 || !isValidDanteLabel(newLabel)) {
        res.status(400).json({ error: 'Parametri rinomina canale Tx non validi.' });
        return;
      }
      frame = encodeArcSetTxChannelName(seq, chId, newLabel);
      opcodeName = 'SET_TX_CHANNEL_NAME';
      summary = `SET_TX_CHANNEL_NAME Ch#${chId} = "${newLabel}"`;
      break;
    }
    case 'set_rx_channel_name': {
      const chId = Number(cmd.channelId);
      const newLabel = typeof cmd.newLabel === 'string' ? cmd.newLabel.trim() : '';
      if (!Number.isInteger(chId) || chId < 1 || chId > 512 || !isValidDanteLabel(newLabel)) {
        res.status(400).json({ error: 'Parametri rinomina canale Rx non validi.' });
        return;
      }
      frame = encodeArcSetRxChannelName(seq, chId, newLabel);
      opcodeName = 'SET_RX_CHANNEL_NAME';
      summary = `SET_RX_CHANNEL_NAME Ch#${chId} = "${newLabel}"`;
      break;
    }
    case 'set_sample_rate': {
      const sr = Number(cmd.sampleRate);
      if (!(ALLOWED_SAMPLE_RATES as readonly number[]).includes(sr)) {
        res.status(400).json({ error: 'Sample rate non supportato.' });
        return;
      }
      frame = encodeArcSetSampleRate(seq, sr);
      opcodeName = 'SET_SAMPLE_RATE';
      summary = `SET_SAMPLE_RATE ${sr} Hz`;
      break;
    }
    case 'set_encoding': {
      const enc = typeof cmd.encoding === 'string' ? cmd.encoding : '';
      if (!(ALLOWED_ENCODINGS as readonly string[]).includes(enc)) {
        res.status(400).json({ error: 'Encoding audio non supportato (PCM16/PCM24/PCM32).' });
        return;
      }
      frame = encodeArcSetEncoding(seq, enc as 'PCM16' | 'PCM24' | 'PCM32');
      opcodeName = 'SET_ENCODING';
      summary = `SET_ENCODING ${enc}`;
      break;
    }
    case 'set_latency': {
      const lat = Number(cmd.latencyMs);
      if (!(ALLOWED_LATENCIES_MS as readonly number[]).includes(lat)) {
        res.status(400).json({ error: 'Valore latenza non supportato (0.15/0.25/0.5/1/2/5 ms).' });
        return;
      }
      frame = encodeArcSetLatency(seq, lat);
      opcodeName = 'SET_LATENCY';
      summary = `SET_LATENCY ${lat} ms`;
      break;
    }
    case 'set_clock_config': {
      // Validazione stretta: un dominio/priorita' fuori range o non valido deve essere rifiutato (HTTP 400)
      // e non silenziosamente "clampato" a un valore diverso da quello richiesto.
      if (
        cmd.preferredLeader !== undefined &&
        typeof cmd.preferredLeader !== 'boolean'
      ) {
        res.status(400).json({ error: 'Parametro preferredLeader non valido (booleano).' });
        return;
      }
      if (
        cmd.syncToExternal !== undefined &&
        typeof cmd.syncToExternal !== 'boolean'
      ) {
        res.status(400).json({ error: 'Parametro syncToExternal non valido (booleano).' });
        return;
      }
      let domain = 0;
      if (cmd.domain !== undefined && cmd.domain !== null) {
        const domNum = Number(cmd.domain);
        if (!Number.isInteger(domNum) || domNum < 0 || domNum > 127) {
          res.status(400).json({ error: 'Dominio PTP non valido (intero 0-127).' });
          return;
        }
        domain = domNum;
      }
      let priority1 = 128;
      if (cmd.priority1 !== undefined && cmd.priority1 !== null) {
        const prioNum = Number(cmd.priority1);
        if (!Number.isInteger(prioNum) || prioNum < 0 || prioNum > 255) {
          res.status(400).json({ error: 'Priorita\' PTP priority1 non valida (intero 0-255).' });
          return;
        }
        priority1 = prioNum;
      }
      const preferredLeader = cmd.preferredLeader === true;
      const syncToExternal = cmd.syncToExternal === true;
      frame = encodeArcSetClockConfig(seq, preferredLeader, syncToExternal, domain, priority1);
      opcodeName = 'SET_CLOCK_CONFIG';
      summary = `SET_CLOCK_CONFIG Pref=${preferredLeader ? 'ON' : 'OFF'} Ext=${syncToExternal ? 'ON' : 'OFF'} D${domain}`;
      break;
    }
    case 'set_aes67': {
      const enabled = Boolean(cmd.enabled);
      const prefix = typeof cmd.prefix === 'string' && cmd.prefix.trim() ? cmd.prefix.trim() : '239.69';
      if (!isAllowedAes67Prefix(prefix)) {
        res.status(400).json({ error: 'Prefisso AES67 non valido (formato 239.x).' });
        return;
      }
      frame = encodeArcSetAes67Config(seq, enabled, prefix);
      opcodeName = 'SET_AES67_CONFIG';
      summary = `SET_AES67_CONFIG ${enabled ? 'ON' : 'OFF'} (${prefix}.x.x)`;
      break;
    }
    case 'add_multicast_flow': {
      const address = typeof cmd.address === 'string' ? cmd.address.trim() : '';
      const flowPort = clampPort(cmd.port, 4321);
      const chIds: number[] = Array.isArray(cmd.channelIds)
        ? cmd.channelIds.map(Number).filter((n: number) => Number.isInteger(n) && n >= 1 && n <= 512)
        : [];
      if (!isAllowedMulticastIpv4(address) || chIds.length === 0 || chIds.length > 8) {
        res.status(400).json({ error: 'Flusso multicast non valido (indirizzo 239.x.x.x e 1–8 canali).' });
        return;
      }
      const isAes67 = Boolean(cmd.isAes67);
      frame = encodeArcAddMulticastFlow(seq, address, flowPort, chIds, isAes67);
      opcodeName = 'ADD_MULTICAST_FLOW';
      summary = `ADD_MULTICAST_FLOW ${address}:${flowPort} [${chIds.join(',')}]`;
      break;
    }
    case 'delete_multicast_flow': {
      const address = typeof cmd.address === 'string' ? cmd.address.trim() : '';
      if (!isAllowedMulticastIpv4(address)) {
        res.status(400).json({ error: 'Indirizzo multicast non valido (239.x.x.x).' });
        return;
      }
      frame = encodeArcDeleteMulticastFlow(seq, address);
      opcodeName = 'DELETE_MULTICAST_FLOW';
      summary = `DELETE_MULTICAST_FLOW ${address}`;
      break;
    }
    case 'set_network_config': {
      const iface = cmd.iface === 'secondary' ? 'secondary' : 'primary';
      const mode = cmd.mode === 'DHCP' ? 'DHCP' : 'Static';
      const ipCfg = typeof cmd.ip === 'string' ? cmd.ip.trim() : '';
      const maskCfg = typeof cmd.subnetMask === 'string' ? cmd.subnetMask.trim() : '255.255.255.0';
      const gwCfg = typeof cmd.gateway === 'string' ? cmd.gateway.trim() : '';
      if (mode === 'Static' && (!isAllowedDanteTargetIp(ipCfg) || !isStrictIpv4(maskCfg) || (gwCfg && !isStrictIpv4(gwCfg)))) {
        res.status(400).json({ error: 'Configurazione IPv4 statica non valida.' });
        return;
      }
      frame = encodeArcSetNetworkConfig(seq, iface, mode === 'DHCP', ipCfg, maskCfg, gwCfg);
      opcodeName = 'SET_NETWORK_CONFIG';
      summary = `SET_NETWORK_CONFIG ${iface} ${mode}${mode === 'Static' ? ` ${ipCfg}` : ''}`;
      break;
    }
    case 'set_switch_mode': {
      const mode = cmd.mode === 'Redundant' ? 'Redundant' : 'Switched';
      frame = encodeArcSetSwitchMode(seq, mode);
      opcodeName = 'SET_SWITCH_MODE';
      summary = `SET_SWITCH_MODE ${mode}`;
      break;
    }
    case 'set_identify': {
      const enabled = Boolean(cmd.enabled);
      frame = encodeArcSetIdentify(seq, enabled);
      opcodeName = 'SET_IDENTIFY';
      summary = `SET_IDENTIFY ${enabled ? 'ON' : 'OFF'}`;
      break;
    }
    case 'set_device_lock': {
      const locked = Boolean(cmd.locked);
      const pin = typeof cmd.pin === 'string' ? cmd.pin.trim() : '0000';
      if (!isValidPin(pin)) {
        res.status(400).json({ error: 'PIN non valido (esattamente 4 cifre).' });
        return;
      }
      frame = encodeArcSetDeviceLock(seq, locked, pin);
      opcodeName = 'SET_DEVICE_LOCK';
      summary = `SET_DEVICE_LOCK ${locked ? 'LOCKED' : 'UNLOCKED'}`;
      break;
    }
    default:
      res.status(400).json({ error: `Comando ARC non supportato: ${cmd.type}` });
      return;
  }

  const result = await sendArcExchange(ipRaw, port, frame, timeoutMs);
  if (result.status === 'reply' && result.rxBuf) {
    const hdr = decodeArcHeader(result.rxBuf);
    const ack = hdr.valid && (hdr.statusCode === 0x0000 || hdr.statusCode === 0x0001);
    res.json({
      status: ack ? 'ack' : 'nack',
      targetIp: ipRaw,
      port,
      opcodeName,
      statusCode: hdr.statusCode,
      rttMs: result.rttMs,
      txHex: result.txHex,
      rxHex: result.rxHex,
      summary,
      note: ack
        ? `ACK da ${ipRaw}:${port} per ${opcodeName} (${result.rttMs ?? 0} ms).`
        : hdr.statusCode === 0x0002
          ? `NACK (comando non supportato, stato 0x0002) da ${ipRaw}:${port} per ${opcodeName}.`
          : `Dispositivo ${ipRaw}:${port} ha rifiutato ${opcodeName} con stato 0x${hdr.statusCode.toString(16).padStart(4, '0')}.`,
    });
    return;
  }

  if (result.status === 'timeout') {
    res.json({
      status: 'timeout',
      targetIp: ipRaw,
      port,
      opcodeName,
      txHex: result.txHex,
      summary,
      note: `Nessuna risposta UDP da ${ipRaw}:${port} per ${opcodeName} entro ${timeoutMs} ms.`,
    });
    return;
  }

  res.json({
    status: 'error',
    targetIp: ipRaw,
    port,
    opcodeName,
    txHex: result.txHex,
    summary,
    note: `Errore invio UDP verso ${ipRaw}:${port}: ${result.errorMessage || 'errore socket'}.`,
  });
});

async function startServer() {
  if (!isProduction) {
    const { createServer: createViteServer } = await import('vite');
    const vite = await createViteServer({
      server: { middlewareMode: true },
      appType: 'spa',
    });
    app.use(vite.middlewares);
  } else {
    const distDir = path.resolve(__dirname, 'dist');
    app.use(express.static(distDir));
    // Express 5 (path-to-regexp v8) vuole la wildcard con un nome: '*' non e' piu' un path
    // valido e lancia all'avvio. '/{*splat}' cattura anche la radice, '/*splat' no.
    app.get('/{*splat}', (req, res) => {
      if (req.path.startsWith('/api/')) {
        res.status(404).json({ error: 'Endpoint API non trovato.' });
        return;
      }
      res.sendFile(path.join(distDir, 'index.html'));
    });
  }

  const httpServer = app.listen(PORT, '0.0.0.0', () => {
    console.log(`Dante Control Linux server listening on http://localhost:${PORT} (ws: /ws/live)`);
  });
  liveWsHub = attachLiveWebSocket(httpServer);
  controllerHttpServer = httpServer;

  const gracefulExit = () => {
    liveWsHub?.close();
    httpServer.close(() => process.exit(0));
    httpServer.closeAllConnections?.();
  };
  process.once('SIGINT', gracefulExit);
  process.once('SIGTERM', gracefulExit);
}

startServer().catch((err) => {
  console.error('Failed to start server:', err);
  process.exit(1);
});
