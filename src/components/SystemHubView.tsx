import { useCallback, useEffect, useRef, useState } from 'react';
import {
  appendWsEvent,
  processLiveWsFrame,
  type LiveTelemetryStatus,
  type WsEventEntry,
} from '../utils/liveWsFeed';
import {
  Activity,
  AlertTriangle,
  Archive,
  CheckCircle2,
  Copy,
  Download,
  ExternalLink,
  RefreshCw,
  ShieldCheck,
  Square,
  Upload,
  Wifi,
  XCircle,
} from 'lucide-react';
import type { DanteDevice } from '../types/dante';
import { exportPresetXml } from '../utils/danteEngine';

interface SystemHubViewProps {
  devices: DanteDevice[];
  onImportXmlText: (xml: string, label?: string) => boolean | void;
  onNotify: (message: string, tone?: 'ok' | 'warn') => void;
}

interface ActivatorModule {
  id: string;
  name: string;
  referenceVersion: string;
  detectedVersion: string;
  license: string;
  role: string;
  debianPackage: string;
  availability:
    | 'compiled_in'
    | 'compiled-in'
    | 'runtime_so_present'
    | 'runtime-so-present'
    | 'builtin_fallback'
    | 'builtin-fallback';
  runtimeSoFound: boolean;
  runtimeSoPath: string | null;
  activeBackend: string;
}

interface AudioBridgeStatus {
  active: boolean;
  platform: string;
  config: {
    backend: 'pipewire' | 'jack' | 'windows_asio_wasapi';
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
  };
  tools: {
    pipewire: boolean;
    pwCli: boolean;
    pwDump: boolean;
    pwLoopback: boolean;
    pwJack: boolean;
    pactl: boolean;
    jackd: boolean;
    jackLsp: boolean;
    ptp4l: boolean;
    pipewireDaemonActive: boolean;
    jackDaemonActive: boolean;
    windowsHost: boolean;
  };
  liveNodes: Array<{ id: string; name: string; mediaClass: string }>;
  estimatedLatencyMs: number;
  configPath: string;
  configPreview: string;
  message: string;
  updatedAt: string;
}

interface DiagnosticStep {
  id: string;
  label: string;
  status: 'pass' | 'warn' | 'fail';
  detail: string;
  rttMs?: number;
}

interface DiagnosticsResult {
  ok: boolean;
  targetIp: string;
  arcPort: number;
  conmonPort: number;
  timestamp: string;
  steps: DiagnosticStep[];
  summary: { pass: number; warn: number; fail: number };
}

interface CompressedArchive {
  ok?: boolean;
  name: string;
  format: string;
  originalBytes: number;
  compressedBytes: number;
  ratio: number;
  sha256: string;
  compressBackend?: string;
  hashBackend?: string;
  payloadBase64: string;
  createdAt?: string;
}

interface UpdateCheckInfo {
  currentVersion: string;
  latestVersion: string | null;
  updateAvailable: boolean;
  releaseUrl?: string | null;
  releaseName?: string | null;
  publishedAt?: string | null;
  releaseNotes?: string | null;
  notes?: string | null;
  note?: string | null;
  httpBackend?: string | null;
}


export function SystemHubView({ devices, onImportXmlText, onNotify }: SystemHubViewProps) {
  // Audio Bridge state
  const [bridge, setBridge] = useState<AudioBridgeStatus | null>(null);
  const [bridgeDraft, setBridgeDraft] = useState<AudioBridgeStatus['config'] | null>(null);
  const [bridgeBusy, setBridgeBusy] = useState(false);

  // Activator modules state
  const [modules, setModules] = useState<ActivatorModule[]>([]);
  const [modulesSummary, setModulesSummary] = useState<{
    total: number;
    compiledIn: number;
    runtimeSoPresent: number;
    builtinFallback: number;
  } | null>(null);
  const [audinateUrl, setAudinateUrl] = useState<string>(
    'https://www.audinate.com/legal/software-licensing/cli-dante-activator-linux-x86_64-open-source-licenses/'
  );

  // WebSocket live feed state
  const [wsConnected, setWsConnected] = useState(false);
  const [wsFrames, setWsFrames] = useState(0);
  const [wsLastAt, setWsLastAt] = useState<string | null>(null);
  const [wsEvents, setWsEvents] = useState<WsEventEntry[]>([]);
  const [wsTelemetry, setWsTelemetry] = useState<LiveTelemetryStatus | null>(null);
  const wsSeqRef = useRef(0);

  // Diagnostics state
  const [diagTargetIp, setDiagTargetIp] = useState('127.0.0.1');
  const [diagArcPort, setDiagArcPort] = useState('4440');
  const [diagConmonPort, setDiagConmonPort] = useState('8700');
  const [diagRunning, setDiagRunning] = useState(false);
  const [diagResult, setDiagResult] = useState<DiagnosticsResult | null>(null);

  // Compressed preset backup state
  const [backupName, setBackupName] = useState('studio-backup');
  const [exportedArchive, setExportedArchive] = useState<CompressedArchive | null>(null);
  const [importJsonText, setImportJsonText] = useState('');
  const [backupBusy, setBackupBusy] = useState(false);
  const [importMessage, setImportMessage] = useState<{ ok: boolean; text: string } | null>(null);

  // Online update check state
  const [updateChecking, setUpdateChecking] = useState(false);
  const [updateInfo, setUpdateInfo] = useState<UpdateCheckInfo | null>(null);

  const loadSystemData = useCallback(async () => {
    try {
      const [bridgeRes, modRes] = await Promise.all([
        fetch('/api/audio-bridge/status'),
        fetch('/api/activator/modules'),
      ]);
      if (bridgeRes.ok) {
        const b = (await bridgeRes.json()) as AudioBridgeStatus;
        setBridge(b);
        setBridgeDraft((prev) => prev ?? b.config);
      }
      if (modRes.ok) {
        const m = await modRes.json();
        const list = Array.isArray(m.modules) ? (m.modules as ActivatorModule[]) : [];
        setModules(list);
        if (m.summary && typeof m.summary === 'object') {
          setModulesSummary(m.summary);
        } else if (typeof m.totalCount === 'number' || typeof m.compiledInCount === 'number') {
          const total = typeof m.totalCount === 'number' ? m.totalCount : list.length;
          const compiledIn = typeof m.compiledInCount === 'number' ? m.compiledInCount : 0;
          const runtimeSoPresent = typeof m.runtimeSoCount === 'number' ? m.runtimeSoCount : 0;
          setModulesSummary({
            total,
            compiledIn,
            runtimeSoPresent,
            builtinFallback: Math.max(0, total - compiledIn - runtimeSoPresent),
          });
        }
        if (typeof m.audinateUrl === 'string') setAudinateUrl(m.audinateUrl);
        else if (typeof m.sourceUrl === 'string') setAudinateUrl(m.sourceUrl);
      }
    } catch {
      onNotify('Impossibile leggere lo stato di sistema dal backend.', 'warn');
    }
  }, [onNotify]);

  useEffect(() => {
    void loadSystemData();
  }, [loadSystemData]);

  // RFC-6455 WebSocket live stream (/ws/live) with graceful reconnect fallback
  useEffect(() => {
    let closedByUnmount = false;
    let ws: WebSocket | null = null;
    let reconnectTimer: number | null = null;

    const connect = () => {
      if (closedByUnmount) return;
      const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
      const url = `${proto}//${window.location.host}/ws/live`;
      try {
        ws = new WebSocket(url);
      } catch {
        setWsConnected(false);
        reconnectTimer = window.setTimeout(connect, 4000);
        return;
      }

      ws.onopen = () => {
        setWsConnected(true);
      };

      ws.onmessage = (evt) => {
        setWsFrames((c) => c + 1);
        const now = new Date().toLocaleTimeString('it-IT');
        setWsLastAt(now);
        try {
          const result = processLiveWsFrame(evt.data, now, () => ++wsSeqRef.current);
          if (result.kind === 'telemetry') {
            setWsTelemetry(result.telemetry);
          } else if (result.kind === 'event') {
            setWsEvents((prev) => appendWsEvent(prev, result.event));
          }
        } catch {
          // ignore malformed frame
        }
      };

      ws.onclose = () => {
        setWsConnected(false);
        if (!closedByUnmount) {
          reconnectTimer = window.setTimeout(connect, 3500);
        }
      };

      ws.onerror = () => {
        setWsConnected(false);
      };
    };

    connect();

    return () => {
      closedByUnmount = true;
      if (reconnectTimer !== null) window.clearTimeout(reconnectTimer);
      try {
        ws?.close();
      } catch {
        // ignore
      }
    };
  }, []);

  const handleSaveBridgeConfig = async (applyAfter = false) => {
    if (!bridgeDraft) return;
    setBridgeBusy(true);
    try {
      const cfgRes = await fetch('/api/audio-bridge/config', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(bridgeDraft),
      });
      const cfgData = await cfgRes.json();
      if (!cfgRes.ok) {
        onNotify(cfgData.error || 'Configurazione bridge non valida.', 'warn');
        return;
      }
      setBridge(cfgData);
      setBridgeDraft(cfgData.config);

      if (applyAfter) {
        const appRes = await fetch('/api/audio-bridge/apply', { method: 'POST' });
        const appData = await appRes.json();
        if (!appRes.ok) {
          onNotify(appData.error || appData.message || 'Errore scrittura configurazione.', 'warn');
        } else {
          onNotify(appData.message || 'Configurazione audio bridge scritta su disco.');
        }
        await loadSystemData();
      } else {
        onNotify('Parametri audio bridge aggiornati.');
      }
    } catch {
      onNotify('Errore di rete durante il salvataggio bridge.', 'warn');
    } finally {
      setBridgeBusy(false);
    }
  };

  const handleStopBridge = async () => {
    setBridgeBusy(true);
    try {
      const res = await fetch('/api/audio-bridge/stop', { method: 'POST' });
      const data = await res.json();
      onNotify(data.message || 'Bridge audio disattivato.');
      await loadSystemData();
    } catch {
      onNotify('Impossibile arrestare il bridge audio.', 'warn');
    } finally {
      setBridgeBusy(false);
    }
  };

  const handleCopyPreview = async () => {
    if (!bridge?.configPreview) return;
    try {
      await navigator.clipboard.writeText(bridge.configPreview);
      onNotify('Configurazione copiata negli appunti.');
    } catch {
      onNotify('Impossibile accedere agli appunti.', 'warn');
    }
  };

  const handleRunDiagnostics = async () => {
    setDiagRunning(true);
    try {
      const res = await fetch('/api/diagnostics/run', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          targetIp: diagTargetIp.trim() || '127.0.0.1',
          arcPort: Number(diagArcPort) || 4440,
          conmonPort: Number(diagConmonPort) || 8700,
        }),
      });
      const data = await res.json();
      if (!res.ok) {
        onNotify(data.error || 'Diagnostica rifiutata.', 'warn');
        return;
      }
      setDiagResult(data as DiagnosticsResult);
      onNotify(`Diagnostica completata: ${data.summary?.pass ?? 0} OK, ${data.summary?.warn ?? 0} avvisi.`);
    } catch {
      onNotify('Errore durante l’esecuzione della diagnostica.', 'warn');
    } finally {
      setDiagRunning(false);
    }
  };

  const handleExportCompressed = async () => {
    setBackupBusy(true);
    setImportMessage(null);
    try {
      const xml = exportPresetXml(devices);
      const res = await fetch('/api/presets/export-compressed', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ name: backupName.trim() || 'studio-backup', xml }),
      });
      const data = await res.json();
      if (!res.ok) {
        onNotify(data.error || 'Esportazione compressa fallita.', 'warn');
        return;
      }
      setExportedArchive(data as CompressedArchive);
      onNotify(`Backup compresso (${data.compressedBytes} B, SHA-256 verificabile).`);
    } catch {
      onNotify('Errore durante la compressione del preset.', 'warn');
    } finally {
      setBackupBusy(false);
    }
  };

  const handleDownloadArchive = () => {
    if (!exportedArchive) return;
    const blob = new Blob([JSON.stringify(exportedArchive, null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${exportedArchive.name.replace(/[^A-Za-z0-9_-]/g, '_') || 'preset'}.dantez.json`;
    a.click();
    URL.revokeObjectURL(url);
  };

  const handleImportArchiveFile = (file: File | null) => {
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      setImportJsonText(String(reader.result || ''));
    };
    reader.readAsText(file);
  };

  const handleImportCompressed = async () => {
    setBackupBusy(true);
    setImportMessage(null);
    try {
      const parsed = JSON.parse(importJsonText);
      const res = await fetch('/api/presets/import-compressed', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          name: parsed.name || 'preset-importato',
          payloadBase64: parsed.payloadBase64,
          sha256: parsed.sha256,
        }),
      });
      const data = await res.json();
      if (!res.ok) {
        setImportMessage({ ok: false, text: data.error || 'Verifica SHA-256 o decompressione fallita.' });
        onNotify(data.error || 'Importazione fallita.', 'warn');
        return;
      }
      onImportXmlText(data.xml, data.name);
      setImportMessage({
        ok: true,
        text: `SHA-256 verificato e preset importato (${data.decompressedBytes} B decompressi via ${data.decompressBackend}).`,
      });
      onNotify('Backup compresso verificato e importato nel workspace.');
    } catch {
      setImportMessage({ ok: false, text: 'JSON archivio non valido.' });
      onNotify('Incolla un file .dantez.json valido.', 'warn');
    } finally {
      setBackupBusy(false);
    }
  };

  const handleCheckUpdates = async () => {
    setUpdateChecking(true);
    try {
      const res = await fetch('/api/update/check?online=1');
      const data = (await res.json()) as UpdateCheckInfo;
      setUpdateInfo(data);
      onNotify(
        data.updateAvailable
          ? `Aggiornamento disponibile: v${data.latestVersion}`
          : 'Controllo aggiornamenti completato.'
      );
    } catch {
      onNotify('Impossibile contattare il servizio aggiornamenti.', 'warn');
    } finally {
      setUpdateChecking(false);
    }
  };

  const availabilityLabel = (a: ActivatorModule['availability']) => {
    if (a === 'runtime_so_present' || a === 'runtime-so-present') return 'Runtime .so';
    if (a === 'compiled_in' || a === 'compiled-in') return 'Attivo';
    return 'Fallback C++';
  };

  const availabilityColor = (a: ActivatorModule['availability']) => {
    if (
      a === 'runtime_so_present' ||
      a === 'runtime-so-present' ||
      a === 'compiled_in' ||
      a === 'compiled-in'
    ) {
      return 'text-emerald-700 dark:text-emerald-400';
    }
    return 'text-slate-500 dark:text-slate-400';
  };

  return (
    <div className="space-y-6">
      {/* Header summary */}
      <div className="flex flex-wrap items-center justify-between gap-4 pb-4 border-b border-slate-200 dark:border-[#2B3340]">
        <div>
          <h1 className="text-[18px] font-semibold tracking-tight text-slate-900 dark:text-[#E6EDF3]">
            Sistema, Bridge Audio &amp; Moduli Activator
          </h1>
          <p className="text-[13px] text-slate-600 dark:text-slate-400 mt-0.5">
            Configurazione PipeWire/JACK/Windows, streaming live WebSocket RFC-6455, diagnostica guidata ARC/ConMon, backup compresso zlib + SHA-256 e stato dei 10 moduli ufficiali CLI Dante Activator.
          </p>
        </div>
        <div className="flex flex-wrap items-center gap-x-3 gap-y-2 text-[12px]">
          <span
            className={`inline-flex items-center gap-1.5 font-medium whitespace-nowrap ${
              wsConnected ? 'text-emerald-700 dark:text-emerald-400' : 'text-amber-700 dark:text-amber-400'
            }`}
          >
            <Wifi className="w-3.5 h-3.5" aria-hidden="true" />
            WS /ws/live: {wsConnected ? 'Connesso' : 'Fallback HTTP'}
          </span>
          <span aria-hidden="true" className="hidden sm:inline text-slate-400">·</span>
          <span className="tabular-nums text-slate-600 dark:text-slate-400 whitespace-nowrap">
            {wsFrames} frame{wsLastAt ? ` · ${wsLastAt}` : ''}
          </span>
          <button
            type="button"
            onClick={() => void loadSystemData()}
            className="inline-flex items-center gap-1.5 px-2.5 py-1 text-[12px] font-medium rounded-md border border-slate-200 dark:border-[#2B3340] text-slate-700 dark:text-slate-300 hover:bg-slate-100 dark:hover:bg-[#1C222B] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
          >
            <RefreshCw className="w-3.5 h-3.5" aria-hidden="true" />
            Aggiorna
          </button>
        </div>
      </div>

      {/* Section 1: Audio Bridge (PipeWire / JACK / Windows WASAPI) */}
      <section className="pb-6 border-b border-slate-200 dark:border-[#2B3340] space-y-4">
        <div className="flex flex-wrap items-center justify-between gap-2">
          <div>
            <h2 className="text-[14px] font-semibold text-slate-900 dark:text-[#E6EDF3]">
              Bridge Scheda Virtuale AES67 (PipeWire / JACK / Windows WASAPI)
            </h2>
            <p className="text-[12px] text-slate-600 dark:text-slate-400">
              {bridge?.message || 'Caricamento stato bridge audio…'}
              {bridge ? ` · Latenza stimata: ${bridge.estimatedLatencyMs.toFixed(2)} ms · Host: ${bridge.platform}` : ''}
            </p>
          </div>
          <div className="flex items-center gap-2">
            <button
              type="button"
              disabled={bridgeBusy || !bridgeDraft}
              onClick={() => void handleSaveBridgeConfig(false)}
              className="px-3 py-1.5 text-[12px] font-medium rounded-md border border-slate-200 dark:border-[#2B3340] text-slate-700 dark:text-slate-200 hover:bg-slate-100 dark:hover:bg-[#1C222B] disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
            >
              Salva parametri
            </button>
            <button
              type="button"
              disabled={bridgeBusy || !bridgeDraft}
              onClick={() => void handleSaveBridgeConfig(true)}
              className="px-3 py-1.5 text-[12px] font-medium rounded-md text-white bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 dark:hover:bg-cyan-400 disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
            >
              Genera &amp; Applica
            </button>
            <button
              type="button"
              disabled={bridgeBusy}
              onClick={() => void handleStopBridge()}
              className="inline-flex items-center gap-1 px-2.5 py-1.5 text-[12px] font-medium rounded-md border border-slate-200 dark:border-[#2B3340] text-slate-700 dark:text-slate-300 hover:bg-slate-100 dark:hover:bg-[#1C222B] disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
            >
              <Square className="w-3 h-3" aria-hidden="true" />
              Stop
            </button>
          </div>
        </div>

        {bridgeDraft && (
          <div className="grid grid-cols-1 sm:grid-cols-2 lg:grid-cols-4 gap-3 text-[12px]">
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Backend Audio</span>
              <select
                value={bridgeDraft.backend}
                onChange={(e) =>
                  setBridgeDraft({
                    ...bridgeDraft,
                    backend: e.target.value as AudioBridgeStatus['config']['backend'],
                  })
                }
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" >
                <option value="pipewire">PipeWire (Linux x86_64)</option>
                <option value="jack">JACK / pw-jack (Linux)</option>
                <option value="windows_asio_wasapi">Windows ASIO nativo (Dante Virtual Soundcard ASIO)</option>
              </select>
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Nome Nodo AES67</span>
              <input
                type="text"
                value={bridgeDraft.nodeName}
                onChange={(e) => setBridgeDraft({ ...bridgeDraft, nodeName: e.target.value })}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Interfaccia Rete</span>
              <input
                type="text"
                value={bridgeDraft.interfaceName}
                onChange={(e) => setBridgeDraft({ ...bridgeDraft, interfaceName: e.target.value })}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Sample Rate / Encoding</span>
              <div className="flex gap-2">
                <select
                  value={bridgeDraft.sampleRate}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, sampleRate: Number(e.target.value) })}
                  className="flex-1 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" >
                  <option value={44100}>44.1 kHz</option>
                  <option value={48000}>48 kHz</option>
                  <option value={88200}>88.2 kHz</option>
                  <option value={96000}>96 kHz</option>
                </select>
                <select
                  value={bridgeDraft.encoding}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, encoding: e.target.value as 'L16' | 'L24' })}
                  className="w-20 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" >
                  <option value="L24">L24</option>
                  <option value="L16">L16</option>
                </select>
              </div>
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">TX Multicast IP : Porta</span>
              <div className="flex gap-2">
                <input
                  type="text"
                  value={bridgeDraft.txMulticastIp}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, txMulticastIp: e.target.value })}
                  className="flex-1 min-w-0 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
                <input
                  type="number"
                  value={bridgeDraft.txPort}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, txPort: Number(e.target.value) })}
                  className="w-20 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
              </div>
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">RX Multicast IP : Porta</span>
              <div className="flex gap-2">
                <input
                  type="text"
                  value={bridgeDraft.rxMulticastIp}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, rxMulticastIp: e.target.value })}
                  className="flex-1 min-w-0 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
                <input
                  type="number"
                  value={bridgeDraft.rxPort}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, rxPort: Number(e.target.value) })}
                  className="w-20 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] font-mono tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
              </div>
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Buffer Quantum (samples)</span>
              <select
                value={bridgeDraft.quantumSamples}
                onChange={(e) => setBridgeDraft({ ...bridgeDraft, quantumSamples: Number(e.target.value) })}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" >
                {[32, 48, 64, 96, 128, 256, 512, 1024].map((q) => (
                  <option key={q} value={q}>
                    {q} samples
                  </option>
                ))}
              </select>
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400 font-medium">Canali TX / RX</span>
              <div className="flex gap-2">
                <input
                  type="number"
                  min={1}
                  max={32}
                  value={bridgeDraft.txChannels}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, txChannels: Number(e.target.value) })}
                  className="flex-1 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
                <input
                  type="number"
                  min={1}
                  max={32}
                  value={bridgeDraft.rxChannels}
                  onChange={(e) => setBridgeDraft({ ...bridgeDraft, rxChannels: Number(e.target.value) })}
                  className="flex-1 px-2 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] tabular-nums focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
              </div>
            </label>
          </div>
        )}

        {bridge && (
          <div className="grid grid-cols-1 lg:grid-cols-3 gap-4 pt-1">
            <div className="lg:col-span-2 space-y-1.5">
              <div className="flex items-center justify-between text-[12px]">
                <span className="font-mono text-slate-600 dark:text-slate-400 truncate">
                  {bridge.configPath}
                </span>
                <button
                  type="button"
                  onClick={() => void handleCopyPreview()}
                  className="inline-flex items-center gap-1 text-cyan-800 dark:text-cyan-400 hover:underline shrink-0 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                >
                  <Copy className="w-3.5 h-3.5" aria-hidden="true" />
                  Copia
                </button>
              </div>
              <pre className="p-3 rounded-md border border-slate-200 dark:border-[#2B3340] bg-slate-50 dark:bg-[#0D1117] text-[11px] font-mono text-slate-800 dark:text-slate-200 overflow-x-auto max-h-56">
                {bridge.configPreview}
              </pre>
            </div>
            <div className="space-y-2 text-[12px]">
              <h3 className="font-semibold text-slate-800 dark:text-slate-200">
                Strumenti Host Rilevati
              </h3>
              <div className="grid grid-cols-2 gap-x-3 gap-y-1 text-slate-600 dark:text-slate-400">
                {[
                  ['PipeWire daemon', bridge.tools.pipewireDaemonActive],
                  ['pw-cli', bridge.tools.pwCli],
                  ['pw-jack', bridge.tools.pwJack],
                  ['JACK daemon', bridge.tools.jackDaemonActive],
                  ['jack_lsp', bridge.tools.jackLsp],
                  ['ptp4l (PTP)', bridge.tools.ptp4l],
                ].map(([label, ok]) => (
                  <div key={String(label)} className="flex items-center justify-between py-0.5 border-b border-slate-100 dark:border-[#212834]">
                    <span>{String(label)}</span>
                    <span className={ok ? 'text-emerald-700 dark:text-emerald-400 font-medium' : 'text-slate-400'}>
                      {ok ? 'Sì' : 'No'}
                    </span>
                  </div>
                ))}
              </div>
              {bridge.liveNodes.length > 0 && (
                <div className="pt-2">
                  <h4 className="font-medium text-slate-700 dark:text-slate-300 mb-1">
                    Nodi Audio Attivi ({bridge.liveNodes.length})
                  </h4>
                  <ul className="space-y-0.5 font-mono text-[11px] text-slate-600 dark:text-slate-400 max-h-24 overflow-y-auto">
                    {bridge.liveNodes.map((n) => (
                      <li key={`${n.id}-${n.name}`} className="truncate">
                        {n.name} ({n.mediaClass})
                      </li>
                    ))}
                  </ul>
                </div>
              )}
            </div>
          </div>
        )}
      </section>

      {/* Section 2: Diagnostics + WebSocket Live Stream side by side */}
      <section className="pb-6 border-b border-slate-200 dark:border-[#2B3340] grid grid-cols-1 lg:grid-cols-3 gap-6">
        <div className="lg:col-span-2 space-y-3">
          <div className="flex flex-wrap items-end justify-between gap-3">
            <div>
              <h2 className="text-[14px] font-semibold text-slate-900 dark:text-[#E6EDF3] flex items-center gap-1.5">
                <Activity className="w-4 h-4 text-cyan-700 dark:text-cyan-400" aria-hidden="true" />
                Diagnostica di Rete Guidata ARC / ConMon
              </h2>
              <p className="text-[12px] text-slate-600 dark:text-slate-400">
                Verifica interfacce IPv4, handshake UDP ARC, telemetria ConMon, stato bridge audio e moduli Activator (solo RFC1918/link-local/loopback).
              </p>
            </div>
            <button
              type="button"
              disabled={diagRunning}
              onClick={() => void handleRunDiagnostics()}
              className="px-3.5 py-1.5 text-[12px] font-medium rounded-md text-white bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 dark:hover:bg-cyan-400 disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
            >
              {diagRunning ? 'Test in corso…' : 'Esegui Test'}
            </button>
          </div>

          <div className="grid grid-cols-3 gap-3 text-[12px]">
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400">IP Target</span>
              <input
                type="text"
                value={diagTargetIp}
                onChange={(e) => setDiagTargetIp(e.target.value)}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] font-mono text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400">Porta ARC</span>
              <input
                type="number"
                value={diagArcPort}
                onChange={(e) => setDiagArcPort(e.target.value)}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] font-mono tabular-nums text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
            </label>
            <label className="space-y-1">
              <span className="text-slate-600 dark:text-slate-400">Porta ConMon</span>
              <input
                type="number"
                value={diagConmonPort}
                onChange={(e) => setDiagConmonPort(e.target.value)}
                className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] font-mono tabular-nums text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
            </label>
          </div>

          {diagResult && (
            <div className="overflow-x-auto border-t border-slate-200 dark:border-[#2B3340]">
              <table className="w-full text-left text-[12px]">
                <tbody className="divide-y divide-slate-100 dark:divide-[#212834]">
                  {diagResult.steps.map((s) => (
                    <tr key={s.id}>
                      <td className="py-2 pr-2 w-6">
                        {s.status === 'pass' ? (
                          <CheckCircle2 className="w-4 h-4 text-emerald-600 dark:text-emerald-400" aria-hidden="true" />
                        ) : s.status === 'warn' ? (
                          <AlertTriangle className="w-4 h-4 text-amber-600 dark:text-amber-400" aria-hidden="true" />
                        ) : (
                          <XCircle className="w-4 h-4 text-rose-600 dark:text-rose-400" aria-hidden="true" />
                        )}
                      </td>
                      <td className="py-2 pr-3 font-medium text-slate-900 dark:text-[#E6EDF3] whitespace-nowrap">
                        {s.label}
                      </td>
                      <td className="py-2 pr-3 text-slate-600 dark:text-slate-400">{s.detail}</td>
                      <td className="py-2 text-right font-mono tabular-nums text-slate-500 whitespace-nowrap">
                        {s.rttMs !== undefined ? `${s.rttMs.toFixed(1)} ms` : '—'}
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </div>

        {/* Live WebSocket Event Stream */}
        <div className="space-y-2 text-[12px]">
          <h3 className="text-[14px] font-semibold text-slate-900 dark:text-[#E6EDF3]">
            Feed Live WebSocket (/ws/live)
          </h3>
          <p className="text-slate-600 dark:text-slate-400">
            Streaming telemetria RFC-6455 in tempo reale dal server locale.
          </p>
          {wsTelemetry && (
            <div className="rounded border border-slate-200 dark:border-[#2B3340] px-2.5 py-1.5 text-slate-600 dark:text-slate-400 flex flex-wrap gap-x-3 gap-y-1">
              <span className="text-slate-700 dark:text-slate-300 font-medium">
                Ultima telemetria #{String(wsTelemetry.sequence)} · {wsTelemetry.timestamp}
              </span>
              {wsTelemetry.bridgeActive !== null && (
                <span>
                  Bridge {wsTelemetry.bridgeActive ? 'attivo' : 'in attesa'} ({wsTelemetry.bridgeBackend ?? 'n/d'})
                </span>
              )}
              {wsTelemetry.activeModules !== null && (
                <span>
                  {wsTelemetry.activeModules}/{wsTelemetry.totalModules ?? 10} moduli attivi
                </span>
              )}
              {wsTelemetry.wsClients !== null && <span>Client WS: {wsTelemetry.wsClients}</span>}
            </div>
          )}
          <div className="border-t border-slate-200 dark:border-[#2B3340] divide-y divide-slate-100 dark:divide-[#212834] max-h-52 overflow-y-auto">
            {wsEvents.length === 0 ? (
              <div className="py-4 text-slate-500 dark:text-slate-400">
                Nessun evento significativo ricevuto. La telemetria periodica aggiorna solo lo stato qui sopra.
              </div>
            ) : (
              wsEvents.map((ev) => (
                <div key={ev.id} className="py-1.5 flex items-start gap-2">
                  <span className="font-mono text-[11px] text-slate-400 shrink-0 tabular-nums">
                    {ev.timestamp}
                  </span>
                  <span className="text-slate-700 dark:text-slate-300 leading-snug">{ev.summary}</span>
                </div>
              ))
            )}
          </div>
        </div>
      </section>

      {/* Section 3: Compressed Preset Backup (zlib + SHA-256) */}
      <section className="pb-6 border-b border-slate-200 dark:border-[#2B3340] space-y-4">
        <div>
          <h2 className="text-[14px] font-semibold text-slate-900 dark:text-[#E6EDF3] flex items-center gap-1.5">
            <Archive className="w-4 h-4 text-cyan-700 dark:text-cyan-400" aria-hidden="true" />
            Backup Preset Compresso (zlib + SHA-256)
          </h2>
          <p className="text-[12px] text-slate-600 dark:text-slate-400">
            Esporta la configurazione XML corrente compressa con zlib e firmata con checksum SHA-256 verificato prima dell’importazione.
          </p>
        </div>

        <div className="grid grid-cols-1 lg:grid-cols-2 gap-6 text-[12px]">
          <div className="space-y-3">
            <div className="flex items-end gap-2">
              <label className="flex-1 space-y-1">
                <span className="text-slate-600 dark:text-slate-400 font-medium">Nome Backup</span>
                <input
                  type="text"
                  value={backupName}
                  onChange={(e) => setBackupName(e.target.value)}
                  className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" autoComplete="off" spellCheck={false} />
              </label>
              <button
                type="button"
                disabled={backupBusy}
                onClick={() => void handleExportCompressed()}
                className="px-3.5 py-1.5 font-medium rounded-md text-white bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-500 dark:text-slate-950 dark:hover:bg-cyan-400 disabled:opacity-50 whitespace-nowrap focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
              >
                Esporta zlib
              </button>
            </div>

            {exportedArchive && (
              <div className="p-3 rounded-md border border-slate-200 dark:border-[#2B3340] bg-slate-50 dark:bg-[#0D1117] space-y-2">
                <div className="flex flex-wrap items-center justify-between gap-2 tabular-nums">
                  <span className="text-slate-700 dark:text-slate-200 font-medium">
                    {exportedArchive.originalBytes} B → {exportedArchive.compressedBytes} B (
                    {Math.round(exportedArchive.ratio * 100)}%)
                  </span>
                  <button
                    type="button"
                    onClick={handleDownloadArchive}
                    className="inline-flex items-center gap-1 text-cyan-800 dark:text-cyan-400 font-medium hover:underline focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
                  >
                    <Download className="w-3.5 h-3.5" aria-hidden="true" />
                    Scarica .dantez.json
                  </button>
                </div>
                <div className="font-mono text-[11px] break-all text-slate-600 dark:text-slate-400">
                  SHA-256: {exportedArchive.sha256}
                </div>
              </div>
            )}
          </div>

          <div className="space-y-2">
            <div className="flex items-center justify-between">
              <span className="text-slate-600 dark:text-slate-400 font-medium">
                Importa archivio verificato (.dantez.json)
              </span>
              <label className="inline-flex items-center gap-1 text-cyan-800 dark:text-cyan-400 hover:underline cursor-pointer">
                <Upload className="w-3.5 h-3.5" aria-hidden="true" />
                Carica file
                <input
                  type="file"
                  accept=".json,.dantez"
                  className="hidden focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                  onChange={(e) => handleImportArchiveFile(e.target.files?.[0] ?? null)}
                />
              </label>
            </div>
            <textarea
              rows={3}
              aria-label="Contenuto JSON configurazione"
              value={importJsonText}
              onChange={(e) => setImportJsonText(e.target.value)}
              placeholder='Incolla il contenuto JSON con "payloadBase64" e "sha256"?'
              className="w-full px-2.5 py-1.5 rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] font-mono text-[11px] text-slate-900 dark:text-[#E6EDF3] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60" spellCheck={false} autoComplete="off" />
            <div className="flex items-center justify-between gap-3">
              <button
                type="button"
                disabled={backupBusy || !importJsonText.trim()}
                onClick={() => void handleImportCompressed()}
                className="inline-flex items-center gap-1.5 px-3 py-1.5 font-medium rounded-md border border-slate-200 dark:border-[#2B3340] text-slate-800 dark:text-slate-200 hover:bg-slate-100 dark:hover:bg-[#1C222B] disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
              >
                <ShieldCheck className="w-3.5 h-3.5" aria-hidden="true" />
                Verifica SHA-256 &amp; Importa
              </button>
              {importMessage && (
                <span
                  className={`text-[12px] ${
                    importMessage.ok
                      ? 'text-emerald-700 dark:text-emerald-400'
                      : 'text-rose-700 dark:text-rose-400'
                  }`}
                >
                  {importMessage.text}
                </span>
              )}
            </div>
          </div>
        </div>
      </section>

      {/* Section 4: 10 Official CLI Dante Activator Modules + Online Updates */}
      <section className="space-y-4">
        <div className="flex flex-wrap items-center justify-between gap-3">
          <div>
            <h2 className="text-[14px] font-semibold text-slate-900 dark:text-[#E6EDF3]">
              Moduli CLI Dante Activator (Linux x86_64) &amp; Aggiornamenti Online
            </h2>
            <p className="text-[12px] text-slate-600 dark:text-slate-400">
              {modulesSummary
                ? `${modulesSummary.compiledIn + modulesSummary.runtimeSoPresent} / ${modulesSummary.total} moduli attivi o rilevati su host · `
                : ''}
              <a
                href={audinateUrl}
                target="_blank"
                rel="noreferrer"
                className="inline-flex items-center gap-1 text-cyan-800 dark:text-cyan-400 hover:underline"
              >
                Licenze open-source ufficiali Audinate
                <ExternalLink className="w-3 h-3" aria-hidden="true" />
              </a>
            </p>
          </div>
          <button
            type="button"
            disabled={updateChecking}
            onClick={() => void handleCheckUpdates()}
            className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12px] font-medium rounded-md border border-slate-200 dark:border-[#2B3340] text-slate-800 dark:text-slate-200 hover:bg-slate-100 dark:hover:bg-[#1C222B] disabled:opacity-50 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 disabled:cursor-not-allowed cursor-pointer"
          >
            <RefreshCw className={`w-3.5 h-3.5 ${updateChecking ? 'animate-spin' : ''}`} aria-hidden="true" />
            Controlla Aggiornamenti Online
          </button>
        </div>

        {updateInfo && (
          <div className="p-3 rounded-md border border-slate-200 dark:border-[#2B3340] bg-slate-50 dark:bg-[#0D1117] text-[12px] space-y-1.5">
            <div className="flex flex-wrap items-center justify-between gap-2">
              <span className="font-medium text-slate-900 dark:text-[#E6EDF3] tabular-nums">
                Versione locale: {updateInfo.currentVersion} · Ultima release:{' '}
                {updateInfo.latestVersion ?? 'non disponibile'}
              </span>
              {updateInfo.releaseUrl && (
                <a
                  href={updateInfo.releaseUrl}
                  target="_blank"
                  rel="noreferrer"
                  className="inline-flex items-center gap-1 text-cyan-800 dark:text-cyan-400 hover:underline"
                >
                  Apri GitHub Release
                  <ExternalLink className="w-3 h-3" aria-hidden="true" />
                </a>
              )}
            </div>
            {(updateInfo.note || updateInfo.httpBackend) && (
              <p className="text-slate-600 dark:text-slate-400">
                {updateInfo.note || `Backend HTTP: ${updateInfo.httpBackend}`}
              </p>
            )}
            {(updateInfo.releaseNotes || updateInfo.notes) && (
              <pre className="p-2 rounded border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#161B22] text-[11px] font-mono whitespace-pre-wrap max-h-36 overflow-y-auto text-slate-700 dark:text-slate-300">
                {updateInfo.releaseNotes || updateInfo.notes}
              </pre>
            )}
          </div>
        )}

        <div className="overflow-x-auto border-t border-slate-200 dark:border-[#2B3340]">
          <table className="w-full text-left text-[12px]">
            <thead>
              <tr className="border-b border-slate-200 dark:border-[#2B3340] text-slate-500 dark:text-slate-400 font-medium">
                <th className="py-2 pr-3">Modulo</th>
                <th className="py-2 pr-3 whitespace-nowrap">Ref.</th>
                <th className="py-2 pr-3 whitespace-nowrap">Licenza</th>
                <th className="py-2 pr-3 whitespace-nowrap">Stato</th>
                <th className="py-2 pr-3">Backend attivo</th>
                <th className="py-2">Ruolo</th>
              </tr>
            </thead>
            <tbody className="divide-y divide-slate-100 dark:divide-[#212834]">
              {modules.map((m) => (
                <tr key={m.id}>
                  <td className="py-2 pr-3 font-medium text-slate-900 dark:text-[#E6EDF3] whitespace-nowrap">
                    {m.name}
                  </td>
                  <td className="py-2 pr-3 font-mono text-[11px] text-slate-600 dark:text-slate-400 tabular-nums whitespace-nowrap">
                    {m.referenceVersion}
                  </td>
                  <td className="py-2 pr-3 font-mono text-[11px] text-slate-600 dark:text-slate-400 whitespace-nowrap">
                    {m.license}
                  </td>
                  <td className={`py-2 pr-3 font-medium whitespace-nowrap ${availabilityColor(m.availability)}`}>
                    {availabilityLabel(m.availability)}
                  </td>
                  <td className="py-2 pr-3 font-mono text-[11px] text-slate-600 dark:text-slate-400 whitespace-nowrap">
                    {m.activeBackend}
                  </td>
                  <td className="py-2 text-slate-600 dark:text-slate-400 min-w-[200px]">{m.role}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </section>
    </div>
  );
}
