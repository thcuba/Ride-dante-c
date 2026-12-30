import { useCallback, useEffect, useRef, useState } from 'react';
import { AlertTriangle, ArrowUpCircle, CheckCircle2, Loader2 } from 'lucide-react';

type NotifyFn = (message: string, severity?: 'info' | 'warning' | 'error') => void;

interface UpdateCheckResponse {
  ok: boolean;
  currentVersion: string;
  latestVersion: string | null;
  updateAvailable: boolean;
  releaseUrl: string | null;
  releaseName: string | null;
  platform?: string;
  canSelfUpdate: boolean;
  selfUpdateReason: string | null;
}

interface UpdateStatusResponse {
  ok: boolean;
  phase: 'idle' | 'downloading' | 'verifying' | 'installing' | 'restarting' | 'error';
  progress: number | null;
  targetVersion: string | null;
  currentVersion: string;
  error: string | null;
}

interface UpdateInstallResponse {
  ok: boolean;
  version?: string;
  error?: string;
}

type UiPhase = 'checking' | 'idle' | 'installing' | 'restarting' | 'error';

const RESTART_MAX_ATTEMPTS = 180;

async function readErrorMessage(res: Response, fallback: string): Promise<string> {
  try {
    const data = (await res.json()) as { error?: string };
    if (data && typeof data.error === 'string' && data.error.trim()) return data.error;
  } catch {
    // risposta non JSON
  }
  return fallback;
}

export function UpdateButton({ onNotify }: { onNotify: NotifyFn }) {
  const [check, setCheck] = useState<UpdateCheckResponse | null>(null);
  const [status, setStatus] = useState<UpdateStatusResponse | null>(null);
  const [phase, setPhase] = useState<UiPhase>('checking');
  const [error, setError] = useState<string | null>(null);
  const targetVersionRef = useRef<string | null>(null);
  const notifyRef = useRef(onNotify);
  notifyRef.current = onNotify;

  const runCheck = useCallback(async (force: boolean) => {
    setPhase('checking');
    setError(null);
    try {
      const res = await fetch(`/api/update/check${force ? '?force=1' : ''}`, { cache: 'no-store' });
      if (!res.ok) {
        throw new Error(await readErrorMessage(res, `Verifica aggiornamenti non riuscita (HTTP ${res.status}).`));
      }
      const data = (await res.json()) as UpdateCheckResponse;
      setCheck(data);
      setPhase('idle');
    } catch (err) {
      const message = err instanceof Error ? err.message : 'Verifica aggiornamenti non riuscita.';
      setError(message);
      setPhase('error');
    }
  }, []);

  useEffect(() => {
    void runCheck(false);
  }, [runCheck]);

  const fail = useCallback((message: string) => {
    setError(message);
    setPhase('error');
    setStatus(null);
    notifyRef.current(message, 'error');
  }, []);

  const startInstall = useCallback(async () => {
    if (!check) return;
    if (!check.updateAvailable || !check.latestVersion) {
      void runCheck(true);
      return;
    }
    if (!check.canSelfUpdate) {
      notifyRef.current(check.selfUpdateReason ?? 'Aggiornamento automatico non disponibile.', 'warning');
      return;
    }
    const target = check.latestVersion;
    const confirmed = window.confirm(
      `Scaricare e installare la versione ${target}?\n\nL'applicazione verrà riavviata automaticamente al termine.` +
        (check.platform === 'win32' ? '\nSu Windows conferma la richiesta di autorizzazione (UAC).' : '')
    );
    if (!confirmed) return;
    targetVersionRef.current = target;
    setError(null);
    setStatus(null);
    setPhase('installing');
    try {
      const res = await fetch('/api/update/install', { method: 'POST' });
      if (!res.ok) {
        throw new Error(await readErrorMessage(res, `Aggiornamento non riuscito (HTTP ${res.status}).`));
      }
      const data = (await res.json()) as UpdateInstallResponse;
      if (!data.ok) throw new Error(data.error || 'Aggiornamento non riuscito.');
      if (data.version) targetVersionRef.current = data.version;
      setPhase('restarting');
    } catch (err) {
      fail(err instanceof Error ? err.message : 'Aggiornamento non riuscito.');
    }
  }, [check, fail, runCheck]);

  useEffect(() => {
    if (phase !== 'installing') return;
    let active = true;
    let timer: number | undefined;
    let failures = 0;
    const tick = async () => {
      if (!active) return;
      try {
        const res = await fetch('/api/update/status', { cache: 'no-store' });
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        const data = (await res.json()) as UpdateStatusResponse;
        if (!active) return;
        failures = 0;
        setStatus(data);
        if (data.phase === 'error') {
          fail(data.error || 'Aggiornamento non riuscito.');
          return;
        }
        const target = targetVersionRef.current;
        if (data.phase === 'restarting' || (data.phase === 'idle' && target && data.currentVersion === target)) {
          setPhase('restarting');
          return;
        }
        timer = window.setTimeout(() => void tick(), 600);
      } catch {
        if (!active) return;
        failures += 1;
        if (failures >= 2) {
          // Il server non risponde più: è in corso il riavvio.
          setPhase('restarting');
          return;
        }
        timer = window.setTimeout(() => void tick(), 600);
      }
    };
    void tick();
    return () => {
      active = false;
      if (timer !== undefined) window.clearTimeout(timer);
    };
  }, [phase, fail]);

  useEffect(() => {
    if (phase !== 'restarting') return;
    let active = true;
    let timer: number | undefined;
    let attempts = 0;
    const poll = async () => {
      if (!active) return;
      attempts += 1;
      try {
        const res = await fetch('/api/health', { cache: 'no-store' });
        if (res.ok) {
          const data = (await res.json()) as { ok?: boolean; version?: string };
          if (!active) return;
          const target = targetVersionRef.current;
          const version = typeof data.version === 'string' ? data.version : null;
          if (data.ok && version && (!target || version === target)) {
            setCheck((prev) => (prev ? { ...prev, currentVersion: version, updateAvailable: false } : prev));
            setStatus(null);
            setPhase('idle');
            notifyRef.current(`Aggiornato alla versione ${version}.`, 'info');
            return;
          }
        }
      } catch {
        // server momentaneamente non disponibile durante il riavvio
      }
      if (!active) return;
      if (attempts >= RESTART_MAX_ATTEMPTS) {
        fail('Tempo scaduto in attesa del riavvio: ricarica la pagina per verificare la versione installata.');
        return;
      }
      timer = window.setTimeout(() => void poll(), 1000);
    };
    timer = window.setTimeout(() => void poll(), 400);
    return () => {
      active = false;
      if (timer !== undefined) window.clearTimeout(timer);
    };
  }, [phase, fail]);

  const baseClass =
    'inline-flex items-center gap-1.5 px-3 py-1.5 text-[12.5px] font-medium border rounded-md whitespace-nowrap transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60';

  if (phase === 'checking') {
    return (
      <button type="button" disabled title="Verifica aggiornamenti in corso…" className={`${baseClass} border-slate-200 dark:border-[#2B3340] text-slate-500 dark:text-slate-400`}>
        <Loader2 className="w-3.5 h-3.5 animate-spin" aria-hidden="true" />
        Verifica…
      </button>
    );
  }

  if (phase === 'installing' || phase === 'restarting') {
    const isWindows = check?.platform === 'win32';
    let label = 'Aggiornamento…';
    if (phase === 'restarting') {
      label = 'Riavvio…';
    } else if (status?.phase === 'downloading') {
      label = status.progress !== null ? `Download ${status.progress}%` : 'Download…';
    } else if (status?.phase === 'verifying') {
      label = 'Verifica integrità…';
    } else if (status?.phase === 'installing') {
      label = 'Installazione…';
    }
    const title =
      phase === 'restarting'
        ? isWindows
          ? "Conferma la richiesta di autorizzazione (UAC) di Windows per completare l'installazione. L'applicazione si riavvierà automaticamente."
          : "Riavvio dell'applicazione in corso…"
        : `Aggiornamento a ${targetVersionRef.current ?? check?.latestVersion ?? ''} in corso…`;
    return (
      <button type="button" disabled title={title} className={`${baseClass} border-cyan-800 dark:border-cyan-500 text-white bg-cyan-800 dark:bg-cyan-300 dark:text-slate-950 opacity-90 cursor-wait font-semibold`}>
        <Loader2 className="w-3.5 h-3.5 animate-spin" aria-hidden="true" />
        {label}
      </button>
    );
  }

  if (phase === 'error') {
    return (
      <button
        type="button"
        onClick={() => void runCheck(true)}
        title={error ?? 'Verifica aggiornamenti non riuscita. Clicca per riprovare.'}
        className={`${baseClass} border-amber-300 dark:border-amber-700 text-amber-800 dark:text-amber-300 bg-amber-50/70 dark:bg-amber-950/30 hover:bg-amber-100/70 dark:hover:bg-amber-950/50`}
      >
        <AlertTriangle className="w-3.5 h-3.5" aria-hidden="true" />
        Aggiorna
      </button>
    );
  }

  if (check?.updateAvailable && check.latestVersion) {
    if (check.canSelfUpdate) {
      return (
        <button
          type="button"
          onClick={() => void startInstall()}
          title={`Aggiorna dalla versione ${check.currentVersion} alla ${check.latestVersion}`}
          className={`${baseClass} border-cyan-800 dark:border-cyan-500 text-white bg-cyan-800 hover:bg-cyan-900 dark:bg-cyan-300 dark:text-slate-950 dark:hover:bg-cyan-200 font-semibold shadow-sm`}
        >
          <ArrowUpCircle className="w-3.5 h-3.5" aria-hidden="true" />
          Aggiorna a {check.latestVersion}
        </button>
      );
    }
    return (
      <button
        type="button"
        onClick={() => void startInstall()}
        title={check.selfUpdateReason ?? 'Aggiornamento automatico non disponibile.'}
        className={`${baseClass} border-slate-200 dark:border-[#2B3340] text-slate-500 dark:text-slate-400 hover:bg-slate-50 dark:hover:bg-[#1E2530]`}
      >
        <ArrowUpCircle className="w-3.5 h-3.5" aria-hidden="true" />
        Aggiorna a {check.latestVersion}
      </button>
    );
  }

  const currentLabel = check?.currentVersion ? ` v${check.currentVersion}` : '';
  return (
    <button
      type="button"
      onClick={() => void runCheck(true)}
      title="Nessun aggiornamento disponibile: clicca per verificare di nuovo"
      className={`${baseClass} border-slate-200 dark:border-[#2B3340] text-emerald-800 dark:text-emerald-300 hover:bg-emerald-50 dark:hover:bg-emerald-950/30`}
    >
      <CheckCircle2 className="w-3.5 h-3.5" aria-hidden="true" />
      Aggiornato{currentLabel}
    </button>
  );
}