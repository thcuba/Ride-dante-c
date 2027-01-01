/**
 * Aggiornamento in-place di AES67 Virtual Soundcard rispetto alla ultima release GitHub.
 *
 * Flusso:
 *  - `GET  /api/update/check`   confronta la versione installata con l'ultima release GitHub;
 *  - `POST /api/update/install` (solo loopback) scarica il pacchetto della piattaforma,
 *    ne verifica lo SHA-256 e lo installa (su Linux sostituendo i file, su Windows
 *    avviando l'installer Inno Setup in modalità silenziosa);
 *  - `GET  /api/update/status`  espone lo stato/progresso dell'operazione in corso.
 *
 * Sicurezza: nessuna shell (`exec`), solo `execFile`/`spawn` con argomenti fissi e
 * sanitizzati; URL di download vincolati al repository GitHub ufficiale; checksum
 * obbligatorio (sidecar `.sha256` e/o `digest` dell'asset).
 */

import { spawn, execFile } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { Readable, Transform } from 'node:stream';
import { pipeline } from 'node:stream/promises';
import { promisify } from 'node:util';
import { Router } from 'express';

const execFileAsync = promisify(execFile);

export const UPDATE_REPO = 'thcuba/Ride-dante-c';
export const UPDATE_REPO_OWNER = 'thcuba';
export const UPDATE_REPO_NAME = 'Ride-dante-c';
export const LATEST_RELEASE_API_URL = `https://api.github.com/repos/${UPDATE_REPO}/releases/latest`;
export const DEV_VERSION = '0.0.0-dev';
export const MAX_UPDATE_DOWNLOAD_BYTES = 200 * 1024 * 1024;
export const MAX_TAR_ENTRIES = 5000;
const RELEASE_CACHE_TTL_MS = 2 * 60 * 1000;
const CHECK_TIMEOUT_MS = 12 * 1000;
const DOWNLOAD_TIMEOUT_MS = 10 * 60 * 1000;

export const SOUNDCARD_ASSET_MATCHERS: UpdateMatchers = {
  linux: /^aes67-virtual-soundcard-(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)\.tar\.gz$/,
  win32: /^AES67VirtualSoundcard-Setup-(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)-x64\.exe$/,
};

export interface UpdateMatchers {
  linux: RegExp;
  win32: RegExp;
}

export interface ParsedVersion {
  major: number;
  minor: number;
  patch: number;
  prerelease: string[];
}

export interface ReleaseAsset {
  name: string;
  size?: number;
  content_type?: string;
  digest?: string | null;
  browser_download_url: string;
}

export interface GitHubRelease {
  tag_name: string;
  name?: string | null;
  html_url?: string;
  published_at?: string | null;
  body?: string | null;
  draft?: boolean;
  prerelease?: boolean;
  assets?: ReleaseAsset[];
}

export interface SelectedReleaseAsset {
  asset: ReleaseAsset;
  name: string;
  version: string | null;
  sidecarName: string;
  expectedSha256: string | null;
}

export interface UpdateCheckResult {
  ok: true;
  currentVersion: string;
  latestVersion: string | null;
  updateAvailable: boolean;
  releaseUrl: string | null;
  releaseName: string | null;
  publishedAt: string | null;
  notes: string | null;
  platform: string;
  arch: string;
  canSelfUpdate: boolean;
  selfUpdateReason: string | null;
  assetName: string | null;
}

export type UpdatePhase =
  | 'idle'
  | 'downloading'
  | 'verifying'
  | 'installing'
  | 'restarting'
  | 'error';

export interface UpdateStatusPayload {
  ok: true;
  phase: UpdatePhase;
  inProgress: boolean;
  progress: number | null;
  downloadedBytes: number;
  totalBytes: number | null;
  targetVersion: string | null;
  currentVersion: string;
  error: string | null;
}

export interface UpdateInstallResult {
  ok: true;
  status: 'restarting';
  version: string;
  previousVersion: string;
  message: string;
}

export class UpdateError extends Error {
  status: number;

  constructor(status: number, message: string) {
    super(message);
    this.name = 'UpdateError';
    this.status = status;
  }
}

export function normalizeVersion(raw: unknown): string | null {
  if (typeof raw !== 'string') return null;
  const trimmed = raw.trim().replace(/^v/i, '');
  const match = /^(\d+)\.(\d+)(?:\.(\d+))?(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$/.exec(trimmed);
  if (!match) return null;
  const major = Number(match[1]);
  const minor = Number(match[2]);
  const patch = Number(match[3] ?? '0');
  if (![major, minor, patch].every((n) => Number.isSafeInteger(n) && n >= 0)) return null;
  const core = `${major}.${minor}.${patch}`;
  return match[4] ? `${core}-${match[4]}` : core;
}

export function parseSemver(version: string): ParsedVersion | null {
  const normalized = normalizeVersion(version);
  if (!normalized) return null;
  const [core, prereleaseRaw] = normalized.split('-', 2);
  const [major, minor, patch] = core.split('.').map(Number);
  return {
    major,
    minor,
    patch,
    prerelease: prereleaseRaw ? prereleaseRaw.split('.') : [],
  };
}

function comparePrereleaseIdentifiers(a: string, b: string): number {
  const aNumeric = /^\d+$/.test(a);
  const bNumeric = /^\d+$/.test(b);
  if (aNumeric && bNumeric) return Math.sign(Number(a) - Number(b));
  if (aNumeric) return -1;
  if (bNumeric) return 1;
  return a === b ? 0 : a < b ? -1 : 1;
}

export function compareSemver(a: string, b: string): number {
  const left = parseSemver(a);
  const right = parseSemver(b);
  if (!left || !right) throw new Error(`Versione non valida: "${a}" / "${b}"`);
  for (const key of ['major', 'minor', 'patch'] as const) {
    if (left[key] !== right[key]) return Math.sign(left[key] - right[key]);
  }
  if (left.prerelease.length === 0 && right.prerelease.length === 0) return 0;
  if (left.prerelease.length === 0) return 1;
  if (right.prerelease.length === 0) return -1;
  const max = Math.max(left.prerelease.length, right.prerelease.length);
  for (let i = 0; i < max; i += 1) {
    const l = left.prerelease[i];
    const r = right.prerelease[i];
    if (l === undefined) return -1;
    if (r === undefined) return 1;
    const cmp = comparePrereleaseIdentifiers(l, r);
    if (cmp !== 0) return cmp;
  }
  return 0;
}

export function isNewerVersion(latest: string, current: string): boolean {
  const l = normalizeVersion(latest);
  const c = normalizeVersion(current);
  if (!l || !c) return false;
  return compareSemver(l, c) > 0;
}

export function isDevVersion(version: string): boolean {
  return /-dev(\.|$)/.test(version.trim());
}

export function readInstalledVersion(
  appDir: string,
  envVar: string,
  env: NodeJS.ProcessEnv = process.env,
  versionFileRelative = 'version.json'
): string {
  const fromEnv = normalizeVersion(env[envVar]?.trim());
  if (fromEnv) return fromEnv;
  try {
    const raw = JSON.parse(fs.readFileSync(path.join(appDir, versionFileRelative), 'utf8'));
    const fromFile = normalizeVersion(String(raw?.version ?? ''));
    if (fromFile) return fromFile;
  } catch {
    // version.json assente (build di sviluppo o release precedenti)
  }
  try {
    const pkg = JSON.parse(fs.readFileSync(path.join(appDir, 'package.json'), 'utf8'));
    const pkgVersion = String(pkg?.version ?? '').trim();
    if (pkgVersion && pkgVersion !== '0.0.0') {
      const fromPackage = normalizeVersion(pkgVersion);
      if (fromPackage) return fromPackage;
    }
  } catch {
    // package.json non leggibile
  }
  return DEV_VERSION;
}

export function parseGitHubDigest(digest: unknown): string | null {
  if (typeof digest !== 'string') return null;
  const match = /^sha256:([0-9a-fA-F]{64})$/.exec(digest.trim());
  return match ? match[1].toLowerCase() : null;
}

export function parseSha256Sidecar(
  text: string,
  expectedFilename?: string
): { sha256: string; filename: string | null } | null {
  const trimmed = String(text ?? '').trim();
  if (!trimmed) return null;
  const match =
    /^([0-9a-fA-F]{64})(?:\s+\*?(\S+))?\s*$/.exec(trimmed.split(/\r?\n/)[0]?.trim() ?? '');
  if (!match) return null;
  const filename = match[2] ?? null;
  if (expectedFilename && filename && filename !== expectedFilename) return null;
  return { sha256: match[1].toLowerCase(), filename };
}

export function releaseVersion(release: Pick<GitHubRelease, 'tag_name' | 'name'>): string | null {
  return normalizeVersion(release.tag_name) ?? normalizeVersion(release.name ?? '');
}

export function selectReleaseAsset(
  release: GitHubRelease,
  platform: NodeJS.Platform | string,
  matchers: UpdateMatchers
): SelectedReleaseAsset | null {
  const matcher = platform === 'win32' ? matchers.win32 : platform === 'linux' ? matchers.linux : null;
  if (!matcher) return null;
  const version = releaseVersion(release);
  const assets = (release.assets ?? []).filter((asset) => matcher.test(asset.name));
  if (assets.length === 0) return null;
  let chosen: ReleaseAsset | null = null;
  for (const asset of assets) {
    const match = matcher.exec(asset.name);
    const assetVersion = match ? normalizeVersion(match[1]) : null;
    if (version && assetVersion === version) {
      chosen = asset;
      break;
    }
  }
  chosen = chosen ?? assets[0];
  const match = matcher.exec(chosen.name);
  return {
    asset: chosen,
    name: chosen.name,
    version: match ? normalizeVersion(match[1]) : version,
    sidecarName: `${chosen.name}.sha256`,
    expectedSha256: parseGitHubDigest(chosen.digest),
  };
}

export function isTrustedDownloadUrl(url: string, tag: string, assetName: string): boolean {
  try {
    const parsed = new URL(url);
    if (parsed.protocol !== 'https:' || parsed.hostname !== 'github.com') return false;
    if (parsed.username || parsed.password || parsed.port) return false;
    const parts = parsed.pathname
      .split('/')
      .filter((segment) => segment.length > 0)
      .map((segment) => {
        try {
          return decodeURIComponent(segment);
        } catch {
          return segment;
        }
      });
    return (
      parts.length === 6 &&
      parts[0] === UPDATE_REPO_OWNER &&
      parts[1] === UPDATE_REPO_NAME &&
      parts[2] === 'releases' &&
      parts[3] === 'download' &&
      parts[4] === tag &&
      parts[5] === assetName
    );
  } catch {
    return false;
  }
}

export function isLoopbackAddress(address: string | undefined | null): boolean {
  if (!address) return false;
  const normalized = address.trim().toLowerCase();
  if (normalized === '::1' || normalized === '0:0:0:0:0:0:0:1') return true;
  if (normalized === '::ffff:7f00:1') return true;
  if (normalized.startsWith('127.')) return true;
  if (normalized.startsWith('::ffff:127.')) return true;
  return false;
}

export function isDockerEnvironment(env: NodeJS.ProcessEnv = process.env): boolean {
  if (env.DANTE_NO_SELF_UPDATE === '1' || env.VSOUNDCARD_NO_SELF_UPDATE === '1') return true;
  try {
    if (fs.existsSync('/.dockerenv') || fs.existsSync('/run/.containerenv')) return true;
  } catch {
    // filesystem non accessibile
  }
  try {
    const cgroup = fs.readFileSync('/proc/1/cgroup', 'utf8').toLowerCase();
    if (cgroup.includes('docker') || cgroup.includes('kubepods') || cgroup.includes('containerd')) {
      return true;
    }
  } catch {
    // /proc non disponibile (es. Windows)
  }
  return false;
}

export function isUnsafeTarEntryName(name: string): boolean {
  const trimmed = name.replace(/\r$/, '');
  if (!trimmed || trimmed.trim() !== trimmed) return true;
  if (trimmed.startsWith('/') || trimmed.startsWith('\\')) return true;
  if (trimmed.includes('\\')) return true;
  if (/^[A-Za-z]:/.test(trimmed)) return true;
  if (/[\u0000-\u001f]/.test(trimmed)) return true;
  return false;
}

export function validateTarEntries(
  listing: string
): { ok: true; topDir: string; entries: string[] } | { ok: false; error: string } {
  const rawEntries = String(listing ?? '')
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line.length > 0);
  if (rawEntries.length === 0) return { ok: false, error: 'Archivio di aggiornamento vuoto.' };
  if (rawEntries.length > MAX_TAR_ENTRIES) {
    return { ok: false, error: 'Archivio di aggiornamento con troppi file.' };
  }
  let topDir: string | null = null;
  const entries: string[] = [];
  for (const raw of rawEntries) {
    if (isUnsafeTarEntryName(raw)) {
      return { ok: false, error: `Archivio di aggiornamento non valido: voce "${raw}" non consentita.` };
    }
    const stripped = raw.replace(/\/+$/, '');
    const segments = stripped.split('/');
    if (segments.some((segment) => segment === '' || segment === '.' || segment === '..')) {
      return { ok: false, error: `Archivio di aggiornamento non valido: percorso "${raw}" non consentito.` };
    }
    if (topDir === null) topDir = segments[0];
    if (segments[0] !== topDir) {
      return { ok: false, error: 'Archivio di aggiornamento non valido: directory radice multipla.' };
    }
    entries.push(stripped);
  }
  if (!topDir) return { ok: false, error: 'Archivio di aggiornamento non valido.' };
  return { ok: true, topDir, entries };
}

export function sha256File(filePath: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const hash = crypto.createHash('sha256');
    const stream = fs.createReadStream(filePath);
    stream.on('error', reject);
    stream.on('data', (chunk) => hash.update(chunk));
    stream.on('end', () => resolve(hash.digest('hex')));
  });
}

const SKIP_UPDATE_ENTRIES = new Set(['node_modules', '.git', '.data', 'runtime']);

function assertNoLinks(root: string): void {
  const stack = [root];
  while (stack.length > 0) {
    const current = stack.pop() as string;
    const stat = fs.lstatSync(current);
    if (stat.isSymbolicLink()) {
      throw new UpdateError(502, 'Archivio di aggiornamento non valido: collegamenti simbolici non consentiti.');
    }
    if (stat.isDirectory()) {
      for (const entry of fs.readdirSync(current)) {
        stack.push(path.join(current, entry));
      }
    } else if (!stat.isFile()) {
      throw new UpdateError(502, 'Archivio di aggiornamento non valido: tipo di file non consentito.');
    }
  }
}

function copyTreeOverwrite(source: string, destination: string, isRoot = true): void {
  for (const entry of fs.readdirSync(source, { withFileTypes: true })) {
    if (isRoot && SKIP_UPDATE_ENTRIES.has(entry.name)) continue;
    const from = path.join(source, entry.name);
    const to = path.join(destination, entry.name);
    if (entry.isDirectory()) {
      fs.mkdirSync(to, { recursive: true });
      copyTreeOverwrite(from, to, false);
    } else if (entry.isFile()) {
      fs.mkdirSync(path.dirname(to), { recursive: true });
      fs.copyFileSync(from, to);
    }
  }
}

export const WINDOWS_UPDATE_HELPER_SCRIPT = `param(
  [Parameter(Mandatory=$true)][int]$ParentPid,
  [Parameter(Mandatory=$true)][string]$InstallerPath,
  [Parameter(Mandatory=$true)][string]$AppDir,
  [Parameter(Mandatory=$true)][string]$VbsName,
  [Parameter(Mandatory=$true)][int]$Port,
  [Parameter(Mandatory=$true)][string]$LogPath
)
$ErrorActionPreference = 'Stop'
function Write-UpdateLog([string]$Message) {
  try {
    $line = "[{0}] {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $Message
    Add-Content -LiteralPath $LogPath -Value $line -Encoding UTF8 -ErrorAction SilentlyContinue
  } catch {}
}
try {
  Write-UpdateLog "Attesa chiusura processo $ParentPid..."
  $deadline = (Get-Date).AddSeconds(30)
  while ((Get-Date) -lt $deadline) {
    if (-not (Get-Process -Id $ParentPid -ErrorAction SilentlyContinue)) { break }
    Start-Sleep -Milliseconds 250
  }
  Write-UpdateLog "Avvio installer: $InstallerPath"
  $installerArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CLOSEAPPLICATIONS', '/SP-')
  $proc = Start-Process -FilePath $InstallerPath -ArgumentList $installerArgs -Verb RunAs -Wait -PassThru
  Write-UpdateLog "Installer terminato con codice $($proc.ExitCode)."
  if ($proc.ExitCode -eq 0 -or $proc.ExitCode -eq 3010) {
    $vbsPath = Join-Path $AppDir $VbsName
    if (Test-Path -LiteralPath $vbsPath) {
      $vbsArgs = @('"' + $vbsPath + '"', '-Port', "$Port")
      Start-Process -FilePath (Join-Path $env:WINDIR 'System32\\wscript.exe') -ArgumentList $vbsArgs | Out-Null
      Write-UpdateLog "Applicazione riavviata: $vbsPath"
    } else {
      Write-UpdateLog "Launcher non trovato: $vbsPath"
    }
  }
} catch {
  Write-UpdateLog "Errore aggiornamento: $($_.Exception.Message)"
} finally {
  try { Remove-Item -LiteralPath $InstallerPath -Force -ErrorAction SilentlyContinue } catch {}
  try { Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue } catch {}
}
`;

export interface UpdateServiceOptions {
  appDir: string;
  entryRelative: string;
  port: number;
  envVarVersion: string;
  matchers: UpdateMatchers;
  windowsVbsName: string;
  logDir: string;
  shutdown: (exitCode: number) => Promise<void> | void;
  fetchFn?: typeof fetch;
  platform?: NodeJS.Platform;
  arch?: string;
  env?: NodeJS.ProcessEnv;
  spawnFn?: typeof spawn;
  isDocker?: () => boolean;
  applyOverride?: (ctx: { tempDir: string; packagePath: string; version: string }) => Promise<void> | void;
}

export class UpdateService {
  readonly appDir: string;
  readonly entryRelative: string;
  readonly port: number;
  readonly envVarVersion: string;
  readonly matchers: UpdateMatchers;
  readonly windowsVbsName: string;
  readonly logDir: string;
  readonly shutdown: (exitCode: number) => Promise<void> | void;
  readonly platform: NodeJS.Platform;
  readonly arch: string;
  readonly fetchFn: typeof fetch;
  readonly env: NodeJS.ProcessEnv;
  readonly spawnFn: typeof spawn;
  readonly isDockerFn: () => boolean;
  readonly applyOverride?: UpdateServiceOptions['applyOverride'];

  currentVersion: string;
  private phase: UpdatePhase = 'idle';
  private inProgress = false;
  private progress: number | null = null;
  private downloadedBytes = 0;
  private totalBytes: number | null = null;
  private targetVersion: string | null = null;
  private lastError: string | null = null;
  private cachedRelease: GitHubRelease | null = null;
  private cachedAt = 0;
  private pendingRestart = false;
  private restartInProgress = false;

  constructor(options: UpdateServiceOptions) {
    this.appDir = options.appDir;
    this.entryRelative = options.entryRelative;
    this.port = options.port;
    this.envVarVersion = options.envVarVersion;
    this.matchers = options.matchers;
    this.windowsVbsName = options.windowsVbsName;
    this.logDir = options.logDir;
    this.shutdown = options.shutdown;
    this.platform = options.platform ?? process.platform;
    this.arch = options.arch ?? process.arch;
    this.fetchFn = options.fetchFn ?? ((input, init) => fetch(input, init));
    this.env = options.env ?? process.env;
    this.spawnFn = options.spawnFn ?? spawn;
    this.isDockerFn = options.isDocker ?? (() => isDockerEnvironment(this.env));
    this.applyOverride = options.applyOverride;
    this.currentVersion = readInstalledVersion(this.appDir, this.envVarVersion, this.env);
  }

  private githubHeaders(): Record<string, string> {
    return {
      Accept: 'application/vnd.github+json',
      'User-Agent': `AES67VirtualSoundcard-Updater/${this.currentVersion}`,
      'X-GitHub-Api-Version': '2022-11-28',
    };
  }

  private async fetchLatestRelease(force: boolean): Promise<GitHubRelease> {
    const now = Date.now();
    if (!force && this.cachedRelease && now - this.cachedAt < RELEASE_CACHE_TTL_MS) {
      return this.cachedRelease;
    }
    let response: Response;
    try {
      response = await this.fetchFn(LATEST_RELEASE_API_URL, {
        headers: this.githubHeaders(),
        signal: AbortSignal.timeout(CHECK_TIMEOUT_MS),
      });
    } catch (err) {
      throw new UpdateError(
        502,
        `Impossibile contattare GitHub per verificare la ultima release: ${errorMessage(err)}`
      );
    }
    if (!response.ok) {
      throw new UpdateError(
        502,
        `Verifica aggiornamenti non riuscita (GitHub ha risposto HTTP ${response.status}).`
      );
    }
    let release: GitHubRelease;
    try {
      release = (await response.json()) as GitHubRelease;
    } catch {
      throw new UpdateError(502, 'Risposta di GitHub non valida durante la verifica aggiornamenti.');
    }
    if (!release || typeof release.tag_name !== 'string') {
      throw new UpdateError(502, 'La release più recente non contiene un tag valido.');
    }
    this.cachedRelease = release;
    this.cachedAt = now;
    return release;
  }

  private selfUpdateCapability(
    platform: NodeJS.Platform | string,
    arch: string,
    hasAsset: boolean,
    latestVersion: string | null
  ): { canSelfUpdate: boolean; reason: string | null } {
    if (isDevVersion(this.currentVersion)) {
      return {
        canSelfUpdate: false,
        reason:
          'Ambiente di sviluppo: l\'aggiornamento automatico è disponibile solo nelle installazioni da release.',
      };
    }
    if (platform !== 'linux' && platform !== 'win32') {
      return {
        canSelfUpdate: false,
        reason: 'Sistema operativo non supportato per l\'aggiornamento automatico (solo Linux e Windows x64).',
      };
    }
    if (arch !== 'x64') {
      return {
        canSelfUpdate: false,
        reason: `Architettura ${arch} non supportata per l'aggiornamento automatico (solo x64).`,
      };
    }
    if (this.isDockerFn()) {
      return {
        canSelfUpdate: false,
        reason:
          'Installazione Docker rilevata: aggiorna l\'immagine/container con la nuova versione della release.',
      };
    }
    if (!hasAsset) {
      return {
        canSelfUpdate: false,
        reason: `Nessun pacchetto di aggiornamento trovato nella release ${latestVersion ?? ''} per ${platform}.`.trim(),
      };
    }
    if (platform === 'linux') {
      try {
        fs.accessSync(this.appDir, fs.constants.W_OK);
      } catch {
        return {
          canSelfUpdate: false,
          reason: `La directory dell'applicazione (${this.appDir}) non è scrivibile dall'utente corrente: aggiorna manualmente con i permessi adeguati.`,
        };
      }
    }
    return { canSelfUpdate: true, reason: null };
  }

  async check(force = false): Promise<UpdateCheckResult> {
    const currentVersion = readInstalledVersion(this.appDir, this.envVarVersion, this.env);
    this.currentVersion = currentVersion;
    const release = await this.fetchLatestRelease(force);
    const latestVersion = releaseVersion(release);
    if (!latestVersion) {
      throw new UpdateError(502, `La release GitHub "${release.tag_name}" non ha una versione valida.`);
    }
    const selected = selectReleaseAsset(release, this.platform, this.matchers);
    const updateAvailable = isNewerVersion(latestVersion, currentVersion);
    const capability = this.selfUpdateCapability(
      this.platform,
      this.arch,
      selected !== null,
      latestVersion
    );
    const notesRaw = typeof release.body === 'string' ? release.body.trim() : '';
    return {
      ok: true,
      currentVersion,
      latestVersion,
      updateAvailable,
      releaseUrl:
        release.html_url ?? `https://github.com/${UPDATE_REPO}/releases/tag/${encodeURIComponent(release.tag_name)}`,
      releaseName: typeof release.name === 'string' && release.name.trim() ? release.name.trim() : null,
      publishedAt: release.published_at ?? null,
      notes: notesRaw ? notesRaw.slice(0, 4000) : null,
      platform: this.platform,
      arch: this.arch,
      canSelfUpdate: capability.canSelfUpdate,
      selfUpdateReason: capability.reason,
      assetName: selected?.name ?? null,
    };
  }

  getStatus(): UpdateStatusPayload {
    return {
      ok: true,
      phase: this.phase,
      inProgress: this.inProgress,
      progress: this.progress,
      downloadedBytes: this.downloadedBytes,
      totalBytes: this.totalBytes,
      targetVersion: this.targetVersion,
      currentVersion: this.currentVersion,
      error: this.lastError,
    };
  }

  private async downloadToFile(
    url: string,
    destPath: string,
    declaredSize?: number
  ): Promise<void> {
    let response: Response;
    try {
      response = await this.fetchFn(url, {
        headers: {
          Accept: 'application/octet-stream',
          'User-Agent': `AES67VirtualSoundcard-Updater/${this.currentVersion}`,
        },
        redirect: 'follow',
        signal: AbortSignal.timeout(DOWNLOAD_TIMEOUT_MS),
      });
    } catch (err) {
      throw new UpdateError(502, `Download del pacchetto non riuscito: ${errorMessage(err)}`);
    }
    if (!response.ok || !response.body) {
      throw new UpdateError(
        502,
        `Download del pacchetto non riuscito (GitHub ha risposto HTTP ${response.status}).`
      );
    }
    const headerLength = Number(response.headers?.get?.('content-length') ?? '') || null;
    const total = headerLength ?? declaredSize ?? null;
    if (total !== null && total > MAX_UPDATE_DOWNLOAD_BYTES) {
      throw new UpdateError(502, 'Pacchetto di aggiornamento troppo grande.');
    }
    this.totalBytes = total;
    this.downloadedBytes = 0;
    this.progress = 0;
    let downloaded = 0;
    const counter = new Transform({
      transform: (chunk: Buffer, _encoding, callback) => {
        downloaded += chunk.length;
        if (downloaded > MAX_UPDATE_DOWNLOAD_BYTES) {
          callback(new UpdateError(502, 'Pacchetto di aggiornamento troppo grande.'));
          return;
        }
        this.downloadedBytes = downloaded;
        if (total && total > 0) {
          this.progress = Math.min(99, Math.round((downloaded / total) * 100));
        }
        callback(null, chunk);
      },
    });
    await pipeline(
      Readable.fromWeb(response.body as never),
      counter,
      fs.createWriteStream(destPath)
    );
    if (downloaded <= 0) {
      throw new UpdateError(502, 'Pacchetto di aggiornamento vuoto.');
    }
    this.progress = 100;
  }

  private async fetchSidecarSha256(
    release: GitHubRelease,
    selected: SelectedReleaseAsset,
    tag: string
  ): Promise<string | null> {
    const sidecarAsset = (release.assets ?? []).find((asset) => asset.name === selected.sidecarName);
    const sidecarUrl =
      sidecarAsset?.browser_download_url ?? `${selected.asset.browser_download_url}.sha256`;
    if (!isTrustedDownloadUrl(sidecarUrl, tag, selected.sidecarName)) return null;
    try {
      const response = await this.fetchFn(sidecarUrl, {
        headers: {
          Accept: 'application/octet-stream',
          'User-Agent': `AES67VirtualSoundcard-Updater/${this.currentVersion}`,
        },
        redirect: 'follow',
        signal: AbortSignal.timeout(CHECK_TIMEOUT_MS),
      });
      if (!response.ok) return null;
      const text = (await response.text()).slice(0, 4096);
      const parsed = parseSha256Sidecar(text, selected.name);
      return parsed?.sha256 ?? null;
    } catch {
      return null;
    }
  }

  private async applyLinuxArchive(packagePath: string, tempDir: string): Promise<void> {
    const extractDir = path.join(tempDir, 'extract');
    fs.mkdirSync(extractDir, { recursive: true });
    let listing: string;
    try {
      const result = await execFileAsync('tar', ['-tzf', packagePath], {
        maxBuffer: 8 * 1024 * 1024,
      });
      listing = String(result.stdout ?? '');
    } catch (err) {
      throw new UpdateError(500, `Impossibile leggere l'archivio di aggiornamento: ${errorMessage(err)}`);
    }
    const validation = validateTarEntries(listing);
    if (!validation.ok) throw new UpdateError(502, validation.error);
    try {
      await execFileAsync(
        'tar',
        ['-xzf', packagePath, '-C', extractDir, '--no-same-owner', '--no-same-permissions'],
        { maxBuffer: 8 * 1024 * 1024 }
      );
    } catch (err) {
      throw new UpdateError(500, `Estrazione dell'archivio non riuscita: ${errorMessage(err)}`);
    }
    const sourceRoot = path.join(extractDir, validation.topDir);
    if (!fs.existsSync(sourceRoot) || !fs.statSync(sourceRoot).isDirectory()) {
      throw new UpdateError(502, 'Archivio di aggiornamento non valido: directory radice mancante.');
    }
    assertNoLinks(sourceRoot);
    copyTreeOverwrite(sourceRoot, this.appDir, true);
    fs.rmSync(tempDir, { recursive: true, force: true });
  }

  private applyWindowsInstaller(packagePath: string, tempDir: string): void {
    fs.mkdirSync(this.logDir, { recursive: true });
    const scriptPath = path.join(tempDir, 'apply-update.ps1');
    fs.writeFileSync(scriptPath, WINDOWS_UPDATE_HELPER_SCRIPT, 'utf8');
    const logPath = path.join(this.logDir, 'update.log');
    const systemRoot = this.env.SystemRoot || this.env.WINDIR || 'C:\\Windows';
    const absolutePowerShell = path.join(
      systemRoot,
      'System32',
      'WindowsPowerShell',
      'v1.0',
      'powershell.exe'
    );
    const powerShellExe = fs.existsSync(absolutePowerShell) ? absolutePowerShell : 'powershell.exe';
    const child = this.spawnFn(
      powerShellExe,
      [
        '-NoProfile',
        '-NonInteractive',
        '-ExecutionPolicy',
        'Bypass',
        '-WindowStyle',
        'Hidden',
        '-File',
        scriptPath,
        '-ParentPid',
        String(process.pid),
        '-InstallerPath',
        packagePath,
        '-AppDir',
        this.appDir,
        '-VbsName',
        this.windowsVbsName,
        '-Port',
        String(this.port),
        '-LogPath',
        logPath,
      ],
      { detached: true, stdio: 'ignore', windowsHide: true }
    );
    if (typeof child.on === 'function') {
      child.on('error', (err: Error) => {
        this.appendLog(`Impossibile avviare l'helper di aggiornamento: ${err.message}`);
      });
    }
    child.unref();
  }

  private async applyPackage(packagePath: string, tempDir: string): Promise<void> {
    if (this.applyOverride) {
      await this.applyOverride({ tempDir, packagePath, version: this.targetVersion ?? '' });
      return;
    }
    if (this.platform === 'win32') {
      this.applyWindowsInstaller(packagePath, tempDir);
      return;
    }
    if (this.platform === 'linux') {
      await this.applyLinuxArchive(packagePath, tempDir);
      return;
    }
    throw new UpdateError(409, 'Piattaforma non supportata per l\'aggiornamento automatico.');
  }

  private appendLog(message: string): void {
    try {
      fs.mkdirSync(this.logDir, { recursive: true });
      fs.appendFileSync(
        path.join(this.logDir, 'update.log'),
        `[${new Date().toISOString()}] ${message}\n`,
        'utf8'
      );
    } catch {
      // log non critico
    }
  }

  async install(): Promise<UpdateInstallResult> {
    if (this.inProgress) {
      throw new UpdateError(409, 'Aggiornamento già in corso.');
    }
    this.inProgress = true;
    this.lastError = null;
    this.targetVersion = null;
    this.progress = null;
    this.downloadedBytes = 0;
    this.totalBytes = null;
    let tempDir: string | null = null;
    try {
      const check = await this.check(true);
      if (!check.updateAvailable || !check.latestVersion) {
        throw new UpdateError(409, 'Nessun aggiornamento disponibile: il sistema è già aggiornato.');
      }
      if (!check.canSelfUpdate) {
        throw new UpdateError(409, check.selfUpdateReason ?? 'Aggiornamento automatico non disponibile.');
      }
      const release = this.cachedRelease;
      if (!release) throw new UpdateError(502, 'Release GitHub non disponibile.');
      const selected = selectReleaseAsset(release, this.platform, this.matchers);
      if (!selected) {
        throw new UpdateError(502, 'Pacchetto di aggiornamento non trovato nella release.');
      }
      const tag = release.tag_name;
      if (!isTrustedDownloadUrl(selected.asset.browser_download_url, tag, selected.name)) {
        throw new UpdateError(502, 'URL di download del pacchetto non attendibile.');
      }
      const targetVersion = selected.version ?? check.latestVersion;
      this.targetVersion = targetVersion;
      this.phase = 'downloading';

      let expectedSha = selected.expectedSha256;
      const sidecarSha = await this.fetchSidecarSha256(release, selected, tag);
      if (sidecarSha) {
        if (expectedSha && expectedSha !== sidecarSha) {
          throw new UpdateError(
            502,
            'Checksum del pacchetto non coerente tra metadati della release e file .sha256.'
          );
        }
        expectedSha = sidecarSha;
      }
      if (!expectedSha) {
        throw new UpdateError(502, 'Checksum SHA-256 non disponibile per il pacchetto di aggiornamento.');
      }

      tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'aes67-soundcard-update-'));
      const packagePath = path.join(tempDir, selected.name);
      await this.downloadToFile(
        selected.asset.browser_download_url,
        packagePath,
        typeof selected.asset.size === 'number' ? selected.asset.size : undefined
      );

      this.phase = 'verifying';
      this.progress = null;
      const actualSha = (await sha256File(packagePath)).toLowerCase();
      if (actualSha !== expectedSha) {
        throw new UpdateError(
          502,
          'Checksum SHA-256 del pacchetto non valido: aggiornamento annullato.'
        );
      }

      this.phase = 'installing';
      this.appendLog(
        `Installazione aggiornamento ${this.currentVersion} -> ${targetVersion} (${selected.name})`
      );
      await this.applyPackage(packagePath, tempDir);
      if (!fs.existsSync(tempDir)) tempDir = null;

      this.phase = 'restarting';
      this.progress = 100;
      this.pendingRestart = true;
      return {
        ok: true,
        status: 'restarting',
        version: targetVersion,
        previousVersion: check.currentVersion,
        message: `Aggiornamento a ${targetVersion} pronto: riavvio in corso.`,
      };
    } catch (err) {
      if (tempDir) {
        try {
          fs.rmSync(tempDir, { recursive: true, force: true });
        } catch {
          // pulizia best-effort
        }
      }
      const message = errorMessage(err);
      this.phase = 'error';
      this.lastError = message;
      this.inProgress = false;
      this.pendingRestart = false;
      this.appendLog(`Aggiornamento non riuscito: ${message}`);
      if (err instanceof UpdateError) throw err;
      throw new UpdateError(500, `Aggiornamento non riuscito: ${message}`);
    }
  }

  async finishAndRestart(): Promise<void> {
    if (!this.pendingRestart || this.restartInProgress) return;
    this.restartInProgress = true;
    this.pendingRestart = false;
    try {
      if (this.platform === 'linux') {
        if (this.env.INVOCATION_ID || this.env.DANTE_UPDATE_EXIT_RESTART === '1') {
          // Avviato da systemd: l'exit non-zero fa scattare Restart=on-failure.
          await this.shutdown(1);
          return;
        }
        const entryPath = path.join(this.appDir, this.entryRelative);
        const childEnv: NodeJS.ProcessEnv = {
          ...this.env,
          NODE_ENV: 'production',
          PORT: String(this.port),
        };
        const child = this.spawnFn(process.execPath, [entryPath], {
          cwd: this.appDir,
          detached: true,
          stdio: 'ignore',
          env: childEnv,
        });
        if (typeof child.on === 'function') {
          child.on('error', (err: Error) => {
            this.appendLog(`Riavvio automatico non riuscito: ${err.message}`);
          });
        }
        child.unref();
        await this.shutdown(0);
        return;
      }
      // Windows: l'helper PowerShell attende la chiusura del processo e poi esegue l'installer.
      await this.shutdown(0);
    } catch (err) {
      this.restartInProgress = false;
      this.inProgress = false;
      this.phase = 'error';
      this.lastError = errorMessage(err);
      this.appendLog(`Riavvio non riuscito: ${this.lastError}`);
    }
  }
}

export function errorMessage(err: unknown): string {
  if (err instanceof Error) return err.message;
  return String(err);
}

function statusForError(err: unknown): number {
  return err instanceof UpdateError ? err.status : 500;
}

export function createUpdateRouter(service: UpdateService): Router {
  const router = Router();

  router.get('/check', async (req, res) => {
    const force = req.query.force === '1' || req.query.force === 'true';
    try {
      const result = await service.check(force);
      res.json(result);
    } catch (err) {
      res.status(statusForError(err)).json({ ok: false, error: errorMessage(err) });
    }
  });

  router.get('/status', (_req, res) => {
    res.json(service.getStatus());
  });

  router.post('/install', async (req, res) => {
    if (!isLoopbackAddress(req.socket.remoteAddress)) {
      res.status(403).json({
        ok: false,
        error: 'L\'aggiornamento può essere avviato solo da questa macchina (connessione locale).',
      });
      return;
    }
    try {
      const result = await service.install();
      res.once('finish', () => {
        setTimeout(() => {
          void service.finishAndRestart();
        }, 250);
      });
      res.json(result);
    } catch (err) {
      res.status(statusForError(err)).json({ ok: false, error: errorMessage(err) });
    }
  });

  return router;
}

export function createUpdateService(options: UpdateServiceOptions): UpdateService {
  return new UpdateService(options);
}
