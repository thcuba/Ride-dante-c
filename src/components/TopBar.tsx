import {
  Activity,
  AudioLines,
  Clock,
  Cpu,
  Grid3X3,
  Radar,
  Save,
  ScrollText,
  Settings2,
  type LucideIcon,
} from 'lucide-react';
import type { AppTab } from '../types/dante';

interface TopBarProps {
  activeTab: AppTab;
  onSelectTab: (tab: AppTab) => void;
  onSavePreset: () => void;
}

interface NavItemConfig {
  id: AppTab;
  label: string;
  title: string;
  icon: LucideIcon;
}

const NAV_ITEMS: NavItemConfig[] = [
  {
    id: 'routing',
    label: 'Routing',
    title: 'Matrice crosspoint audio TX/RX',
    icon: Grid3X3,
  },
  {
    id: 'clock',
    label: 'Clock Status',
    title: 'Stato sincronizzazione PTPv2 e leader',
    icon: Clock,
  },
  {
    id: 'device_info',
    label: 'Device Info',
    title: 'Elenco dispositivi e configurazione',
    icon: Cpu,
  },
  {
    id: 'network_status',
    label: 'Network Status',
    title: 'Diagnostica link, banda ed errori di rete',
    icon: Activity,
  },
  {
    id: 'discovery',
    label: 'Discovery',
    title: 'Scansione subnet e mDNS / ARC',
    icon: Radar,
  },
  {
    id: 'events',
    label: 'Events',
    title: 'Registro eventi di sistema e rete',
    icon: ScrollText,
  },
  {
    id: 'vsoundcard',
    label: 'Virtual Soundcard',
    title: 'Scheda audio virtuale AES67',
    icon: AudioLines,
  },
  {
    id: 'system',
    label: 'Sistema',
    title: 'Riepilogo, preset e diagnostica di sistema',
    icon: Settings2,
  },
];

export function TopBar({ activeTab, onSelectTab, onSavePreset }: TopBarProps) {
  return (
    <header className="sticky top-0 z-30 flex flex-wrap xl:flex-nowrap items-center justify-between gap-x-3 2xl:gap-x-5 px-3.5 xl:px-4 2xl:px-5 xl:h-[64px] bg-white dark:bg-[#141920] border-b border-slate-200 dark:border-[#262F3B] shadow-[0_1px_3px_rgba(15,23,42,0.04)] dark:shadow-none">
      {/* Zone 1: Brand icon and wordmark */}
      <div className="order-1 h-12 xl:h-auto flex items-center gap-2 shrink-0">
        <img
          src="/app-icon.png"
          alt="Dante Control Linux"
          width={28}
          height={28}
          className="w-7 h-7 rounded-lg object-cover border border-slate-200 dark:border-[#2D3746] shrink-0"
        />
        <h1 className="text-[14px] 2xl:text-[15px] font-bold tracking-tight text-slate-900 dark:text-[#E6EDF3] whitespace-nowrap">
          Dante Control Linux
        </h1>
      </div>

      {/* Zone 2: Distinct tactile navigation buttons with icons */}
      <nav
        aria-label="Navigazione principale"
        className="order-3 xl:order-2 w-full xl:w-auto flex items-center gap-1.5 2xl:gap-2 overflow-x-auto no-scrollbar py-2 xl:py-1 px-0.5 border-t border-slate-100 dark:border-[#202732] xl:border-t-0"
      >
        {NAV_ITEMS.map((item) => {
          const isActive = activeTab === item.id;
          const Icon = item.icon;
          return (
            <button
              key={item.id}
              type="button"
              onClick={() => onSelectTab(item.id)}
              aria-current={isActive ? 'page' : undefined}
              title={item.title}
              className={`group inline-flex items-center justify-center gap-1.5 h-10 xl:h-[36px] 2xl:h-[38px] px-2.5 2xl:px-3.5 text-[12px] 2xl:text-[13px] font-semibold rounded-lg border whitespace-nowrap shrink-0 cursor-pointer transition-[background-color,border-color,color,box-shadow,transform] duration-150 active:scale-[0.98] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-offset-1 focus-visible:ring-cyan-700/70 dark:focus-visible:ring-cyan-400/70 dark:focus-visible:ring-offset-[#141920] ${
                isActive
                  ? 'bg-cyan-800 text-white border-cyan-900 shadow-[inset_0_1px_0_rgba(255,255,255,0.2),0_2px_8px_rgba(21,94,117,0.3)] dark:bg-cyan-500/20 dark:text-cyan-100 dark:border-cyan-400/70 dark:shadow-[inset_0_1px_0_rgba(165,243,252,0.2),0_2px_10px_rgba(6,182,212,0.18)]'
                  : 'bg-slate-50 text-slate-700 border-slate-200 shadow-[0_1px_2px_rgba(15,23,42,0.04)] hover:bg-white hover:text-slate-950 hover:border-slate-300 hover:shadow-[0_2px_6px_rgba(15,23,42,0.08)] dark:bg-[#1B222C] dark:text-slate-200 dark:border-[#2E3847] dark:shadow-[0_1px_2px_rgba(0,0,0,0.28)] dark:hover:bg-[#242D3A] dark:hover:text-white dark:hover:border-slate-500/80'
              }`}
            >
              <Icon
                aria-hidden="true"
                strokeWidth={isActive ? 2.1 : 1.85}
                className={`w-[14px] h-[14px] 2xl:w-[15px] 2xl:h-[15px] shrink-0 transition-colors duration-150 ${
                  isActive
                    ? 'text-cyan-200 dark:text-cyan-300'
                    : 'text-cyan-700/85 group-hover:text-cyan-800 dark:text-cyan-400/80 dark:group-hover:text-cyan-300'
                }`}
              />
              <span>{item.label}</span>
            </button>
          );
        })}
      </nav>

      {/* Zone 3: Single primary action */}
      <div className="order-2 xl:order-3 flex items-center shrink-0 h-12 xl:h-auto">
        <button
          type="button"
          onClick={onSavePreset}
          className="inline-flex items-center gap-1.5 h-9 xl:h-[36px] 2xl:h-[38px] px-3 2xl:px-4 text-[12px] 2xl:text-[13px] font-semibold text-white bg-slate-900 hover:bg-slate-800 border border-slate-900 dark:bg-cyan-400 dark:text-slate-950 dark:border-cyan-300 dark:hover:bg-cyan-300 rounded-lg shadow-[0_1px_3px_rgba(15,23,42,0.22)] dark:shadow-[0_2px_10px_rgba(34,211,238,0.22)] transition-[background-color,border-color,color,box-shadow,transform] duration-150 active:scale-[0.98] whitespace-nowrap shrink-0 cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-offset-2 focus-visible:ring-cyan-700 dark:focus-visible:ring-cyan-400 dark:focus-visible:ring-offset-[#141920]"
        >
          <Save className="w-[14px] h-[14px] 2xl:w-[15px] 2xl:h-[15px] shrink-0" aria-hidden="true" strokeWidth={2} />
          <span>Salva Preset</span>
        </button>
      </div>
    </header>
  );
}
