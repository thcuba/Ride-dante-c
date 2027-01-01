/**
 * Live Linux/Node.js Virtual Soundcard engine with real AES67 (RTP L16/L24, SAP/SDP UDP 9875)
 * and optional Dante ARC (UDP 4440) / ConMon (UDP 8700) compatibility bridge.
 */

import dgram from 'dgram';
import fs from 'fs';
import os from 'os';
import path from 'path';
import { execFile } from 'child_process';
import { promisify } from 'util';
import {
  canInspectProcModules,
  commandExistsOnPlatform,
  isWindowsPlatform,
} from './internal/platformLite.ts';
import {
  AES67_ALLOWED_ENCODINGS,
  AES67_ALLOWED_PACKET_TIMES_MS,
  AES67_ALLOWED_SAMPLE_RATES,
  AES67_ALLOWED_SIGNAL_SOURCES,
  AES67_SAP_MULTICAST_ADDR,
  AES67_SAP_PORT,
  ASIO_ALLOWED_BRIDGE_MODES,
  ASIO_ALLOWED_BUFFER_SIZES,
  ASIO_ALLOWED_FORMATS,
  bytesPerSample,
  createDefaultAsioConfig,
  createDefaultVirtualSoundcardConfig,
  decodeRtpAudioPacket,
  decodeRtpPayloadToFloat32,
  decodeSapAnnouncementPacket,
  encodeRtpAudioPacket,
  encodeSapAnnouncementPacket,
  estimatedAes67BitrateMbps,
  generateAes67SessionSdp,
  generatePcmFrameSamples,
  hashStringToMsgId,
  isAllowedAes67StreamIp,
  isValidAes67SessionName,
  isValidAsioDriverName,
  isValidRtpPort,
  measurePcmPayloadLevels,
  rtpPacketIpSizeBytes,
  rtpSequenceDelta,
  sanitizeInterfaceName,
  samplesPerRtpPacket,
  updateRfc3550JitterUs,
  type Aes67Encoding,
  type Aes67PacketTimeMs,
  type Aes67SampleRate,
  type Aes67SignalSource,
  type AsioBufferSize,
  type AsioClockSource,
  type AsioConfig,
  type AsioHostBridgeMode,
  type AsioSampleFormat,
  type ChannelLevelMeter,
  type DiscoveredAes67Stream,
  type LinuxAudioToolsStatus,
  type VirtualRxStreamConfig,
  type VirtualSoundcardConfig,
  type VirtualStreamStats,
  type VirtualTxStreamConfig,
} from './aes67Engine.ts';
import {
  ARC_OPCODES,
  CONMON_TELEMETRY_OPCODE,
  decodeArcHeader,
  encodeConMonTelemetryReply,
  isAllowedDanteTargetIp,
  isAllowedMulticastIpv4,
  isValidDanteLabel,
  resolveConMonLayout,
} from './internal/danteWireLite.ts';
import { MDNS_DEFAULT_VERSION, MDNS_PORT, MdnsResponder } from './mdnsResponder.ts';

function resolveMdnsPortOverride(): number | undefined {
  const raw = process.env.VSOUNDCARD_MDNS_PORT?.trim();
  if (!raw) return undefined;
  const n = Number(raw);
  return Number.isInteger(n) && n >= 0 && n <= 65535 ? n : undefined;
}

function resolveMdnsVersion(): string {
  const raw = process.env.VSOUNDCARD_APP_VERSION?.trim();
  return raw || MDNS_DEFAULT_VERSION;
}

const METER_REFRESH_INTERVAL_MS = 25; // ~40 Hz studio meter update rate (avoids 1-4 kHz per-packet math)
const RX_STALE_TIMEOUT_MS = 1500; // Decay RX bitrate & meters when sender stops transmitting
const SAP_ENTRY_TTL_MS = 60_000; // Prune unrefreshed SAP announcements after 60 s
const NATIVE_BRIDGE_DEFAULT_RENDER_PORT = 47120;
const NATIVE_BRIDGE_DEFAULT_CAPTURE_PORT = 47121;
const NATIVE_BRIDGE_PAYLOAD_TYPE = 96;
const NATIVE_BRIDGE_MAX_PAYLOAD_BYTES = 1200;

function resolveBridgePort(envKey: string, fallback: number): number {
  const raw = process.env[envKey]?.trim();
  if (!raw) return fallback;
  const n = Number(raw);
  return Number.isInteger(n) && n >= 1024 && n <= 65535 ? n : fallback;
}

/** Coda PCM interleaved a canali fissi: assorbe i blocchi della DAW e li consuma al ritmo del flusso Tx. */
class PcmQueue {
  private readonly channels: number;
  private readonly capacityFrames: number;
  private readonly buf: Float32Array;
  private readFrame = 0;
  private writeFrame = 0;
  private count = 0;

  constructor(channels: number, capacityFrames: number) {
    this.channels = channels;
    this.capacityFrames = capacityFrames;
    this.buf = new Float32Array(Math.max(1, channels) * capacityFrames);
  }

  public push(interleaved: Float32Array, frames: number, srcChannels = this.channels): void {
    const ch = this.channels;
    for (let f = 0; f < frames; f++) {
      const src = f * srcChannels;
      const dst = this.writeFrame * ch;
      for (let c = 0; c < ch; c++) {
        this.buf[dst + c] = c < srcChannels ? (interleaved[src + c] ?? 0) : 0;
      }
      this.writeFrame = (this.writeFrame + 1) % this.capacityFrames;
      if (this.count < this.capacityFrames) {
        this.count++;
      } else {
        this.readFrame = (this.readFrame + 1) % this.capacityFrames;
      }
    }
  }

  public read(frames: number, destChannels: number): Float32Array {
    const dest = new Float32Array(frames * destChannels);
    const n = Math.min(frames, this.count);
    const copyCh = Math.min(this.channels, destChannels);
    for (let f = 0; f < n; f++) {
      const src = this.readFrame * this.channels;
      const dst = f * destChannels;
      for (let c = 0; c < copyCh; c++) dest[dst + c] = this.buf[src + c];
      this.readFrame = (this.readFrame + 1) % this.capacityFrames;
    }
    this.count -= n;
    return dest;
  }
}

interface NativeAsioBridge {
  renderSocket: dgram.Socket;
  captureSocket: dgram.Socket;
  renderPort: number;
  capturePort: number;
  configPath: string;
  configWritten: boolean;
  payload: Aes67Encoding;
  dllInputChannels: number;
  dllOutputChannels: number;
  captureSeq: number;
  captureTs: number;
  captureSsrc: number;
  /** Code PCM per flusso Tx con signalSource 'native_driver', indicizzate per id flusso. */
  renderQueues: Map<string, PcmQueue>;
  /** Primo canale ASIO In per ciascun flusso Rx abilitato, indicizzato per id flusso. */
  rxBaseInputs: Map<string, number>;
  lastRenderAtMs: number;
}

function bridgePayloadForFormat(format: AsioSampleFormat): string {
  if (format === 'ASIOSTInt32LSB') return 'int32';
  if (format === 'ASIOSTFloat32LSB') return 'float32';
  return 'int24';
}

export function resolveSoundcardDataDir(): string {
  const fromEnv = process.env.VSOUNDCARD_DATA_DIR?.trim();
  if (fromEnv) return path.resolve(fromEnv);
  const localAppData = process.env.LOCALAPPDATA?.trim();
  if (localAppData) return path.join(localAppData, 'AES67VirtualSoundcard');
  return path.join(os.homedir(), '.aes67-virtual-soundcard');
}

function resolveAsioSafe(config: VirtualSoundcardConfig): AsioConfig {
  return config.asio ?? createDefaultAsioConfig(config.rxChannels, config.txChannels);
}

/**
 * Migra lo stato salvato dalle versioni precedenti, che usavano il default FlexASIO, al driver
 * ASIO nativo del progetto. Un profilo FlexASIO scelto esplicitamente (driverName diverso dal
 * default "FlexASIO") viene invece preservato.
 */
function migrateLegacyAsioDefaults(config: VirtualSoundcardConfig): VirtualSoundcardConfig {
  const asio = config.asio;
  if (!asio) return config;
  if (asio.bridgeMode !== 'flexasio_wasapi' || asio.driverName.trim().toLowerCase() !== 'flexasio') {
    return config;
  }
  const nativeDefaults = createDefaultAsioConfig(asio.inputChannels, asio.outputChannels);
  return {
    ...config,
    txStreams: config.txStreams.map((s) =>
      s.id === 'tx-aes67-1' && s.signalSource === 'silence' ? { ...s, signalSource: 'native_driver' as const } : s
    ),
    asio: {
      ...asio,
      driverName: nativeDefaults.driverName,
      bridgeMode: nativeDefaults.bridgeMode,
    },
  };
}

interface TxRuntime {
  cfg: VirtualTxStreamConfig;
  socket: dgram.Socket;
  sequenceNumber: number;
  timestamp: number;
  ssrc: number;
  nextSendNs: bigint;
  intervalNs: bigint;
  samplesPerCh: number;
  sessionId: string;
  sdp: string;
  msgIdHash: number;
  genState: { phase: number; b0: number; b1: number; b2: number; seed: number };
  packets: number;
  bytes: number;
  bitrateWindowBytes: number;
  bitrateWindowStartMs: number;
  bitrateMbps: number;
  levels: ChannelLevelMeter[];
  lastPacketMs?: number;
  lastMeterMs: number;
  lastError?: string;
  /** Coda PCM dal bridge ASIO nativo (solo per signalSource === 'native_driver'). */
  nativeQueue?: PcmQueue;
}

interface RxRuntime {
  cfg: VirtualRxStreamConfig;
  socket: dgram.Socket;
  packets: number;
  bytes: number;
  lostPackets: number;
  outOfOrderPackets: number;
  lastSeq: number | null;
  lastSsrc: number | null;
  lastTimestamp: number | null;
  jitterSamples: number;
  transitSamples: number | null;
  jitterUs: number;
  bitrateWindowBytes: number;
  bitrateWindowStartMs: number;
  bitrateMbps: number;
  levels: ChannelLevelMeter[];
  lastPacketMs?: number;
  lastMeterMs: number;
  lastError?: string;
  active: boolean;
  /** Primo canale ASIO In a cui questo flusso Rx viene instradato dal bridge nativo. */
  bridgeBaseInput?: number;
}

export interface VirtualSoundcardStatus {
  running: boolean;
  startedAt: string | null;
  config: VirtualSoundcardConfig;
  sapListening: boolean;
  arcBridgeActive: boolean;
  conmonBridgeActive: boolean;
  /** mDNS responder (_netaudio-arc._udp.local) bound and answering queries. */
  mdnsListening: boolean;
  /** Instance name advertised via mDNS (e.g. `Linux-AES67-VSC._netaudio-arc._udp.local`). */
  mdnsInstanceName: string | null;
  txStats: VirtualStreamStats[];
  rxStats: VirtualStreamStats[];
  discoveredStreams: DiscoveredAes67Stream[];
  warnings: string[];
  linuxTools: LinuxAudioToolsStatus;
  clockState: SoundcardClockState;
  asioDiagnostics: AsioDiagnostics;
  persistedStatePath: string | null;
  arcChannels: {
    deviceName: string;
    txLabels: string[];
    rxLabels: string[];
    subscriptions: Array<{ rxId: number; txChannelLabel: string; txDeviceName: string }>;
  };
}

interface ArcSubscriptionEntry {
  txChannelLabel: string;
  txDeviceName: string;
}

export interface SoundcardClockState {
  /** Il clock di rete e' sempre automatico (PTP IEEE 1588, elezione BMCA). */
  mode: 'automatic_ptp_network';
  ptpDomain: number;
  preferredLeader: boolean;
  syncToExternal: boolean;
  priority1: number;
  /** true solo se uno stack PTP (ptp4l/linuxptp) e' realmente presente e agganciato. */
  ptpStackAvailable: boolean;
  ptpLocked: boolean;
  grandmasterId: string | null;
  offsetUs: number | null;
  note: string;
}

export interface AsioDiagnostics {
  bridgeMode: AsioHostBridgeMode;
  driverName: string;
  driverInstalled: boolean;
  detectedDrivers: string[];
  /** Il bridge ASIO attuale inoltra audio reale della DAW verso AES67 solo se true. */
  audioBridgeImplemented: boolean;
  /** true quando il relay RTP loopback verso dante_vsc_asio.dll e' in ascolto. */
  bridgeActive?: boolean;
  /** Percorso del file di configurazione letto dal driver ASIO nativo (se attivo). */
  bridgeConfigPath?: string | null;
  note: string;
}

interface PersistedSoundcardState {
  schemaVersion: 1;
  config: VirtualSoundcardConfig;
  wasRunning: boolean;
  arcDeviceName: string;
  arcTxLabels: string[];
  arcRxLabels: string[];
  arcSubscriptions: Array<{ rxId: number; txChannelLabel: string; txDeviceName: string }>;
  clockPriority1?: number;
}

let cachedTools: { at: number; data: LinuxAudioToolsStatus } | null = null;

async function hasBinary(name: string): Promise<boolean> {
  return commandExistsOnPlatform(name, 1200);
}

const execFileAsync = promisify(execFile);

const WINEASIO_KNOWN_PATHS = [
  '/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/wineasio64.dll',
  '/usr/lib/wine/x86_64-windows/wineasio64.dll',
  '/usr/lib/x86_64-linux-gnu/wine/wineasio.dll.so',
  '/usr/lib/i386-linux-gnu/wine/i386-windows/wineasio32.dll',
  '/usr/share/wineasio/wineasio64.dll',
];

async function detectWindowsAsioDrivers(): Promise<string[]> {
  if (!isWindowsPlatform()) return [];
  try {
    const { stdout } = await execFileAsync('reg', ['query', 'HKLM\\SOFTWARE\\ASIO'], {
      timeout: 1500,
    });
    const prefix = 'HKEY_LOCAL_MACHINE\\SOFTWARE\\ASIO\\';
    return stdout
      .split(/\r?\n/)
      .map((line) => line.trim())
      .filter((line) => line.toUpperCase().startsWith(prefix.toUpperCase()))
      .map((line) => line.slice(prefix.length).trim())
      .filter((name) => name.length > 0 && name.length <= 80);
  } catch {
    return [];
  }
}

export async function detectLinuxAudioTools(): Promise<LinuxAudioToolsStatus> {
  if (cachedTools && Date.now() - cachedTools.at < 10_000) {
    return cachedTools.data;
  }
  const [pipewire, pwCli, pwJack, pactl, jackd, aplay, arecord, ptp4l, wine, windowsAsioDrivers] =
    await Promise.all([
      hasBinary('pipewire'),
      hasBinary('pw-cli'),
      hasBinary('pw-jack'),
      hasBinary('pactl'),
      hasBinary('jackd'),
      hasBinary('aplay'),
      hasBinary('arecord'),
      hasBinary('ptp4l'),
      hasBinary('wine'),
      detectWindowsAsioDrivers(),
    ]);
  let sndAloopLoaded = false;
  let ravennaLkmLoaded = false;
  if (canInspectProcModules()) {
    try {
      const modules = fs.readFileSync('/proc/modules', 'utf8');
      sndAloopLoaded = /^snd_aloop\b/m.test(modules);
      ravennaLkmLoaded = /MergingRavenna|ravenna_alsa/i.test(modules);
    } catch {
      // /proc/modules may be restricted in sandbox containers
    }
  }
  const wineasioInstalled =
    !isWindowsPlatform() && WINEASIO_KNOWN_PATHS.some((p) => fs.existsSync(p));
  const data: LinuxAudioToolsStatus = {
    pipewire,
    pwCli,
    pwJack,
    pactl,
    jackd,
    aplay,
    arecord,
    ptp4l,
    wine,
    wineasioInstalled,
    sndAloopLoaded,
    ravennaLkmLoaded,
    windowsAsioDrivers,
  };
  cachedTools = { at: Date.now(), data };
  return data;
}

export function validateVirtualSoundcardConfig(raw: unknown): {
  ok: true;
  config: VirtualSoundcardConfig;
} | {
  ok: false;
  error: string;
} {
  if (!raw || typeof raw !== 'object') {
    return { ok: false, error: 'Configurazione Virtual Soundcard non valida.' };
  }
  const input = raw as Record<string, unknown>;
  const deviceName = String(input.deviceName ?? '').trim();
  if (!isValidDanteLabel(deviceName)) {
    return { ok: false, error: 'Nome dispositivo non valido (1-31 caratteri RFC, senza @).' };
  }
  const bindIp = String(input.bindIp ?? '127.0.0.1').trim();
  if (!isAllowedDanteTargetIp(bindIp)) {
    return { ok: false, error: 'Indirizzo IP di bind non consentito (usare LAN privata, link-local o 127.0.0.1).' };
  }
  const interfaceName = sanitizeInterfaceName(input.interfaceName, 'lo');

  const sampleRate = Number(input.sampleRate) as Aes67SampleRate;
  if (!AES67_ALLOWED_SAMPLE_RATES.includes(sampleRate)) {
    return { ok: false, error: 'Sample rate AES67 non valido (ammessi 48000 o 96000 Hz).' };
  }
  const encoding = String(input.encoding) as Aes67Encoding;
  if (!AES67_ALLOWED_ENCODINGS.includes(encoding)) {
    return { ok: false, error: 'Encoding AES67 non valido (ammessi L24 o L16).' };
  }
  const packetTimeMs = Number(input.packetTimeMs) as Aes67PacketTimeMs;
  if (!AES67_ALLOWED_PACKET_TIMES_MS.includes(packetTimeMs)) {
    return { ok: false, error: 'Packet time AES67 non valido (ammessi 0.25 o 1 ms).' };
  }
  const ptpDomain = Number(input.ptpDomain ?? 0);
  if (!Number.isInteger(ptpDomain) || ptpDomain < 0 || ptpDomain > 127) {
    return { ok: false, error: 'Dominio PTPv2 non valido (0-127).' };
  }
  const txChannels = Number(input.txChannels ?? 8);
  const rxChannels = Number(input.rxChannels ?? 8);
  if (!Number.isInteger(txChannels) || txChannels < 1 || txChannels > 32) {
    return { ok: false, error: 'Numero canali Tx non valido (1-32).' };
  }
  if (!Number.isInteger(rxChannels) || rxChannels < 1 || rxChannels > 32) {
    return { ok: false, error: 'Numero canali Rx non valido (1-32).' };
  }
  const sapAnnounceIntervalSec = Math.max(1, Math.min(60, Math.round(Number(input.sapAnnounceIntervalSec ?? 5))));
  // Default ON: il controller deve poter rilevare la soundcard appena avviata.
  // Un false esplicito resta rispettato.
  const danteArcBridge = input.danteArcBridge === undefined ? true : Boolean(input.danteArcBridge);
  const danteArcPort = Number(input.danteArcPort ?? 4440);
  const danteConmonPort = Number(input.danteConmonPort ?? 8700);
  if (!isValidRtpPort(danteArcPort) || !isValidRtpPort(danteConmonPort)) {
    return { ok: false, error: 'Porte ARC/ConMon non valide (1024-65535).' };
  }
  if (danteArcBridge && danteArcPort === danteConmonPort) {
    return { ok: false, error: 'Le porte Dante ARC e ConMon devono essere diverse.' };
  }

  const rawTx = Array.isArray(input.txStreams) ? input.txStreams : [];
  if (rawTx.length > 8) return { ok: false, error: 'Massimo 8 flussi AES67 Tx.' };
  const txStreams: VirtualTxStreamConfig[] = [];
  for (let i = 0; i < rawTx.length; i++) {
    const s = (rawTx[i] ?? {}) as Record<string, unknown>;
    const name = String(s.name ?? '').trim();
    if (!isValidAes67SessionName(name)) {
      return { ok: false, error: `Nome flusso Tx #${i + 1} non valido.` };
    }
    const address = String(s.address ?? '').trim();
    if (!isAllowedAes67StreamIp(address)) {
      return { ok: false, error: `Indirizzo flusso Tx "${name}" non consentito (usare 239.x.x.x o LAN/loopback).` };
    }
    const port = Number(s.port);
    if (!isValidRtpPort(port)) {
      return { ok: false, error: `Porta RTP Tx "${name}" non valida (1024-65535).` };
    }
    const channels = Number(s.channels);
    if (!Number.isInteger(channels) || channels < 1 || channels > 16) {
      return { ok: false, error: `Canali Tx "${name}" non validi (1-16).` };
    }
    const sEnc = String(s.encoding ?? encoding) as Aes67Encoding;
    if (!AES67_ALLOWED_ENCODINGS.includes(sEnc)) {
      return { ok: false, error: `Encoding Tx "${name}" non valido.` };
    }
    const sRate = Number(s.sampleRate ?? sampleRate) as Aes67SampleRate;
    if (!AES67_ALLOWED_SAMPLE_RATES.includes(sRate)) {
      return { ok: false, error: `Sample rate Tx "${name}" non valido.` };
    }
    const sPtime = Number(s.packetTimeMs ?? packetTimeMs) as Aes67PacketTimeMs;
    if (!AES67_ALLOWED_PACKET_TIMES_MS.includes(sPtime)) {
      return { ok: false, error: `Packet time Tx "${name}" non valido.` };
    }
    const pt = Number(s.payloadType ?? 96);
    if (!Number.isInteger(pt) || pt < 96 || pt > 127) {
      return { ok: false, error: `Payload type Tx "${name}" non valido (96-127).` };
    }
    const signalSource = String(s.signalSource ?? 'silence') as Aes67SignalSource;
    if (!AES67_ALLOWED_SIGNAL_SOURCES.includes(signalSource)) {
      return { ok: false, error: `Sorgente segnale Tx "${name}" non valida.` };
    }
    txStreams.push({
      id: String(s.id || `tx-aes67-${i + 1}`).replace(/[^a-zA-Z0-9_-]/g, '').slice(0, 40) || `tx-${i + 1}`,
      name,
      address,
      port,
      channels,
      encoding: sEnc,
      sampleRate: sRate,
      packetTimeMs: sPtime,
      payloadType: pt,
      ptpDomain: Number.isInteger(Number(s.ptpDomain)) ? Math.min(127, Math.max(0, Number(s.ptpDomain))) : ptpDomain,
      signalSource,
      enabled: s.enabled !== false,
    });
  }

  const rawRx = Array.isArray(input.rxStreams) ? input.rxStreams : [];
  if (rawRx.length > 8) return { ok: false, error: 'Massimo 8 flussi AES67 Rx.' };
  const rxStreams: VirtualRxStreamConfig[] = [];
  for (let i = 0; i < rawRx.length; i++) {
    const s = (rawRx[i] ?? {}) as Record<string, unknown>;
    const name = String(s.name ?? '').trim();
    if (!isValidAes67SessionName(name)) {
      return { ok: false, error: `Nome flusso Rx #${i + 1} non valido.` };
    }
    const address = String(s.address ?? '').trim();
    if (!isAllowedAes67StreamIp(address)) {
      return { ok: false, error: `Indirizzo flusso Rx "${name}" non consentito (usare 239.x.x.x o LAN/loopback).` };
    }
    const port = Number(s.port);
    if (!isValidRtpPort(port)) {
      return { ok: false, error: `Porta RTP Rx "${name}" non valida (1024-65535).` };
    }
    const channels = Number(s.channels);
    if (!Number.isInteger(channels) || channels < 1 || channels > 16) {
      return { ok: false, error: `Canali Rx "${name}" non validi (1-16).` };
    }
    const sEnc = String(s.encoding ?? encoding) as Aes67Encoding;
    if (!AES67_ALLOWED_ENCODINGS.includes(sEnc)) {
      return { ok: false, error: `Encoding Rx "${name}" non valido.` };
    }
    const sRate = Number(s.sampleRate ?? sampleRate) as Aes67SampleRate;
    if (!AES67_ALLOWED_SAMPLE_RATES.includes(sRate)) {
      return { ok: false, error: `Sample rate Rx "${name}" non valido.` };
    }
    const pt = Number(s.payloadType ?? 96);
    if (!Number.isInteger(pt) || pt < 96 || pt > 127) {
      return { ok: false, error: `Payload type Rx "${name}" non valido (96-127).` };
    }
    rxStreams.push({
      id: String(s.id || `rx-aes67-${i + 1}`).replace(/[^a-zA-Z0-9_-]/g, '').slice(0, 40) || `rx-${i + 1}`,
      name,
      address,
      port,
      channels,
      encoding: sEnc,
      sampleRate: sRate,
      payloadType: pt,
      enabled: s.enabled !== false,
    });
  }

  // Optional ASIO compatibility profile
  let asio: AsioConfig = createDefaultAsioConfig(rxChannels, txChannels);
  if (input.asio && typeof input.asio === 'object') {
    const rawAsio = input.asio as Record<string, unknown>;
    const driverName = String(rawAsio.driverName ?? asio.driverName).trim();
    if (!isValidAsioDriverName(driverName)) {
      return { ok: false, error: 'Nome driver ASIO non valido (1-31 caratteri sicuri).' };
    }
    const bufferSizeSamples = Number(rawAsio.bufferSizeSamples ?? asio.bufferSizeSamples) as AsioBufferSize;
    if (!ASIO_ALLOWED_BUFFER_SIZES.includes(bufferSizeSamples)) {
      return {
        ok: false,
        error: 'Buffer size ASIO non valido (ammessi 32, 64, 128, 256, 512, 1024, 2048 campioni).',
      };
    }
    const sampleFormat = String(rawAsio.sampleFormat ?? asio.sampleFormat) as AsioSampleFormat;
    if (!ASIO_ALLOWED_FORMATS.includes(sampleFormat)) {
      return { ok: false, error: 'Formato sample ASIO non valido.' };
    }
    const bridgeMode = String(rawAsio.bridgeMode ?? asio.bridgeMode) as AsioHostBridgeMode;
    if (!ASIO_ALLOWED_BRIDGE_MODES.includes(bridgeMode)) {
      return { ok: false, error: 'Modalità bridge ASIO non valida.' };
    }
    // Il clock di rete e' sempre automatico (PTP BMCA): eventuali valori legacy vengono ignorati.
    const clockSource: AsioClockSource = 'ptp_aes67';
    const inputChannels = Math.round(Number(rawAsio.inputChannels ?? rxChannels));
    const outputChannels = Math.round(Number(rawAsio.outputChannels ?? txChannels));
    if (
      !Number.isInteger(inputChannels) ||
      inputChannels < 2 ||
      inputChannels > 32 ||
      !Number.isInteger(outputChannels) ||
      outputChannels < 2 ||
      outputChannels > 32
    ) {
      return { ok: false, error: 'Numero canali ASIO In/Out non valido (2-32).' };
    }
    asio = {
      enabled: rawAsio.enabled !== false,
      driverName,
      bufferSizeSamples,
      sampleFormat,
      bridgeMode,
      clockSource,
      preferredLeader: Boolean(rawAsio.preferredLeader),
      syncToExternal: Boolean(rawAsio.syncToExternal),
      inputChannels,
      outputChannels,
    };
  }

  return {
    ok: true,
    config: {
      deviceName,
      bindIp,
      interfaceName,
      sampleRate,
      encoding,
      packetTimeMs,
      ptpDomain,
      txChannels,
      rxChannels,
      sapAnnounceIntervalSec,
      danteArcBridge,
      danteArcPort,
      danteConmonPort,
      txStreams,
      rxStreams,
      asio,
    },
  };
}

function makeArcReply(
  seq: number,
  opcode: number,
  status: number,
  payload: Buffer = Buffer.alloc(0),
  protocolVersion = 0x27ff
): Buffer {
  const len = 10 + payload.length;
  const buf = Buffer.alloc(len);
  buf.writeUInt16BE(protocolVersion & 0xffff, 0);
  buf.writeUInt16BE(len, 2);
  buf.writeUInt16BE(seq & 0xffff, 4);
  buf.writeUInt16BE(opcode & 0xffff, 6);
  buf.writeUInt16BE(status & 0xffff, 8);
  payload.copy(buf, 10);
  return buf;
}

function readCString(buf: Buffer, offset: number): string {
  if (offset < 0 || offset >= buf.length) return '';
  const end = buf.indexOf(0, offset);
  return buf.toString('utf8', offset, end === -1 ? buf.length : end);
}

class VirtualSoundcardManager {
  private config: VirtualSoundcardConfig = createDefaultVirtualSoundcardConfig();
  private running = false;
  private startedAt: string | null = null;
  private txRuntimes: TxRuntime[] = [];
  private rxRuntimes: RxRuntime[] = [];
  private sapSocket: dgram.Socket | null = null;
  private sapListening = false;
  private sapTimer: NodeJS.Timeout | null = null;
  private rtpTimer: NodeJS.Timeout | null = null;
  private arcSocket: dgram.Socket | null = null;
  private conmonSocket: dgram.Socket | null = null;
  private mdnsResponder: MdnsResponder | null = null;
  private nativeBridge: NativeAsioBridge | null = null;
  private warnings: string[] = [];
  private discovered = new Map<string, DiscoveredAes67Stream>();
  private opChain: Promise<unknown> = Promise.resolve();

  private runExclusive<T>(fn: () => Promise<T>): Promise<T> {
    const next = this.opChain.then(fn, fn);
    this.opChain = next.then(
      () => undefined,
      () => undefined
    );
    return next;
  }

  // State exposed through optional Dante ARC bridge
  private arcDeviceName = 'Linux-AES67-VSC';
  private arcTxLabels: string[] = [];
  private arcRxLabels: string[] = [];
  private arcSubscriptions = new Map<number, ArcSubscriptionEntry>();
  private arcUptimeStartMs = Date.now();
  private clockPriority1 = 128;
  private stateLoaded = false;

  private initArcChannelState() {
    this.arcDeviceName = this.config.deviceName;
    this.arcTxLabels = Array.from({ length: this.config.txChannels }, (_, i) => `VSC-Tx-${i + 1}`);
    this.arcRxLabels = Array.from({ length: this.config.rxChannels }, (_, i) => `VSC-Rx-${i + 1}`);
    this.arcSubscriptions.clear();
    this.arcUptimeStartMs = Date.now();
  }

  /** Ridimensiona le etichette mantenendo nomi e sottoscrizioni esistenti tra riavvii/ricalcoli. */
  private syncArcChannelState() {
    const prevTx = this.arcTxLabels;
    const prevRx = this.arcRxLabels;
    this.arcDeviceName = this.config.deviceName;
    this.arcTxLabels = Array.from(
      { length: this.config.txChannels },
      (_, i) => prevTx[i] ?? `VSC-Tx-${i + 1}`
    );
    this.arcRxLabels = Array.from(
      { length: this.config.rxChannels },
      (_, i) => prevRx[i] ?? `VSC-Rx-${i + 1}`
    );
    for (const rxId of Array.from(this.arcSubscriptions.keys())) {
      if (rxId > this.config.rxChannels) this.arcSubscriptions.delete(rxId);
    }
  }

  public getPersistedStatePath(): string | null {
    try {
      return path.join(resolveSoundcardDataDir(), 'state.json');
    } catch {
      return null;
    }
  }

  private persistState(): void {
    const file = this.getPersistedStatePath();
    if (!file) return;
    const payload: PersistedSoundcardState = {
      schemaVersion: 1,
      config: this.config,
      wasRunning: this.running,
      arcDeviceName: this.arcDeviceName,
      arcTxLabels: this.arcTxLabels,
      arcRxLabels: this.arcRxLabels,
      arcSubscriptions: Array.from(this.arcSubscriptions.entries()).map(([rxId, sub]) => ({
        rxId,
        ...sub,
      })),
      clockPriority1: this.clockPriority1,
    };
    try {
      fs.mkdirSync(path.dirname(file), { recursive: true });
      const tmp = `${file}.${process.pid}.tmp`;
      fs.writeFileSync(tmp, JSON.stringify(payload, null, 2), 'utf8');
      fs.renameSync(tmp, file);
    } catch {
      // Persistenza best-effort: un errore di scrittura non deve fermare l'audio.
    }
  }

  /** Carica lo stato salvato e (se era in esecuzione e l'autostart non e' disabilitato) riavvia la scheda. */
  public initialize(): Promise<VirtualSoundcardStatus> {
    return this.runExclusive(async () => {
      const file = this.getPersistedStatePath();
      this.stateLoaded = true;
      let shouldAutoStart = false;
      if (file && fs.existsSync(file)) {
        try {
          const parsed = JSON.parse(fs.readFileSync(file, 'utf8')) as Partial<PersistedSoundcardState>;
          const validated = validateVirtualSoundcardConfig(parsed.config);
          if (validated.ok) {
            this.config = migrateLegacyAsioDefaults(validated.config);
          }
          this.arcDeviceName =
            typeof parsed.arcDeviceName === 'string' && isValidDanteLabel(parsed.arcDeviceName)
              ? parsed.arcDeviceName
              : this.config.deviceName;
          this.arcTxLabels = Array.from(
            { length: this.config.txChannels },
            (_, i) =>
              typeof parsed.arcTxLabels?.[i] === 'string' && isValidDanteLabel(parsed.arcTxLabels[i])
                ? parsed.arcTxLabels[i]
                : `VSC-Tx-${i + 1}`
          );
          this.arcRxLabels = Array.from(
            { length: this.config.rxChannels },
            (_, i) =>
              typeof parsed.arcRxLabels?.[i] === 'string' && isValidDanteLabel(parsed.arcRxLabels[i])
                ? parsed.arcRxLabels[i]
                : `VSC-Rx-${i + 1}`
          );
          this.arcSubscriptions.clear();
          for (const sub of parsed.arcSubscriptions ?? []) {
            if (
              Number.isInteger(sub?.rxId) &&
              sub.rxId >= 1 &&
              sub.rxId <= this.config.rxChannels &&
              isValidDanteLabel(sub.txChannelLabel) &&
              isValidDanteLabel(sub.txDeviceName)
            ) {
              this.arcSubscriptions.set(sub.rxId, {
                txChannelLabel: sub.txChannelLabel,
                txDeviceName: sub.txDeviceName,
              });
            }
          }
          if (parsed.wasRunning === true) shouldAutoStart = true;
          if (
            typeof parsed.clockPriority1 === 'number' &&
            Number.isInteger(parsed.clockPriority1) &&
            parsed.clockPriority1 >= 0 &&
            parsed.clockPriority1 <= 255
          ) {
            this.clockPriority1 = parsed.clockPriority1;
          }
        } catch {
          // File corrotto: si riparte dalla configurazione di default.
        }
      }
      const autoStartDisabled = process.env.VSOUNDCARD_AUTOSTART === '0';
      if (shouldAutoStart && !autoStartDisabled) {
        await this.startUnlocked();
      }
      return this.getStatus();
    });
  }

  private buildClockState(linuxTools: LinuxAudioToolsStatus): SoundcardClockState {
    const asio = resolveAsioSafe(this.config);
    const ptpStackAvailable = linuxTools.ptp4l;
    return {
      mode: 'automatic_ptp_network',
      ptpDomain: this.config.ptpDomain,
      preferredLeader: asio.preferredLeader,
      syncToExternal: asio.syncToExternal,
      priority1: this.clockPriority1,
      ptpStackAvailable,
      ptpLocked: false,
      grandmasterId: null,
      offsetUs: null,
      note: ptpStackAvailable
        ? 'Clock di rete automatico (PTP IEEE 1588 BMCA): il grandmaster viene eletto dalla rete; Preferred Leader e Sync to External sono preferenze, non selezioni manuali della sorgente.'
        : 'Clock di rete automatico (PTP IEEE 1588 BMCA) configurato, ma nessuno stack PTP (ptp4l/linuxptp) e\' attivo su questo host: la sincronizzazione hardware al grandmaster non e\' verificata.',
    };
  }

  private buildAsioDiagnostics(linuxTools: LinuxAudioToolsStatus): AsioDiagnostics {
    const asio = resolveAsioSafe(this.config);
    const detectedDrivers = linuxTools.windowsAsioDrivers;
    const driverInstalled =
      asio.bridgeMode === 'wineasio_pipewire'
        ? linuxTools.wineasioInstalled
        : detectedDrivers.some((d) => d.toLowerCase() === asio.driverName.toLowerCase());
    const nativeBridgeActive = Boolean(this.nativeBridge) && this.running;
    const notes: Record<AsioHostBridgeMode, string> = {
      flexasio_wasapi: driverInstalled
        ? `Driver ${asio.driverName} rilevato nel registro ASIO di Windows. FlexASIO e' un driver di terze parti legacy: il profilo TOML generato lo configura, ma l'audio RTP di questa scheda resta generato internamente (silence/sine/pink) e non passa dal driver. Per l'audio reale della DAW usare il driver ASIO nativo "Dante Virtual Soundcard ASIO".`
        : `Driver ASIO "${asio.driverName}" NON presente nel registro ASIO di Windows. FlexASIO e' un driver di terze parti legacy e non viene fornito dal progetto. Selezionare la modalita' nativa "Dante Virtual Soundcard ASIO" (dante_vsc_asio.dll, incluso nel pacchetto Windows).`,
      wineasio_pipewire: linuxTools.wineasioInstalled
        ? "WineASIO rilevato. Il bridge audio reale verso AES67 non e' implementato per WineASIO: su Windows usare il driver ASIO nativo del progetto."
        : 'WineASIO non installato su questo host (su Windows usare il driver ASIO nativo Dante Virtual Soundcard ASIO).',
      native_dante_vs:
        asio.driverName.toLowerCase() === 'dante virtual soundcard asio'
          ? driverInstalled
            ? nativeBridgeActive
              ? "Driver ASIO nativo Dante Virtual Soundcard ASIO rilevato nel registro di Windows e bridge attivo: l'audio della DAW viene inoltrato via RTP verso i flussi Tx con sorgente 'Driver ASIO nativo' e i flussi Rx ricevuti vengono consegnati agli ingressi ASIO. Il trasporto verso la DAW e' RTP su loopback (nessun routing di rete esterno)."
              : "Driver ASIO nativo rilevato, ma il bridge RTP non e' attivo: avviare la scheda virtuale per scrivere la configurazione del bridge e aprire le porte loopback."
            : `Driver ASIO nativo "${asio.driverName}" non ancora registrato su questo host: dante_vsc_asio.dll viene installato e registrato (regsvr32) dall'installer Windows; senza registrazione la DAW non lo vede e il driver resta in modalita' loopback.`
          : `Modalita' nativa selezionata ma nome driver personalizzato "${asio.driverName}": il driver incluso si registra come "Dante Virtual Soundcard ASIO".`,
    };
    const isNative = asio.bridgeMode === 'native_dante_vs';
    return {
      bridgeMode: asio.bridgeMode,
      driverName: asio.driverName,
      driverInstalled,
      detectedDrivers,
      audioBridgeImplemented: isNative,
      bridgeActive: isNative ? nativeBridgeActive : false,
      bridgeConfigPath: isNative ? (this.nativeBridge?.configPath ?? null) : null,
      note: notes[asio.bridgeMode],
    };
  }

  private createSilentMeters(channels: number): ChannelLevelMeter[] {
    return Array.from({ length: channels }, (_, i) => ({
      channel: i + 1,
      peakDbfs: -96,
      rmsDbfs: -96,
    }));
  }

  public async getStatus(): Promise<VirtualSoundcardStatus> {
    const linuxTools = await detectLinuxAudioTools();
    const clockState = this.buildClockState(linuxTools);
    const asioDiagnostics = this.buildAsioDiagnostics(linuxTools);
    const derivedWarnings: string[] = [];
    if (this.config.asio?.enabled && !asioDiagnostics.driverInstalled) {
      derivedWarnings.push(`ASIO: driver "${asioDiagnostics.driverName}" non rilevato su questo host.`);
    }
    if (!linuxTools.ptp4l) {
      derivedWarnings.push('PTP: stack ptp4l non disponibile, clock di rete non verificato.');
    }
    const txStats: VirtualStreamStats[] = this.txRuntimes.map((rt) => ({
      id: rt.cfg.id,
      name: rt.cfg.name,
      direction: 'tx',
      address: rt.cfg.address,
      port: rt.cfg.port,
      channels: rt.cfg.channels,
      encoding: rt.cfg.encoding,
      sampleRate: rt.cfg.sampleRate,
      packets: rt.packets,
      bytes: rt.bytes,
      lostPackets: 0,
      outOfOrderPackets: 0,
      jitterUs: 0,
      bitrateMbps: rt.bitrateMbps,
      active: this.running && !rt.lastError,
      lastError: rt.lastError,
      lastPacketAt: rt.lastPacketMs !== undefined ? new Date(rt.lastPacketMs).toISOString() : undefined,
      sdp: rt.sdp,
      levels: rt.levels,
    }));

    const nowMs = Date.now();
    const rxStats: VirtualStreamStats[] = this.rxRuntimes.map((rt) => {
      const isStale = rt.lastPacketMs !== undefined && nowMs - rt.lastPacketMs > RX_STALE_TIMEOUT_MS;
      return {
        id: rt.cfg.id,
        name: rt.cfg.name,
        direction: 'rx',
        address: rt.cfg.address,
        port: rt.cfg.port,
        channels: rt.cfg.channels,
        encoding: rt.cfg.encoding,
        sampleRate: rt.cfg.sampleRate,
        packets: rt.packets,
        bytes: rt.bytes,
        lostPackets: rt.lostPackets,
        outOfOrderPackets: rt.outOfOrderPackets,
        jitterUs: rt.jitterUs,
        bitrateMbps: isStale ? 0 : rt.bitrateMbps,
        active: this.running && rt.active,
        lastError: rt.lastError,
        lastPacketAt: rt.lastPacketMs !== undefined ? new Date(rt.lastPacketMs).toISOString() : undefined,
        levels: isStale ? this.createSilentMeters(rt.cfg.channels) : rt.levels,
      };
    });

    // Expire SAP peers that stopped announcing without sending an RFC-2974 delete packet
    for (const [key, entry] of this.discovered.entries()) {
      if (nowMs - Date.parse(entry.lastSeenAt) > SAP_ENTRY_TTL_MS) {
        this.discovered.delete(key);
      }
    }

    return {
      running: this.running,
      startedAt: this.startedAt,
      config: this.config,
      sapListening: this.sapListening,
      arcBridgeActive: Boolean(this.arcSocket),
      conmonBridgeActive: Boolean(this.conmonSocket),
      mdnsListening: Boolean(this.mdnsResponder?.isListening),
      mdnsInstanceName: this.mdnsResponder?.isListening ? this.mdnsResponder.instanceFqdn : null,
      txStats,
      rxStats,
      discoveredStreams: Array.from(this.discovered.values()).sort((a, b) =>
        a.sessionName.localeCompare(b.sessionName)
      ),
      warnings: [...this.warnings, ...derivedWarnings].slice(-12),
      linuxTools,
      clockState,
      asioDiagnostics,
      persistedStatePath: this.getPersistedStatePath(),
      arcChannels: {
        deviceName: this.arcDeviceName,
        txLabels: this.arcTxLabels.slice(),
        rxLabels: this.arcRxLabels.slice(),
        subscriptions: Array.from(this.arcSubscriptions.entries()).map(([rxId, sub]) => ({
          rxId,
          ...sub,
        })),
      },
    };
  }

  private nativeBridgeEnabled(): boolean {
    const asio = resolveAsioSafe(this.config);
    return Boolean(asio.enabled) && asio.bridgeMode === 'native_dante_vs';
  }

  /**
   * Apre il relay RTP loopback verso il driver ASIO nativo (dante_vsc_asio.dll) e scrive il
   * file di configurazione che il driver legge all'avvio dello stream:
   *  - renderSocket ascolta su 127.0.0.1:<renderPort> i pacchetti RTP inviati dalla DAW (TX del DLL);
   *  - captureSocket invia su 127.0.0.1:<capturePort> i pacchetti RTP dei flussi Rx da consegnare alla DAW.
   */
  private async startNativeBridge(): Promise<void> {
    if (!this.nativeBridgeEnabled()) return;
    const asio = resolveAsioSafe(this.config);
    const renderPort = resolveBridgePort('VSOUNDCARD_ASIO_RENDER_PORT', NATIVE_BRIDGE_DEFAULT_RENDER_PORT);
    const capturePort = resolveBridgePort('VSOUNDCARD_ASIO_CAPTURE_PORT', NATIVE_BRIDGE_DEFAULT_CAPTURE_PORT);
    const envConfigPath = process.env.DANTE_ASIO_CONFIG?.trim();
    const configPath = envConfigPath || path.join(resolveSoundcardDataDir(), 'asio-bridge.json');
    const payload: Aes67Encoding = 'L24';

    const renderSocket = dgram.createSocket({ type: 'udp4' });
    const captureSocket = dgram.createSocket({ type: 'udp4' });
    const closeBoth = () => {
      for (const s of [renderSocket, captureSocket]) {
        try {
          s.close();
        } catch {
          // ignore
        }
      }
    };

    const bound = await new Promise<boolean>((resolve) => {
      let settled = false;
      const done = (ok: boolean) => {
        if (!settled) {
          settled = true;
          resolve(ok);
        }
      };
      renderSocket.once('error', (err) => {
        this.warnings.push(`ASIO nativo (render ${renderPort}): ${err.message}`);
        done(false);
      });
      captureSocket.once('error', (err) => {
        this.warnings.push(`ASIO nativo (capture ${capturePort}): ${err.message}`);
        done(false);
      });
      renderSocket.bind(renderPort, '127.0.0.1', () => {
        captureSocket.bind(0, '127.0.0.1', () => done(true));
      });
    });
    if (!bound) {
      closeBoth();
      return;
    }

    const dllInputChannels = asio.inputChannels;
    const dllOutputChannels = asio.outputChannels;
    const bridge: NativeAsioBridge = {
      renderSocket,
      captureSocket,
      renderPort,
      capturePort,
      configPath,
      configWritten: false,
      payload,
      dllInputChannels,
      dllOutputChannels,
      captureSeq: Math.floor(Math.random() * 65535),
      captureTs: 0,
      captureSsrc: (hashStringToMsgId('dante-vsc-native-asio-capture') << 16) | 0xae67,
      renderQueues: new Map(),
      rxBaseInputs: new Map(),
      lastRenderAtMs: 0,
    };

    renderSocket.on('message', (msg) => {
      if (!this.nativeBridge) return;
      const decoded = decodeRtpAudioPacket(msg);
      if (!decoded) return;
      if (decoded.header.payloadType !== NATIVE_BRIDGE_PAYLOAD_TYPE) return;
      if (decoded.header.padding || decoded.header.extension) return;
      const bytes = bytesPerSample(payload);
      if (decoded.payload.length < dllOutputChannels * bytes) return;
      const frames = Math.floor(decoded.payload.length / (dllOutputChannels * bytes));
      const samples = decodeRtpPayloadToFloat32(decoded.payload, dllOutputChannels, payload);
      for (const queue of bridge.renderQueues.values()) {
        queue.push(samples, frames, dllOutputChannels);
      }
      bridge.lastRenderAtMs = Date.now();
    });
    renderSocket.on('error', (err) => {
      this.warnings.push(`ASIO nativo (render ${renderPort}): ${err.message}`);
    });
    captureSocket.on('error', (err) => {
      this.warnings.push(`ASIO nativo (capture ${capturePort}): ${err.message}`);
    });

    const config = {
      backend: 'aes67',
      tx_host: '127.0.0.1',
      tx_port: renderPort,
      rx_port: capturePort,
      payload: payload.toLowerCase(),
      input_channels: dllInputChannels,
      output_channels: dllOutputChannels,
      sample_rate: this.config.sampleRate,
      ssrc: 1,
      format: bridgePayloadForFormat(asio.sampleFormat),
      buffer_size: asio.bufferSizeSamples,
    };
    try {
      fs.mkdirSync(path.dirname(configPath), { recursive: true });
      const tmp = `${configPath}.${process.pid}.tmp`;
      fs.writeFileSync(tmp, JSON.stringify(config, null, 2), 'utf8');
      fs.renameSync(tmp, configPath);
      bridge.configWritten = true;
    } catch (err) {
      this.warnings.push(`ASIO nativo: impossibile scrivere ${configPath}: ${(err as Error).message}`);
      closeBoth();
      return;
    }

    this.nativeBridge = bridge;
  }

  private stopNativeBridge(): void {
    const bridge = this.nativeBridge;
    if (!bridge) return;
    this.nativeBridge = null;
    for (const s of [bridge.renderSocket, bridge.captureSocket]) {
      try {
        s.close();
      } catch {
        // ignore
      }
    }
    if (bridge.configWritten) {
      try {
        fs.rmSync(bridge.configPath, { force: true });
      } catch {
        // ignore
      }
    }
  }

  /** Inoltra al driver ASIO nativo il PCM decodificato di un pacchetto RTP ricevuto su un flusso Rx. */
  private forwardRxPacketToNativeBridge(cfg: VirtualRxStreamConfig, payload: Uint8Array): void {
    const bridge = this.nativeBridge;
    if (!bridge) return;
    const base = bridge.rxBaseInputs.get(cfg.id);
    if (base === undefined || base >= bridge.dllInputChannels) return;
    const bytes = bytesPerSample(cfg.encoding);
    if (payload.length < cfg.channels * bytes) return;
    const frames = Math.floor(payload.length / (cfg.channels * bytes));
    const samples = decodeRtpPayloadToFloat32(payload, cfg.channels, cfg.encoding);
    const copyCh = Math.min(cfg.channels, bridge.dllInputChannels - base);
    const outCh = bridge.dllInputChannels;
    const maxFramesPerPacket = Math.max(1, Math.floor(NATIVE_BRIDGE_MAX_PAYLOAD_BYTES / (outCh * bytesPerSample(bridge.payload))));
    for (let offset = 0; offset < frames; offset += maxFramesPerPacket) {
      const chunkFrames = Math.min(maxFramesPerPacket, frames - offset);
      const interleaved = new Float32Array(chunkFrames * outCh);
      for (let f = 0; f < chunkFrames; f++) {
        const src = (offset + f) * cfg.channels;
        const dst = f * outCh + base;
        for (let c = 0; c < copyCh; c++) interleaved[dst + c] = samples[src + c];
      }
      const packet = encodeRtpAudioPacket({
        payloadType: NATIVE_BRIDGE_PAYLOAD_TYPE,
        sequenceNumber: bridge.captureSeq,
        timestamp: bridge.captureTs,
        ssrc: bridge.captureSsrc,
        encoding: bridge.payload,
        samples: interleaved,
      });
      bridge.captureSeq = (bridge.captureSeq + 1) & 0xffff;
      bridge.captureTs = (bridge.captureTs + chunkFrames) >>> 0;
      bridge.captureSocket.send(packet, bridge.capturePort, '127.0.0.1', () => {
        // Best-effort su loopback: se il driver non e' caricato il pacchetto viene scartato.
      });
    }
  }

  private async startUnlocked(): Promise<void> {
    this.running = true;
    this.startedAt = new Date().toISOString();

    await this.startNativeBridge();
    await this.startSapSocket();
    await this.startRxStreams();
    await this.startTxStreams();
    if (this.config.danteArcBridge) {
      await this.startDanteBridge();
      await this.startMdnsResponder();
    }
    this.persistState();
  }

  private async startMdnsResponder(): Promise<void> {
    if (this.mdnsResponder) return;
    const responder = new MdnsResponder({
      bindIp: this.config.bindIp,
      deviceName: this.arcDeviceName,
      arcPort: this.config.danteArcPort,
      conmonPort: this.config.danteConmonPort,
      sampleRate: this.config.sampleRate,
      version: resolveMdnsVersion(),
      port: resolveMdnsPortOverride(),
      onWarning: (message) => {
        this.warnings.push(message);
        if (this.warnings.length > 12) this.warnings = this.warnings.slice(-12);
        if (this.mdnsResponder === responder && !responder.isListening) {
          this.mdnsResponder = null;
        }
      },
    });
    const ok = await responder.start();
    this.mdnsResponder = ok ? responder : null;
  }

  public start(config: VirtualSoundcardConfig): Promise<VirtualSoundcardStatus> {
    return this.runExclusive(async () => {
      await this.stopUnlocked(false);
      this.config = config;
      this.warnings = [];
      if (this.arcTxLabels.length === 0 && this.arcRxLabels.length === 0) {
        this.initArcChannelState();
      } else {
        this.syncArcChannelState();
      }
      await this.startUnlocked();
      return this.getStatus();
    });
  }

  public stop(): Promise<VirtualSoundcardStatus> {
    return this.runExclusive(() => this.stopUnlocked(true));
  }

  private async stopUnlocked(persist = true): Promise<VirtualSoundcardStatus> {
    this.running = false;
    this.startedAt = null;

    if (this.rtpTimer) {
      clearInterval(this.rtpTimer);
      this.rtpTimer = null;
    }
    if (this.sapTimer) {
      clearInterval(this.sapTimer);
      this.sapTimer = null;
    }
    this.stopNativeBridge();

    // Send RFC-2974 SAP delete announcements before closing sockets
    if (this.sapSocket && this.txRuntimes.length > 0) {
      for (const rt of this.txRuntimes) {
        this.sendSapPacketForRuntime(rt, true);
      }
    }

    for (const rt of this.txRuntimes) {
      try {
        rt.socket.close();
      } catch {
        // ignore close errors
      }
    }
    this.txRuntimes = [];

    for (const rt of this.rxRuntimes) {
      try {
        rt.socket.close();
      } catch {
        // ignore close errors
      }
    }
    this.rxRuntimes = [];

    if (this.sapSocket) {
      try {
        this.sapSocket.close();
      } catch {
        // ignore
      }
      this.sapSocket = null;
    }
    this.sapListening = false;

    if (this.arcSocket) {
      try {
        this.arcSocket.close();
      } catch {
        // ignore
      }
      this.arcSocket = null;
    }
    if (this.conmonSocket) {
      try {
        this.conmonSocket.close();
      } catch {
        // ignore
      }
      this.conmonSocket = null;
    }

    if (this.mdnsResponder) {
      const responder = this.mdnsResponder;
      this.mdnsResponder = null;
      try {
        await responder.close();
      } catch {
        // ignore
      }
    }

    if (persist) this.persistState();
    return this.getStatus();
  }

  public updateConfig(config: VirtualSoundcardConfig): Promise<VirtualSoundcardStatus> {
    return this.runExclusive(async () => {
      this.config = config;
      this.warnings = [];
      if (this.arcTxLabels.length === 0 && this.arcRxLabels.length === 0) {
        this.initArcChannelState();
      } else {
        this.syncArcChannelState();
      }
      if (this.running) {
        await this.stopUnlocked(false);
        await this.startUnlocked();
      } else {
        this.persistState();
      }
      return this.getStatus();
    });
  }

  /**
   * Se il chiamante omette `asio` (es. riavvio via API o script), preserva il profilo ASIO
   * e le preferenze clock correnti invece di riportarli ai valori di default.
   */
  public withPreservedClockPreferences(raw: unknown): unknown {
    if (!raw || typeof raw !== 'object') return raw;
    const input = raw as Record<string, unknown>;
    if (input.asio && typeof input.asio === 'object') return raw;
    return { ...input, asio: { ...resolveAsioSafe(this.config) } };
  }

  public clearDiscovered(): void {
    this.discovered.clear();
  }

  public async sendOneShotSapProbe(): Promise<VirtualSoundcardStatus> {
    if (!this.sapSocket) {
      await this.startSapSocket();
    }
    for (const rt of this.txRuntimes) {
      this.sendSapPacketForRuntime(rt, false);
    }
    return this.getStatus();
  }

  private async startSapSocket(): Promise<void> {
    return new Promise((resolve) => {
      const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
      let settled = false;
      const done = () => {
        if (!settled) {
          settled = true;
          resolve();
        }
      };

      sock.on('error', (err) => {
        this.warnings.push(`SAP UDP ${AES67_SAP_PORT}: ${err.message}`);
        this.sapListening = false;
        try {
          sock.close();
        } catch {
          // ignore
        }
        if (this.sapSocket === sock) this.sapSocket = null;
        done();
      });

      sock.on('message', (msg, rinfo) => {
        const decoded = decodeSapAnnouncementPacket(msg);
        if (!decoded || !decoded.sdp) return;
        const key = `${decoded.originIp}:${decoded.sdp.address}:${decoded.sdp.port}`;
        if (decoded.isDelete) {
          this.discovered.delete(key);
          return;
        }
        this.discovered.set(key, {
          key,
          originIp: decoded.originIp || rinfo.address,
          sessionName: decoded.sdp.sessionName,
          address: decoded.sdp.address,
          port: decoded.sdp.port,
          channels: decoded.sdp.channels,
          encoding: decoded.sdp.encoding,
          sampleRate: decoded.sdp.sampleRate,
          packetTimeMs: decoded.sdp.packetTimeMs,
          payloadType: decoded.sdp.payloadType,
          ptpDomain: decoded.sdp.ptpDomain,
          lastSeenAt: new Date().toISOString(),
          sdpRaw: decoded.sdpRaw,
        });
      });

      sock.bind(AES67_SAP_PORT, '0.0.0.0', () => {
        this.sapSocket = sock;
        this.sapListening = true;
        try {
          sock.setMulticastTTL(32);
          sock.setMulticastLoopback(true);
          if (this.config.bindIp !== '127.0.0.1') {
            sock.setMulticastInterface(this.config.bindIp);
            sock.addMembership(AES67_SAP_MULTICAST_ADDR, this.config.bindIp);
          } else {
            sock.addMembership(AES67_SAP_MULTICAST_ADDR);
          }
        } catch (err) {
          this.warnings.push(
            `Multicast SAP ${AES67_SAP_MULTICAST_ADDR} non disponibile su questo host (${(err as Error).message}).`
          );
        }
        done();
      });
    });
  }

  private sendSapPacketForRuntime(rt: TxRuntime, isDelete: boolean): void {
    if (!this.sapSocket) return;
    const frame = encodeSapAnnouncementPacket({
      originIp: this.config.bindIp,
      msgIdHash: rt.msgIdHash,
      sdp: rt.sdp,
      isDelete,
    });
    const targets = new Set<string>([AES67_SAP_MULTICAST_ADDR]);
    if (this.config.bindIp === '127.0.0.1') {
      targets.add('127.0.0.1');
    }
    for (const target of targets) {
      this.sapSocket.send(frame, AES67_SAP_PORT, target, () => {
        // Best-effort multicast announce; errors are non-fatal on isolated hosts
      });
    }
  }

  private async startTxStreams(): Promise<void> {
    const enabledTx = this.config.txStreams.filter((s) => s.enabled);
    const nowSec = String(Math.floor(Date.now() / 1000));

    for (let i = 0; i < enabledTx.length; i++) {
      const cfg = enabledTx[i];
      const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
      const sdp = generateAes67SessionSdp({
        sessionName: `${this.config.deviceName}-${cfg.name}`,
        originIp: this.config.bindIp,
        sessionId: `${nowSec}${i + 1}`,
        sessionVersion: '1',
        address: cfg.address,
        ttl: 32,
        port: cfg.port,
        payloadType: cfg.payloadType,
        encoding: cfg.encoding,
        sampleRate: cfg.sampleRate,
        channels: cfg.channels,
        packetTimeMs: cfg.packetTimeMs,
        ptpDomain: cfg.ptpDomain,
        grandmasterId: '02-42-AC-FF-FE-00-67-01',
        direction: 'sendonly',
      });

      const rt: TxRuntime = {
        cfg,
        socket: sock,
        sequenceNumber: Math.floor(Math.random() * 65535),
        timestamp: 0,
        ssrc: (hashStringToMsgId(cfg.id) << 16) | 0xae67,
        nextSendNs: process.hrtime.bigint(),
        intervalNs: BigInt(Math.round(cfg.packetTimeMs * 1_000_000)),
        samplesPerCh: samplesPerRtpPacket(cfg.sampleRate, cfg.packetTimeMs),
        sessionId: `${nowSec}${i + 1}`,
        sdp,
        msgIdHash: hashStringToMsgId(`${this.config.deviceName}:${cfg.id}`),
        genState: { phase: 0, b0: 0, b1: 0, b2: 0, seed: 1337 + i * 97 },
        packets: 0,
        bytes: 0,
        bitrateWindowBytes: 0,
        bitrateWindowStartMs: Date.now(),
        bitrateMbps: estimatedAes67BitrateMbps(cfg.sampleRate, cfg.channels, cfg.encoding, cfg.packetTimeMs),
        levels: this.createSilentMeters(cfg.channels),
        lastMeterMs: 0,
      };
      if (cfg.signalSource === 'native_driver' && this.nativeBridge) {
        rt.nativeQueue = new PcmQueue(cfg.channels, cfg.sampleRate * 2);
        this.nativeBridge.renderQueues.set(cfg.id, rt.nativeQueue);
      }

      const ipBytes = rtpPacketIpSizeBytes(cfg.sampleRate, cfg.channels, cfg.encoding, cfg.packetTimeMs);
      if (ipBytes > 1500) {
        this.warnings.push(
          `Tx "${cfg.name}": ${ipBytes} B/pacchetto supera MTU Ethernet 1500 B (possibile frammentazione IP). Riduci packet time a 0.25 ms o i canali per flusso.`
        );
      }

      sock.on('error', (err) => {
        rt.lastError = err.message;
      });
      if (isAllowedMulticastIpv4(cfg.address)) {
        await new Promise<void>((resolve) => {
          let settled = false;
          const done = () => {
            if (!settled) {
              settled = true;
              resolve();
            }
          };
          sock.once('error', () => done());
          sock.bind(0, this.config.bindIp === '127.0.0.1' ? '0.0.0.0' : this.config.bindIp, () => {
            try {
              sock.setMulticastTTL(32);
              sock.setMulticastLoopback(true);
              if (this.config.bindIp !== '127.0.0.1') {
                sock.setMulticastInterface(this.config.bindIp);
              }
            } catch (err) {
              rt.lastError = (err as Error).message;
            }
            done();
          });
        });
      }

      this.txRuntimes.push(rt);
      this.sendSapPacketForRuntime(rt, false);
    }

    if (this.txRuntimes.length > 0) {
      const startNs = process.hrtime.bigint();
      for (const rt of this.txRuntimes) {
        rt.nextSendNs = startNs;
      }
      // Periodic SAP announce loop
      this.sapTimer = setInterval(() => {
        if (!this.running) return;
        for (const rt of this.txRuntimes) {
          this.sendSapPacketForRuntime(rt, false);
        }
      }, this.config.sapAnnounceIntervalSec * 1000);

      // Monotonic real-time RTP packet scheduler
      this.rtpTimer = setInterval(() => {
        if (!this.running) return;
        const currentNs = process.hrtime.bigint();
        const nowMs = Date.now();
        for (const rt of this.txRuntimes) {
          const { intervalNs, samplesPerCh } = rt;
          let sent = 0;
          let lastPayload: Uint8Array | null = null;
          while (currentNs >= rt.nextSendNs && sent < 16) {
            let pcm: Float32Array;
            if (rt.cfg.signalSource === 'native_driver') {
              if (rt.nativeQueue && this.nativeBridge) {
                pcm = rt.nativeQueue.read(samplesPerCh, rt.cfg.channels);
              } else {
                pcm = new Float32Array(samplesPerCh * rt.cfg.channels);
              }
            } else {
              pcm = generatePcmFrameSamples(
                samplesPerCh,
                rt.cfg.channels,
                rt.cfg.sampleRate,
                rt.cfg.signalSource,
                rt.genState
              );
            }
            const packet = encodeRtpAudioPacket({
              payloadType: rt.cfg.payloadType,
              sequenceNumber: rt.sequenceNumber,
              timestamp: rt.timestamp,
              ssrc: rt.ssrc,
              encoding: rt.cfg.encoding,
              samples: pcm,
            });
            rt.sequenceNumber = (rt.sequenceNumber + 1) & 0xffff;
            rt.timestamp = (rt.timestamp + samplesPerCh) >>> 0;
            rt.nextSendNs += intervalNs;
            sent++;

            rt.socket.send(packet, rt.cfg.port, rt.cfg.address, (err) => {
              if (!this.running) return;
              if (err) {
                rt.lastError = err.message;
              } else {
                rt.lastError = undefined;
              }
            });

            rt.packets++;
            rt.bytes += packet.length;
            rt.bitrateWindowBytes += packet.length;
            rt.lastPacketMs = nowMs;
            lastPayload = packet.subarray(12);
          }

          if (
            lastPayload &&
            (rt.lastMeterMs === 0 || nowMs - rt.lastMeterMs >= METER_REFRESH_INTERVAL_MS)
          ) {
            rt.levels = measurePcmPayloadLevels(
              lastPayload,
              rt.cfg.channels,
              rt.cfg.encoding
            );
            rt.lastMeterMs = nowMs;
          }

          if (currentNs - rt.nextSendNs > intervalNs * 16n) {
            rt.nextSendNs = currentNs;
          }

          const elapsedMs = nowMs - rt.bitrateWindowStartMs;
          if (elapsedMs >= 1000) {
            rt.bitrateMbps = Number((((rt.bitrateWindowBytes * 8) / elapsedMs) / 1000).toFixed(3));
            rt.bitrateWindowBytes = 0;
            rt.bitrateWindowStartMs = nowMs;
          }
        }
      }, 1);
    }
  }

  private async startRxStreams(): Promise<void> {
    const enabledRx = this.config.rxStreams.filter((s) => s.enabled);
    for (const cfg of enabledRx) {
      await new Promise<void>((resolve) => {
        const sock = dgram.createSocket({ type: 'udp4', reuseAddr: true });
        const rt: RxRuntime = {
          cfg,
          socket: sock,
          packets: 0,
          bytes: 0,
          lostPackets: 0,
          outOfOrderPackets: 0,
          lastSeq: null,
          lastSsrc: null,
          lastTimestamp: null,
          jitterSamples: 0,
          transitSamples: null,
          jitterUs: 0,
          bitrateWindowBytes: 0,
          bitrateWindowStartMs: Date.now(),
          bitrateMbps: 0,
          levels: this.createSilentMeters(cfg.channels),
          lastMeterMs: 0,
          active: false,
        };
        this.rxRuntimes.push(rt);
        if (this.nativeBridge) {
          const used = new Set(this.nativeBridge.rxBaseInputs.values());
          let base = 0;
          while (used.has(base)) base += cfg.channels;
          if (base + cfg.channels <= this.nativeBridge.dllInputChannels) {
            this.nativeBridge.rxBaseInputs.set(cfg.id, base);
          }
        }

        let settled = false;
        const done = () => {
          if (!settled) {
            settled = true;
            resolve();
          }
        };

        sock.on('error', (err) => {
          rt.lastError = err.message;
          rt.active = false;
          this.warnings.push(`Rx "${cfg.name}" (${cfg.address}:${cfg.port}): ${err.message}`);
          done();
        });

        sock.on('message', (msg) => {
          const decoded = decodeRtpAudioPacket(msg);
          if (!decoded) return;
          if (decoded.header.payloadType !== cfg.payloadType) return;

          const nowMs = performance.now();
          const nowWall = Date.now();

          // Detect sender restart / SSRC switch per RFC-3550 to avoid fake packet-loss spikes
          if (rt.lastSsrc !== null && decoded.header.ssrc !== rt.lastSsrc) {
            rt.lastSeq = null;
            rt.lastTimestamp = null;
            rt.jitterSamples = 0;
            rt.transitSamples = null;
            rt.jitterUs = 0;
          }
          rt.lastSsrc = decoded.header.ssrc;

          rt.packets++;
          rt.bytes += msg.length;
          rt.bitrateWindowBytes += msg.length;
          rt.lastPacketMs = nowWall;

          let isDuplicate = false;
          if (rt.lastSeq !== null) {
            const delta = rtpSequenceDelta(decoded.header.sequenceNumber, rt.lastSeq);
            if (delta > 1) {
              rt.lostPackets += delta - 1;
              rt.lastSeq = decoded.header.sequenceNumber;
            } else if (delta === 1) {
              rt.lastSeq = decoded.header.sequenceNumber;
            } else {
              rt.outOfOrderPackets++;
              if (delta === 0) isDuplicate = true;
            }
          } else {
            rt.lastSeq = decoded.header.sequenceNumber;
          }

          if (!isDuplicate) {
            const jitter = updateRfc3550JitterUs(
              rt.jitterSamples,
              rt.transitSamples,
              nowMs,
              decoded.header.timestamp,
              cfg.sampleRate,
              rt.lastTimestamp
            );
            rt.jitterSamples = jitter.jitterSamples;
            rt.transitSamples = jitter.transitSamples;
            rt.jitterUs = jitter.jitterUs;
            rt.lastTimestamp = decoded.header.timestamp;
          }

          if (rt.lastMeterMs === 0 || nowWall - rt.lastMeterMs >= METER_REFRESH_INTERVAL_MS) {
            const expectedBps = bytesPerSample(cfg.encoding);
            if (decoded.payload.length >= cfg.channels * expectedBps) {
              rt.levels = measurePcmPayloadLevels(decoded.payload, cfg.channels, cfg.encoding);
              rt.lastMeterMs = nowWall;
            }
          }
          if (!isDuplicate) {
            this.forwardRxPacketToNativeBridge(cfg, decoded.payload);
          }

          const elapsedWall = nowWall - rt.bitrateWindowStartMs;
          if (elapsedWall >= 1000) {
            rt.bitrateMbps = Number((((rt.bitrateWindowBytes * 8) / elapsedWall) / 1000).toFixed(3));
            rt.bitrateWindowBytes = 0;
            rt.bitrateWindowStartMs = nowWall;
          }
        });

        const bindHost = isAllowedMulticastIpv4(cfg.address) ? '0.0.0.0' : cfg.address;
        sock.bind(cfg.port, bindHost, () => {
          rt.active = true;
          if (isAllowedMulticastIpv4(cfg.address)) {
            try {
              if (this.config.bindIp !== '127.0.0.1') {
                sock.addMembership(cfg.address, this.config.bindIp);
              } else {
                sock.addMembership(cfg.address);
              }
            } catch (err) {
              const msg = (err as Error).message;
              rt.lastError = `Multicast join: ${msg}`;
              this.warnings.push(`Rx "${cfg.name}" join ${cfg.address}: ${msg}`);
            }
          }
          done();
        });
      });
    }
  }

  private async startDanteBridge(): Promise<void> {
    // Optional Dante ARC UDP responder
    await new Promise<void>((resolve) => {
      const arc = dgram.createSocket({ type: 'udp4', reuseAddr: true });
      let settled = false;
      const done = () => {
        if (!settled) {
          settled = true;
          resolve();
        }
      };

      arc.on('error', (err) => {
        this.warnings.push(`Bridge Dante ARC (${this.config.bindIp}:${this.config.danteArcPort}): ${err.message}`);
        try {
          arc.close();
        } catch {
          // ignore
        }
        if (this.arcSocket === arc) this.arcSocket = null;
        done();
      });

      arc.on('message', (msg, rinfo) => {
        const hdr = decodeArcHeader(msg);
        if (!hdr.valid) return;
        let reply: Buffer | null = null;
        const pv = hdr.protocolVersion ?? 0x27ff;
        const ack = (status: number, payload: Buffer = Buffer.alloc(0)) =>
          makeArcReply(hdr.sequenceId, hdr.opcode, status, payload, pv);
        switch (hdr.opcode) {
          case ARC_OPCODES.GET_DEVICE_NAME: {
            const p = Buffer.from(`${this.arcDeviceName}\0`, 'utf8');
            reply = ack(0x0001, p);
            break;
          }
          case ARC_OPCODES.SET_DEVICE_NAME: {
            const next = readCString(msg, 10);
            if (isValidDanteLabel(next)) {
              this.arcDeviceName = next;
              this.mdnsResponder?.update({ deviceName: next });
              reply = ack(0x0001);
            } else {
              reply = ack(0x0002);
            }
            break;
          }
          case ARC_OPCODES.GET_CHANNEL_COUNT: {
            const p = Buffer.alloc(4);
            p.writeUInt16BE(this.arcTxLabels.length, 0);
            p.writeUInt16BE(this.arcRxLabels.length, 2);
            reply = ack(0x0001, p);
            break;
          }
          case ARC_OPCODES.GET_TX_CHANNELS: {
            const start = Math.max(1, msg.length >= 14 ? msg.readUInt16BE(12) : 1);
            const ids: number[] = [];
            for (let i = start; i <= Math.min(this.arcTxLabels.length, start + 15); i++) {
              ids.push(i);
            }
            const headerLen = 12 + ids.length * 4;
            const strParts: Buffer[] = [];
            const entries: Array<{ id: number; off: number }> = [];
            let cursor = headerLen;
            for (const id of ids) {
              const sb = Buffer.from(`${this.arcTxLabels[id - 1]}\0`, 'utf8');
              entries.push({ id, off: cursor });
              strParts.push(sb);
              cursor += sb.length;
            }
            const out = Buffer.alloc(cursor);
            out.writeUInt16BE(pv, 0);
            out.writeUInt16BE(cursor, 2);
            out.writeUInt16BE(hdr.sequenceId & 0xffff, 4);
            out.writeUInt16BE(hdr.opcode & 0xffff, 6);
            out.writeUInt16BE(0x0001, 8);
            out.writeUInt16BE(entries.length, 10);
            entries.forEach((e, idx) => {
              out.writeUInt16BE(e.id, 12 + idx * 4);
              out.writeUInt16BE(e.off, 14 + idx * 4);
            });
            let pos = headerLen;
            for (const sb of strParts) {
              sb.copy(out, pos);
              pos += sb.length;
            }
            reply = out;
            break;
          }
          case ARC_OPCODES.GET_RX_CHANNELS: {
            const start = Math.max(1, msg.length >= 14 ? msg.readUInt16BE(12) : 1);
            const ids: number[] = [];
            for (let i = start; i <= Math.min(this.arcRxLabels.length, start + 15); i++) {
              ids.push(i);
            }
            const headerLen = 12 + ids.length * 8;
            const strParts: Buffer[] = [];
            const entries: Array<{ id: number; lblOff: number; txChOff: number; txDevOff: number }> = [];
            let cursor = headerLen;
            for (const id of ids) {
              const lb = Buffer.from(`${this.arcRxLabels[id - 1]}\0`, 'utf8');
              const lblOff = cursor;
              strParts.push(lb);
              cursor += lb.length;
              let txChOff = 0;
              let txDevOff = 0;
              const sub = this.arcSubscriptions.get(id);
              if (sub?.txChannelLabel && sub?.txDeviceName) {
                const cb = Buffer.from(`${sub.txChannelLabel}\0`, 'utf8');
                txChOff = cursor;
                strParts.push(cb);
                cursor += cb.length;
                const db = Buffer.from(`${sub.txDeviceName}\0`, 'utf8');
                txDevOff = cursor;
                strParts.push(db);
                cursor += db.length;
              }
              entries.push({ id, lblOff, txChOff, txDevOff });
            }
            const out = Buffer.alloc(cursor);
            out.writeUInt16BE(pv, 0);
            out.writeUInt16BE(cursor, 2);
            out.writeUInt16BE(hdr.sequenceId & 0xffff, 4);
            out.writeUInt16BE(hdr.opcode & 0xffff, 6);
            out.writeUInt16BE(0x0001, 8);
            out.writeUInt16BE(entries.length, 10);
            entries.forEach((e, idx) => {
              const base = 12 + idx * 8;
              out.writeUInt16BE(e.id, base);
              out.writeUInt16BE(e.lblOff, base + 2);
              out.writeUInt16BE(e.txChOff, base + 4);
              out.writeUInt16BE(e.txDevOff, base + 6);
            });
            let pos = headerLen;
            for (const sb of strParts) {
              sb.copy(out, pos);
              pos += sb.length;
            }
            reply = out;
            break;
          }
          case ARC_OPCODES.ADD_SUBSCRIPTION: {
            if (msg.length < 16) {
              reply = ack(0x0002);
              break;
            }
            const rxId = msg.readUInt16BE(10);
            const chOff = msg.readUInt16BE(12);
            const devOff = msg.readUInt16BE(14);
            if (chOff < 16 || chOff >= msg.length || devOff < 16 || devOff >= msg.length) {
              reply = ack(0x0002);
              break;
            }
            const txChannelLabel = readCString(msg, chOff);
            const txDeviceName = readCString(msg, devOff);
            if (
              rxId >= 1 &&
              rxId <= this.arcRxLabels.length &&
              isValidDanteLabel(txChannelLabel) &&
              isValidDanteLabel(txDeviceName)
            ) {
              this.arcSubscriptions.set(rxId, { txChannelLabel, txDeviceName });
              reply = ack(0x0001);
            } else {
              reply = ack(0x0002);
            }
            break;
          }
          case ARC_OPCODES.CLEAR_SUBSCRIPTION: {
            const rxId = msg.length >= 12 ? msg.readUInt16BE(10) : 0;
            if (rxId >= 1 && rxId <= this.arcRxLabels.length) {
              this.arcSubscriptions.delete(rxId);
              reply = ack(0x0001);
            } else {
              reply = ack(0x0002);
            }
            break;
          }
          case ARC_OPCODES.SET_TX_CHANNEL_NAME: {
            const chId = msg.length >= 12 ? msg.readUInt16BE(10) : 0;
            const label = msg.length >= 13 ? readCString(msg, 12) : '';
            if (chId >= 1 && chId <= this.arcTxLabels.length && isValidDanteLabel(label)) {
              this.arcTxLabels[chId - 1] = label;
              reply = ack(0x0001);
            } else {
              reply = ack(0x0002);
            }
            break;
          }
          case ARC_OPCODES.SET_RX_CHANNEL_NAME: {
            const chId = msg.length >= 12 ? msg.readUInt16BE(10) : 0;
            const label = msg.length >= 13 ? readCString(msg, 12) : '';
            if (chId >= 1 && chId <= this.arcRxLabels.length && isValidDanteLabel(label)) {
              this.arcRxLabels[chId - 1] = label;
              reply = ack(0x0001);
            } else {
              reply = ack(0x0002);
            }
            break;
          }
          case ARC_OPCODES.SET_CLOCK_CONFIG: {
            // Wire layout (allineato a controller danteWire.ts, backend C++ e simulatore):
            // byte 8-9 = 0x0000/0x0001 riservati, byte 10 = flags (bit0 Preferred Leader, bit1 Sync to External),
            // byte 11 = dominio PTP (0..127), byte 12 = priority1 (0..255), byte 13 = riservato.
            if (msg.length < 13) {
              reply = ack(0x0002);
              break;
            }
            const flags = msg.readUInt8(10);
            const preferredLeader = (flags & 0x0001) !== 0;
            const syncToExternal = (flags & 0x0002) !== 0;
            const domain = msg.readUInt8(11);
            const priority1 = msg.readUInt8(12);
            if (domain > 127) {
              reply = ack(0x0002);
              break;
            }
            const currentAsio = resolveAsioSafe(this.config);
            this.config = {
              ...this.config,
              ptpDomain: this.config.danteArcBridge ? domain : this.config.ptpDomain,
              asio: {
                ...currentAsio,
                preferredLeader,
                syncToExternal,
                // Il clock di rete resta sempre automatico: nessuna sorgente manuale.
                clockSource: 'ptp_aes67',
              },
            };
            this.clockPriority1 = priority1;
            this.persistState();
            reply = ack(0x0001);
            break;
          }
          default:
            reply = ack(0x0002);
            break;
        }
        if (reply) {
          arc.send(reply, rinfo.port, rinfo.address);
        }
      });

      arc.bind(this.config.danteArcPort, this.config.bindIp, () => {
        this.arcSocket = arc;
        done();
      });
    });

    // Optional ConMon UDP telemetry responder reporting real RTP jitter & levels
    await new Promise<void>((resolve) => {
      const cm = dgram.createSocket({ type: 'udp4', reuseAddr: true });
      let settled = false;
      const done = () => {
        if (!settled) {
          settled = true;
          resolve();
        }
      };

      cm.on('error', (err) => {
        this.warnings.push(`Bridge ConMon (${this.config.bindIp}:${this.config.danteConmonPort}): ${err.message}`);
        try {
          cm.close();
        } catch {
          // ignore
        }
        if (this.conmonSocket === cm) this.conmonSocket = null;
        done();
      });

      cm.on('message', (msg, rinfo) => {
        if (msg.length < 8) return;
        const head = msg.readUInt16BE(0);
        const seq = msg.readUInt16BE(4);
        const op = msg.readUInt16BE(6);
        if (!resolveConMonLayout(head) || op !== CONMON_TELEMETRY_OPCODE) return;

        const txLevelsDb: number[] = [];
        for (const rt of this.txRuntimes) {
          for (const m of rt.levels) txLevelsDb.push(m.peakDbfs);
        }
        while (txLevelsDb.length < this.arcTxLabels.length) txLevelsDb.push(-96);

        const rxLevelsDb: number[] = [];
        let maxJitterUs = 0;
        let droppedPackets = 0;
        for (const rt of this.rxRuntimes) {
          maxJitterUs = Math.max(maxJitterUs, rt.jitterUs);
          droppedPackets += rt.lostPackets;
          for (const m of rt.levels) rxLevelsDb.push(m.peakDbfs);
        }
        while (rxLevelsDb.length < this.arcRxLabels.length) rxLevelsDb.push(-96);

        const reply = encodeConMonTelemetryReply(seq, {
          temperatureC: 35.0,
          uptimeHours: Number(((Date.now() - this.arcUptimeStartMs) / 3_600_000).toFixed(2)),
          offsetUs: 0.0,
          jitterUs: maxJitterUs,
          frequencyOffsetPpm: 0.0,
          primaryLinkUp: true,
          secondaryLinkUp: false,
          primarySpeedMbps: 1000,
          secondarySpeedMbps: 0,
          rxErrors: 0,
          txErrors: 0,
          crcErrors: 0,
          droppedPackets,
          latencyHistogram: [92, 6, 2, 0, 0, 0],
          txLevelsDb: txLevelsDb.slice(0, this.arcTxLabels.length),
          rxLevelsDb: rxLevelsDb.slice(0, this.arcRxLabels.length),
        });
        cm.send(reply, rinfo.port, rinfo.address);
      });

      cm.bind(this.config.danteConmonPort, this.config.bindIp, () => {
        this.conmonSocket = cm;
        done();
      });
    });
  }
}

export const virtualSoundcardManager = new VirtualSoundcardManager();
