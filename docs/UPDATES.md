# In-App Updates (Update Button)

The web console header displays the **Update** button, which compares the installed version against the latest GitHub Release of this repository (`thcuba/Ride-dante`) and, if a newer version exists, downloads and installs the package matching the current platform.

## Platforms

- **Linux:** installs the release archive (`dante-control-linux-<v>-linux-x64.tar.gz`) over the installation directory (which must be writable by the user running the service). Under systemd the process exits with code `1` so the service restarts (`Restart=on-failure`); in manual/portable runs the new process is launched and the old one exits with code `0`.
- **Windows:** runs the Inno Setup installer (`DanteControlLinux-Setup-<v>-x64.exe`) silently (`/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS`), requesting administrator privileges via UAC, then restarts the app through the installed silent launcher (`start-dante-control.vbs`).

## Details

- The package records the release version in `version.json` (written by the Linux/Windows packaging steps); `GET /api/health` returns it as `version`. Resolution order: `DANTE_APP_VERSION` environment variable, `version.json`, bundled `package.json`.
- Downloads are restricted to official URLs `https://github.com/thcuba/Ride-dante/releases/download/<tag>/<asset>` and must match the SHA-256 digest in the release metadata and `.sha256` sidecar. Archives are rejected if they contain absolute paths, `..`, links, or unsafe entries.
- `POST /api/update/install` accepts only loopback requests (`127.0.0.1` / `::1`).
- Development builds (`0.0.0-dev`, e.g. `npm run dev` without `version.json`) can check for updates but cannot self-update. Docker containers (`DANTE_NO_SELF_UPDATE=1`), non-x64 hosts, and non-writable installations report manual update.
- Activity is logged to `<DATA_DIR>/update.log` (`%LOCALAPPDATA%\DanteControlLinux\update.log` on Windows).
- Installations packaged before `version.json` was added report the version from the bundled `package.json` (e.g. `1.0.0`) and may require a manual update to the first release that includes the button.

The standalone **AES67 Virtual Soundcard** provides the same button and endpoints independently (see [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md)).
