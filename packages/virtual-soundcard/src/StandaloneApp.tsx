import { useCallback, useEffect, useState } from 'react';
import { Moon, Sun, X } from 'lucide-react';
import { VirtualSoundcardView, type SoundcardHostInfo } from './VirtualSoundcardView';
import { UpdateButton } from './UpdateButton';

interface ToastState {
  message: string;
  severity: 'info' | 'warning' | 'error';
}

interface HealthSummary extends SoundcardHostInfo {
  ok: boolean;
}

const THEME_STORAGE_KEY = 'vsc-theme';

export function StandaloneApp() {
  const [dark, setDark] = useState<boolean>(() => {
    try {
      return window.localStorage.getItem(THEME_STORAGE_KEY) !== 'light';
    } catch {
      return true;
    }
  });
  const [health, setHealth] = useState<HealthSummary | null>(null);
  const [toast, setToast] = useState<ToastState | null>(null);

  useEffect(() => {
    const root = document.documentElement;
    if (dark) {
      root.classList.add('dark');
    } else {
      root.classList.remove('dark');
    }
    try {
      window.localStorage.setItem(THEME_STORAGE_KEY, dark ? 'dark' : 'light');
    } catch {
      // ignore storage errors
    }
  }, [dark]);

  useEffect(() => {
    let active = true;
    const checkHealth = async () => {
      try {
        const res = await fetch('/api/health');
        if (!res.ok) throw new Error('offline');
        const data = (await res.json()) as HealthSummary;
        if (active) setHealth(data);
      } catch {
        if (active) setHealth({ ok: false });
      }
    };
    void checkHealth();
    const timer = window.setInterval(() => {
      void checkHealth();
    }, 5000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, []);

  useEffect(() => {
    if (!toast) return;
    const timer = window.setTimeout(() => setToast(null), 4000);
    return () => window.clearTimeout(timer);
  }, [toast]);

  const handleNotify = useCallback(
    (message: string, severity: 'info' | 'warning' | 'error' = 'info') => {
      setToast({ message, severity });
    },
    []
  );

  return (
    <div className="min-h-screen flex flex-col bg-[#F4F5F7] text-slate-900 dark:bg-[#0D1117] dark:text-[#E6EDF3]">
      <header className="sticky top-0 z-30 h-14 bg-white dark:bg-[#161B22] border-b border-slate-200 dark:border-[#2B3340] px-4 sm:px-6 flex items-center justify-between gap-4">
        <div className="flex items-center gap-2.5 min-w-0 shrink-0">
          <img
            src="/app-icon.png"
            alt="AES67 Virtual Soundcard"
            width={28}
            height={28}
            className="w-7 h-7 rounded-md object-cover border border-slate-200 dark:border-[#2B3340] shrink-0"
          />
          <span className="text-[15px] font-semibold tracking-tight text-slate-900 dark:text-slate-100 whitespace-nowrap">
            AES67 Virtual Soundcard
          </span>
        </div>

        <div className="flex items-center gap-2">
          <UpdateButton onNotify={handleNotify} />
          <button
            type="button"
            onClick={() => setDark((prev) => !prev)}
            aria-label={dark ? 'Attiva tema chiaro' : 'Attiva tema scuro'}
            title={dark ? 'Tema chiaro' : 'Tema scuro'}
            className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12.5px] font-medium border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-700 dark:text-slate-200 hover:bg-slate-50 dark:hover:bg-[#1E2530] whitespace-nowrap shrink-0 transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
          >
            {dark ? <Sun className="w-3.5 h-3.5" aria-hidden="true" /> : <Moon className="w-3.5 h-3.5" aria-hidden="true" />}
            <span>{dark ? 'Chiaro' : 'Scuro'}</span>
          </button>
        </div>
      </header>

      <main className="flex-1 w-full max-w-[780px] mx-auto px-4 sm:px-6 py-6 sm:py-10 flex flex-col">
        {health && !health.ok && (
          <div
            role="alert"
            className="mb-5 px-4 py-3 border border-rose-300 dark:border-rose-800 bg-rose-50 dark:bg-rose-950/30 rounded-lg text-[13px] text-rose-800 dark:text-rose-300"
          >
            Il server locale della Virtual Soundcard non risponde. Controlla che il servizio sia avviato.
          </div>
        )}
        <VirtualSoundcardView
          onNotify={handleNotify}
          hostInfo={health?.ok ? health : undefined}
        />
      </main>

      {toast && (
        <div
          role="status"
          aria-live="polite"
          className={`fixed bottom-5 right-5 z-40 max-w-sm px-4 py-3 rounded-lg border text-[13px] flex items-center gap-3 bg-white dark:bg-[#161B22] shadow-sm ${
            toast.severity === 'error'
              ? 'border-rose-300 dark:border-rose-800 text-rose-800 dark:text-rose-300'
              : toast.severity === 'warning'
                ? 'border-amber-300 dark:border-amber-800 text-amber-800 dark:text-amber-300'
                : 'border-emerald-300 dark:border-emerald-800 text-emerald-800 dark:text-emerald-300'
          }`}
        >
          <span className="flex-1 leading-snug">{toast.message}</span>
          <button
            type="button"
            onClick={() => setToast(null)}
            aria-label="Chiudi notifica"
            className="p-0.5 text-slate-400 hover:text-slate-700 dark:hover:text-slate-200 shrink-0 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 cursor-pointer"
          >
            <X className="w-4 h-4" aria-hidden="true" />
          </button>
        </div>
      )}
    </div>
  );
}
