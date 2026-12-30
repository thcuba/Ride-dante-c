import { useMemo, useState } from 'react';
import { AlertTriangle, Download, Info, Search, Trash2, XCircle } from 'lucide-react';
import type { DanteEvent, EventSeverity } from '../types/dante';

interface EventsViewProps {
  events: DanteEvent[];
  onClearEvents: () => void;
}

const utcTimestampFormatter = new Intl.DateTimeFormat('it-IT', {
  year: 'numeric',
  month: '2-digit',
  day: '2-digit',
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
  hour12: false,
  timeZone: 'UTC',
});

function formatUtcTimestamp(iso: string): string {
  const date = new Date(iso);
  return Number.isNaN(date.getTime()) ? iso : utcTimestampFormatter.format(date);
}

export function EventsView({ events, onClearEvents }: EventsViewProps) {
  const [severityFilter, setSeverityFilter] = useState<'all' | EventSeverity>('all');
  const [query, setQuery] = useState('');
  const [confirmClear, setConfirmClear] = useState(false);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return events.filter((e) => {
      if (severityFilter !== 'all' && e.severity !== severityFilter) return false;
      if (!q) return true;
      return (
        e.message.toLowerCase().includes(q) ||
        e.source.toLowerCase().includes(q) ||
        e.category.toLowerCase().includes(q)
      );
    });
  }, [events, severityFilter, query]);

  const exportCsv = () => {
    const header = 'Timestamp,Severity,Category,Source,Message';
    const rows = filtered.map((e) =>
      [
        e.timestamp,
        e.severity,
        e.category,
        `"${e.source.replaceAll('"', '""')}"`,
        `"${e.message.replaceAll('"', '""')}"`,
      ].join(',')
    );
    const blob = new Blob([[header, ...rows].join('\n')], { type: 'text/csv;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `dante-events-${new Date().toISOString().slice(0, 10)}.csv`;
    a.click();
    URL.revokeObjectURL(url);
  };

  return (
    <div className="flex flex-col gap-4">
      <div className="flex flex-wrap items-center justify-between gap-3 bg-white dark:bg-[#161B22] border border-slate-200 dark:border-[#2B3340] rounded-lg px-4 py-2.5">
        <div className="flex flex-wrap items-center gap-3">
          <div className="relative">
            <Search className="w-3.5 h-3.5 text-slate-400 absolute left-2.5 top-1/2 -translate-y-1/2 pointer-events-none" aria-hidden="true" />
            <input
              type="text"
              name="events-search"
              autoComplete="off"
              spellCheck={false}
              value={query}
              onChange={(e) => setQuery(e.target.value)}
              placeholder="Cerca negli eventi…"
              aria-label="Cerca eventi"
              className="pl-8 pr-3 py-1.5 w-60 text-[12px] bg-slate-50 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md text-slate-900 dark:text-slate-100 placeholder:text-slate-400 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
            />
          </div>

          <div
            role="group"
            aria-label="Filtra per livello di evento"
            className="flex items-center gap-0.5 p-0.5 bg-slate-100 dark:bg-[#0D1117] border border-slate-200 dark:border-[#2B3340] rounded-md"
          >
            {(
              [
                { id: 'all', label: `Tutti (${events.length})` },
                { id: 'info', label: 'Info' },
                { id: 'warning', label: 'Avvisi' },
                { id: 'error', label: 'Errori' },
              ] as const
            ).map((opt) => (
              <button
                key={opt.id}
                type="button"
                onClick={() => setSeverityFilter(opt.id)}
                aria-pressed={severityFilter === opt.id}
                className={`px-2.5 py-1 text-[12px] font-medium rounded transition-colors whitespace-nowrap cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 ${
                  severityFilter === opt.id
                    ? 'bg-white dark:bg-[#1C222B] text-slate-900 dark:text-slate-100 shadow-xs'
                    : 'text-slate-600 dark:text-slate-400 hover:text-slate-900 dark:hover:text-slate-200'
                }`}
              >
                {opt.label}
              </button>
            ))}
          </div>
        </div>

        <div className="flex items-center gap-2">
          <button
            type="button"
            onClick={exportCsv}
            disabled={filtered.length === 0}
            className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12px] font-medium border border-slate-200 dark:border-[#2B3340] rounded-md bg-white dark:bg-[#0D1117] text-slate-700 dark:text-slate-300 hover:bg-slate-50 dark:hover:bg-[#1C222B] disabled:opacity-40 disabled:cursor-not-allowed cursor-pointer whitespace-nowrap focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
          >
            <Download className="w-3.5 h-3.5" aria-hidden="true" />
            Esporta CSV
          </button>
          {confirmClear && events.length > 0 ? (
            <span className="inline-flex items-center gap-1.5" role="group" aria-label="Conferma svuotamento registro">
              <button
                type="button"
                onClick={() => {
                  onClearEvents();
                  setConfirmClear(false);
                }}
                onKeyDown={(e) => {
                  if (e.key === 'Escape') setConfirmClear(false);
                }}
                className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12px] font-medium rounded-md bg-red-700 dark:bg-red-600 text-white hover:bg-red-800 dark:hover:bg-red-500 cursor-pointer whitespace-nowrap focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-red-600 focus-visible:ring-offset-1"
              >
                Conferma svuotamento
              </button>
              <button
                type="button"
                onClick={() => setConfirmClear(false)}
                className="px-2.5 py-1.5 text-[12px] font-medium rounded-md border border-slate-200 dark:border-[#2B3340] bg-white dark:bg-[#0D1117] text-slate-700 dark:text-slate-300 hover:bg-slate-50 dark:hover:bg-[#1C222B] cursor-pointer whitespace-nowrap focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
              >
                Annulla
              </button>
            </span>
          ) : (
            <button
              type="button"
              onClick={() => setConfirmClear(true)}
              disabled={events.length === 0}
              className="inline-flex items-center gap-1.5 px-3 py-1.5 text-[12px] font-medium border border-slate-200 dark:border-[#2B3340] rounded-md bg-white dark:bg-[#0D1117] text-red-700 dark:text-red-400 hover:bg-red-50 dark:hover:bg-red-950/30 disabled:opacity-40 disabled:cursor-not-allowed cursor-pointer whitespace-nowrap focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
            >
              <Trash2 className="w-3.5 h-3.5" aria-hidden="true" />
              Svuota Registro
            </button>
          )}
        </div>
      </div>

      <div className="bg-white dark:bg-[#161B22] border border-slate-200 dark:border-[#2B3340] rounded-lg overflow-x-auto">
        <table className="w-full border-collapse text-[12.5px]">
          <thead className="bg-slate-50 dark:bg-[#131820] border-b border-slate-200 dark:border-[#2B3340] text-slate-600 dark:text-slate-400 text-left">
            <tr>
              <th className="py-2.5 px-4 font-semibold w-[160px]">Ora (UTC)</th>
              <th className="py-2.5 px-3 font-semibold w-[100px]">Livello</th>
              <th className="py-2.5 px-3 font-semibold w-[105px]">Categoria</th>
              <th className="py-2.5 px-3 font-semibold w-[170px]">Sorgente</th>
              <th className="py-2.5 px-4 font-semibold">Messaggio</th>
            </tr>
          </thead>
          <tbody className="divide-y divide-slate-200 dark:divide-[#2B3340]">
            {filtered.map((evt) => (
              <tr key={evt.id} className="hover:bg-slate-50 dark:hover:bg-[#1C222B]">
                <td className="py-2.5 px-4 font-mono text-[11.5px] tabular-nums text-slate-500 dark:text-slate-400 whitespace-nowrap">
                  <time dateTime={evt.timestamp}>{formatUtcTimestamp(evt.timestamp)}</time>
                </td>
                <td className="py-2.5 px-3">
                  {evt.severity === 'error' ? (
                    <span className="inline-flex items-center gap-1 text-red-700 dark:text-red-400 font-medium text-[12px]">
                      <XCircle className="w-3.5 h-3.5" aria-hidden="true" />
                      Errore
                    </span>
                  ) : evt.severity === 'warning' ? (
                    <span className="inline-flex items-center gap-1 text-amber-700 dark:text-amber-400 font-medium text-[12px]">
                      <AlertTriangle className="w-3.5 h-3.5" aria-hidden="true" />
                      Avviso
                    </span>
                  ) : (
                    <span className="inline-flex items-center gap-1 text-slate-600 dark:text-slate-400 text-[12px]">
                      <Info className="w-3.5 h-3.5" aria-hidden="true" />
                      Info
                    </span>
                  )}
                </td>
                <td className="py-2.5 px-3 text-slate-600 dark:text-slate-400">{evt.category}</td>
                <td className="py-2.5 px-3 font-mono text-[12px] text-slate-800 dark:text-slate-200">
                  {evt.source}
                </td>
                <td className="py-2.5 px-4 text-slate-700 dark:text-slate-300">{evt.message}</td>
              </tr>
            ))}
          </tbody>
        </table>
        {filtered.length === 0 && (
          <div className="p-10 text-center text-[13px] text-slate-500 dark:text-slate-400">
            Nessun evento nel registro per i filtri selezionati.
          </div>
        )}
      </div>
    </div>
  );
}
