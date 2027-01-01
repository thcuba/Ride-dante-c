/**
 * Route di sistema per Dante Control Linux (parità con il backend C++20):
 *  - GET  /api/activator/modules
 *  - GET  /api/audio-bridge/status
 *  - POST /api/audio-bridge/config
 *  - POST /api/audio-bridge/apply
 *  - POST /api/audio-bridge/stop
 *  - POST /api/presets/export-compressed (zlib + SHA-256)
 *  - POST /api/presets/import-compressed (verifica SHA-256 prima di inflate, max 4 MB)
 *  - POST /api/diagnostics/run (diagnostica guidata ARC/ConMon/AudioBridge/Activator)
 *  - WebSocket RFC-6455 live su /ws/live (zero dipendenze npm esterne)
 */

import { execFile } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import type http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import type net from 'node:net';
import { promisify } from 'node:util';
import zlib from 'node:zlib';
import { Router } from 'express';
import {
  decodeArcHeader,
  decodeConMonTelemetryReply,
  encodeArcGetDeviceName,
  encodeConMonTelemetryRequest,
  isAllowedDanteTargetIp,
  isAllowedMulticastIpv4,
  isStrictIpv4,
} from '../utils/danteWire.ts';
import { commandExistsOnPlatform, isWindowsPlatform } from './platform.ts';

const execFileAsync = promisify(execFile);

const WS_MAGIC_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';

/** Elenca i driver ASIO realmente registrati in HKLM\SOFTWARE\ASIO (solo Windows). */
async function detectWindowsAsioDrivers(): Promise<string[]> {
  if (!isWindowsPlatform()) return [];
  try {
    const { stdout } = await execFileAsync('reg', ['query', 'HKLM\\SOFTWARE\\ASIO'], { timeout: 1500 });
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
const AUDINATE_LICENSES_URL =
  'https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/';

export type BridgeBackend = 'pipewire' | 'jack' | 'windows_asio_wasapi';

export interface AudioBridgeConfig {
  backend: BridgeBackend;
  nodeName: string;
  interfaceName: string;
  txMulticastIp: string;
  txPort: number;
  rxMulticastIp: string;
  rxPort: number;
  sampleRate: number;
  quantumSamples: number;
  txChannels: number;
  rxChannels: number;
  packetTimeMs: number;
  encoding: 'L16' | 'L24';
}

export interface ActivatorModuleEntry {
  id: string;
  name: string;
  referenceVersion: string;
  detectedVersion: string;
  license: string;
  role: string;
  debianPackage: string;
  availability: 'compiled_in' | 'runtime_so_present' | 'builtin_fallback';
  runtimeSoFound: boolean;
  runtimeSoPath: string;
  activeBackend: string;
}

export interface ArcExchangeLike {
  status: 'reply' | 'timeout' | 'error';
  rttMs?: number;
  rxBuf?: Buffer;
  errorMessage?: string;
}

export interface SystemRouterDeps {
  sendArcExchange: (ip: string, port: number, frame: Uint8Array, timeoutMs?: number) => Promise<ArcExchangeLike>;
  getDiscoverySummary?: () => { devicesCount?: number; activeStreams?: number };
}

export interface LiveWsHub {
  broadcast: (payload: Record<string, unknown>) => void;
  getClientCount: () => number;
  close: () => void;
}

function sanitizeNodeName(raw: string, fallback = 'DanteAES67VSC'): string {
  const cleaned = raw.replace(/[^A-Za-z0-9_-]/g, '').slice(0, 31);
  return cleaned || fallback;
}

function sanitizeIfaceName(raw: string): string {
  const cleaned = raw.replace(/[^A-Za-z0-9_.:-]/g, '').slice(0, 31);
  return cleaned || 'eth0';
}

function isAllowedStreamIp(ip: string): boolean {
  if (!isStrictIpv4(ip)) return false;
  return isAllowedMulticastIpv4(ip) || isAllowedDanteTargetIp(ip);
}

function isValidRtpPort(port: number): boolean {
  return Number.isInteger(port) && port >= 1024 && port <= 65535;
}

function findSoFile(candidates: string[]): string {
  if (isWindowsPlatform()) return '';
  const searchDirs = [
    '/usr/lib/x86_64-linux-gnu',
    '/lib/x86_64-linux-gnu',
    '/usr/lib64',
    '/usr/lib',
  ];
  for (const dir of searchDirs) {
    for (const name of candidates) {
      const full = path.join(dir, name);
      try {
        if (fs.existsSync(full)) return full;
      } catch {
        // ignore permission errors
      }
    }
  }
  return '';
}

function inspectActivatorModules(): {
  audinateUrl: string;
  modules: ActivatorModuleEntry[];
  summary: { total: number; compiledIn: number; runtimeSoPresent: number; builtinFallback: number };
} {
  const defs: Array<{
    id: string;
    name: string;
    ref: string;
    license: string;
    role: string;
    pkg: string;
    so: string[];
    nodeBuiltin?: string;
  }> = [
    {
      id: 'openssl',
      name: 'OpenSSL',
      ref: '3.3.1',
      license: 'Apache-2.0',
      role: 'TLS 1.3, SHA-256 checksum & SHA-1 WebSocket accept key',
      pkg: 'libssl-dev',
      so: ['libcrypto.so.3', 'libssl.so.3'],
      nodeBuiltin: `node:crypto (OpenSSL ${process.versions.openssl || '3.x'})`,
    },
    {
      id: 'libsodium',
      name: 'libsodium',
      ref: '1.0.19',
      license: 'ISC',
      role: 'CSPRNG sequenze ARC/ConMon e primitive crittografiche',
      pkg: 'libsodium-dev',
      so: ['libsodium.so.23', 'libsodium.so.26', 'libsodium.so'],
    },
    {
      id: 'curl',
      name: 'cURL',
      ref: '8.8.0',
      license: 'curl',
      role: 'Client HTTPS verifica aggiornamenti GitHub Releases',
      pkg: 'libcurl4-openssl-dev',
      so: ['libcurl.so.4', 'libcurl.so'],
    },
    {
      id: 'jansson',
      name: 'jansson',
      ref: '2.13.1',
      license: 'MIT',
      role: 'Parser/validatore JSON C per API REST e telemetria',
      pkg: 'libjansson-dev',
      so: ['libjansson.so.4', 'libjansson.so'],
    },
    {
      id: 'jsoncpp',
      name: 'jsoncpp',
      ref: '1.9.5',
      license: 'MIT',
      role: 'Adapter serializzazione JSON C++',
      pkg: 'libjsoncpp-dev',
      so: ['libjsoncpp.so.25', 'libjsoncpp.so.24', 'libjsoncpp.so'],
    },
    {
      id: 'zlib',
      name: 'zlib',
      ref: '1.2.11',
      license: 'Zlib',
      role: 'Compressione/decompressione preset backup con limite anti zip-bomb',
      pkg: 'zlib1g-dev',
      so: ['libz.so.1', 'libz.so'],
      nodeBuiltin: `node:zlib (${process.versions.zlib || 'builtin'})`,
    },
    {
      id: 'websocketpp',
      name: 'WebSocket++',
      ref: '0.8.2',
      license: 'BSD-3-Clause',
      role: 'Streaming live RFC-6455 su /ws/live per meter, eventi e diagnostica',
      pkg: 'libwebsocketpp-dev',
      so: [],
      nodeBuiltin: 'RFC-6455 builtin (/ws/live)',
    },
    {
      id: 'asio',
      name: 'asio',
      ref: '1.18.1',
      license: 'BSL-1.0',
      role: 'I/O UDP asincrono per scambi ARC 4440 e ConMon 8700',
      pkg: 'libasio-dev',
      so: [],
      nodeBuiltin: 'node:dgram (UDP)',
    },
    {
      id: 'boost',
      name: 'Boost',
      ref: '1.83.0',
      license: 'BSL-1.0',
      role: 'Utility di supporto cross-platform (C++20)',
      pkg: 'libboost-dev',
      so: [],
    },
    {
      id: 'mdnsresponder',
      name: 'mDNSResponder / Avahi DNS-SD',
      ref: '379.27.1',
      license: 'Apache-2.0',
      role: 'Discovery Bonjour/DNS-SD _netaudio-arc._udp',
      pkg: 'libavahi-compat-libdnssd-dev',
      so: ['libdns_sd.so.1', 'libavahi-client.so.3'],
    },
  ];

  let compiledIn = 0;
  let runtimeSoPresent = 0;
  let builtinFallback = 0;

  const modules: ActivatorModuleEntry[] = defs.map((d) => {
    const soPath = findSoFile(d.so);
    let availability: ActivatorModuleEntry['availability'] = 'builtin_fallback';
    let activeBackend = d.nodeBuiltin || 'C++20 builtin / preview fallback';
    let detectedVersion = 'builtin';

    if (soPath) {
      availability = 'runtime_so_present';
      activeBackend = d.nodeBuiltin ? `${d.nodeBuiltin} · ${path.basename(soPath)}` : `${path.basename(soPath)} (dlopen C++)`;
      detectedVersion = d.ref === '3.3.1' ? (process.versions.openssl || '3.x') : 'runtime .so';
      runtimeSoPresent++;
    } else if (d.nodeBuiltin) {
      availability = 'compiled_in';
      detectedVersion = d.id === 'zlib' ? (process.versions.zlib || d.ref) : 'attivo';
      compiledIn++;
    } else {
      builtinFallback++;
    }

    return {
      id: d.id,
      name: d.name,
      referenceVersion: d.ref,
      detectedVersion,
      license: d.license,
      role: d.role,
      debianPackage: d.pkg,
      availability,
      runtimeSoFound: Boolean(soPath),
      runtimeSoPath: soPath,
      activeBackend,
    };
  });

  return {
    audinateUrl: AUDINATE_LICENSES_URL,
    modules,
    summary: {
      total: modules.length,
      compiledIn,
      runtimeSoPresent,
      builtinFallback,
    },
  };
}

function generatePipeWireDropin(cfg: AudioBridgeConfig): string {
  const safeName = sanitizeNodeName(cfg.nodeName);
  const safeIface = sanitizeIfaceName(cfg.interfaceName);
  const fmt = cfg.encoding === 'L16' ? 'S16BE' : 'S24BE';
  return [
    '# ~/.config/pipewire/pipewire.conf.d/50-dante-aes67-vsc.conf',
    '# Bridge reale PipeWire <-> AES67 RTP/SAP (Linux x86_64)',
    'context.properties = {',
    `  default.clock.rate = ${cfg.sampleRate}`,
    `  default.clock.quantum = ${cfg.quantumSamples}`,
    '  default.clock.allowed-rates = [ 44100 48000 88200 96000 ]',
    '}',
    '',
    'context.modules = [',
    '  {',
    '    name = libpipewire-module-rtp-sink',
    '    args = {',
    `      local.ifname = "${safeIface}"`,
    `      destination.ip = "${cfg.txMulticastIp}"`,
    `      destination.port = ${cfg.txPort}`,
    `      sess.name = "${safeName}-TX"`,
    `      sess.min-ptime = ${cfg.packetTimeMs}`,
    `      sess.max-ptime = ${cfg.packetTimeMs}`,
    '      sess.sap.announce = true',
    `      audio.format = "${fmt}"`,
    `      audio.rate = ${cfg.sampleRate}`,
    `      audio.channels = ${cfg.txChannels}`,
    '      node.name = "dante_aes67_tx"',
    `      node.description = "${safeName} AES67 TX"`,
    '      stream.props = { media.class = "Audio/Sink" }',
    '    }',
    '  }',
    '  {',
    '    name = libpipewire-module-rtp-source',
    '    args = {',
    `      local.ifname = "${safeIface}"`,
    `      source.ip = "${cfg.rxMulticastIp}"`,
    `      source.port = ${cfg.rxPort}`,
    `      sess.name = "${safeName}-RX"`,
    '      sess.sap.listen = true',
    `      audio.format = "${fmt}"`,
    `      audio.rate = ${cfg.sampleRate}`,
    `      audio.channels = ${cfg.rxChannels}`,
    '      node.name = "dante_aes67_rx"',
    `      node.description = "${safeName} AES67 RX"`,
    '      stream.props = { media.class = "Audio/Source" }',
    '    }',
    '  }',
    ']',
    '',
  ].join('\n');
}

function generateJackScript(cfg: AudioBridgeConfig): string {
  const safeName = sanitizeNodeName(cfg.nodeName);
  return [
    '# Avvio server JACK (oppure wrapper pw-jack su host PipeWire)',
    `pw-metadata -n settings 0 clock.force-rate ${cfg.sampleRate}`,
    `pw-metadata -n settings 0 clock.force-quantum ${cfg.quantumSamples}`,
    `jackd -d dummy -r ${cfg.sampleRate} -p ${cfg.quantumSamples} -C ${cfg.rxChannels} -P ${cfg.txChannels} &`,
    `# Collegamento nodo AES67: ${safeName} (${cfg.txChannels}x${cfg.rxChannels})`,
  ].join('\n');
}

function generateWindowsProfile(cfg: AudioBridgeConfig): string {
  // Profilo descrittivo del solo Dante Control: questo server NON installa driver.
  // Il driver ASIO nativo (Dante Virtual Soundcard ASIO, dante_vsc_asio.dll) viene compilato e
  // registrato dall'installer di AES67 Virtual Soundcard, che gestisce anche il bridge RTP-ASIO.
  // FlexASIO resta solo un'alternativa legacy di terze parti e non legge questo file.
  const safeName = sanitizeNodeName(cfg.nodeName);
  return [
    '# Profilo descrittivo AES67 Virtual Soundcard per driver ASIO su Windows (non installa alcun driver)',
    `# Nome nodo/scheda: ${safeName}`,
    '# Driver consigliato: Dante Virtual Soundcard ASIO (nativo, incluso nell\'installer di AES67 Virtual Soundcard).',
    '# Alternativa legacy di terze parti: FlexASIO (https://github.com/dechamps/FlexASIO).',
    'backend = "Windows WASAPI"',
    `sampleRate = ${cfg.sampleRate}`,
    `bufferSizeSamples = ${cfg.quantumSamples}`,
    `inputChannels = ${cfg.rxChannels}`,
    `outputChannels = ${cfg.txChannels}`,
    `txMulticast = "${cfg.txMulticastIp}:${cfg.txPort}"`,
    `rxMulticast = "${cfg.rxMulticastIp}:${cfg.rxPort}"`,
    '# Nota: il bridge audio reale (DAW <-> RTP AES67) lo gestisce AES67 Virtual Soundcard con il driver ASIO nativo.',
    '',
  ].join('\n');
}

function resolveBridgeConfigPath(backend: BridgeBackend): string {
  if (backend === 'windows_asio_wasapi' || isWindowsPlatform()) {
    const base = process.env.LOCALAPPDATA || process.cwd();
    return path.join(base, 'DanteControlLinux', 'flexasio-aes67-profile.toml');
  }
  const base = process.env.XDG_CONFIG_HOME || path.join(os.homedir() || '/tmp', '.config');
  if (backend === 'jack') {
    return path.join(base, 'dante-control-linux', 'dante-aes67-jack.sh');
  }
  return path.join(base, 'pipewire', 'pipewire.conf.d', '50-dante-aes67-vsc.conf');
}

class AudioBridgeState {
  active = false;
  config: AudioBridgeConfig = {
    backend: isWindowsPlatform() ? 'windows_asio_wasapi' : 'pipewire',
    nodeName: 'DanteAES67VSC',
    interfaceName: 'eth0',
    txMulticastIp: '239.69.1.10',
    txPort: 5004,
    rxMulticastIp: '239.69.1.11',
    rxPort: 5004,
    sampleRate: 48000,
    quantumSamples: 128,
    txChannels: 8,
    rxChannels: 8,
    packetTimeMs: 1.0,
    encoding: 'L24',
  };
  configPath = resolveBridgeConfigPath(isWindowsPlatform() ? 'windows_asio_wasapi' : 'pipewire');
  message = 'Bridge pronto (nessun file di configurazione ancora applicato).';
  updatedAt = new Date().toISOString();
  private cachedBinaries: {
    checkedAt: number;
    pipewire: boolean;
    pwCli: boolean;
    pwDump: boolean;
    pwLoopback: boolean;
    pwJack: boolean;
    pactl: boolean;
    jackd: boolean;
    jackLsp: boolean;
    ptp4l: boolean;
  } | null = null;

  getPreview(): string {
    if (this.config.backend === 'jack') return generateJackScript(this.config);
    if (this.config.backend === 'windows_asio_wasapi') return generateWindowsProfile(this.config);
    return generatePipeWireDropin(this.config);
  }

  private async getBinaryAvailability() {
    const now = Date.now();
    if (this.cachedBinaries && now - this.cachedBinaries.checkedAt < 30_000) {
      return this.cachedBinaries;
    }
    const [pipewire, pwCli, pwDump, pwLoopback, pwJack, pactl, jackd, jackLsp, ptp4l] = await Promise.all([
      commandExistsOnPlatform('pipewire', 1000),
      commandExistsOnPlatform('pw-cli', 1000),
      commandExistsOnPlatform('pw-dump', 1000),
      commandExistsOnPlatform('pw-loopback', 1000),
      commandExistsOnPlatform('pw-jack', 1000),
      commandExistsOnPlatform('pactl', 1000),
      commandExistsOnPlatform('jackd', 1000),
      commandExistsOnPlatform('jack_lsp', 1000),
      commandExistsOnPlatform('ptp4l', 1000),
    ]);
    this.cachedBinaries = {
      checkedAt: now,
      pipewire,
      pwCli,
      pwDump,
      pwLoopback,
      pwJack,
      pactl,
      jackd,
      jackLsp,
      ptp4l,
    };
    return this.cachedBinaries;
  }

  async detectToolsAndNodes() {
    const windowsHost = isWindowsPlatform();
    if (windowsHost) {
      return {
        tools: {
          pipewire: false,
          pwCli: false,
          pwDump: false,
          pwLoopback: false,
          pwJack: false,
          pactl: false,
          jackd: false,
          jackLsp: false,
          ptp4l: false,
          pipewireDaemonActive: false,
          jackDaemonActive: false,
          windowsHost: true,
          detectedWindowsAsioDrivers: await detectWindowsAsioDrivers(),
        },
        liveNodes: [] as Array<{ id: string; name: string; mediaClass: string }>,
      };
    }

    const { pipewire, pwCli, pwDump, pwLoopback, pwJack, pactl, jackd, jackLsp, ptp4l } =
      await this.getBinaryAvailability();

    let pipewireDaemonActive = false;
    let jackDaemonActive = false;
    const liveNodes: Array<{ id: string; name: string; mediaClass: string }> = [];

    if (pwCli) {
      try {
        const { stdout } = await execFileAsync('pw-cli', ['list-objects', 'Node'], { timeout: 1200 });
        pipewireDaemonActive = stdout.trim().length > 0;
        let curId = 'pw';
        for (const line of stdout.split('\n')) {
          if (liveNodes.length >= 24) break;
          if (line.includes('id ') && line.includes('PipeWire:Interface:Node')) {
            curId = line.trim().slice(0, 16);
          } else if (line.includes('node.name')) {
            const m = /"([^"]+)"/.exec(line);
            if (m) liveNodes.push({ id: curId, name: m[1], mediaClass: 'PipeWire Node' });
          }
        }
      } catch {
        pipewireDaemonActive = false;
      }
    }

    if (jackLsp) {
      try {
        const { stdout } = await execFileAsync('jack_lsp', [], { timeout: 1200 });
        const lines = stdout.split('\n').map((l) => l.trim()).filter(Boolean);
        jackDaemonActive = lines.length > 0;
        if (liveNodes.length === 0) {
          lines.slice(0, 24).forEach((name, idx) => {
            liveNodes.push({ id: `jack-${idx + 1}`, name, mediaClass: 'JACK Port' });
          });
        }
      } catch {
        jackDaemonActive = false;
      }
    }

    return {
      tools: {
        pipewire,
        pwCli,
        pwDump,
        pwLoopback,
        pwJack,
        pactl,
        jackd,
        jackLsp,
        ptp4l,
        pipewireDaemonActive,
        jackDaemonActive,
        windowsHost: false,
        detectedWindowsAsioDrivers: [] as string[],
      },
      liveNodes,
    };
  }

  async getStatus() {
    const { tools, liveNodes } = await this.detectToolsAndNodes();
    const oneWayMs = (this.config.quantumSamples / this.config.sampleRate) * 1000;
    return {
      active: this.active,
      platform: os.platform(),
      config: this.config,
      tools,
      liveNodes,
      estimatedLatencyMs: Math.round((oneWayMs * 2 + this.config.packetTimeMs) * 100) / 100,
      configPath: this.configPath,
      configPreview: this.getPreview(),
      message: this.message,
      updatedAt: this.updatedAt,
    };
  }
}

const sharedBridge = new AudioBridgeState();

function buildWsFrame(opcode: number, payload: Buffer): Buffer {
  const len = payload.length;
  let header: Buffer;
  if (len < 126) {
    header = Buffer.alloc(2);
    header[0] = 0x80 | (opcode & 0x0f);
    header[1] = len;
  } else if (len <= 0xffff) {
    header = Buffer.alloc(4);
    header[0] = 0x80 | (opcode & 0x0f);
    header[1] = 126;
    header.writeUInt16BE(len, 2);
  } else {
    header = Buffer.alloc(10);
    header[0] = 0x80 | (opcode & 0x0f);
    header[1] = 127;
    header.writeBigUInt64BE(BigInt(len), 2);
  }
  return Buffer.concat([header, payload]);
}

export const LIVE_WS_PING_INTERVAL_MS = 15_000;
export const LIVE_WS_CLIENT_TIMEOUT_MS = 45_000;

export function shouldPingLiveClient(
  now: number,
  state: { lastActivityAt: number; lastPingAt: number }
): 'none' | 'ping' | 'drop' {
  const silentMs = now - state.lastActivityAt;
  if (silentMs >= LIVE_WS_CLIENT_TIMEOUT_MS) return 'drop';
  if (silentMs >= LIVE_WS_PING_INTERVAL_MS && now - state.lastPingAt >= LIVE_WS_PING_INTERVAL_MS) {
    return 'ping';
  }
  return 'none';
}

export function attachLiveWebSocket(
  server: http.Server,
  getExtraSnapshot?: () => Record<string, unknown>
): LiveWsHub {
  const clients = new Map<net.Socket, { lastActivityAt: number; lastPingAt: number }>();
  let seq = 0;
  let telemetryPollInFlight = false;
  let lastHeartbeatAt = 0;

  const broadcast = (payload: Record<string, unknown>) => {
    if (clients.size === 0) return;
    const frame = buildWsFrame(0x1, Buffer.from(JSON.stringify(payload), 'utf8'));
    for (const sock of clients.keys()) {
      if (sock.destroyed || !sock.writable) {
        clients.delete(sock);
        sock.destroy();
        continue;
      }
      try {
        sock.write(frame);
      } catch {
        clients.delete(sock);
        sock.destroy();
      }
    }
  };

  const heartbeat = (now: number) => {
    if (now - lastHeartbeatAt < 1000) return;
    lastHeartbeatAt = now;
    for (const [sock, state] of clients) {
      if (sock.destroyed || !sock.writable) {
        clients.delete(sock);
        sock.destroy();
        continue;
      }
      const action = shouldPingLiveClient(now, state);
      if (action === 'drop') {
        clients.delete(sock);
        sock.destroy();
        continue;
      }
      if (action === 'ping') {
        state.lastPingAt = now;
        try {
          sock.write(buildWsFrame(0x9, Buffer.from([0xd0, 0x17])));
        } catch {
          clients.delete(sock);
          sock.destroy();
        }
      }
    }
  };

  server.on('upgrade', (req, socket, _head) => {
    const reqUrl = new URL(req.url || '/', 'http://127.0.0.1');
    if (reqUrl.pathname !== '/ws/live') {
      socket.destroy();
      return;
    }
    const key = req.headers['sec-websocket-key'];
    const upgrade = String(req.headers.upgrade || '').toLowerCase();
    if (upgrade !== 'websocket' || typeof key !== 'string' || !key) {
      socket.write('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }
    const accept = crypto.createHash('sha1').update(`${key}${WS_MAGIC_GUID}`).digest('base64');
    socket.write(
      [
        'HTTP/1.1 101 Switching Protocols',
        'Upgrade: websocket',
        'Connection: Upgrade',
        `Sec-WebSocket-Accept: ${accept}`,
        '',
        '',
      ].join('\r\n')
    );

    const tcpSocket = socket as net.Socket;
    const now = Date.now();
    const state = { lastActivityAt: now, lastPingAt: 0 };
    clients.set(tcpSocket, state);

    // Send immediate welcome snapshot
    const welcome = {
      type: 'telemetry',
      seq: ++seq,
      timestamp: new Date().toISOString(),
      wsClients: clients.size,
      activatorModules: inspectActivatorModules().summary,
      ...(getExtraSnapshot ? getExtraSnapshot() : {}),
    };
    try {
      tcpSocket.write(buildWsFrame(0x1, Buffer.from(JSON.stringify(welcome), 'utf8')));
    } catch {
      clients.delete(tcpSocket);
      tcpSocket.destroy();
      return;
    }

    let pending = Buffer.alloc(0);
    tcpSocket.on('data', (chunk: Buffer) => {
      state.lastActivityAt = Date.now();
      pending = Buffer.concat([pending, chunk]);
      while (pending.length >= 2) {
        const opcode = pending[0] & 0x0f;
        const masked = (pending[1] & 0x80) !== 0;
        let payloadLen = pending[1] & 0x7f;
        let offset = 2;
        if (payloadLen === 126) {
          if (pending.length < 4) return;
          payloadLen = pending.readUInt16BE(2);
          offset = 4;
        } else if (payloadLen === 127) {
          if (pending.length < 10) return;
          payloadLen = Number(pending.readBigUInt64BE(2));
          offset = 10;
        }
        if (payloadLen > 64 * 1024) {
          tcpSocket.destroy();
          return;
        }
        const maskLen = masked ? 4 : 0;
        if (pending.length < offset + maskLen + payloadLen) return;
        const mask = masked ? pending.subarray(offset, offset + 4) : null;
        const payload = Buffer.from(pending.subarray(offset + maskLen, offset + maskLen + payloadLen));
        pending = pending.subarray(offset + maskLen + payloadLen);

        if (mask) {
          for (let i = 0; i < payload.length; i++) {
            payload[i] ^= mask[i % 4];
          }
        }
        if (opcode === 0x8) {
          try {
            tcpSocket.write(buildWsFrame(0x8, Buffer.alloc(0)));
          } catch {
            // ignore
          }
          tcpSocket.end();
          return;
        }
        if (opcode === 0x9) {
          try {
            tcpSocket.write(buildWsFrame(0xa, payload));
          } catch {
            tcpSocket.destroy();
            return;
          }
        }
      }
    });

    const cleanup = () => {
      clients.delete(tcpSocket);
    };
    tcpSocket.on('close', cleanup);
    tcpSocket.on('error', cleanup);
  });

  const interval = setInterval(() => {
    heartbeat(Date.now());
    if (clients.size === 0 || telemetryPollInFlight) return;
    telemetryPollInFlight = true;
    void (async () => {
      try {
        const bridgeStatus = await sharedBridge.getStatus();
        if (clients.size === 0) return;
        broadcast({
          type: 'telemetry',
          seq: ++seq,
          timestamp: new Date().toISOString(),
          wsClients: clients.size,
          audioBridge: {
            active: bridgeStatus.active,
            backend: bridgeStatus.config.backend,
            estimatedLatencyMs: bridgeStatus.estimatedLatencyMs,
            pipewireDaemonActive: bridgeStatus.tools.pipewireDaemonActive,
            jackDaemonActive: bridgeStatus.tools.jackDaemonActive,
            liveNodeCount: bridgeStatus.liveNodes.length,
          },
          activatorModules: inspectActivatorModules().summary,
          ...(getExtraSnapshot ? getExtraSnapshot() : {}),
        });
      } catch {
        // Telemetry failures must not overlap future polls or crash the hub.
      } finally {
        telemetryPollInFlight = false;
      }
    })();
  }, 2000);
  interval.unref?.();

  return {
    broadcast,
    getClientCount: () => {
      for (const [sock] of clients) {
        if (sock.destroyed || !sock.writable) clients.delete(sock);
      }
      return clients.size;
    },
    close: () => {
      clearInterval(interval);
      for (const s of clients.keys()) {
        try {
          s.write(buildWsFrame(0x8, Buffer.alloc(0)));
        } catch {
          // ignore
        }
        s.destroy();
      }
      clients.clear();
    },
  };
}

export function createSystemRouter(deps: SystemRouterDeps, getWsHub?: () => LiveWsHub | null): Router {
  const router = Router();

  router.get('/activator/modules', (_req, res) => {
    res.json(inspectActivatorModules());
  });

  router.get('/audio-bridge/status', async (_req, res) => {
    res.json(await sharedBridge.getStatus());
  });

  router.post('/audio-bridge/config', async (req, res) => {
    const body = req.body ?? {};
    const next: AudioBridgeConfig = { ...sharedBridge.config };

    if (typeof body.backend === 'string') {
      if (body.backend === 'pipewire' || body.backend === 'jack' || body.backend === 'windows_asio_wasapi') {
        next.backend = body.backend;
      } else {
        res.status(400).json({ error: 'Backend audio bridge non valido.' });
        return;
      }
    }
    if (typeof body.nodeName === 'string') {
      if (!body.nodeName.trim() || body.nodeName.length > 31) {
        res.status(400).json({ error: 'Nome nodo non valido (1-31 caratteri).' });
        return;
      }
      next.nodeName = sanitizeNodeName(body.nodeName);
    }
    if (typeof body.interfaceName === 'string') {
      next.interfaceName = sanitizeIfaceName(body.interfaceName);
    }
    if (typeof body.txMulticastIp === 'string') {
      if (!isAllowedStreamIp(body.txMulticastIp)) {
        res.status(400).json({ error: 'IP TX multicast/loopback non consentito.' });
        return;
      }
      next.txMulticastIp = body.txMulticastIp;
    }
    if (typeof body.rxMulticastIp === 'string') {
      if (!isAllowedStreamIp(body.rxMulticastIp)) {
        res.status(400).json({ error: 'IP RX multicast/loopback non consentito.' });
        return;
      }
      next.rxMulticastIp = body.rxMulticastIp;
    }
    if (body.txPort !== undefined) {
      const p = Number(body.txPort);
      if (!isValidRtpPort(p)) {
        res.status(400).json({ error: 'Porta RTP TX non valida (1024-65535).' });
        return;
      }
      next.txPort = p;
    }
    if (body.rxPort !== undefined) {
      const p = Number(body.rxPort);
      if (!isValidRtpPort(p)) {
        res.status(400).json({ error: 'Porta RTP RX non valida (1024-65535).' });
        return;
      }
      next.rxPort = p;
    }
    if (body.sampleRate !== undefined) {
      const sr = Number(body.sampleRate);
      if (![44100, 48000, 88200, 96000].includes(sr)) {
        res.status(400).json({ error: 'Sample rate non supportato.' });
        return;
      }
      next.sampleRate = sr;
    }
    if (body.quantumSamples !== undefined) {
      const q = Number(body.quantumSamples);
      if (![32, 48, 64, 96, 128, 256, 512, 1024].includes(q)) {
        res.status(400).json({ error: 'Buffer quantum non valido (32..1024).' });
        return;
      }
      next.quantumSamples = q;
    }
    if (body.txChannels !== undefined) {
      const ch = Number(body.txChannels);
      if (!Number.isFinite(ch) || !Number.isInteger(ch) || ch < 1 || ch > 32) {
        res.status(400).json({ error: 'Numero canali TX non valido (1-32).' });
        return;
      }
      next.txChannels = ch;
    }
    if (body.rxChannels !== undefined) {
      const ch = Number(body.rxChannels);
      if (!Number.isFinite(ch) || !Number.isInteger(ch) || ch < 1 || ch > 32) {
        res.status(400).json({ error: 'Numero canali RX non valido (1-32).' });
        return;
      }
      next.rxChannels = ch;
    }
    if (body.encoding === 'L16' || body.encoding === 'L24') {
      next.encoding = body.encoding;
    }

    sharedBridge.config = next;
    sharedBridge.configPath = resolveBridgeConfigPath(next.backend);
    sharedBridge.updatedAt = new Date().toISOString();
    sharedBridge.message = 'Configurazione bridge aggiornata.';
    const status = await sharedBridge.getStatus();
    getWsHub?.()?.broadcast({ type: 'audio_bridge', timestamp: status.updatedAt, active: status.active, backend: next.backend });
    res.json({ ok: true, ...status });
  });

  router.post('/audio-bridge/apply', async (_req, res) => {
    const backend = sharedBridge.config.backend;
    const content =
      backend === 'windows_asio_wasapi'
        ? generateWindowsProfile(sharedBridge.config)
        : backend === 'jack'
          ? generateJackScript(sharedBridge.config)
          : generatePipeWireDropin(sharedBridge.config);
    const targetPath = resolveBridgeConfigPath(backend);
    sharedBridge.configPath = targetPath;
    sharedBridge.updatedAt = new Date().toISOString();

    const { tools } = await sharedBridge.detectToolsAndNodes();
    try {
      fs.mkdirSync(path.dirname(targetPath), { recursive: true });
      fs.writeFileSync(targetPath, content, 'utf8');
      // Only a file was written: the bridge is not actually running unless a real audio backend is active.
      sharedBridge.active = false;
      sharedBridge.message =
        sharedBridge.config.backend === 'pipewire'
          ? tools.pipewireDaemonActive
            ? 'Configurazione PipeWire AES67 scritta su disco. Riavvia con: systemctl --user restart pipewire (il bridge audio non e\' gestito da questa UI).'
            : 'Configurazione PipeWire AES67 generata su disco (daemon PipeWire non attivo in questo ambiente).'
          : sharedBridge.config.backend === 'jack'
            ? tools.jackDaemonActive
              ? 'Parametri bridge JACK scritti su disco (server JACK rilevato, avvio manuale).'
              : 'Script e parametri JACK generati su disco (server jackd/pw-jack non attivo in questo ambiente).'
            : 'Profilo descrittivo Windows WASAPI/ASIO scritto su disco: nessun driver installato e nessun bridge audio attivo.';

      getWsHub?.()?.broadcast({ type: 'audio_bridge', timestamp: sharedBridge.updatedAt, active: false, backend: sharedBridge.config.backend });
      res.json({ ok: true, configPath: targetPath, message: sharedBridge.message, configPreview: content });
    } catch (err) {
      sharedBridge.active = false;
      sharedBridge.message = `Impossibile scrivere ${targetPath}: ${(err as Error).message}`;
      res.status(500).json({ ok: false, configPath: targetPath, message: sharedBridge.message, error: sharedBridge.message });
    }
  });

  router.post('/audio-bridge/stop', (_req, res) => {
    sharedBridge.active = false;
    sharedBridge.updatedAt = new Date().toISOString();
    sharedBridge.message = 'Bridge audio disattivato (configurazione mantenuta su disco).';
    getWsHub?.()?.broadcast({ type: 'audio_bridge', timestamp: sharedBridge.updatedAt, active: false, backend: sharedBridge.config.backend });
    res.json({ ok: true, active: false, message: sharedBridge.message });
  });

  router.post('/presets/export-compressed', (req, res) => {
    const name = typeof req.body?.name === 'string' && req.body.name.trim() ? req.body.name.trim().slice(0, 80) : 'preset-backup';
    const xml = typeof req.body?.xml === 'string' ? req.body.xml : '';
    if (!xml || Buffer.byteLength(xml, 'utf8') > 1024 * 1024) {
      res.status(400).json({ error: 'Contenuto XML mancante o superiore a 1 MB.' });
      return;
    }
    const raw = Buffer.from(xml, 'utf8');
    const compressed = zlib.deflateSync(raw, { level: 6 });
    const sha256 = crypto.createHash('sha256').update(compressed).digest('hex');
    res.json({
      ok: true,
      name,
      format: 'dante-preset-zlib-v1',
      originalBytes: raw.length,
      compressedBytes: compressed.length,
      ratio: raw.length ? compressed.length / raw.length : 1,
      sha256,
      compressBackend: `node:zlib (${process.versions.zlib || 'builtin'})`,
      hashBackend: `node:crypto (OpenSSL ${process.versions.openssl || '3.x'})`,
      payloadBase64: compressed.toString('base64'),
      createdAt: new Date().toISOString(),
    });
  });

  router.post('/presets/import-compressed', (req, res) => {
    const name = typeof req.body?.name === 'string' && req.body.name.trim() ? req.body.name.trim().slice(0, 80) : 'preset-importato';
    const payloadBase64 = typeof req.body?.payloadBase64 === 'string' ? req.body.payloadBase64.trim() : '';
    const expectedSha = typeof req.body?.sha256 === 'string' ? req.body.sha256.trim().toLowerCase() : '';
    if (!payloadBase64 || expectedSha.length !== 64 || !/^[0-9a-f]{64}$/.test(expectedSha)) {
      res.status(400).json({ error: 'Archivio compresso o checksum SHA-256 non valido.' });
      return;
    }
    const compressed = Buffer.from(payloadBase64, 'base64');
    if (compressed.length === 0 || compressed.length > 2 * 1024 * 1024) {
      res.status(400).json({ error: 'Payload compresso vuoto o superiore a 2 MB.' });
      return;
    }
    const actualSha = crypto.createHash('sha256').update(compressed).digest('hex');
    if (actualSha !== expectedSha) {
      res.status(400).json({
        error: "Verifica integrità SHA-256 fallita: l'archivio è stato alterato o corrotto.",
        verified: false,
        expectedSha256: expectedSha,
        actualSha256: actualSha,
      });
      return;
    }
    try {
      const decompressed = zlib.inflateSync(compressed, { maxOutputLength: 4 * 1024 * 1024 });
      const xml = decompressed.toString('utf8');
      if (!xml.includes('<preset')) {
        res.status(400).json({ error: 'Il contenuto decompresso non sembra un preset XML Dante valido.' });
        return;
      }
      res.json({
        ok: true,
        name,
        xml,
        sha256: actualSha,
        verified: true,
        decompressBackend: `node:zlib (${process.versions.zlib || 'builtin'})`,
        hashBackend: `node:crypto (OpenSSL ${process.versions.openssl || '3.x'})`,
        decompressedBytes: decompressed.length,
      });
    } catch (err) {
      res.status(400).json({ error: `Decompressione zlib fallita: ${(err as Error).message}` });
    }
  });

  router.post('/diagnostics/run', async (req, res) => {
    const targetIp = typeof req.body?.targetIp === 'string' && req.body.targetIp.trim() ? req.body.targetIp.trim() : '127.0.0.1';
    const arcPort = Math.max(1, Math.min(65535, Math.floor(Number(req.body?.arcPort) || 4440)));
    const conmonPort = Math.max(1, Math.min(65535, Math.floor(Number(req.body?.conmonPort) || 8700)));

    if (!isAllowedDanteTargetIp(targetIp)) {
      res.status(400).json({
        error: 'Target IP non consentito: ammessi solo RFC1918, link-local (escluso 169.254.169.254) o loopback.',
      });
      return;
    }

    const steps: Array<{ id: string; label: string; status: 'pass' | 'warn' | 'fail'; detail: string; rttMs?: number }> = [];
    const summary = { pass: 0, warn: 0, fail: 0 };
    const push = (id: string, label: string, status: 'pass' | 'warn' | 'fail', detail: string, rttMs?: number) => {
      summary[status]++;
      steps.push(rttMs !== undefined ? { id, label, status, detail, rttMs } : { id, label, status, detail });
    };

    // 1. Local IPv4 interfaces
    const ifaces = os.networkInterfaces();
    const ipv4s: string[] = [];
    for (const entries of Object.values(ifaces)) {
      for (const e of entries || []) {
        if (e.family === 'IPv4' && !e.internal) ipv4s.push(e.address);
      }
    }
    push(
      'interfaces',
      'Interfacce IPv4 locali',
      ipv4s.length > 0 ? 'pass' : 'warn',
      ipv4s.length > 0
        ? `Rilevate ${ipv4s.length} interfacce IPv4 locali (${ipv4s.slice(0, 3).join(', ')}).`
        : 'Nessuna interfaccia LAN non-loopback rilevata; attivo solo loopback.'
    );

    // 2. ARC probe
    const seq = crypto.randomInt(1, 0xfffe);
    const arcRes = await deps.sendArcExchange(targetIp, arcPort, encodeArcGetDeviceName(seq), 700);
    if (arcRes.status === 'reply' && arcRes.rxBuf) {
      const arcHdr = decodeArcHeader(arcRes.rxBuf);
      if (arcHdr.valid) {
        push('arc_probe', `Test rapido ARC UDP (${arcPort})`, 'pass', `Risposta ARC valida ricevuta da ${targetIp}:${arcPort}.`, arcRes.rttMs);
      } else {
        push(
          'arc_probe',
          `Test rapido ARC UDP (${arcPort})`,
          'warn',
          `Risposta UDP ricevuta su ${targetIp}:${arcPort} ma header Dante ARC non valido.`,
          arcRes.rttMs
        );
      }
    } else {
      push(
        'arc_probe',
        `Test rapido ARC UDP (${arcPort})`,
        'warn',
        `Nessuna risposta ARC da ${targetIp}:${arcPort} (normale se nessun nodo Dante/VSC è in ascolto).`,
        arcRes.rttMs
      );
    }

    // 3. ConMon telemetry poll
    const cmRes = await deps.sendArcExchange(targetIp, conmonPort, encodeConMonTelemetryRequest(seq + 1), 700);
    if (cmRes.status === 'reply' && cmRes.rxBuf) {
      const decodedTelemetry = decodeConMonTelemetryReply(cmRes.rxBuf);
      if (decodedTelemetry) {
        push(
          'conmon_telemetry',
          `Telemetria ConMon UDP (${conmonPort})`,
          'pass',
          `Pacchetto ConMon valido ricevuto da ${targetIp}:${conmonPort} (${decodedTelemetry.temperatureC.toFixed(1)} °C).`,
          cmRes.rttMs
        );
      } else {
        push(
          'conmon_telemetry',
          `Telemetria ConMon UDP (${conmonPort})`,
          'warn',
          `Risposta UDP ricevuta su ${targetIp}:${conmonPort} ma formato telemetria ConMon non riconosciuto.`,
          cmRes.rttMs
        );
      }
    } else {
      push(
        'conmon_telemetry',
        `Telemetria ConMon UDP (${conmonPort})`,
        'warn',
        `Nessuna telemetria ConMon ricevuta su ${targetIp}:${conmonPort}.`,
        cmRes.rttMs
      );
    }

    // 4. Audio bridge readiness
    const bridge = await sharedBridge.getStatus();
    if (bridge.tools.pipewireDaemonActive || bridge.tools.jackDaemonActive) {
      push(
        'audio_bridge',
        'Bridge Audio Host (PipeWire/JACK)',
        'pass',
        bridge.tools.pipewireDaemonActive
          ? 'Daemon PipeWire attivo e pronto per il bridge AES67.'
          : 'Server JACK attivo e pronto.'
      );
    } else if (bridge.tools.windowsHost) {
      push(
        'audio_bridge',
        'Bridge Audio Host (Windows)',
        'warn',
        'Ambiente Windows rilevato: il bridge audio ASIO nativo non e\' ancora attivo in questa build (solo profilo descrittivo su disco). L\'audio RTP della scheda virtuale viene generato internamente.'
      );
    } else {
      push(
        'audio_bridge',
        'Bridge Audio Host (PipeWire/JACK)',
        'warn',
        'Nessun daemon PipeWire o JACK attivo rilevato in questo host; disponibile generazione config drop-in.'
      );
    }

    // 5. Activator modules
    const mods = inspectActivatorModules().summary;
    const activeCount = mods.compiledIn + mods.runtimeSoPresent;
    push(
      'activator_modules',
      'Moduli CLI Dante Activator',
      activeCount > 0 ? 'pass' : 'warn',
      `${activeCount} / ${mods.total} moduli nativi/runtime attivi (fallback attivo per i restanti).`
    );

    getWsHub?.()?.broadcast({ type: 'diagnostics', timestamp: new Date().toISOString(), targetIp, summary });
    res.json({
      ok: summary.fail === 0,
      targetIp,
      arcPort,
      conmonPort,
      timestamp: new Date().toISOString(),
      steps,
      summary,
    });
  });

  return router;
}
