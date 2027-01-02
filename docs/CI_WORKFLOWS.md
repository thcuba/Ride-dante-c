# CI, Build, and Release Workflows

All workflows live in `.github/workflows/`; automated dependency updates are configured in `.github/dependabot.yml`.

| Workflow | Trigger | Output |
| --- | --- | --- |
| `.github/workflows/ci.yml` | Push to `main`/`master` and PR | TypeScript lint (`tsc --noEmit`), unit tests (`tsx --test` for `danteEngine`, `danteProtocol`, `netaudioProtocol`, `liveWsFeed`, `deviceRequestQueue`, `platform`, `update`, `subnetScanner`), production build and script validation on Linux and Windows, plus C++20 build/test of the 10 pinned CLI Dante Activator modules on Linux x86_64 |
| `.github/workflows/vsoundcard-ci.yml` | Changes under `packages/virtual-soundcard/**`, manual, or `workflow_call` | Independent Virtual Soundcard build, isolation check, `aes67-virtual-soundcard-<v>.tar.gz` + `.sha256` |
| `.github/workflows/e2e-integration.yml` | Push to `main`/`master`, PR, or manual | Loopback HTTP + UDP E2E verification between Dante Control Linux and standalone Virtual Soundcard |
| `.github/workflows/validate-workflows.yml` | Changes to `.github/workflows/**`, `.github/dependabot.yml`, PR, or manual | Static workflow linting (`actionlint`) and Dependabot YAML validation |
| `.github/workflows/build-linux.yml` | Manual (`workflow_dispatch`) or `workflow_call` | Archive `dante-control-linux-<v>-linux-x64.tar.gz` + `.sha256` |
| `.github/workflows/build-windows-installer.yml` | Manual (`workflow_dispatch`) or `workflow_call` | Installer `DanteControlLinux-Setup-<v>-x64.exe` + `.sha256` |
| `.github/workflows/build-vsoundcard-windows.yml` | Manual (`workflow_dispatch`) or `workflow_call` | Installer `AES67VirtualSoundcard-Setup-<v>-x64.exe` + `.sha256` |
| `.github/workflows/release.yml` | Publishing a GitHub Release (any numeric tag, e.g. `1.2`, `v1.2.0`) or manual dispatch | Runs Linux and Windows builds for Dante Control Linux and standalone Virtual Soundcard and attaches artifacts and checksums to the GitHub Release |
| `.github/dependabot.yml` | Weekly (Monday) | Automated PRs for GitHub Actions and npm dependencies in both modules |

## Useful Local Checks

```bash
# Lint (TypeScript check)
npm run lint

# Core unit tests (same list executed by CI)
npm test

# End-to-end test
npm run test:e2e

# Production build
npm run build

# Virtual soundcard: isolation, build, and tests
npm run check:vsoundcard
npm run build:vsoundcard
npm --prefix packages/virtual-soundcard test

# Native ASIO driver (loopback test isolated from the running soundcard bridge)
powershell -NoProfile -ExecutionPolicy Bypass -File drivers/windows-dante-vsc/scripts/build.ps1 -SkipKernel -RunTests
```

For C++20 build details see [CPP_BACKEND.md](CPP_BACKEND.md).
