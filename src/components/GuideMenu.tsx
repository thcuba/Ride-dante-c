import { useEffect, useRef, useState } from 'react';
import { BookOpen, ChevronDown, X } from 'lucide-react';

export type GuideSectionId =
  | 'quickstart'
  | 'routing'
  | 'clock'
  | 'network'
  | 'vsoundcard'
  | 'diagnostics';

interface GuideSectionMeta {
  id: GuideSectionId;
  title: string;
  shortTitle: string;
  summary: string;
}

const GUIDE_SECTIONS: GuideSectionMeta[] = [
  {
    id: 'quickstart',
    title: 'Avvio rapido',
    shortTitle: 'Avvio rapido',
    summary: 'Scoperta nodi, primo patch e salvataggio preset.',
  },
  {
    id: 'routing',
    title: 'Routing & Multicast',
    shortTitle: 'Routing',
    summary: 'Matrice Tx/Rx, patch diagonale, stati e flussi multicast.',
  },
  {
    id: 'clock',
    title: 'Clock PTPv2 & Latenza',
    shortTitle: 'Clock PTPv2',
    summary: 'Elezione BMCA, domini separati, jitter e margini di latenza.',
  },
  {
    id: 'network',
    title: 'Rete, Porte & Firewall',
    shortTitle: 'Rete e porte',
    summary: 'Porte UDP richieste, indirizzi consentiti e requisiti switch.',
  },
  {
    id: 'vsoundcard',
    title: 'Virtual Soundcard AES67',
    shortTitle: 'Virtual Soundcard',
    summary: 'Collegamento via UDP, limiti MTU e formati supportati.',
  },
  {
    id: 'diagnostics',
    title: 'Diagnostica & Aggiornamenti',
    shortTitle: 'Diagnostica',
    summary: 'Discovery, Packet Inspector, eventi, preset e update.',
  },
];

const NETWORK_PORTS: Array<{
  port: string;
  proto: string;
  service: string;
  note: string;
}> = [
  { port: '5353', proto: 'UDP', service: 'mDNS / Bonjour', note: 'Scoperta automatica nodi Dante (_netaudio-*)' },
  { port: '4440', proto: 'UDP', service: 'Dante ARC', note: 'Controllo routing, nomi canali e configurazione' },
  { port: '4455', proto: 'UDP', service: 'Dante Control', note: 'Segnalazione e stato di controllo dispositivi' },
  { port: '8700–8800', proto: 'UDP', service: 'Dante ConMon', note: 'Telemetria, temperatura, errori link e meter dBFS' },
  { port: '319–320', proto: 'UDP', service: 'PTPv2 (IEEE 1588)', note: 'Sincronizzazione clock tra nodi audio' },
  { port: '4321', proto: 'UDP', service: 'Dante Audio', note: 'Trasporto audio multicast Dante standard' },
  { port: '5004–5020', proto: 'UDP', service: 'AES67 RTP', note: 'Flussi audio RTP L24/L16 della Virtual Soundcard' },
  { port: '9875', proto: 'UDP', service: 'AES67 SAP/SDP', note: 'Annunci automatici flussi su 239.255.255.255' },
  { port: '3000, 3001', proto: 'TCP', service: 'Interfacce Web', note: 'Controller (3000) e Virtual Soundcard (3001)' },
];

export function GuideMenu() {
  const [menuOpen, setMenuOpen] = useState(false);
  const [activeSection, setActiveSection] = useState<GuideSectionId | null>(null);
  const menuRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!menuOpen) return;
    const onPointerDown = (e: MouseEvent) => {
      if (menuRef.current && !menuRef.current.contains(e.target as Node)) {
        setMenuOpen(false);
      }
    };
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === 'Escape') setMenuOpen(false);
    };
    document.addEventListener('mousedown', onPointerDown);
    document.addEventListener('keydown', onKeyDown);
    return () => {
      document.removeEventListener('mousedown', onPointerDown);
      document.removeEventListener('keydown', onKeyDown);
    };
  }, [menuOpen]);

  useEffect(() => {
    if (!activeSection) return;
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === 'Escape') setActiveSection(null);
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [activeSection]);

  const openSection = (id: GuideSectionId) => {
    setMenuOpen(false);
    setActiveSection(id);
  };

  const currentMeta = GUIDE_SECTIONS.find((s) => s.id === activeSection) ?? GUIDE_SECTIONS[0];

  return (
    <>
      <div ref={menuRef} className="relative">
        <button
          type="button"
          onClick={() => setMenuOpen((prev) => !prev)}
          aria-haspopup="menu"
          aria-expanded={menuOpen}
          className="inline-flex items-center gap-1 px-2.5 py-1 text-[12px] font-medium text-slate-700 dark:text-slate-300 hover:bg-slate-200/70 dark:hover:bg-[#1C222B] rounded-md whitespace-nowrap transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
        >
          <BookOpen className="w-3.5 h-3.5" aria-hidden="true" />
          Guida
          <ChevronDown className={`w-3.5 h-3.5 transition-transform duration-150 ${menuOpen ? 'rotate-180' : ''}`} aria-hidden="true" />
        </button>

        {menuOpen && (
          <>
            <div
              aria-hidden="true"
              className="fixed inset-0 z-30 bg-slate-950/40 sm:hidden"
              onClick={() => setMenuOpen(false)}
            />
            <div
              role="menu"
              aria-label="Indice guida"
              className="fixed inset-x-3 bottom-3 max-h-[75vh] overflow-y-auto sm:overflow-visible sm:max-h-none sm:bottom-auto sm:inset-x-auto sm:absolute sm:right-0 sm:mt-1.5 sm:w-72 z-40 bg-white dark:bg-[#161B22] border border-slate-200 dark:border-[#2B3340] rounded-xl sm:rounded-lg shadow-xl sm:shadow-lg py-1.5"
            >
              <div className="px-3 py-1.5 text-[11px] font-medium text-slate-500 dark:text-slate-400 border-b border-slate-100 dark:border-[#212834] flex items-center justify-between">
                <span>Manuale operativo</span>
                <button
                  type="button"
                  onClick={() => setMenuOpen(false)}
                  aria-label="Chiudi menu guida"
                  className="sm:hidden p-1 -mr-1 rounded text-slate-500 hover:text-slate-900 dark:hover:text-slate-100 cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
                >
                  <X className="w-3.5 h-3.5" />
                </button>
              </div>
              {GUIDE_SECTIONS.map((section) => (
                <button
                  key={section.id}
                  role="menuitem"
                  type="button"
                  onClick={() => openSection(section.id)}
                  className="w-full text-left px-3 py-2 hover:bg-slate-50 dark:hover:bg-[#1C222B] transition-colors flex flex-col gap-0.5 cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 focus-visible:bg-slate-100 dark:focus-visible:bg-[#1C222B]"
                >
                  <span className="text-[12.5px] font-semibold text-slate-900 dark:text-slate-100">
                    {section.title}
                  </span>
                  <span className="text-[11.5px] text-slate-500 dark:text-slate-400 leading-snug">
                    {section.summary}
                  </span>
                </button>
              ))}
            </div>
          </>
        )}
      </div>

      {activeSection && (
        <div
          role="dialog"
          aria-modal="true"
          aria-label={`Guida: ${currentMeta.title}`}
          className="fixed inset-0 z-50 bg-slate-950/55 flex items-center justify-center p-4 overscroll-contain"
          onClick={(e) => {
            if (e.target === e.currentTarget) setActiveSection(null);
          }}
        >
          <div className="w-full max-w-4xl max-h-[85vh] bg-white dark:bg-[#161B22] border border-slate-200 dark:border-[#2B3340] rounded-xl shadow-xl flex flex-col overflow-hidden">
            {/* Header */}
            <div className="px-5 py-4 border-b border-slate-200 dark:border-[#2B3340] flex items-center justify-between gap-3 shrink-0">
              <div>
                <h2 className="text-[16px] font-semibold text-slate-900 dark:text-slate-100">
                  Guida Dante Control Linux
                </h2>
                <p className="text-[12px] text-slate-500 dark:text-slate-400 mt-0.5">
                  Riferimento completo per routing, clock, rete e diagnostica
                </p>
              </div>
              <button
                type="button"
                onClick={() => setActiveSection(null)}
                aria-label="Chiudi guida"
                className="p-1.5 text-slate-500 hover:text-slate-900 dark:hover:text-slate-100 hover:bg-slate-100 dark:hover:bg-[#1C222B] rounded-md transition-colors cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60"
              >
                <X className="w-4 h-4" />
              </button>
            </div>

            {/* Body: left section menu + readable content */}
            <div className="flex-1 min-h-0 flex flex-col md:flex-row overflow-hidden">
              <nav
                aria-label="Argomenti guida"
                className="md:w-56 shrink-0 border-b md:border-b-0 md:border-r border-slate-200 dark:border-[#2B3340] bg-slate-50/70 dark:bg-[#12161D] p-2.5 flex md:flex-col gap-1 overflow-x-auto md:overflow-y-auto"
              >
                {GUIDE_SECTIONS.map((section) => {
                  const active = activeSection === section.id;
                  return (
                    <button
                      key={section.id}
                      type="button"
                      onClick={() => setActiveSection(section.id)}
                      aria-current={active ? 'page' : undefined}
                      className={`shrink-0 text-left px-3 py-2 rounded-md text-[12.5px] font-medium whitespace-nowrap md:whitespace-normal transition-colors cursor-pointer focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-700/60 dark:focus-visible:ring-cyan-400/60 ${
                        active
                          ? 'bg-white dark:bg-[#1C222B] text-cyan-800 dark:text-cyan-300 border border-slate-200 dark:border-[#2B3340]'
                          : 'text-slate-600 dark:text-slate-400 border border-transparent hover:text-slate-900 dark:hover:text-slate-100 hover:bg-white/60 dark:hover:bg-[#161B22]'
                      }`}
                    >
                      {section.title}
                    </button>
                  );
                })}
              </nav>

              <div className="flex-1 overflow-y-auto p-5 sm:p-6 text-[13px] leading-relaxed text-slate-700 dark:text-slate-300 space-y-5">
                {activeSection === 'quickstart' && <QuickStartContent />}
                {activeSection === 'routing' && <RoutingContent />}
                {activeSection === 'clock' && <ClockContent />}
                {activeSection === 'network' && <NetworkContent />}
                {activeSection === 'vsoundcard' && <VirtualSoundcardContent />}
                {activeSection === 'diagnostics' && <DiagnosticsContent />}
              </div>
            </div>
          </div>
        </div>
      )}
    </>
  );
}

function SectionHeading({ title, lead }: { title: string; lead: string }) {
  return (
    <div className="space-y-1">
      <h3 className="text-[17px] font-semibold text-slate-900 dark:text-slate-100">{title}</h3>
      <p className="text-[13px] text-slate-500 dark:text-slate-400">{lead}</p>
    </div>
  );
}

function GuideBlock({ title, children }: { title: string; children: React.ReactNode }) {
  return (
    <div className="space-y-2 pt-3 border-t border-slate-100 dark:border-[#212834]">
      <h4 className="text-[13.5px] font-semibold text-slate-900 dark:text-slate-100">{title}</h4>
      {children}
    </div>
  );
}

function QuickStartContent() {
  return (
    <>
      <SectionHeading
        title="Avvio rapido"
        lead="L’applicazione non usa dati fittizi: opera solo su nodi reali sulla LAN, su preset XML importati o su dispositivi aggiunti manualmente."
      />
      <GuideBlock title="1. Collegare e scoprire i dispositivi">
        <p>
          Collega il computer alla stessa rete LAN dei dispositivi Dante o della Virtual Soundcard. Apri
          <strong> Discovery</strong> per avviare una scansione automatica mDNS / sottorete, oppure premi
          <strong> Nuovo Nodo</strong> in alto per inserire manualmente un dispositivo conoscendone l’indirizzo IP.
        </p>
      </GuideBlock>
      <GuideBlock title="2. Verificare clock e frequenza di campionamento">
        <p>
          Controlla in <strong>Clock Status</strong> che sia presente un unico Leader per dominio PTPv2 e che tutti i nodi
          da collegare lavorino allo stesso sample rate (es. 48 kHz o 96 kHz).
        </p>
      </GuideBlock>
      <GuideBlock title="3. Creare il routing audio">
        <p>
          Apri <strong>Routing</strong>, espandi i dispositivi Tx (colonne) e Rx (righe) e clicca gli incroci desiderati.
          Con <strong>UDP Live: ON</strong> ogni clic invia pacchetti reali Dante ARC sulla porta UDP 4440 e attende la
          conferma (ACK) del dispositivo.
        </p>
      </GuideBlock>
      <GuideBlock title="4. Salvare la configurazione">
        <p>
          Usa <strong>Salva Preset</strong> nella barra superiore per salvare uno snapshot XML su disco locale, oppure
          esporta e importa i file <span className="font-mono">.xml</span> dalla sezione <strong>Preset XML</strong> di
          <strong> Linux Host</strong>.
        </p>
      </GuideBlock>
    </>
  );
}

function RoutingContent() {
  return (
    <>
      <SectionHeading
        title="Routing & Multicast"
        lead="La matrice mostra tutte le sottoscrizioni Tx → Rx e segnala in tempo reale eventuali conflitti o limiti di flusso."
      />
      <GuideBlock title="Patch singolo e diagonale">
        <p>
          Un clic su una cella crea o rimuove la singola connessione Tx → Rx. Attivando la modalità diagonale è possibile
          collegare blocchi consecutivi di canali in un solo clic (fermandosi automaticamente al termine dei canali disponibili).
          Il loopback verso lo stesso dispositivo è protetto.
        </p>
      </GuideBlock>
      <GuideBlock title="Stati degli incroci">
        <ul className="space-y-1.5 list-disc pl-5">
          <li><strong>Connesso:</strong> instradamento unicast attivo e risolto.</li>
          <li><strong>Multicast:</strong> canale trasmesso dentro un flusso multicast (più ricevitori possono iscriversi senza consumare flussi Tx extra).</li>
          <li><strong>Sample rate mismatch:</strong> trasmettitore e ricevitore operano a frequenze diverse; allinea la frequenza in Device View.</li>
          <li><strong>Flow limit:</strong> superato il numero massimo di flussi Tx o Rx supportati dal dispositivo; converti i canali comuni in multicast.</li>
          <li><strong>Device Lock:</strong> dispositivo protetto da PIN a 4 cifre; sbloccalo in Device View prima di modificare il routing.</li>
        </ul>
      </GuideBlock>
      <GuideBlock title="Indicatori livello segnale">
        <p>
          Quando la telemetria ConMon (UDP 8700) restituisce i meter dBFS reali, ogni incrocio mostra l’attività del canale:
          silenzio, segnale nominale, livello caldo o clip (vicino a 0 dBFS).
        </p>
      </GuideBlock>
    </>
  );
}

function ClockContent() {
  return (
    <>
      <SectionHeading
        title="Clock PTPv2 & Latenza"
        lead="La sincronizzazione IEEE 1588 mantiene allineato il campionamento di tutti i dispositivi sulla rete audio."
      />
      <GuideBlock title="Elezione del Leader (BMCA)">
        <p>
          Ogni dominio PTPv2 elegge il proprio Leader in modo indipendente. Ha priorità il nodo con
          <strong> Sync to External</strong> attivo (se presente), poi <strong>Preferred Leader</strong>, quindi il valore
          Priority1 più basso e infine l’indirizzo MAC più basso in formato esadecimale canonico.
        </p>
      </GuideBlock>
      <GuideBlock title="Metriche di stabilità">
        <ul className="space-y-1.5 list-disc pl-5">
          <li><strong>Offset (µs):</strong> scostamento istantaneo rispetto al clock Leader.</li>
          <li><strong>Jitter (µs):</strong> variazione temporale tra i pacchetti ricevuti; valori bassi e stabili indicano una rete sana.</li>
          <li><strong>Freq (ppm):</strong> deriva di frequenza dell’oscillatore locale.</li>
          <li><strong>GM Changes:</strong> numero di cambi di Grandmaster; se cresce frequentemente verifica cavi, switch o priorità.</li>
        </ul>
      </GuideBlock>
      <GuideBlock title="Scelta della latenza">
        <p>
          Scegli la latenza in Device View in base alla complessità della rete: <strong>0,25–0,5 ms</strong> per collegamenti
          diretti o singoli switch Gigabit dedicati; <strong>1,0 ms</strong> come valore equilibrato per impianti standard;
          <strong> 2,0–5,0 ms</strong> per topologie estese o reti con più hop.
        </p>
      </GuideBlock>
    </>
  );
}

function NetworkContent() {
  return (
    <>
      <SectionHeading
        title="Rete, Porte & Firewall"
        lead="Elenco delle porte UDP/TCP usate dal controller e dalla Virtual Soundcard e raccomandazioni per switch e interfacce."
      />
      <div className="border border-slate-200 dark:border-[#2B3340] rounded-lg overflow-x-auto">
        <table className="w-full border-collapse text-[12px]">
          <thead className="bg-slate-50 dark:bg-[#12161D] border-b border-slate-200 dark:border-[#2B3340] text-left text-slate-600 dark:text-slate-400">
            <tr>
              <th className="py-2 px-3 font-semibold whitespace-nowrap">Porta</th>
              <th className="py-2 px-3 font-semibold whitespace-nowrap">Proto</th>
              <th className="py-2 px-3 font-semibold whitespace-nowrap">Servizio</th>
              <th className="py-2 px-3 font-semibold">Funzione</th>
            </tr>
          </thead>
          <tbody className="divide-y divide-slate-100 dark:divide-[#212834]">
            {NETWORK_PORTS.map((row) => (
              <tr key={`${row.port}-${row.service}`}>
                <td className="py-2 px-3 font-mono tabular-nums font-medium text-slate-900 dark:text-slate-100 whitespace-nowrap">
                  {row.port}
                </td>
                <td className="py-2 px-3 font-mono text-slate-600 dark:text-slate-400 whitespace-nowrap">
                  {row.proto}
                </td>
                <td className="py-2 px-3 font-medium text-slate-800 dark:text-slate-200 whitespace-nowrap">
                  {row.service}
                </td>
                <td className="py-2 px-3 text-slate-600 dark:text-slate-400">{row.note}</td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>
      <GuideBlock title="Indirizzi consentiti">
        <p>
          Per sicurezza il controller comunica solo con reti private locali (<span className="font-mono">10.x</span>,{' '}
          <span className="font-mono">172.16–31.x</span>, <span className="font-mono">192.168.x</span>), link-local
          Dante (<span className="font-mono">169.254.x.x</span>), loopback (<span className="font-mono">127.0.0.1</span>)
          e multicast audio (<span className="font-mono">239.x.x.x</span>).
        </p>
      </GuideBlock>
      <GuideBlock title="Requisiti rete audio consigliati">
        <ul className="space-y-1.5 list-disc pl-5">
          <li>Collegamento Gigabit (1000 Mbps Full Duplex) su switch gestiti senza risparmio energetico EEE.</li>
          <li>Rete Primary e Secondary su subnet separate quando usi la modalità <strong>Redundant</strong>.</li>
          <li>Con flussi multicast attivi, verifica che IGMP Snooping e Querier siano configurati correttamente sullo switch.</li>
        </ul>
      </GuideBlock>
    </>
  );
}

function VirtualSoundcardContent() {
  return (
    <>
      <SectionHeading
        title="Virtual Soundcard AES67"
        lead="Il modulo standalone AES67 Virtual Soundcard gira sulla porta 3001 ed è visibile da Dante Control Linux tramite bridge UDP."
      />
      <GuideBlock title="Integrazione con il controller">
        <p>
          Attiva il bridge ARC/ConMon sulla Virtual Soundcard assicurandoti che le due porte siano diverse
          (predefinite: ARC <span className="font-mono">4440</span>, ConMon <span className="font-mono">8700</span>).
          Da questo controller puoi poi rilevarla in <strong>Discovery</strong> o collegarla direttamente tramite IP.
        </p>
      </GuideBlock>
      <GuideBlock title="Limite MTU Ethernet (1500 byte)">
        <p>
          Ogni pacchetto IPv4 AES67 include 40 byte di header (IP + UDP + RTP) più il payload PCM. Configurazioni
          ad alta densità come <strong>96 kHz / 8 ch / 1 ms L24</strong> (2344 byte) o{' '}
          <strong>48 kHz / 16 ch / 1 ms L24</strong> superano la MTU standard di 1500 byte causando frammentazione e
          dropout: riduci il packet time a <strong>0,25 ms</strong> oppure il numero di canali per flusso.
        </p>
      </GuideBlock>
      <GuideBlock title="Interfaccia di rete e flussi">
        <p>
          Su workstation con più schede di rete, seleziona esplicitamente l’interfaccia audio dedicata in{' '}
          <strong>Impostazioni</strong> prima di premere <strong>Avvia</strong>. Mentre la scheda è in esecuzione i
          parametri di base sono bloccati per proteggere la stabilità dei flussi attivi.
        </p>
      </GuideBlock>
    </>
  );
}

function DiagnosticsContent() {
  return (
    <>
      <SectionHeading
        title="Diagnostica & Aggiornamenti"
        lead="Strumenti integrati per isolare problemi di comunicazione, ispezionare pacchetti e mantenere aggiornata l’applicazione."
      />
      <GuideBlock title="Discovery e Linux Host">
        <p>
          In <strong>Linux Host → Interfacce</strong> puoi controllare le schede IPv4 rilevate sul sistema e avviare una
          scansione mDNS / ARC mirata sull’interfaccia scelta. Se una rete filtra il multicast mDNS, usa la scansione
          diretta di sottorete in <strong>Discovery</strong>.
        </p>
      </GuideBlock>
      <GuideBlock title="Packet Inspector e modalità offline">
        <p>
          In <strong>Linux Host → Packet Inspector</strong> trovi probe ARC diretto (<span className="font-mono">GET_DEVICE_NAME</span>),
          query mDNS raw e l’hex dump di tutti i pacchetti TX/RX. Disattivando <strong>UDP Live</strong> dalla barra
          superiore puoi preparare e testare patch in locale senza inviare traffico sulla rete.
        </p>
      </GuideBlock>
      <GuideBlock title="Registro eventi e aggiornamenti">
        <p>
          La scheda <strong>Events</strong> raccoglie cronologicamente errori ACK/NACK, timeout UDP, cambi clock e
          salvataggi preset. Il pulsante <strong>Aggiorna</strong> verifica la presenza di nuove release ufficiali e,
          quando supportato dall’installazione locale, scarica, verifica SHA-256 e applica l’aggiornamento in autonomia.
        </p>
      </GuideBlock>
    </>
  );
}
