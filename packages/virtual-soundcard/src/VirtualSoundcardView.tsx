import { useCallback, useEffect, useMemo, useRef, useState, type ReactNode } from 'react';
import {
  AlertTriangle,
  Check,
  ChevronDown,
  ChevronRight,
  Copy,
  Download,
  Lock,
  Plus,
  Power,
  Radio,
  RefreshCw,
  Trash2,
} from 'lucide-react';
import {
  ASIO_ALLOWED_BUFFER_SIZES,
  calculateAsioLatency,
  createDefaultAsioConfig,
  createDefaultVirtualSoundcardConfig,
  generateAes67DaemonJson,
  generateAes67PtpCommands,
  generateAsioBridgeProfileJson,
  generateFlexAsioTomlConfig,
  generatePipeWireAes67Config,
  generateWineAsioSetupScript,
  samplesPerRtpPacket,
  type Aes67Encoding,
  type Aes67PacketTimeMs,
  type Aes67SampleRate,
  type Aes67SignalSource,
  type AsioBufferSize,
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
} from './aes67Engine';
import type { HostNetworkInterface } from './types';

export interface SoundcardHostInfo {
  hostname?: string;
  platform?: string;
  port?: number;
  version?: string;
}

interface VirtualSoundcardStatusPayload {
  running: boolean;
  startedAt: string | null;
  config: VirtualSoundcardConfig;
  sapListening: boolean;
  arcBridgeActive: boolean;
  conmonBridgeActive: boolean;
  mdnsListening?: boolean;
  mdnsInstanceName?: string | null;
  txStats: VirtualStreamStats[];
  rxStats: VirtualStreamStats[];
  discoveredStreams: DiscoveredAes67Stream[];
  warnings: string[];
  linuxTools: LinuxAudioToolsStatus;
  clockState?: {
    mode: 'automatic_ptp_network';
    ptpDomain: number;
    preferredLeader: boolean;
    syncToExternal: boolean;
    priority1: number;
    ptpStackAvailable: boolean;
    ptpLocked: boolean;
    grandmasterId: string | null;
    offsetUs: number | null;
    note: string;
  };
  asioDiagnostics?: {
    bridgeMode: string;
    driverName: string;
    driverInstalled: boolean;
    detectedDrivers: string[];
    audioBridgeImplemented: boolean;
    bridgeActive?: boolean;
    bridgeConfigPath?: string | null;
    note: string;
  };
  persistedStatePath?: string | null;
  arcChannels?: {
    deviceName: string;
    txLabels: string[];
    rxLabels: string[];
    subscriptions: Array<{ rxId: number; txChannelLabel: string; txDeviceName: string }>;
  };
}

interface VirtualSoundcardViewProps {
  apiBaseUrl?: string;
  onSyncLocalBridge?: (ip: string, arcPort: number, conmonPort: number) => void;
  onNotify: (message: string, severity?: 'info' | 'warning' | 'error') => void;
  hostInfo?: SoundcardHostInfo;
}

type DvsTab = 'settings' | 'streams' | 'options' | 'about';

function meterWidthPct(dbfs: number): number {
  const clamped = Math.max(-60, Math.min(0, dbfs));
  return Math.round(((clamped + 60) / 60) * 100);
}

function PeakBar({ levels }: { levels: ChannelLevelMeter[] }) {
  if (!levels || levels.length === 0) {
    return <span className="text-[12px] text-slate-400">Inattivo</span>;
  }
  const maxPeak = Math.max(...levels.map((l) => l.peakDbfs));
  const pct = meterWidthPct(maxPeak);
  const barColor =
    maxPeak > -6
      ? 'bg-rose-500'
      : maxPeak > -18
        ? 'bg-amber-500'
        : maxPeak > -55
          ? 'bg-emerald-500'
          : 'bg-slate-300 dark:bg-slate-700';

  return (
    <div
      className="flex items-center gap-2 shrink-0"
      title={levels
        .slice(0, 8)
        .map((m) => `Ch ${m.channel}: ${m.peakDbfs.toFixed(1)} dBFS`)
        .join(' · ')}
    >
      <div className="w-16 h-2 bg-slate-100 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-full overflow-hidden shrink-0">
        <div
          className={`h-full transition-[width] duration-150 ${barColor}`}
          style={{ width: `${pct}%` }}
        />
      </div>
      <span className="font-mono text-[11.5px] tabular-nums text-slate-700 dark:text-slate-300 w-14 text-right shrink-0">
        {maxPeak <= -95 ? 'Silenzio' : `${maxPeak.toFixed(1)} dB`}
      </span>
    </div>
  );
}

function sourceLabel(src: Aes67SignalSource): string {
  switch (src) {
    case 'sine_1khz_minus20':
      return 'Tono 1 kHz';
    case 'pink_minus20':
      return 'Rumore rosa';
    case 'native_driver':
      return 'Driver ASIO nativo';
    default:
      return 'Silenzio';
  }
}

function bridgeModeLabel(mode: AsioHostBridgeMode): string {
  switch (mode) {
    case 'flexasio_wasapi':
      return 'ASIO via FlexASIO (Windows)';
    case 'native_dante_vs':
      return 'Driver ASIO nativo Dante Virtual Soundcard';
    default:
      return 'WineASIO + PipeWire (solo Linux)';
  }
}

function normalizeApiBaseUrl(raw?: string): string {
  const trimmed = (raw ?? '').trim().replace(/\/+$/, '');
  if (!trimmed) return '';
  try {
    const parsed = new URL(trimmed);
    if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') return '';
    return parsed.origin;
  } catch {
    return '';
  }
}

const INPUT_CLASS =
  'w-full h-9 px-3 text-[13px] bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-900 dark:text-slate-100 disabled:opacity-60 disabled:cursor-not-allowed focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/50 dark:focus-visible:ring-cyan-400/50';

function StyledSelect({
  value,
  onChange,
  disabled = false,
  ariaLabel,
  className = '',
  children,
}: {
  value: string | number;
  onChange: (value: string) => void;
  disabled?: boolean;
  ariaLabel?: string;
  className?: string;
  children: ReactNode;
}) {
  return (
    <div className={`relative ${className}`}>
      <select
        value={value}
        disabled={disabled}
        aria-label={ariaLabel}
        onChange={(e) => onChange(e.target.value)}
        className="w-full h-9 pl-3 pr-9 appearance-none text-[13px] bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-900 dark:text-slate-100 disabled:opacity-60 disabled:cursor-not-allowed focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/50 dark:focus-visible:ring-cyan-400/50" autoComplete="off" >
        {children}
      </select>
      <ChevronDown
        aria-hidden="true"
        className={`pointer-events-none absolute right-2.5 top-1/2 -translate-y-1/2 w-4 h-4 ${
          disabled ? 'text-slate-400/60 dark:text-slate-600' : 'text-slate-500 dark:text-slate-400'
        }`}
      />
    </div>
  );
}

const QUALITY_PRESETS: Array<{
  value: string;
  label: string;
  sampleRate: Aes67SampleRate;
  encoding: Aes67Encoding;
}> = [
  { value: '48000-L24', label: '48 kHz · 24-bit', sampleRate: 48000, encoding: 'L24' },
  { value: '48000-L16', label: '48 kHz · 16-bit', sampleRate: 48000, encoding: 'L16' },
  { value: '96000-L24', label: '96 kHz · 24-bit', sampleRate: 96000, encoding: 'L24' },
  { value: '96000-L16', label: '96 kHz · 16-bit', sampleRate: 96000, encoding: 'L16' },
];

const LATENCY_PRESETS: Array<{
  value: string;
  label: string;
  bufferSizeSamples: AsioBufferSize;
  packetTimeMs: Aes67PacketTimeMs;
}> = [
  { value: '64-0.25', label: 'Molto bassa', bufferSizeSamples: 64, packetTimeMs: 0.25 },
  { value: '128-1', label: 'Standard', bufferSizeSamples: 128, packetTimeMs: 1 },
  { value: '256-1', label: 'Sicura', bufferSizeSamples: 256, packetTimeMs: 1 },
  { value: '512-1', label: 'Alta stabilità', bufferSizeSamples: 512, packetTimeMs: 1 },
];

function SettingRow({
  label,
  hint,
  children,
}: {
  label: string;
  hint?: string;
  children: ReactNode;
}) {
  return (
    <div className="px-5 sm:px-6 py-4 flex flex-col sm:flex-row sm:items-center justify-between gap-2 sm:gap-6">
      <div className="min-w-0 sm:w-[210px] shrink-0">
        <div className="text-[13.5px] font-medium text-slate-800 dark:text-slate-100">{label}</div>
        {hint && (
          <div className="text-[12px] text-slate-500 dark:text-slate-400 tabular-nums mt-0.5">
            {hint}
          </div>
        )}
      </div>
      <div className="flex-1 min-w-0 sm:max-w-[340px]">{children}</div>
    </div>
  );
}

export function VirtualSoundcardView({
  apiBaseUrl = '',
  onSyncLocalBridge,
  onNotify,
  hostInfo,
}: VirtualSoundcardViewProps) {
  const normalizedBaseUrl = useMemo(() => normalizeApiBaseUrl(apiBaseUrl), [apiBaseUrl]);
  const apiUrl = useCallback(
    (path: string) => `${normalizedBaseUrl}${path}`,
    [normalizedBaseUrl]
  );

  const [activeTab, setActiveTab] = useState<DvsTab>('settings');
  const [showAddTx, setShowAddTx] = useState(false);
  const [showAddRx, setShowAddRx] = useState(false);
  const [openExportKey, setOpenExportKey] = useState<string | null>(null);
  const [expandedSdp, setExpandedSdp] = useState<string | null>(null);

  const [interfaces, setInterfaces] = useState<HostNetworkInterface[]>([]);
  const [config, setConfig] = useState<VirtualSoundcardConfig>(() =>
    createDefaultVirtualSoundcardConfig('127.0.0.1', 'lo')
  );
  const [status, setStatus] = useState<VirtualSoundcardStatusPayload | null>(null);
  const [busy, setBusy] = useState(false);
  const [errorMsg, setErrorMsg] = useState<string | null>(null);
  const [copiedKey, setCopiedKey] = useState<string | null>(null);
  const [driverDraft, setDriverDraft] = useState('');
  const initializedRef = useRef(false);
  const isWindowsHost = useMemo(
    () =>
      typeof navigator !== 'undefined' &&
      /Win/i.test(navigator.platform || navigator.userAgent || ''),
    []
  );

  // Add Tx stream draft
  const [txDraftName, setTxDraftName] = useState('Uscita-2');
  const [txDraftAddr, setTxDraftAddr] = useState('239.69.1.11');
  const [txDraftPort, setTxDraftPort] = useState(5004);
  const [txDraftChannels, setTxDraftChannels] = useState(2);
  const [txDraftSource, setTxDraftSource] = useState<Aes67SignalSource>('native_driver');

  // Add Rx stream draft
  const [rxDraftName, setRxDraftName] = useState('Ingresso-1');
  const [rxDraftAddr, setRxDraftAddr] = useState('239.69.1.20');
  const [rxDraftPort, setRxDraftPort] = useState(5004);
  const [rxDraftChannels, setRxDraftChannels] = useState(2);
  const [rxDraftEncoding, setRxDraftEncoding] = useState<Aes67Encoding>('L24');

  const pollStatus = useCallback(
    async (syncConfig = false) => {
      try {
        const res = await fetch(apiUrl('/api/vsoundcard/status'));
        if (!res.ok) return;
        const data = (await res.json()) as VirtualSoundcardStatusPayload;
        setStatus(data);
        if (syncConfig && !initializedRef.current) {
          setConfig(data.config);
          initializedRef.current = true;
        }
      } catch {
        // Transient fetch errors ignored during background poll
      }
    },
    [apiUrl]
  );

  useEffect(() => {
    void pollStatus(true);
    fetch(apiUrl('/api/network/interfaces'))
      .then((r) => (r.ok ? r.json() : null))
      .then((data) => {
        if (data && Array.isArray(data.interfaces)) {
          setInterfaces(data.interfaces as HostNetworkInterface[]);
        }
      })
      .catch(() => {
        // fallback to loopback option only
      });
    const id = window.setInterval(() => {
      void pollStatus(false);
    }, 1000);
    return () => window.clearInterval(id);
  }, [apiUrl, pollStatus]);

  const txStatsById = useMemo(() => {
    const map = new Map<string, VirtualStreamStats>();
    for (const s of status?.txStats ?? []) map.set(s.id, s);
    return map;
  }, [status]);

  const rxStatsById = useMemo(() => {
    const map = new Map<string, VirtualStreamStats>();
    for (const s of status?.rxStats ?? []) map.set(s.id, s);
    return map;
  }, [status]);

  const totalTxMbps = useMemo(
    () => (status?.txStats ?? []).reduce((sum, s) => sum + s.bitrateMbps, 0),
    [status]
  );
  const totalRxMbps = useMemo(
    () => (status?.rxStats ?? []).reduce((sum, s) => sum + s.bitrateMbps, 0),
    [status]
  );

  const asioConfig: AsioConfig = useMemo(
    () => config.asio ?? createDefaultAsioConfig(config.rxChannels, config.txChannels),
    [config.asio, config.rxChannels, config.txChannels]
  );

  useEffect(() => {
    setDriverDraft(asioConfig.driverName);
  }, [asioConfig.driverName]);
  const asioLatency = useMemo(
    () => calculateAsioLatency(config.sampleRate, asioConfig.bufferSizeSamples, config.packetTimeMs),
    [config.sampleRate, asioConfig.bufferSizeSamples, config.packetTimeMs]
  );

  const pipewireConf = useMemo(() => generatePipeWireAes67Config(config), [config]);
  const daemonJson = useMemo(() => generateAes67DaemonJson(config), [config]);
  const ptpCommands = useMemo(() => generateAes67PtpCommands(config), [config]);
  const wineAsioScript = useMemo(() => generateWineAsioSetupScript(config), [config]);
  const flexAsioToml = useMemo(() => generateFlexAsioTomlConfig(config), [config]);
  const asioProfileJson = useMemo(() => generateAsioBridgeProfileJson(config), [config]);

  const handleCopy = async (key: string, text: string) => {
    try {
      await navigator.clipboard.writeText(text);
      setCopiedKey(key);
      window.setTimeout(() => setCopiedKey(null), 1500);
    } catch {
      onNotify('Impossibile copiare negli appunti.', 'warning');
    }
  };

  const handleDownload = (filename: string, content: string, mime = 'text/plain') => {
    const blob = new Blob([content], { type: mime });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
  };

  const handleStart = async (overrideCfg?: VirtualSoundcardConfig) => {
    const targetCfg = overrideCfg ?? config;
    setBusy(true);
    setErrorMsg(null);
    try {
      const res = await fetch(apiUrl('/api/vsoundcard/start'), {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ config: targetCfg }),
      });
      const data = await res.json();
      if (!res.ok) {
        const msg = data?.error || 'Impossibile avviare la scheda audio.';
        setErrorMsg(msg);
        onNotify(msg, 'error');
        return;
      }
      setStatus(data);
      setConfig(data.config);
      onNotify(
        `Scheda audio avviata (${data.config.sampleRate / 1000} kHz · ${data.config.encoding === 'L24' ? '24-bit' : '16-bit'}).`,
        'info'
      );
    } catch (err) {
      const msg = (err as Error).message;
      setErrorMsg(msg);
      onNotify(msg, 'error');
    } finally {
      setBusy(false);
    }
  };

  const handleStop = async () => {
    setBusy(true);
    setErrorMsg(null);
    try {
      const res = await fetch(apiUrl('/api/vsoundcard/stop'), { method: 'POST' });
      const data = await res.json().catch(() => null);
      if (!res.ok || !data) {
        const msg = data?.error || 'Impossibile arrestare la scheda audio.';
        setErrorMsg(msg);
        onNotify(msg, 'error');
        return;
      }
      setStatus(data);
      onNotify('Scheda audio arrestata.', 'info');
    } catch (err) {
      const msg = (err as Error).message || 'Server non raggiungibile.';
      setErrorMsg(msg);
      onNotify(msg, 'error');
    } finally {
      setBusy(false);
    }
  };

  const handleApplyConfig = async (nextCfg: VirtualSoundcardConfig) => {
    setConfig(nextCfg);
    if (status?.running) {
      await handleStart(nextCfg);
    } else {
      try {
        const res = await fetch(apiUrl('/api/vsoundcard/config'), {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ config: nextCfg }),
        });
        const data = await res.json();
        if (!res.ok) {
          const msg = data?.error || 'Configurazione non valida.';
          setErrorMsg(msg);
          setConfig(status?.config ?? config);
          onNotify(msg, 'error');
          return;
        }
        setErrorMsg(null);
        setStatus(data);
        setConfig(data.config);
      } catch {
        const msg = 'Impossibile salvare la configurazione: server non raggiungibile.';
        setErrorMsg(msg);
        onNotify(msg, 'error');
      }
    }
  };

  const updateAsio = (patch: Partial<AsioConfig>) => {
    void handleApplyConfig({
      ...config,
      asio: { ...asioConfig, ...patch },
    });
  };

  const detectedAsioDrivers = useMemo(() => {
    const list = [
      ...(status?.asioDiagnostics?.detectedDrivers ?? []),
      ...(status?.linuxTools?.windowsAsioDrivers ?? []),
    ].filter((v, i, arr) => typeof v === 'string' && v.trim() && arr.indexOf(v) === i);
    return list;
  }, [status]);

  const handleSapAnnounce = async () => {
    try {
      const res = await fetch(apiUrl('/api/vsoundcard/sap-announce'), { method: 'POST' });
      if (!res.ok) {
        const errData = await res.json().catch(() => null);
        onNotify(errData?.error || 'Impossibile inviare annuncio SAP.', 'warning');
        return;
      }
      setStatus(await res.json());
      onNotify('Annuncio di rete inviato.', 'info');
    } catch {
      onNotify('Impossibile inviare annuncio SAP.', 'warning');
    }
  };

  const handleClearDiscovered = async () => {
    try {
      const res = await fetch(apiUrl('/api/vsoundcard/discovered'), { method: 'DELETE' });
      if (!res.ok) {
        onNotify('Impossibile svuotare la lista.', 'warning');
        return;
      }
      await pollStatus(false);
    } catch {
      onNotify('Errore di rete durante la pulizia.', 'warning');
    }
  };

  const handleAddTxStream = () => {
    const stream: VirtualTxStreamConfig = {
      id: `tx-aes67-${Date.now()}`,
      name: txDraftName.trim() || `Uscita-${config.txStreams.length + 1}`,
      address: txDraftAddr.trim(),
      port: Number(txDraftPort),
      channels: Number(txDraftChannels),
      encoding: config.encoding,
      sampleRate: config.sampleRate,
      packetTimeMs: config.packetTimeMs,
      payloadType: 96,
      ptpDomain: config.ptpDomain,
      signalSource: txDraftSource,
      enabled: true,
    };
    void handleApplyConfig({ ...config, txStreams: [...config.txStreams, stream] });
    setTxDraftName(`Uscita-${config.txStreams.length + 2}`);
    setShowAddTx(false);
  };

  const handleAddRxStream = (preset?: Partial<VirtualRxStreamConfig>) => {
    const stream: VirtualRxStreamConfig = {
      id: `rx-aes67-${Date.now()}`,
      name: preset?.name || rxDraftName.trim() || `Ingresso-${config.rxStreams.length + 1}`,
      address: preset?.address || rxDraftAddr.trim(),
      port: preset?.port ?? Number(rxDraftPort),
      channels: preset?.channels ?? Number(rxDraftChannels),
      encoding: preset?.encoding || rxDraftEncoding,
      sampleRate: preset?.sampleRate || config.sampleRate,
      payloadType: preset?.payloadType ?? 96,
      enabled: true,
    };
    void handleApplyConfig({ ...config, rxStreams: [...config.rxStreams, stream] });
    if (preset) {
      onNotify(`Ingresso "${stream.name}" aggiunto.`, 'info');
    } else {
      setRxDraftName(`Ingresso-${config.rxStreams.length + 2}`);
      setShowAddRx(false);
    }
  };

  const handleRemoveTx = (id: string) => {
    void handleApplyConfig({
      ...config,
      txStreams: config.txStreams.filter((s) => s.id !== id),
    });
  };

  const handleRemoveRx = (id: string) => {
    void handleApplyConfig({
      ...config,
      rxStreams: config.rxStreams.filter((s) => s.id !== id),
    });
  };

  const handleToggleTx = (id: string) => {
    void handleApplyConfig({
      ...config,
      txStreams: config.txStreams.map((s) => (s.id === id ? { ...s, enabled: !s.enabled } : s)),
    });
  };

  const handleChangeTxSource = (id: string, signalSource: Aes67SignalSource) => {
    void handleApplyConfig({
      ...config,
      txStreams: config.txStreams.map((s) => (s.id === id ? { ...s, signalSource } : s)),
    });
  };

  const interfaceOptions = useMemo(() => {
    const opts = [{ name: 'lo', address: '127.0.0.1' }];
    for (const iface of interfaces) {
      if (iface.address && !opts.some((o) => o.address === iface.address)) {
        opts.push({ name: iface.name, address: iface.address });
      }
    }
    return opts;
  }, [interfaces]);

  const running = Boolean(status?.running);
  const tools = status?.linuxTools;
  const qualityKey = `${config.sampleRate}-${config.encoding}`;
  const latencyKey = `${asioConfig.bufferSizeSamples}-${config.packetTimeMs}`;
  const isCustomLatency = !LATENCY_PRESETS.some((p) => p.value === latencyKey);
  const samples1ms = samplesPerRtpPacket(config.sampleRate, 1);
  const samplesQuarterMs = samplesPerRtpPacket(config.sampleRate, 0.25);

  const exportBlocks = useMemo(
    () => [
      {
        key: 'flexasio',
        title: 'FlexASIO.toml (fallback legacy per Windows - non necessario col driver nativo)',
        filename: 'FlexASIO.toml',
        content: flexAsioToml,
        mime: 'text/plain',
      },
      {
        key: 'asio-json',
        title: 'Profilo Bridge ASIO ↔ AES67 (descrittivo, clock automatico)',
        filename: 'asio-aes67-profile.json',
        content: asioProfileJson,
        mime: 'application/json',
      },
      {
        key: 'standalone',
        title: 'Comandi avvio manuale (Windows PowerShell)',
        filename: 'start-vsoundcard.ps1',
        content:
          '# Avvio manuale dalla sorgente (Windows PowerShell)\ncd packages\\virtual-soundcard\nnpm install\nnpm run build\nnpm run start\n\n# Porta/host personalizzati:\n$env:VSOUNDCARD_PORT = "3001"; $env:VSOUNDCARD_HOST = "127.0.0.1"; npm run start\n\n# Avvio installazione Windows (launcher ufficiale):\n# powershell -ExecutionPolicy Bypass -File "C:\\Program Files\\AES67 Virtual Soundcard\\deploy\\windows\\launcher.ps1" -Port 3001\n',
        mime: 'text/plain',
      },
      {
        key: 'ptp4l',
        title: 'Clock PTPv2 Linux (ptp4l — solo per host Linux/Ravenna)',
        filename: 'aes67-ptp4l.cfg',
        content: ptpCommands,
        mime: 'text/plain',
      },
      {
        key: 'pipewire',
        title: 'PipeWire AES67 (solo Linux)',
        filename: '50-aes67-vsoundcard.conf',
        content: pipewireConf,
        mime: 'text/plain',
      },
      {
        key: 'daemon',
        title: 'aes67-linux-daemon RAVENNA/ALSA (solo Linux)',
        filename: 'aes67-daemon.json',
        content: daemonJson,
        mime: 'application/json',
      },
      {
        key: 'wineasio',
        title: 'Script WineASIO + PipeWire (solo Linux)',
        filename: 'setup-wineasio.sh',
        content: wineAsioScript,
        mime: 'text/x-shellscript',
      },
    ],
    [asioProfileJson, daemonJson, flexAsioToml, pipewireConf, ptpCommands, wineAsioScript]
  );

  const detectedSummary = useMemo(() => {
    if (isWindowsHost) {
      return [
        {
          label: 'Driver ASIO Windows',
          ok: (status?.asioDiagnostics?.detectedDrivers?.length ?? detectedAsioDrivers.length) > 0,
        },
        { label: 'Driver ASIO nativo', ok: Boolean(status?.asioDiagnostics?.driverInstalled) },
      ];
    }
    return [
      { label: 'PipeWire', ok: Boolean(tools?.pipewire) },
      { label: 'JACK', ok: Boolean(tools?.jackd || tools?.pwJack) },
      { label: 'ALSA', ok: Boolean(tools?.aplay || tools?.arecord) },
      { label: 'ptp4l', ok: Boolean(tools?.ptp4l) },
      { label: 'WineASIO', ok: Boolean(tools?.wineasioInstalled) },
      { label: 'snd_aloop', ok: Boolean(tools?.sndAloopLoaded) },
      { label: 'ravenna_lkm', ok: Boolean(tools?.ravennaLkmLoaded) },
    ];
  }, [isWindowsHost, status, detectedAsioDrivers, tools]);

  const discoveredCount = status?.discoveredStreams.length ?? 0;

  return (
    <div className="space-y-4">
      {(errorMsg || (status?.warnings?.length ?? 0) > 0) && (
        <div
          role="alert"
          className="bg-amber-50 dark:bg-amber-950/20 border border-amber-200 dark:border-amber-900/50 rounded-lg px-4 py-3 text-[12.5px] text-amber-800 dark:text-amber-300 space-y-1"
        >
          {errorMsg && (
            <div className="flex items-center gap-2 font-medium">
              <AlertTriangle className="w-4 h-4 shrink-0" aria-hidden="true" />
              <span>{errorMsg}</span>
            </div>
          )}
          {status?.warnings?.map((w, i) => (
            <div key={i} className="font-mono text-[11.5px]">
              {w}
            </div>
          ))}
        </div>
      )}

      {/* Single DVS-style control panel window */}
      <div className="bg-white dark:bg-[#161B22] border border-slate-200 dark:border-[#2B3340] rounded-xl overflow-hidden">
        {/* Classic DVS Tabs */}
        <nav
          aria-label="Sezioni Virtual Soundcard"
          className="flex items-center gap-1 px-4 sm:px-6 bg-slate-50/70 dark:bg-[#12161D] border-b border-slate-200 dark:border-[#2B3340] overflow-x-auto"
        >
          {(
            [
              { id: 'settings', label: 'Impostazioni' },
              {
                id: 'streams',
                label: discoveredCount > 0 ? `Flussi (${discoveredCount})` : 'Flussi',
              },
              { id: 'options', label: 'Opzioni' },
              { id: 'about', label: 'Info' },
            ] as const
          ).map((tab) => {
            const active = activeTab === tab.id;
            return (
              <button
                key={tab.id}
                type="button"
                onClick={() => setActiveTab(tab.id)}
                aria-current={active ? 'page' : undefined}
                className={`relative px-3.5 py-3.5 text-[13.5px] font-medium whitespace-nowrap shrink-0 transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-cyan-700/50 dark:focus-visible:ring-cyan-400/50 ${
                  active
                    ? 'text-cyan-800 dark:text-cyan-300'
                    : 'text-slate-500 dark:text-slate-400 hover:text-slate-900 dark:hover:text-slate-100'
                }`}
              >
                {tab.label}
                {active && (
                  <span className="absolute bottom-0 left-3 right-3 h-[2px] bg-cyan-700 dark:bg-cyan-400" />
                )}
              </button>
            );
          })}
        </nav>

        {/* TAB 1: IMPOSTAZIONI (Audinate DVS Settings experience) */}
        {activeTab === 'settings' && (
          <div>
            {/* Power Action Header */}
            <div className="px-5 sm:px-6 py-6 flex flex-wrap items-center justify-between gap-5 border-b border-slate-200 dark:border-[#2B3340]">
              <div className="space-y-1 min-w-0">
                <h1 className="text-[20px] sm:text-[22px] font-semibold tracking-tight text-slate-900 dark:text-slate-100">
                  {running ? 'In esecuzione' : 'Pronta'}
                </h1>
                <p className="text-[13px] text-slate-600 dark:text-slate-400 tabular-nums">
                  {config.deviceName} · {config.sampleRate / 1000} kHz ·{' '}
                  {config.encoding === 'L24' ? '24-bit' : '16-bit'} ·{' '}
                  {config.txChannels === config.rxChannels
                    ? `${config.txChannels}×${config.txChannels} ch`
                    : `${config.txChannels} Tx / ${config.rxChannels} Rx`}
                </p>
              </div>

              <button
                type="button"
                disabled={busy}
                onClick={() => void (running ? handleStop() : handleStart())}
                className={`inline-flex items-center justify-center gap-2.5 h-11 min-w-[144px] px-6 text-[14px] font-semibold rounded-lg disabled:opacity-50 transition-colors whitespace-nowrap shrink-0 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-offset-2 dark:focus-visible:ring-offset-[#161B22] ${
                  running
                    ? 'bg-rose-700 hover:bg-rose-800 text-white focus-visible:ring-rose-500'
                    : 'bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 dark:hover:bg-cyan-400 text-white focus-visible:ring-cyan-500'
                }`}
              >
                <Power className="w-4 h-4" aria-hidden="true" />
                <span>{running ? 'Arresta' : 'Avvia'}</span>
              </button>
            </div>

            {/* Classic 5-row DVS Settings Form (locked while running) */}
            <div className="divide-y divide-slate-100 dark:divide-[#212834]">
              <SettingRow label="Interfaccia Audio" hint="Driver o bridge per la DAW">
                <StyledSelect
                  ariaLabel="Interfaccia Audio"
                  disabled={running}
                  value={asioConfig.bridgeMode}
                  onChange={(val) =>
                    updateAsio({ bridgeMode: val as AsioHostBridgeMode })
                  }
                >
                  <option value="native_dante_vs">{bridgeModeLabel('native_dante_vs')}</option>
                  <option value="wineasio_pipewire">{bridgeModeLabel('wineasio_pipewire')}</option>
                  <option value="flexasio_wasapi">{bridgeModeLabel('flexasio_wasapi')}</option>
                </StyledSelect>
              </SettingRow>

              <SettingRow label="Canali Audio" hint="Ingressi e uscite verso la rete">
                <StyledSelect
                  ariaLabel="Canali Audio"
                  disabled={running}
                  value={config.txChannels}
                  onChange={(val) => {
                    const count = Number(val);
                    void handleApplyConfig({
                      ...config,
                      txChannels: count,
                      rxChannels: count,
                      asio: {
                        ...asioConfig,
                        inputChannels: Math.max(2, count),
                        outputChannels: Math.max(2, count),
                      },
                    });
                  }}
                >
                  {[2, 4, 8, 16, 32].map((n) => (
                    <option key={n} value={n}>
                      {n} × {n} canali
                    </option>
                  ))}
                </StyledSelect>
              </SettingRow>

              <SettingRow label="Qualità Audio" hint="Frequenza e profondità di bit">
                <StyledSelect
                  ariaLabel="Qualità Audio"
                  disabled={running}
                  value={qualityKey}
                  onChange={(val) => {
                    const preset = QUALITY_PRESETS.find((p) => p.value === val);
                    if (!preset) return;
                    void handleApplyConfig({
                      ...config,
                      sampleRate: preset.sampleRate,
                      encoding: preset.encoding,
                      txStreams: config.txStreams.map((s) => ({
                        ...s,
                        sampleRate: preset.sampleRate,
                        encoding: preset.encoding,
                      })),
                    });
                  }}
                >
                  {QUALITY_PRESETS.map((p) => (
                    <option key={p.value} value={p.value}>
                      {p.label}
                    </option>
                  ))}
                </StyledSelect>
              </SettingRow>

              <SettingRow
                label="Latenza"
                hint={`Totale stimata: ${asioLatency.totalRoundTripMs.toFixed(1)} ms`}
              >
                <StyledSelect
                  ariaLabel="Latenza"
                  disabled={running}
                  value={latencyKey}
                  onChange={(val) => {
                    const preset = LATENCY_PRESETS.find((p) => p.value === val);
                    if (!preset) return;
                    void handleApplyConfig({
                      ...config,
                      packetTimeMs: preset.packetTimeMs,
                      txStreams: config.txStreams.map((s) => ({
                        ...s,
                        packetTimeMs: preset.packetTimeMs,
                      })),
                      asio: {
                        ...asioConfig,
                        bufferSizeSamples: preset.bufferSizeSamples,
                      },
                    });
                  }}
                >
                  {isCustomLatency && (
                    <option value={latencyKey}>
                      Personalizzata · {asioLatency.totalRoundTripMs.toFixed(1)} ms ({asioConfig.bufferSizeSamples} camp.)
                    </option>
                  )}
                  {LATENCY_PRESETS.map((p) => {
                    const est = calculateAsioLatency(
                      config.sampleRate,
                      p.bufferSizeSamples,
                      p.packetTimeMs
                    );
                    return (
                      <option key={p.value} value={p.value}>
                        {est.totalRoundTripMs.toFixed(1)} ms · {p.label}
                      </option>
                    );
                  })}
                </StyledSelect>
              </SettingRow>

              <SettingRow
                label="Interfaccia di Rete"
                hint={
                  running
                    ? status?.sapListening
                      ? status?.mdnsListening
                        ? `Attiva su ${config.bindIp} · SAP UDP 9875 · mDNS UDP 5353`
                        : `Attiva su ${config.bindIp} · SAP UDP 9875`
                      : `Attiva su ${config.bindIp}`
                    : `Scheda selezionata: ${config.interfaceName}`
                }
              >
                <StyledSelect
                  ariaLabel="Interfaccia di Rete"
                  disabled={running}
                  value={config.bindIp}
                  onChange={(val) => {
                    const sel = interfaceOptions.find((o) => o.address === val);
                    void handleApplyConfig({
                      ...config,
                      bindIp: val,
                      interfaceName: sel?.name ?? config.interfaceName,
                    });
                  }}
                >
                  {interfaceOptions.map((o) => (
                    <option key={o.address} value={o.address}>
                      {o.name} ({o.address})
                    </option>
                  ))}
                </StyledSelect>
              </SettingRow>
            </div>
          </div>
        )}

        {/* TAB 2: FLUSSI (Live Tx/Rx RTP + SAP Discovery) */}
        {activeTab === 'streams' && (
          <div className="divide-y divide-slate-200 dark:divide-[#2B3340]">
            {/* Outputs (Tx) */}
            <div>
              <div className="px-5 sm:px-6 py-4 flex items-center justify-between gap-3 border-b border-slate-100 dark:border-[#212834]">
                <div>
                  <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                    Uscite audio (Tx)
                  </h2>
                  <p className="text-[12px] text-slate-500 dark:text-slate-400">
                    Flussi trasmessi verso la rete locale.
                  </p>
                </div>
                <button
                  type="button"
                  onClick={() => setShowAddTx((prev) => !prev)}
                  className="inline-flex items-center gap-1.5 h-8 px-3 text-[12.5px] font-medium border border-slate-200 dark:border-[#2B3340] text-slate-800 dark:text-slate-100 hover:bg-slate-50 dark:hover:bg-[#1E2530] rounded-md whitespace-nowrap shrink-0 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                >
                  <Plus className="w-3.5 h-3.5" aria-hidden="true" />
                  Aggiungi
                </button>
              </div>

              {showAddTx && (
                <div className="px-5 sm:px-6 py-4 bg-slate-50 dark:bg-[#0D1117]/60 border-b border-slate-100 dark:border-[#212834] space-y-3">
                  <div className="grid grid-cols-1 sm:grid-cols-2 lg:grid-cols-5 gap-3">
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Nome</span>
                      <input
                        type="text"
                        value={txDraftName}
                        onChange={(e) => setTxDraftName(e.target.value)}
                        className={INPUT_CLASS} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Indirizzo IP</span>
                      <input
                        type="text"
                        value={txDraftAddr}
                        onChange={(e) => setTxDraftAddr(e.target.value)}
                        className={`${INPUT_CLASS} font-mono`} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Porta</span>
                      <input
                        type="number"
                        value={txDraftPort}
                        onChange={(e) => setTxDraftPort(Number(e.target.value))}
                        className={`${INPUT_CLASS} font-mono tabular-nums`} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Canali</span>
                      <StyledSelect
                        value={txDraftChannels}
                        onChange={(val) => setTxDraftChannels(Number(val))}
                      >
                        {[1, 2, 4, 8, 16].map((c) => (
                          <option key={c} value={c}>{c} ch</option>
                        ))}
                      </StyledSelect>
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Segnale</span>
                      <StyledSelect
                        value={txDraftSource}
                        onChange={(val) => setTxDraftSource(val as Aes67SignalSource)}
                      >
                        <option value="native_driver">{sourceLabel('native_driver')}</option>
                        <option value="silence">{sourceLabel('silence')}</option>
                        <option value="sine_1khz_minus20">{sourceLabel('sine_1khz_minus20')}</option>
                        <option value="pink_minus20">{sourceLabel('pink_minus20')}</option>
                      </StyledSelect>
                    </label>
                  </div>
                  <div className="flex items-center justify-end gap-2">
                    <button
                      type="button"
                      onClick={() => setShowAddTx(false)}
                      className="h-8 px-3 text-[12.5px] font-medium text-slate-600 dark:text-slate-400 hover:text-slate-900 dark:hover:text-slate-100 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      Annulla
                    </button>
                    <button
                      type="button"
                      onClick={handleAddTxStream}
                      className="h-8 px-3.5 text-[12.5px] font-medium bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 text-white rounded-md focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      Salva uscita
                    </button>
                  </div>
                </div>
              )}

              {config.txStreams.length === 0 ? (
                <div className="px-5 sm:px-6 py-7 text-center text-[13px] text-slate-500 dark:text-slate-400">
                  Nessuna uscita configurata.
                </div>
              ) : (
                <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                  {config.txStreams.map((s) => {
                    const st = txStatsById.get(s.id);
                    return (
                      <div
                        key={s.id}
                        className="px-5 sm:px-6 py-3.5 flex flex-col sm:flex-row sm:items-center justify-between gap-3"
                      >
                        <div className="flex items-center gap-3 min-w-0 flex-1">
                          <input
                            type="checkbox"
                            checked={s.enabled}
                            onChange={() => handleToggleTx(s.id)}
                            aria-label={`Attiva ${s.name}`}
                            className="accent-cyan-700 w-4 h-4 shrink-0 rounded-sm focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                          />
                          <div className="min-w-0">
                            <div className="text-[13.5px] font-semibold text-slate-900 dark:text-slate-100 truncate">
                              {s.name}
                            </div>
                            <div className="text-[11.5px] font-mono tabular-nums text-slate-500 dark:text-slate-400 truncate">
                              {s.address}:{s.port} · {s.channels} ch
                              {running && st && (
                                <span className="whitespace-nowrap">
                                  {' '}· {st.bitrateMbps.toFixed(2)} Mbps
                                </span>
                              )}
                            </div>
                          </div>
                        </div>

                        <div className="flex flex-wrap sm:flex-nowrap items-center gap-2.5 shrink-0 pl-7 sm:pl-0">
                          <StyledSelect
                            value={s.signalSource}
                            onChange={(val) =>
                              handleChangeTxSource(s.id, val as Aes67SignalSource)
                            }
                            ariaLabel={`Sorgente per ${s.name}`}
                            className="w-[122px] shrink-0"
                          >
                            <option value="native_driver">{sourceLabel('native_driver')}</option>
                            <option value="silence">{sourceLabel('silence')}</option>
                            <option value="sine_1khz_minus20">{sourceLabel('sine_1khz_minus20')}</option>
                            <option value="pink_minus20">{sourceLabel('pink_minus20')}</option>
                          </StyledSelect>

                          <PeakBar levels={st?.levels ?? []} />

                          <div className="flex items-center gap-1 shrink-0 ml-auto sm:ml-0">
                            {st?.sdp && (
                              <button
                                type="button"
                                onClick={() => void handleCopy(`sdp-${s.id}`, st.sdp || '')}
                                className="inline-flex items-center gap-1 h-8 px-2 text-[11.5px] border border-slate-200 dark:border-[#2B3340] text-slate-600 dark:text-slate-300 rounded-md hover:bg-slate-50 dark:hover:bg-[#1E2530] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                                title="Copia descrizione SDP"
                              >
                                {copiedKey === `sdp-${s.id}` ? (
                                  <Check className="w-3.5 h-3.5 text-emerald-600" aria-hidden="true" />
                                ) : (
                                  <Copy className="w-3.5 h-3.5" aria-hidden="true" />
                                )}
                                SDP
                              </button>
                            )}
                            <button
                              type="button"
                              onClick={() => handleRemoveTx(s.id)}
                              aria-label={`Rimuovi ${s.name}`}
                              className="p-1.5 text-slate-400 hover:text-rose-600 rounded-md transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                            >
                              <Trash2 className="w-4 h-4" aria-hidden="true" />
                            </button>
                          </div>
                        </div>
                      </div>
                    );
                  })}
                </div>
              )}
            </div>

            {/* Inputs (Rx) */}
            <div>
              <div className="px-5 sm:px-6 py-4 flex items-center justify-between gap-3 border-b border-slate-100 dark:border-[#212834]">
                <div>
                  <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                    Ingressi audio (Rx)
                  </h2>
                  <p className="text-[12px] text-slate-500 dark:text-slate-400">
                    Flussi ricevuti dalla rete locale.
                  </p>
                </div>
                <button
                  type="button"
                  onClick={() => setShowAddRx((prev) => !prev)}
                  className="inline-flex items-center gap-1.5 h-8 px-3 text-[12.5px] font-medium border border-slate-200 dark:border-[#2B3340] text-slate-800 dark:text-slate-100 hover:bg-slate-50 dark:hover:bg-[#1E2530] rounded-md whitespace-nowrap shrink-0 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                >
                  <Plus className="w-3.5 h-3.5" aria-hidden="true" />
                  Aggiungi
                </button>
              </div>

              {showAddRx && (
                <div className="px-5 sm:px-6 py-4 bg-slate-50 dark:bg-[#0D1117]/60 border-b border-slate-100 dark:border-[#212834] space-y-3">
                  <div className="grid grid-cols-1 sm:grid-cols-2 lg:grid-cols-5 gap-3">
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Nome</span>
                      <input
                        type="text"
                        value={rxDraftName}
                        onChange={(e) => setRxDraftName(e.target.value)}
                        className={INPUT_CLASS} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Indirizzo IP</span>
                      <input
                        type="text"
                        value={rxDraftAddr}
                        onChange={(e) => setRxDraftAddr(e.target.value)}
                        className={`${INPUT_CLASS} font-mono`} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Porta</span>
                      <input
                        type="number"
                        value={rxDraftPort}
                        onChange={(e) => setRxDraftPort(Number(e.target.value))}
                        className={`${INPUT_CLASS} font-mono tabular-nums`} autoComplete="off" spellCheck={false} />
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Canali</span>
                      <StyledSelect
                        value={rxDraftChannels}
                        onChange={(val) => setRxDraftChannels(Number(val))}
                      >
                        {[1, 2, 4, 8, 16].map((c) => (
                          <option key={c} value={c}>{c} ch</option>
                        ))}
                      </StyledSelect>
                    </label>
                    <label className="space-y-1 block">
                      <span className="text-[11.5px] text-slate-500 dark:text-slate-400">Formato</span>
                      <StyledSelect
                        value={rxDraftEncoding}
                        onChange={(val) => setRxDraftEncoding(val as Aes67Encoding)}
                      >
                        <option value="L24">24-bit</option>
                        <option value="L16">16-bit</option>
                      </StyledSelect>
                    </label>
                  </div>
                  <div className="flex items-center justify-end gap-2">
                    <button
                      type="button"
                      onClick={() => setShowAddRx(false)}
                      className="h-8 px-3 text-[12.5px] font-medium text-slate-600 dark:text-slate-400 hover:text-slate-900 dark:hover:text-slate-100 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      Annulla
                    </button>
                    <button
                      type="button"
                      onClick={() => handleAddRxStream()}
                      className="h-8 px-3.5 text-[12.5px] font-medium bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 text-white rounded-md focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      Salva ingresso
                    </button>
                  </div>
                </div>
              )}

              {config.rxStreams.length === 0 ? (
                <div className="px-5 sm:px-6 py-7 text-center text-[13px] text-slate-500 dark:text-slate-400">
                  Nessun ingresso configurato. Puoi aggiungerlo qui o sceglierlo qui sotto tra i flussi rilevati.
                </div>
              ) : (
                <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                  {config.rxStreams.map((s) => {
                    const st = rxStatsById.get(s.id);
                    return (
                      <div
                        key={s.id}
                        className="px-5 sm:px-6 py-3.5 flex flex-wrap items-center justify-between gap-3"
                      >
                        <div className="min-w-[180px]">
                          <div className="text-[13.5px] font-semibold text-slate-900 dark:text-slate-100 truncate">
                            {s.name}
                          </div>
                          <div className="text-[12px] font-mono tabular-nums text-slate-500 dark:text-slate-400">
                            {s.address}:{s.port} · {s.channels} ch
                            {running && st && (
                              <>
                                {' '}· jitter {st.jitterUs.toFixed(0)} µs
                                {st.lostPackets > 0 && (
                                  <span className="text-rose-600 dark:text-rose-400">
                                    {' '}· {st.lostPackets} persi
                                  </span>
                                )}
                              </>
                            )}
                          </div>
                        </div>

                        <div className="flex items-center gap-3">
                          <PeakBar levels={st?.levels ?? []} />
                          <button
                            type="button"
                            onClick={() => handleRemoveRx(s.id)}
                            aria-label={`Rimuovi ${s.name}`}
                            className="p-2 text-slate-400 hover:text-rose-600 rounded-md transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                          >
                            <Trash2 className="w-4 h-4" aria-hidden="true" />
                          </button>
                        </div>
                      </div>
                    );
                  })}
                </div>
              )}
            </div>

            {/* Discovered on network (SAP/SDP) */}
            <div>
              <div className="px-5 sm:px-6 py-4 flex flex-wrap items-center justify-between gap-3 border-b border-slate-100 dark:border-[#212834]">
                <div>
                  <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                    Rilevati in rete (SAP/SDP)
                  </h2>
                  <p className="text-[12px] text-slate-500 dark:text-slate-400">
                    Annunci automatici sulla porta UDP 9875.
                  </p>
                </div>
                <div className="flex items-center gap-2">
                  {running && (
                    <button
                      type="button"
                      onClick={() => void handleSapAnnounce()}
                      className="inline-flex items-center gap-1.5 h-8 px-3 text-[12.5px] font-medium border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-700 dark:text-slate-200 hover:bg-slate-50 dark:hover:bg-[#1E2530] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      <Radio className="w-3.5 h-3.5" aria-hidden="true" />
                      Annuncia
                    </button>
                  )}
                  {discoveredCount > 0 && (
                    <button
                      type="button"
                      onClick={() => void handleClearDiscovered()}
                      className="h-8 px-3 text-[12.5px] font-medium border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-600 dark:text-slate-300 hover:bg-slate-50 dark:hover:bg-[#1E2530] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      Svuota
                    </button>
                  )}
                </div>
              </div>

              {discoveredCount === 0 ? (
                <div className="px-5 sm:px-6 py-7 text-center text-[13px] text-slate-500 dark:text-slate-400">
                  Nessun flusso rilevato al momento. Avvia la scheda o attiva AES67 su un altro dispositivo.
                </div>
              ) : (
                <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                  {status!.discoveredStreams.map((item) => (
                    <div key={item.key} className="px-5 sm:px-6 py-3.5 space-y-2.5">
                      <div className="flex flex-wrap items-center justify-between gap-3">
                        <div>
                          <div className="text-[13.5px] font-semibold text-slate-900 dark:text-slate-100">
                            {item.sessionName}
                          </div>
                          <div className="text-[12px] font-mono tabular-nums text-slate-500 dark:text-slate-400">
                            {item.address}:{item.port} · {item.channels} ch · {item.sampleRate / 1000} kHz · {item.originIp}
                          </div>
                        </div>
                        <div className="flex items-center gap-2">
                          <button
                            type="button"
                            onClick={() =>
                              setExpandedSdp(expandedSdp === item.key ? null : item.key)
                            }
                            className="h-8 px-3 text-[12px] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-600 dark:text-slate-300 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                          >
                            {expandedSdp === item.key ? 'Nascondi' : 'SDP'}
                          </button>
                          <button
                            type="button"
                            onClick={() =>
                              handleAddRxStream({
                                name: item.sessionName.slice(0, 31),
                                address: item.address,
                                port: item.port,
                                channels: item.channels,
                                encoding: item.encoding,
                                sampleRate: item.sampleRate === 96000 ? 96000 : 48000,
                                payloadType: item.payloadType,
                              })
                            }
                            className="h-8 px-3 text-[12px] font-medium bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 text-white rounded-md focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                          >
                            Ricevi
                          </button>
                        </div>
                      </div>
                      {expandedSdp === item.key && (
                        <pre className="text-[11.5px] font-mono bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md p-3 overflow-x-auto text-slate-700 dark:text-slate-300">
                          {item.sdpRaw}
                        </pre>
                      )}
                    </div>
                  ))}
                </div>
              )}
            </div>
          </div>
        )}

        {/* TAB 3: OPZIONI (Power-user settings & config exports) */}
        {activeTab === 'options' && (
          <div className="divide-y divide-slate-200 dark:divide-[#2B3340]">
            <div>
              <div className="px-5 sm:px-6 py-4 border-b border-slate-100 dark:border-[#212834]">
                <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                  Rete e sincronizzazione
                </h2>
              </div>
              <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                <SettingRow label="Nome dispositivo" hint="Visibile su SAP e Dante Controller">
                  <input
                    type="text"
                    aria-label="Nome dispositivo"
                    disabled={running}
                    value={config.deviceName}
                    onChange={(e) => setConfig({ ...config, deviceName: e.target.value })}
                    onBlur={() => void handleApplyConfig(config)}
                    className={`${INPUT_CLASS} font-mono`} autoComplete="off" spellCheck={false} />
                </SettingRow>

                <SettingRow label="Packet Time" hint="Durata di ogni pacchetto RTP">
                  <StyledSelect
                    disabled={running}
                    ariaLabel="Packet Time"
                    value={config.packetTimeMs}
                    onChange={(val) => {
                      const nextPtime = Number(val) as Aes67PacketTimeMs;
                      void handleApplyConfig({
                        ...config,
                        packetTimeMs: nextPtime,
                        txStreams: config.txStreams.map((s) => ({
                          ...s,
                          packetTimeMs: nextPtime,
                        })),
                      });
                    }}
                  >
                    <option value={1}>1 ms ({samples1ms} campioni)</option>
                    <option value={0.25}>0.25 ms ({samplesQuarterMs} campioni)</option>
                  </StyledSelect>
                </SettingRow>

                <SettingRow label="Dominio PTPv2" hint="0–127 (default AES67: 0)">
                  <input
                    type="number"
                    aria-label="Dominio PTPv2"
                    disabled={running}
                    min={0}
                    max={127}
                    value={config.ptpDomain}
                    onChange={(e) => {
                      const nextDom = Math.max(0, Math.min(127, Number(e.target.value) || 0));
                      setConfig({
                        ...config,
                        ptpDomain: nextDom,
                        txStreams: config.txStreams.map((s) => ({
                          ...s,
                          ptpDomain: nextDom,
                        })),
                      });
                    }}
                    onBlur={() => void handleApplyConfig(config)}
                    className={`${INPUT_CLASS} font-mono tabular-nums`} autoComplete="off" spellCheck={false} />
                </SettingRow>

                <SettingRow label="Canali asimmetrici" hint="Imposta Tx e Rx separatamente">
                  <div className="grid grid-cols-2 gap-3">
                    <StyledSelect
                      disabled={running}
                      ariaLabel="Canali Tx Virtual Soundcard"
                      value={config.txChannels}
                      onChange={(val) =>
                        void handleApplyConfig({ ...config, txChannels: Number(val) })
                      }
                    >
                      {[2, 4, 8, 16, 32].map((n) => (
                        <option key={n} value={n}>{n} Tx</option>
                      ))}
                    </StyledSelect>
                    <StyledSelect
                      disabled={running}
                      ariaLabel="Canali Rx Virtual Soundcard"
                      value={config.rxChannels}
                      onChange={(val) =>
                        void handleApplyConfig({ ...config, rxChannels: Number(val) })
                      }
                    >
                      {[2, 4, 8, 16, 32].map((n) => (
                        <option key={n} value={n}>{n} Rx</option>
                      ))}
                    </StyledSelect>
                  </div>
                </SettingRow>

                <div className="px-5 sm:px-6 py-4 flex flex-wrap items-center justify-between gap-3">
                  <label className="inline-flex items-center gap-2.5 text-[13px] text-slate-700 dark:text-slate-300 cursor-pointer">
                    <input
                      type="checkbox"
                      disabled={running}
                      checked={config.danteArcBridge}
                      onChange={(e) =>
                        void handleApplyConfig({ ...config, danteArcBridge: e.target.checked })
                      }
                      className="accent-cyan-700 w-4 h-4 disabled:opacity-60 rounded-sm focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                    />
                    <span>
                      Bridge ARC/ConMon per Dante Control (UDP :{config.danteArcPort} / :{config.danteConmonPort})
                    </span>
                  </label>
                  {status?.arcBridgeActive && onSyncLocalBridge && (
                    <button
                      type="button"
                      onClick={() =>
                        onSyncLocalBridge(config.bindIp, config.danteArcPort, config.danteConmonPort)
                      }
                      className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12.5px] font-medium border border-cyan-600/40 text-cyan-800 dark:text-cyan-300 hover:bg-cyan-50 dark:hover:bg-cyan-950/30 rounded-md focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                    >
                      <RefreshCw className="w-3.5 h-3.5" aria-hidden="true" />
                      Sincronizza in Routing
                    </button>
                  )}
                </div>
              </div>
            </div>

            {/* ASIO fine-tuning */}
            <div>
              <div className="px-5 sm:px-6 py-4 border-b border-slate-100 dark:border-[#212834] flex flex-wrap items-center justify-between gap-3">
                <div>
                  <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                    Profilo ASIO
                  </h2>
                  <p className="text-[12px] text-slate-500 dark:text-slate-400 tabular-nums">
                    Buffer {asioLatency.roundTripBufferMs.toFixed(1)} ms + rete{' '}
                    {asioLatency.aes67NetworkMs.toFixed(2)} ms ={' '}
                    {asioLatency.totalRoundTripMs.toFixed(1)} ms
                  </p>
                </div>
                <label className="inline-flex items-center gap-2 text-[13px] text-slate-700 dark:text-slate-300 cursor-pointer">
                  <input
                    type="checkbox"
                    disabled={running}
                    checked={asioConfig.enabled}
                    onChange={(e) => updateAsio({ enabled: e.target.checked })}
                    className="accent-cyan-700 w-4 h-4 disabled:opacity-60 rounded-sm focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                  />
                  Attivo
                </label>
              </div>
              <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                <SettingRow label="Dimensione buffer">
                  <StyledSelect
                    disabled={running}
                    ariaLabel="Dimensione buffer"
                    value={asioConfig.bufferSizeSamples}
                    onChange={(val) =>
                      updateAsio({ bufferSizeSamples: Number(val) as AsioBufferSize })
                    }
                  >
                    {ASIO_ALLOWED_BUFFER_SIZES.map((sz) => (
                      <option key={sz} value={sz}>
                        {sz} campioni
                      </option>
                    ))}
                  </StyledSelect>
                </SettingRow>
                <SettingRow label="Formato campioni">
                  <StyledSelect
                    disabled={running}
                    ariaLabel="Formato campioni"
                    value={asioConfig.sampleFormat}
                    onChange={(val) => updateAsio({ sampleFormat: val as AsioSampleFormat })}
                  >
                    <option value="ASIOSTInt24LSB">24-bit Int</option>
                    <option value="ASIOSTInt32LSB">32-bit Int</option>
                    <option value="ASIOSTFloat32LSB">32-bit Float</option>
                  </StyledSelect>
                </SettingRow>
                <SettingRow
                  label="Clock di rete"
                  hint="Sempre automatico: nessuna sorgente manuale"
                >
                  <div className="text-[13px] text-slate-800 dark:text-slate-100">
                    Automatico — PTPv2 (BMCA)
                    <div className="text-[11.5px] text-slate-500 dark:text-slate-400">
                      Dominio {asioConfig.preferredLeader !== undefined ? config.ptpDomain : config.ptpDomain} · Leader eletto dalla rete
                    </div>
                  </div>
                </SettingRow>
                <SettingRow
                  label="Preferred Leader"
                  hint="Propone questa scheda come Clock Leader (BMCA)"
                >
                  <label className="inline-flex items-center gap-2 text-[13px] text-slate-700 dark:text-slate-300 cursor-pointer">
                    <input
                      type="checkbox"
                      name="asio-preferred-leader"
                      aria-label="Preferred Leader"
                      checked={Boolean(asioConfig.preferredLeader)}
                      onChange={(e) => updateAsio({ preferredLeader: e.target.checked })}
                      className="accent-cyan-700 w-4 h-4 rounded-sm focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                    />
                    <span>Preferred Leader</span>
                  </label>
                </SettingRow>
                <SettingRow
                  label="Enable Sync to External"
                  hint="Il leader accetta un riferimento di clock esterno"
                >
                  <label className="inline-flex items-center gap-2 text-[13px] text-slate-700 dark:text-slate-300 cursor-pointer">
                    <input
                      type="checkbox"
                      name="asio-sync-to-external"
                      aria-label="Enable Sync to External"
                      checked={Boolean(asioConfig.syncToExternal)}
                      onChange={(e) => updateAsio({ syncToExternal: e.target.checked })}
                      className="accent-cyan-700 w-4 h-4 rounded-sm focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                    />
                    <span>Enable Sync to External</span>
                  </label>
                </SettingRow>
                <SettingRow
                  label="Driver ASIO (DAW)"
                  hint={
                    detectedAsioDrivers.length > 0
                      ? 'Seleziona un driver ASIO realmente installato'
                      : 'Nessun driver ASIO rilevato nel registro di Windows'
                  }
                >
                  <div className="space-y-1.5">
                    <input
                      type="text"
                      list="asio-detected-drivers"
                      aria-label="Nome driver ASIO"
                      value={driverDraft}
                      onChange={(e) => setDriverDraft(e.target.value)}
                      onBlur={() => {
                        const v = driverDraft.trim();
                        if (v && v !== asioConfig.driverName) updateAsio({ driverName: v });
                      }}
                      onKeyDown={(e) => {
                        if (e.key === 'Enter') (e.target as HTMLInputElement).blur();
                      }}
                      placeholder="Dante Virtual Soundcard ASIO"
                      className="w-full h-9 px-3 text-[13px] bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-900 dark:text-slate-100 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/50 dark:focus-visible:ring-cyan-400/50"
                    />
                    <datalist id="asio-detected-drivers">
                      {detectedAsioDrivers.map((name) => (
                        <option key={name} value={name} />
                      ))}
                    </datalist>
                    {detectedAsioDrivers.length > 0 && (
                      <div className="text-[11.5px] text-slate-500 dark:text-slate-400">
                        Rilevati: <span className="font-mono">{detectedAsioDrivers.join(', ')}</span>
                      </div>
                    )}
                  </div>
                </SettingRow>
              </div>
              <div className="mx-5 sm:mx-6 mb-5 mt-1 rounded-md border border-slate-200 dark:border-[#2B3340] bg-slate-50/70 dark:bg-[#0D1117] px-4 py-3 text-[12px] text-slate-600 dark:text-slate-400 space-y-1.5">
                <div>
                  <span className="font-medium text-slate-800 dark:text-slate-200">Stato clock:</span>{' '}
                  {status?.clockState
                    ? `${status.clockState.mode === 'automatic_ptp_network' ? 'automatico PTP di rete (BMCA)' : status.clockState.mode} · dominio ${status.clockState.ptpDomain} · Preferred Leader ${status.clockState.preferredLeader ? 'ON' : 'OFF'} · Sync to External ${status.clockState.syncToExternal ? 'ON' : 'OFF'} · stack PTP ${status.clockState.ptpStackAvailable ? 'disponibile' : 'assente'} · lock ${status.clockState.ptpLocked ? 'agganciato' : 'non agganciato'}`
                    : 'in attesa di sincronizzazione con il server locale…'}
                </div>
                {status?.clockState?.note && <div>{status.clockState.note}</div>}
                <div>
                  <span className="font-medium text-slate-800 dark:text-slate-200">Driver ASIO:</span>{' '}
                  {status?.asioDiagnostics
                    ? `${status.asioDiagnostics.driverName || 'N/D'} - ${status.asioDiagnostics.driverInstalled ? 'installato' : 'non rilevato nel registro ASIO di Windows'} | bridge RTP ${status.asioDiagnostics.bridgeActive ? 'attivo' : 'inattivo'}`
                    : 'in attesa di sincronizzazione…'}
                </div>
                {status?.asioDiagnostics?.bridgeConfigPath && status.asioDiagnostics.bridgeActive && (
                  <div className="font-mono text-[11px] break-all">
                    Config driver: {status.asioDiagnostics.bridgeConfigPath}
                  </div>
                )}
                {status?.asioDiagnostics && !status.asioDiagnostics.driverInstalled && (
                  <div className="text-amber-800 dark:text-amber-300">
                    {status.asioDiagnostics.bridgeMode === 'native_dante_vs'
                      ? 'Driver ASIO nativo non ancora registrato: installa AES67 Virtual Soundcard con l\'installer Windows (registra dante_vsc_asio.dll) oppure esegui drivers\\windows-dante-vsc\\scripts\\install-asio.ps1 come amministratore.'
                      : 'Il driver selezionato non risulta installato: la DAW non lo vedra finche non installi il driver ASIO indicato e allinei il nome.'}
                  </div>
                )}
                <div className={status?.asioDiagnostics?.audioBridgeImplemented ? 'text-slate-600 dark:text-slate-400' : 'text-amber-800 dark:text-amber-300'}>
                  {status?.asioDiagnostics?.note ||
                    'Avvia la scheda per attivare il bridge RTP-ASIO nativo (dante_vsc_asio.dll).'}
                </div>
              </div>
            </div>

            {/* Export files */}
            <div>
              <div className="px-5 sm:px-6 py-4 border-b border-slate-100 dark:border-[#212834]">
                <h2 className="text-[14px] font-semibold text-slate-900 dark:text-slate-100">
                  File di configurazione pronti
                </h2>
                <p className="text-[12px] text-slate-500 dark:text-slate-400">
                  Esporta i file di configurazione (profilo ASIO nativo, fallback FlexASIO per Windows, PipeWire/JACK per Linux); non installa driver.
                </p>
              </div>
              <div className="divide-y divide-slate-100 dark:divide-[#212834]">
                {exportBlocks.map((block) => {
                  const isOpen = openExportKey === block.key;
                  return (
                    <div key={block.key}>
                      <div className="px-5 sm:px-6 py-3 flex flex-wrap items-center justify-between gap-2">
                        <button
                          type="button"
                          onClick={() => setOpenExportKey(isOpen ? null : block.key)}
                          className="inline-flex items-center gap-2 text-[13px] font-medium text-slate-800 dark:text-slate-200 hover:text-cyan-800 dark:hover:text-cyan-300 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                        >
                          {isOpen ? (
                            <ChevronDown className="w-4 h-4 text-slate-400" aria-hidden="true" />
                          ) : (
                            <ChevronRight className="w-4 h-4 text-slate-400" aria-hidden="true" />
                          )}
                          <span>{block.title}</span>
                        </button>
                        <div className="flex items-center gap-2">
                          <button
                            type="button"
                            onClick={() => void handleCopy(block.key, block.content)}
                            className="inline-flex items-center gap-1.5 h-8 px-2.5 text-[12px] border border-slate-200 dark:border-[#2B3340] text-slate-600 dark:text-slate-300 rounded-md hover:bg-slate-50 dark:hover:bg-[#1E2530] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                          >
                            {copiedKey === block.key ? (
                              <Check className="w-3.5 h-3.5 text-emerald-600" aria-hidden="true" />
                            ) : (
                              <Copy className="w-3.5 h-3.5" aria-hidden="true" />
                            )}
                            Copia
                          </button>
                          <button
                            type="button"
                            onClick={() =>
                              handleDownload(block.filename, block.content, block.mime)
                            }
                            className="inline-flex items-center gap-1.5 h-8 px-2.5 text-[12px] border border-slate-200 dark:border-[#2B3340] text-slate-600 dark:text-slate-300 rounded-md hover:bg-slate-50 dark:hover:bg-[#1E2530] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                          >
                            <Download className="w-3.5 h-3.5" aria-hidden="true" />
                            Scarica
                          </button>
                        </div>
                      </div>
                      {isOpen && (
                        <pre className="mx-5 sm:mx-6 mb-4 p-3.5 text-[11.5px] font-mono leading-relaxed overflow-x-auto bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-700 dark:text-slate-300">
                          {block.content}
                        </pre>
                      )}
                    </div>
                  );
                })}
              </div>
            </div>
          </div>
        )}

        {/* TAB 4: INFO (Classic DVS About tab) */}
        {activeTab === 'about' && (
          <div className="px-5 sm:px-6 py-7 space-y-6">
            <div className="flex items-center gap-4">
              <img
                src="/app-icon.png"
                alt="AES67 Virtual Soundcard"
                width={56}
                height={56}
                className="w-14 h-14 rounded-xl object-cover border border-slate-200 dark:border-[#2B3340] shrink-0"
              />
              <div>
                <h2 className="text-[18px] font-semibold tracking-tight text-slate-900 dark:text-slate-100">
                  AES67 Virtual Soundcard
                </h2>
                <p className="text-[13px] text-slate-500 dark:text-slate-400 tabular-nums">
                  Versione {hostInfo?.version ?? 'sviluppo'}
                  {hostInfo?.platform ? ` · ${hostInfo.platform}` : ''}
                  {hostInfo?.hostname ? ` · ${hostInfo.hostname}` : ''}
                </p>
              </div>
            </div>

            <div className="border-t border-slate-100 dark:border-[#212834] pt-5 space-y-2">
              <h3 className="text-[13.5px] font-semibold text-slate-900 dark:text-slate-100">
                Componenti audio rilevati
              </h3>
              <p className="text-[13px] text-slate-600 dark:text-slate-400 leading-relaxed">
                {detectedSummary.map((item, idx) => (
                  <span key={item.label}>
                    {idx > 0 && (
                      <span className="mx-2 text-slate-300 dark:text-slate-600">·</span>
                    )}
                    <span
                      className={
                        item.ok
                          ? 'text-emerald-700 dark:text-emerald-400 font-medium'
                          : 'text-slate-500 dark:text-slate-400'
                      }
                    >
                      {item.label}: {item.ok ? 'OK' : 'assente'}
                    </span>
                  </span>
                ))}
              </p>
              {(tools?.windowsAsioDrivers?.length ?? 0) > 0 && (
                <p className="text-[12.5px] text-slate-600 dark:text-slate-400 pt-1">
                  Driver ASIO Windows:{' '}
                  <span className="font-mono">{tools!.windowsAsioDrivers.join(', ')}</span>
                </p>
              )}
            </div>

            <div className="border-t border-slate-100 dark:border-[#212834] pt-5 text-[12.5px] text-slate-500 dark:text-slate-400 space-y-1 tabular-nums">
              <p>
                Protocolli: AES67 (RTP L16/L24, SAP/SDP UDP 9875) · Bridge Dante ARC (UDP{' '}
                {config.danteArcPort}) / ConMon (UDP {config.danteConmonPort}) · Annuncio mDNS{' '}
                <span className="font-mono">_netaudio-arc._udp.local</span> (UDP 5353) — necessario
                per il rilevamento dal controller
              </p>
              {running && status?.mdnsInstanceName && (
                <p>
                  Annuncio mDNS: <span className="font-mono">{status.mdnsInstanceName}</span>
                </p>
              )}
              {status?.persistedStatePath && (
                <p>
                  Stato persistito: <span className="font-mono">{status.persistedStatePath}</span>
                </p>
              )}
              {hostInfo?.port && <p>Console locale: porta TCP {hostInfo.port}</p>}
            </div>
          </div>
        )}

        {/* Quiet DVS bottom status bar */}
        <div className="px-5 sm:px-6 py-3 bg-slate-50/70 dark:bg-[#12161D] border-t border-slate-200 dark:border-[#2B3340] flex flex-wrap items-center justify-between gap-2 text-[12px] text-slate-500 dark:text-slate-400 tabular-nums">
          <div className="inline-flex items-center gap-2 min-w-0">
            {running && (activeTab === 'settings' || activeTab === 'options') && (
              <Lock className="w-3.5 h-3.5 shrink-0 text-slate-400" aria-hidden="true" />
            )}
            <span className="truncate">
              {running
                ? activeTab === 'settings' || activeTab === 'options'
                  ? 'Impostazioni bloccate: arresta la scheda per modificarle.'
                  : `In esecuzione · ${config.interfaceName} (${config.bindIp})`
                : `Inattiva · ${config.interfaceName} (${config.bindIp})`}
            </span>
          </div>
          {running && (
            <span className="font-mono whitespace-nowrap shrink-0">
              Tx {totalTxMbps.toFixed(2)} / Rx {totalRxMbps.toFixed(2)} Mbps
            </span>
          )}
        </div>
      </div>
    </div>
  );
}
