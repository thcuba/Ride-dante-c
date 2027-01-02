# Project Structure

```text
server.ts                              # Express server, Dante routes, UDP sockets, and Vite middleware
Dockerfile                             # Node 22 image with Linux userspace audio/network tools
docker-compose.yml                     # Quick start with network_mode: host
deploy/                                # systemd, PipeWire AES67, and ptp4l templates
deploy/windows/                        # Inno Setup script (.iss), PowerShell launcher, and silent wrapper
.github/workflows/                     # CI, Linux/Windows builds, and automated releases
scripts/
  install-linux-deps.sh                # Multi-distro Linux dependency installer + build script
  build-windows-installer.ps1          # Windows packaging + Inno Setup compilation
docs/                                  # Extended documentation (index in docs/README.md)
cpp/                                   # C++20 Activator backend (see cpp/README.md)
drivers/
  windows-dante-vsc/                   # Experimental Windows external module: ASIO 2.3 DLL + WDM/PortCls driver
    include/asio_abi.h                 # Clean-room ASIO 2.3 ABI (IASIO, structs, constants)
    src/core/                          # PCM codec, SPSC FloatRing, RTP/AES67 helpers, native Dante codec (media, control, keepalive)
    src/asio/                          # IASIO/IClassFactory, loopback/aes67/dante backends, .def exports
    src/wdm/                           # WDM driver derived from SysVAD (MS-PL): adapter, WaveRT/Topology miniports, dante_transport.* (RTP/WSK), INF, license
    tests/                             # test_core (core) and test_asio_host (simulated ASIO host)
    scripts/                           # build.ps1, install-asio.ps1, install-driver.ps1, uninstall.ps1
    docs/ARCHITETTURA.md               # Technical details verified against the code
packages/
  virtual-soundcard/                   # Standalone AES67 Virtual Soundcard package (zero external imports)
    package.json                       # Standalone manifest and scripts (build, start, pack:archive)
    vite.config.ts                     # Vite config for the standalone web console
    scripts/
      check-isolation.mjs              # Verifies that no import escapes the package
      package-archive.sh               # Produces standalone .tar.gz + .sha256 archive
    src/
      index.ts                         # Public backend/engine barrel export
      routes.ts                        # Reusable Express router (/api/vsoundcard)
      service.ts                       # Node.js AES67 RTP/SAP engine and ARC/ConMon bridge
      standaloneServer.ts              # Standalone server serving API and built UI (port 3001)
      StandaloneApp.tsx                # Independent 3-zone studio shell with dual theme
      update.ts                        # Standalone in-app update service for the soundcard
      UpdateButton.tsx                 # Update button calling /api/update/*
      update.test.ts                   # Unit tests for the update service and helpers
      aes67Engine.ts                   # RTP/SAP/SDP codec, PCM metering, jitter, ASIO and config generators
      VirtualSoundcardView.tsx         # Exportable UI view (supports optional apiBaseUrl)
      types.ts                         # Internal HostNetworkInterface definition
      internal/                        # Minimal duplicated wire and platform helpers
src/
  App.tsx                              # Network state, ConMon polling, ARC dispatch, toasts, and navigation
  types/dante.ts                       # Shared types
  server/
    platform.ts                        # Host platform helpers
    update.ts                          # In-app update service (GitHub Releases, SHA-256, install/restart)
    deviceRequestQueue.ts              # Per-device scheduler (4 in-flight / 64 pending, priority)
    systemRoutes.ts                    # Status routes and /ws/live WebSocket feed
  components/
    TopBar.tsx                         # Main navigation bar
    UpdateButton.tsx                   # Update button calling /api/update/*
    RoutingMatrix.tsx                  # Tx/Rx crosspoint matrix
    ClockStatusView.tsx                # PTPv2 / BMCA status view
    DeviceInfoView.tsx                 # Device table and quick actions
    DeviceViewModal.tsx                # Detailed per-device configuration
    NetworkStatusView.tsx              # Network diagnostics, link state, and errors
    EventsView.tsx                     # Event log
    LinuxHostView.tsx                  # Interfaces, Packet Inspector, and XML presets
    AddDeviceModal.tsx                 # Manual device addition modal
    SystemHubView.tsx                  # Status hub with telemetry summary and event log
  utils/
    danteWire.ts                       # Shared binary codecs and validators for ARC/ConMon/mDNS
    danteProtocol.ts                   # Packet Inspector wrapper and logging
    danteEngine.ts                     # Routing resolution, BMCA, bandwidth, XML, and Linux commands
    netaudioProtocol.ts                # Pure library: profiles, capabilities, flow parsers, and FlowInventory
    netaudioProtocol.test.ts           # Unit tests for the netaudioProtocol library
    liveWsFeed.ts                      # Live feed logic (telemetry vs. events)
    subnetScanner.ts                   # Subnet scanning
```

Some files may have been added or renamed since this map was written: the repository itself remains the source of truth.
