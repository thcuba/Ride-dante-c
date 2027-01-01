# Struttura del progetto

```text
server.ts                              # Server Express, route Dante, socket UDP e middleware Vite
Dockerfile                             # Immagine Node 22 con strumenti audio/rete userspace Linux
docker-compose.yml                     # Avvio rapido con network_mode: host
deploy/                                # Template systemd, PipeWire AES67 e ptp4l
deploy/windows/                        # Script Inno Setup (.iss), launcher PowerShell e wrapper silenzioso
.github/workflows/                     # CI, build Linux/Windows e release automatiche
scripts/
  install-linux-deps.sh                # Installer dipendenze multi-distro Linux + script di build
  build-windows-installer.ps1          # Packaging + compilazione Inno Setup per Windows
docs/                                  # Documentazione estesa (indice in docs/README.md)
cpp/                                   # Backend C++20 Activator (vedi cpp/README.md)
drivers/
  windows-dante-vsc/                   # Modulo esterno Windows sperimentale: DLL ASIO 2.3 + driver WDM/PortCls
    include/asio_abi.h                 # ABI ASIO 2.3 clean-room (IASIO, struct, costanti)
    src/core/                          # Codec PCM, FloatRing SPSC, helper RTP/AES67, codec nativo Dante (media, controllo, keepalive)
    src/asio/                          # IASIO/IClassFactory, backend loopback, aes67 e dante, export .def
    src/wdm/                           # Driver WDM derivato da SysVAD (MS-PL): adattatore, miniport WaveRT/Topologia, dante_transport.* (RTP/WSK), INF, licenza
    tests/                             # test_core (core) e test_asio_host (host ASIO simulato)
    scripts/                           # build.ps1, install-asio.ps1, install-driver.ps1, uninstall.ps1
    docs/ARCHITETTURA.md               # Dettagli tecnici verificati sul codice
packages/
  virtual-soundcard/                   # Pacchetto AES67 Virtual Soundcard autonomo (zero import esterni)
    package.json                       # Manifest standalone e script (build, start, pack:archive)
    vite.config.ts                     # Config Vite della console web standalone
    scripts/
      check-isolation.mjs              # Verifica che nessun import esca dal pacchetto
      package-archive.sh               # Produce archivio standalone .tar.gz + .sha256
    src/
      index.ts                         # Export pubblico del barrel backend/engine
      routes.ts                        # Router Express riusabile (/api/vsoundcard)
      service.ts                       # Engine Node.js AES67 RTP/SAP e bridge ARC/ConMon
      standaloneServer.ts              # Server standalone che serve API e UI buildata (porta 3001)
      StandaloneApp.tsx                # Shell studio indipendente a 3 zone con doppio tema
      update.ts                        # Servizio di aggiornamento in-app autonomo per la scheda
      UpdateButton.tsx                 # Pulsante Aggiorna che chiama /api/update/*
      update.test.ts                   # Test unitari del servizio di update e helper
      aes67Engine.ts                   # Codec RTP/SAP/SDP, metering PCM, jitter, generatori ASIO e config
      VirtualSoundcardView.tsx         # Vista UI esportabile (supporta apiBaseUrl opzionale)
      types.ts                         # Definizione interna HostNetworkInterface
      internal/                        # Helper minimi duplicati di wire e platform
src/
  App.tsx                              # Stato di rete, polling ConMon, dispatch ARC, toast e navigazione
  types/dante.ts                       # Tipi condivisi
  server/
    platform.ts                        # Helper piattaforma host
    update.ts                          # Servizio aggiornamento in-app (GitHub Releases, SHA-256, install/restart)
    deviceRequestQueue.ts              # Scheduler per dispositivo (4 in volo / 64 pending, priorita)
    systemRoutes.ts                    # Route di stato e feed WebSocket /ws/live
  components/
    TopBar.tsx                         # Barra di navigazione principale
    UpdateButton.tsx                   # Pulsante Aggiorna che chiama /api/update/*
    RoutingMatrix.tsx                  # Matrice crosspoint Tx/Rx
    ClockStatusView.tsx                # Vista stato PTPv2 / BMCA
    DeviceInfoView.tsx                 # Tabella dispositivi e azioni rapide
    DeviceViewModal.tsx                # Configurazione dettagliata per dispositivo
    NetworkStatusView.tsx              # Diagnostica rete, stato link ed errori
    EventsView.tsx                     # Log eventi
    LinuxHostView.tsx                  # Interfacce, Packet Inspector e preset XML
    AddDeviceModal.tsx                 # Modale aggiunta manuale dispositivo
    SystemHubView.tsx                  # Hub di stato con riepilogo telemetria e log eventi
  utils/
    danteWire.ts                       # Codec e validatori binari condivisi ARC/ConMon/mDNS
    danteProtocol.ts                   # Wrapper Packet Inspector e logging
    danteEngine.ts                     # Risoluzione routing, BMCA, banda, XML e comandi Linux
    netaudioProtocol.ts                # Libreria pura: profili, capability, parser flussi e FlowInventory
    netaudioProtocol.test.ts           # Test unitari della libreria netaudioProtocol
    liveWsFeed.ts                      # Logica del feed live (telemetria vs eventi)
    subnetScanner.ts                   # Scansione subnet
```

Alcuni file potrebbero essere stati aggiunti o rinominati dopo la scrittura di questa mappa: la fonte di verita resta il repository.
