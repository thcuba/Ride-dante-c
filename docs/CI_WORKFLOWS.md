# Workflow di CI, build e release

Tutti i workflow vivono in `.github/workflows/`; gli aggiornamenti automatici delle dipendenze sono in `.github/dependabot.yml`.

| Workflow | Trigger | Output |
| --- | --- | --- |
| `.github/workflows/ci.yml` | Push su `main`/`master` e PR | Lint TypeScript (`tsc --noEmit`), test unitari (`tsx --test` di `danteEngine`, `danteProtocol`, `netaudioProtocol`, `liveWsFeed`, `deviceRequestQueue`, `platform`, `update`, `subnetScanner`), build di produzione e validazione script su Linux e Windows, piu build/test C++20 dei 10 moduli pinned CLI Dante Activator su Linux x86_64 |
| `.github/workflows/vsoundcard-ci.yml` | Modifiche a `packages/virtual-soundcard/**`, manuale o `workflow_call` | Build indipendente della Virtual Soundcard, verifica di isolamento, `aes67-virtual-soundcard-<v>.tar.gz` + `.sha256` |
| `.github/workflows/e2e-integration.yml` | Push su `main`/`master`, PR o manuale | Verifica E2E HTTP + UDP in loopback tra Dante Control Linux e Virtual Soundcard standalone |
| `.github/workflows/validate-workflows.yml` | Modifiche a `.github/workflows/**`, `.github/dependabot.yml`, PR o manuale | Lint statico dei workflow (`actionlint`) e validazione YAML di Dependabot |
| `.github/workflows/build-linux.yml` | Manuale (`workflow_dispatch`) o `workflow_call` | Archivio `dante-control-linux-<v>-linux-x64.tar.gz` + `.sha256` |
| `.github/workflows/build-windows-installer.yml` | Manuale (`workflow_dispatch`) o `workflow_call` | Installer `DanteControlLinux-Setup-<v>-x64.exe` + `.sha256` |
| `.github/workflows/build-vsoundcard-windows.yml` | Manuale (`workflow_dispatch`) o `workflow_call` | Installer `AES67VirtualSoundcard-Setup-<v>-x64.exe` + `.sha256` |
| `.github/workflows/release.yml` | Pubblicazione di una GitHub Release (qualsiasi tag numerico, es. `1.2`, `v1.2.0`) o dispatch manuale | Esegue build Linux e Windows per Dante Control Linux e Virtual Soundcard standalone e allega artefatti e checksum alla GitHub Release |
| `.github/dependabot.yml` | Settimanale (lunedi) | PR automatiche per GitHub Actions e dipendenze npm in entrambi i moduli |

## Verifiche locali utili

```bash
# Lint (TypeScript check)
npm run lint

# Test unitari del core (stesso elenco eseguito dalla CI)
npm test

# Test end-to-end
npm run test:e2e

# Build produzione
npm run build

# Scheda virtuale: isolamento, build e test
npm run check:vsoundcard
npm run build:vsoundcard
npm --prefix packages/virtual-soundcard test

# Driver ASIO nativo (test su loopback isolato dal bridge della scheda in esecuzione)
powershell -NoProfile -ExecutionPolicy Bypass -File drivers/windows-dante-vsc/scripts/build.ps1 -SkipKernel -RunTests
```

Per i dettagli della build C++20 vedi [CPP_BACKEND.md](CPP_BACKEND.md).
