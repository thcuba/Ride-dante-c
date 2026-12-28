import test, { after } from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import express from 'express';
import {
  SOUNDCARD_ASSET_MATCHERS,
  DEV_VERSION,
  LATEST_RELEASE_API_URL,
  MAX_TAR_ENTRIES,
  UpdateError,
  type UpdateService,
  compareSemver,
  createUpdateRouter,
  createUpdateService,
  isDevVersion,
  isDockerEnvironment,
  isLoopbackAddress,
  isNewerVersion,
  isTrustedDownloadUrl,
  isUnsafeTarEntryName,
  normalizeVersion,
  parseGitHubDigest,
  parseSemver,
  parseSha256Sidecar,
  readInstalledVersion,
  releaseVersion,
  selectReleaseAsset,
  sha256File,
  validateTarEntries,
  type GitHubRelease,
  type UpdateServiceOptions,
} from './update.ts';

const tempDirs: string[] = [];
after(() => {
  for (const dir of tempDirs) fs.rmSync(dir, { recursive: true, force: true });
});

function makeTempDir(prefix: string): string {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), prefix));
  tempDirs.push(dir);
  return dir;
}

function makeAppDir(options: { version?: string; pkgVersion?: string } = {}): string {
  const dir = makeTempDir('vsoundcard-update-test-');
  if (options.version !== undefined) {
    fs.writeFileSync(path.join(dir, 'version.json'), JSON.stringify({ version: options.version }));
  }
  if (options.pkgVersion !== undefined) {
    fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify({ name: 'test', version: options.pkgVersion }));
  }
  return dir;
}

const ASSET_SHA = 'a'.repeat(64);
const ASSET_NAME = 'aes67-virtual-soundcard-1.2.1.tar.gz';
const ASSET_URL = `https://github.com/thcuba/Ride-dante/releases/download/v1.2.1/${ASSET_NAME}`;
const EXE_NAME = 'AES67VirtualSoundcard-Setup-1.2.1-x64.exe';

function makeRelease(overrides: Partial<GitHubRelease> = {}): GitHubRelease {
  return {
    tag_name: 'v1.2.1',
    name: 'Release v1.2.1',
    html_url: 'https://github.com/thcuba/Ride-dante/releases/tag/v1.2.1',
    published_at: '2026-01-15T10:00:00Z',
    body: 'Note di rilascio',
    assets: [
      {
        name: ASSET_NAME,
        size: 1024,
        digest: `sha256:${ASSET_SHA}`,
        browser_download_url: ASSET_URL,
      },
      {
        name: `${ASSET_NAME}.sha256`,
        browser_download_url: `${ASSET_URL}.sha256`,
      },
      {
        name: EXE_NAME,
        size: 2048,
        digest: `sha256:${ASSET_SHA}`,
        browser_download_url: `https://github.com/thcuba/Ride-dante/releases/download/v1.2.1/${EXE_NAME}`,
      },
      {
        name: 'dante-control-linux-1.2.1-linux-x64.tar.gz',
        browser_download_url:
          'https://github.com/thcuba/Ride-dante/releases/download/v1.2.1/dante-control-linux-1.2.1-linux-x64.tar.gz',
      },
    ],
    ...overrides,
  };
}

function makeService(overrides: Partial<UpdateServiceOptions> & { appDir: string }): UpdateService {
  const logDir = makeTempDir('vsoundcard-update-log-');
  return createUpdateService({
    entryRelative: path.join('src', 'standaloneServer.ts'),
    port: 3000,
    envVarVersion: 'VSOUNDCARD_APP_VERSION',
    matchers: SOUNDCARD_ASSET_MATCHERS,
    windowsVbsName: 'start-vsoundcard.vbs',
    logDir,
    shutdown: () => undefined,
    platform: 'linux',
    arch: 'x64',
    env: {},
    isDocker: () => false,
    ...overrides,
  });
}

function jsonResponse(body: unknown, status = 200): Response {
  return new Response(JSON.stringify(body), { status, headers: { 'content-type': 'application/json' } });
}

test('normalizeVersion e parseSemver normalizzano tag e prerelease', () => {
  assert.equal(normalizeVersion('v1.2'), '1.2.0');
  assert.equal(normalizeVersion(' 1.2.3-beta.1+build.7 '), '1.2.3-beta.1');
  assert.equal(normalizeVersion('V2.0.0'), '2.0.0');
  assert.equal(normalizeVersion('1.2.3.4'), null);
  assert.equal(normalizeVersion('abc'), null);
  assert.equal(normalizeVersion(''), null);
  assert.equal(normalizeVersion(undefined), null);
  assert.deepEqual(parseSemver('v1.2'), { major: 1, minor: 2, patch: 0, prerelease: [] });
  assert.deepEqual(parseSemver('1.2.3-rc.2'), { major: 1, minor: 2, patch: 3, prerelease: ['rc', '2'] });
  assert.equal(parseSemver('non-valida'), null);
});

test('compareSemver e isNewerVersion seguono la precedenza semver', () => {
  assert.equal(compareSemver('1.2.10', '1.2.9'), 1);
  assert.equal(compareSemver('v1.2.0', '1.2'), 0);
  assert.equal(compareSemver('1.2.3', '1.2.3-beta.2'), 1);
  assert.equal(compareSemver('1.2.3-beta.2', '1.2.3-beta.10'), -1);
  assert.equal(compareSemver('1.2.3-alpha', '1.2.3-beta'), -1);
  assert.equal(compareSemver('1.2.3-beta', '1.2.3-beta.1'), -1);
  assert.equal(compareSemver('2.0.0', '1.9.9'), 1);
  assert.throws(() => compareSemver('x', '1.0.0'), /Versione non valida/);
  assert.equal(isNewerVersion('1.2.1', '1.2.0'), true);
  assert.equal(isNewerVersion('1.2.0', '1.2.0'), false);
  assert.equal(isNewerVersion('1.1.9', '1.2.0'), false);
  assert.equal(isNewerVersion('non-valida', '1.2.0'), false);
});

test('isDevVersion riconosce solo le build di sviluppo', () => {
  assert.equal(isDevVersion(DEV_VERSION), true);
  assert.equal(isDevVersion('1.2.3-dev.1'), true);
  assert.equal(isDevVersion('1.2.3'), false);
  assert.equal(isDevVersion('1.2.3-development'), false);
});

test('readInstalledVersion da priorita a env, poi version.json, poi package.json', () => {
  const dir = makeAppDir({ pkgVersion: '0.0.0' });
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', {}), DEV_VERSION);
  fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify({ version: '2.3.4' }));
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', {}), '2.3.4');
  fs.writeFileSync(path.join(dir, 'version.json'), JSON.stringify({ version: 'v1.5.0' }));
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', {}), '1.5.0');
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', { VSOUNDCARD_APP_VERSION: '3.0.0' }), '3.0.0');
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', { VSOUNDCARD_APP_VERSION: 'garbage' }), '1.5.0');
  fs.writeFileSync(path.join(dir, 'version.json'), '{ non-json');
  assert.equal(readInstalledVersion(dir, 'VSOUNDCARD_APP_VERSION', {}), '2.3.4');
});

test('parseGitHubDigest e parseSha256Sidecar validano i digest', () => {
  const hash = '0123456789abcdef'.repeat(4);
  assert.equal(parseGitHubDigest(`sha256:${hash}`), hash);
  assert.equal(parseGitHubDigest(`sha256:${hash.toUpperCase()}`), hash);
  assert.equal(parseGitHubDigest(`md5:${hash}`), null);
  assert.equal(parseGitHubDigest('sha256:short'), null);
  assert.equal(parseGitHubDigest(null), null);
  assert.deepEqual(parseSha256Sidecar(`${hash}  ${ASSET_NAME}\n`, ASSET_NAME), { sha256: hash, filename: ASSET_NAME });
  assert.deepEqual(parseSha256Sidecar(`${hash.toUpperCase()} *${ASSET_NAME}\r\n`), { sha256: hash, filename: ASSET_NAME });
  assert.deepEqual(parseSha256Sidecar(`${hash}\nseconda-riga`), { sha256: hash, filename: null });
  assert.equal(parseSha256Sidecar(`${hash}  altro-file.tar.gz`, ASSET_NAME), null);
  assert.equal(parseSha256Sidecar('non-un-checksum'), null);
  assert.equal(parseSha256Sidecar(''), null);
});

test('releaseVersion ricava la versione da tag o nome', () => {
  assert.equal(releaseVersion({ tag_name: 'v1.2', name: 'ignorato' }), '1.2.0');
  assert.equal(releaseVersion({ tag_name: 'nightly', name: 'v2.0.0' }), '2.0.0');
  assert.equal(releaseVersion({ tag_name: 'nightly', name: null }), null);
});

test('selectReleaseAsset sceglie il pacchetto giusto per piattaforma e versione', () => {
  const release = makeRelease();
  const linux = selectReleaseAsset(release, 'linux', SOUNDCARD_ASSET_MATCHERS);
  assert.equal(linux?.name, ASSET_NAME);
  assert.equal(linux?.version, '1.2.1');
  assert.equal(linux?.sidecarName, `${ASSET_NAME}.sha256`);
  assert.equal(linux?.expectedSha256, ASSET_SHA);

  const windows = selectReleaseAsset(release, 'win32', SOUNDCARD_ASSET_MATCHERS);
  assert.equal(windows?.name, EXE_NAME);
  assert.equal(windows?.version, '1.2.1');

  assert.equal(selectReleaseAsset(release, 'darwin', SOUNDCARD_ASSET_MATCHERS), null);

  const shortTag = makeRelease({ tag_name: 'v1.2.0', name: null });
  const shortAsset = {
    name: 'aes67-virtual-soundcard-1.2.0.tar.gz',
    browser_download_url:
      'https://github.com/thcuba/Ride-dante/releases/download/v1.2.1/aes67-virtual-soundcard-1.2.0.tar.gz',
  };
  const selected = selectReleaseAsset({ ...shortTag, assets: [shortAsset] }, 'linux', SOUNDCARD_ASSET_MATCHERS);
  assert.equal(selected?.name, shortAsset.name);
  assert.equal(selected?.version, '1.2.0');
  assert.equal(selected?.expectedSha256, null);

  const wrongVersion = selectReleaseAsset(makeRelease({ tag_name: 'v9.9.9' }), 'linux', SOUNDCARD_ASSET_MATCHERS);
  assert.equal(wrongVersion?.name, ASSET_NAME);
  assert.equal(wrongVersion?.version, '1.2.1');
});

test('isTrustedDownloadUrl accetta solo URL ufficiali del repository', () => {
  assert.equal(isTrustedDownloadUrl(ASSET_URL, 'v1.2.1', ASSET_NAME), true);
  assert.equal(isTrustedDownloadUrl(ASSET_URL.replace('github.com', 'evil.example'), 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl(ASSET_URL.replace('https://', 'http://'), 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl(ASSET_URL.replace('thcuba', 'altro'), 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl(ASSET_URL, 'v9.9.9', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl(`${ASSET_URL}/extra`, 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl('https://user:pass@github.com/thcuba/Ride-dante/releases/download/v1.2.1/' + ASSET_NAME, 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl('https://github.com:8443/thcuba/Ride-dante/releases/download/v1.2.1/' + ASSET_NAME, 'v1.2.1', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl('https://github.com/thcuba/Ride-dante/releases/download/%2E%2E/' + ASSET_NAME, '..', ASSET_NAME), false);
  assert.equal(isTrustedDownloadUrl('not-a-url', 'v1.2.1', ASSET_NAME), false);
});

test('isLoopbackAddress e isDockerEnvironment riconoscono solo i casi attesi', () => {
  for (const address of ['127.0.0.1', '127.1.2.3', '::1', '::ffff:127.0.0.1', '::ffff:7f00:1', '0:0:0:0:0:0:0:1']) {
    assert.equal(isLoopbackAddress(address), true, address);
  }
  for (const address of ['192.168.1.10', '10.0.0.5', '::ffff:192.168.1.10', '', undefined, null]) {
    assert.equal(isLoopbackAddress(address), false, String(address));
  }
  assert.equal(isDockerEnvironment({ VSOUNDCARD_NO_SELF_UPDATE: '1' }), true);
  assert.equal(isDockerEnvironment({ VSOUNDCARD_NO_SELF_UPDATE: '0', DANTE_NO_SELF_UPDATE: '0' }), false);
});

test('validateTarEntries rifiuta archivi non sicuri', () => {
  assert.equal(isUnsafeTarEntryName('aes67-virtual-soundcard-1.2.1/src/standaloneServer.ts'), false);
  assert.equal(isUnsafeTarEntryName('/etc/passwd'), true);
  assert.equal(isUnsafeTarEntryName('C:\\Windows\\system32'), true);
  assert.equal(isUnsafeTarEntryName('dante\\server.ts'), true);
  assert.equal(isUnsafeTarEntryName(' con-spazio'), true);
  assert.equal(isUnsafeTarEntryName(''), true);

  const ok = validateTarEntries('aes67-virtual-soundcard-1.2.1/\naes67-virtual-soundcard-1.2.1/src/standaloneServer.ts\naes67-virtual-soundcard-1.2.1/src/update.ts\n');
  assert.equal(ok.ok, true);
  if (ok.ok) {
    assert.equal(ok.topDir, 'aes67-virtual-soundcard-1.2.1');
    assert.equal(ok.entries.length, 3);
  }
  assert.equal(validateTarEntries('').ok, false);
  assert.equal(validateTarEntries('/etc/passwd').ok, false);
  assert.equal(validateTarEntries('pkg/../../evil.txt').ok, false);
  assert.equal(validateTarEntries('./pkg/server.ts').ok, false);
  assert.equal(validateTarEntries('pkg/server.ts\naltro/file.txt').ok, false);
  assert.equal(validateTarEntries('pkg\\server.ts').ok, false);
  const tooMany = Array.from({ length: MAX_TAR_ENTRIES + 1 }, (_value, index) => `pkg/file-${index}.txt`).join('\n');
  assert.equal(validateTarEntries(tooMany).ok, false);
});

test('sha256File calcola lo SHA-256 del file', async () => {
  const dir = makeTempDir('vsoundcard-update-sha-');
  const file = path.join(dir, 'payload.bin');
  const payload = Buffer.from('contenuto-di-test');
  fs.writeFileSync(file, payload);
  assert.equal(await sha256File(file), crypto.createHash('sha256').update(payload).digest('hex'));
});

test('UpdateService.check confronta la versione installata con l ultima release e usa la cache', async () => {
  const appDir = makeAppDir({ version: '1.2.0' });
  let calls = 0;
  const fetchFn = (async () => {
    calls += 1;
    return jsonResponse(makeRelease({ body: 'x'.repeat(5000) }));
  }) as typeof fetch;
  const service = makeService({ appDir, fetchFn });
  const first = await service.check();
  assert.equal(first.currentVersion, '1.2.0');
  assert.equal(first.latestVersion, '1.2.1');
  assert.equal(first.updateAvailable, true);
  assert.equal(first.canSelfUpdate, true);
  assert.equal(first.selfUpdateReason, null);
  assert.equal(first.assetName, ASSET_NAME);
  assert.equal(first.notes?.length, 4000);
  assert.equal(first.platform, 'linux');
  await service.check();
  assert.equal(calls, 1);
  await service.check(true);
  assert.equal(calls, 2);
});

test('UpdateService.check segnala aggiornamento non necessario e limita l aggiornamento automatico', async () => {
  const release = makeRelease();
  const fetchFn = (async () => jsonResponse(release)) as typeof fetch;

  const upToDate = await makeService({ appDir: makeAppDir({ version: '1.2.1' }), fetchFn }).check();
  assert.equal(upToDate.updateAvailable, false);

  const dev = await makeService({ appDir: makeAppDir({ pkgVersion: '0.0.0' }), fetchFn }).check();
  assert.equal(dev.currentVersion, DEV_VERSION);
  assert.equal(dev.updateAvailable, true);
  assert.equal(dev.canSelfUpdate, false);
  assert.match(dev.selfUpdateReason ?? '', /sviluppo/);

  const docker = await makeService({ appDir: makeAppDir({ version: '1.2.0' }), fetchFn, isDocker: () => true }).check();
  assert.equal(docker.canSelfUpdate, false);
  assert.match(docker.selfUpdateReason ?? '', /Docker/);

  const arm = await makeService({ appDir: makeAppDir({ version: '1.2.0' }), fetchFn, arch: 'arm64' }).check();
  assert.equal(arm.canSelfUpdate, false);
  assert.match(arm.selfUpdateReason ?? '', /arm64/);

  const mac = await makeService({ appDir: makeAppDir({ version: '1.2.0' }), fetchFn, platform: 'darwin' }).check();
  assert.equal(mac.assetName, null);
  assert.equal(mac.canSelfUpdate, false);

  const windows = await makeService({ appDir: makeAppDir({ version: '1.2.0' }), fetchFn, platform: 'win32' }).check();
  assert.equal(windows.assetName, EXE_NAME);
  assert.equal(windows.canSelfUpdate, true);
});

test('UpdateService.check traduce gli errori GitHub in UpdateError 502', async () => {
  const httpError = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async () => new Response('rate limit', { status: 403 })) as typeof fetch,
  });
  await assert.rejects(httpError.check(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /HTTP 403/.test(err.message));
  assert.equal(httpError.getStatus().phase, 'idle');

  const networkError = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async () => { throw new Error('ECONNREFUSED'); }) as typeof fetch,
  });
  await assert.rejects(networkError.check(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /ECONNREFUSED/.test(err.message));

  const invalidRelease = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async () => jsonResponse({ name: 'senza tag' })) as typeof fetch,
  });
  await assert.rejects(invalidRelease.check(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502);
});

test('UpdateService.install scarica, verifica lo SHA-256 e applica il pacchetto', async () => {
  const appDir = makeAppDir({ version: '1.2.0' });
  const payload = Buffer.from('contenuto-pacchetto-finto');
  const payloadSha = crypto.createHash('sha256').update(payload).digest('hex');
  const release = makeRelease();
  const asset = (release.assets ?? [])[0];
  asset.digest = `sha256:${payloadSha}`;
  const calls: string[] = [];
  const applied: Array<{ tempDir: string; packagePath: string; version: string }> = [];
  const fetchFn = (async (input: string | URL | Request) => {
    const url = String(input);
    calls.push(url);
    if (url === LATEST_RELEASE_API_URL) return jsonResponse(release);
    if (url === `${asset.browser_download_url}.sha256`) {
      return new Response(`${payloadSha}  ${asset.name}\n`, { status: 200 });
    }
    if (url === asset.browser_download_url) {
      return new Response(payload, { status: 200, headers: { 'content-length': String(payload.length) } });
    }
    throw new Error(`URL inatteso: ${url}`);
  }) as typeof fetch;
  const service = makeService({
    appDir,
    fetchFn,
    applyOverride: async (ctx) => {
      applied.push(ctx);
      assert.equal(fs.readFileSync(ctx.packagePath).toString(), payload.toString());
    },
  });
  const result = await service.install();
  assert.equal(result.ok, true);
  assert.equal(result.status, 'restarting');
  assert.equal(result.version, '1.2.1');
  assert.equal(result.previousVersion, '1.2.0');
  assert.equal(applied.length, 1);
  assert.equal(applied[0].version, '1.2.1');
  assert.equal(path.basename(applied[0].tempDir).startsWith('aes67-soundcard-update-'), true);
  tempDirs.push(applied[0].tempDir);
  assert.equal(fs.readFileSync(path.join(appDir, 'version.json'), 'utf8'), JSON.stringify({ version: '1.2.0' }));
  const status = service.getStatus();
  assert.equal(status.phase, 'restarting');
  assert.equal(status.inProgress, true);
  assert.equal(status.targetVersion, '1.2.1');
  assert.equal(status.progress, 100);
  assert.equal(status.error, null);
  assert.deepEqual(calls, [LATEST_RELEASE_API_URL, `${asset.browser_download_url}.sha256`, asset.browser_download_url]);
});

test('UpdateService.install rifiuta richieste quando non c e nulla da aggiornare o l ambiente non lo consente', async () => {
  let applied = 0;
  const applyOverride = () => { applied += 1; };

  const upToDate = makeService({
    appDir: makeAppDir({ version: '1.2.1' }),
    fetchFn: (async () => jsonResponse(makeRelease())) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(upToDate.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 409 && /già aggiornato/.test(err.message));

  const dev = makeService({
    appDir: makeAppDir({ pkgVersion: '0.0.0' }),
    fetchFn: (async () => jsonResponse(makeRelease())) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(dev.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 409 && /sviluppo/.test(err.message));

  const docker = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async () => jsonResponse(makeRelease())) as typeof fetch,
    isDocker: () => true,
    applyOverride,
  });
  await assert.rejects(docker.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 409 && /Docker/.test(err.message));

  assert.equal(applied, 0);
  assert.equal(upToDate.getStatus().phase, 'error');
  assert.equal(upToDate.getStatus().inProgress, false);
});

test('UpdateService.install blocca download non attendibili, checksum mancanti o non coerenti', async () => {
  let applied = 0;
  const applyOverride = () => { applied += 1; };

  const untrustedRelease = makeRelease();
  (untrustedRelease.assets ?? [])[0].browser_download_url = 'https://evil.example/aes67-virtual-soundcard-1.2.1.tar.gz';
  const untrustedCalls: string[] = [];
  const untrusted = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async (input: string | URL | Request) => {
      untrustedCalls.push(String(input));
      return jsonResponse(untrustedRelease);
    }) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(untrusted.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /non attendibile/.test(err.message));
  assert.equal(untrustedCalls.length, 1);

  const noChecksumRelease = makeRelease();
  (noChecksumRelease.assets ?? [])[0].digest = null;
  const noChecksumCalls: string[] = [];
  const noChecksum = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async (input: string | URL | Request) => {
      const url = String(input);
      noChecksumCalls.push(url);
      if (url === LATEST_RELEASE_API_URL) return jsonResponse(noChecksumRelease);
      return new Response('Not found', { status: 404 });
    }) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(noChecksum.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /Checksum SHA-256 non disponibile/.test(err.message));
  assert.equal(noChecksumCalls.length, 2);

  const mismatchRelease = makeRelease();
  const mismatched = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async (input: string | URL | Request) => {
      const url = String(input);
      if (url === LATEST_RELEASE_API_URL) return jsonResponse(mismatchRelease);
      return new Response(`${'b'.repeat(64)}  ${ASSET_NAME}\n`, { status: 200 });
    }) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(mismatched.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /non coerente/.test(err.message));

  const badPayload = Buffer.from('payload-corrotto');
  const badSha = crypto.createHash('sha256').update(badPayload).digest('hex');
  const invalidRelease = makeRelease();
  (invalidRelease.assets ?? [])[0].digest = null;
  const invalidChecksum = makeService({
    appDir: makeAppDir({ version: '1.2.0' }),
    fetchFn: (async (input: string | URL | Request) => {
      const url = String(input);
      if (url === LATEST_RELEASE_API_URL) return jsonResponse(invalidRelease);
      if (url.endsWith('.sha256')) return new Response(`${'c'.repeat(64)}  ${ASSET_NAME}\n`, { status: 200 });
      return new Response(badPayload, { status: 200 });
    }) as typeof fetch,
    applyOverride,
  });
  await assert.rejects(invalidChecksum.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 502 && /Checksum SHA-256 del pacchetto non valido/.test(err.message));
  assert.equal(invalidChecksum.getStatus().phase, 'error');
  assert.match(invalidChecksum.getStatus().error ?? '', /Checksum SHA-256 del pacchetto non valido/);
  assert.equal(invalidChecksum.getStatus().inProgress, false);

  assert.equal(applied, 0);
});

test('UpdateService.install rifiuta una seconda richiesta mentre un aggiornamento è in corso', async () => {
  const appDir = makeAppDir({ version: '1.2.0' });
  let resolveDownload: ((response: Response) => void) | null = null;
  const fetchFn = (async (input: string | URL | Request) => {
    const url = String(input);
    if (url === LATEST_RELEASE_API_URL) return jsonResponse(makeRelease());
    if (url.endsWith('.sha256')) return new Response(`${ASSET_SHA}  ${ASSET_NAME}\n`, { status: 200 });
    return new Promise<Response>((resolve) => {
      resolveDownload = resolve;
    });
  }) as typeof fetch;
  const service = makeService({ appDir, fetchFn, applyOverride: () => undefined });
  const first = service.install().then(
    () => 'ok',
    (err: unknown) => err
  );
  for (let i = 0; i < 100 && !resolveDownload; i += 1) {
    await new Promise((resolve) => setTimeout(resolve, 10));
  }
  assert.ok(resolveDownload);
  assert.equal(service.getStatus().inProgress, true);
  await assert.rejects(service.install(), (err: unknown) =>
    err instanceof UpdateError && err.status === 409 && /già in corso/.test(err.message));
  (resolveDownload as (response: Response) => void)(new Response(Buffer.from('payload-non-valido'), { status: 200 }));
  const firstResult = await first;
  assert.ok(firstResult instanceof UpdateError);
  assert.equal(firstResult.status, 502);
  assert.equal(service.getStatus().inProgress, false);
  assert.equal(service.getStatus().phase, 'error');
});

test('finishAndRestart con systemd termina con exit code 1 per far riavviare il servizio', async () => {
  const appDir = makeAppDir({ version: '1.2.0' });
  const payload = Buffer.from('payload');
  const payloadSha = crypto.createHash('sha256').update(payload).digest('hex');
  const release = makeRelease();
  (release.assets ?? [])[0].digest = `sha256:${payloadSha}`;
  const fetchFn = (async (input: string | URL | Request) => {
    const url = String(input);
    if (url === LATEST_RELEASE_API_URL) return jsonResponse(release);
    if (url.endsWith('.sha256')) return new Response(`${payloadSha}  ${ASSET_NAME}\n`, { status: 200 });
    return new Response(payload, { status: 200 });
  }) as typeof fetch;
  const exits: number[] = [];
  const service = makeService({
    appDir,
    fetchFn,
    env: { INVOCATION_ID: 'systemd-invocation' },
    shutdown: (exitCode) => { exits.push(exitCode); },
    applyOverride: () => undefined,
  });
  await service.install();
  await service.finishAndRestart();
  assert.deepEqual(exits, [1]);
  await service.finishAndRestart();
  assert.deepEqual(exits, [1]);
});

test('finishAndRestart su Linux senza systemd rilancia il processo e termina con exit code 0', async () => {
  const appDir = makeAppDir({ version: '1.2.0' });
  const payload = Buffer.from('payload');
  const payloadSha = crypto.createHash('sha256').update(payload).digest('hex');
  const release = makeRelease();
  (release.assets ?? [])[0].digest = `sha256:${payloadSha}`;
  const fetchFn = (async (input: string | URL | Request) => {
    const url = String(input);
    if (url === LATEST_RELEASE_API_URL) return jsonResponse(release);
    if (url.endsWith('.sha256')) return new Response(`${payloadSha}  ${ASSET_NAME}\n`, { status: 200 });
    return new Response(payload, { status: 200 });
  }) as typeof fetch;
  const spawned: Array<{ command: string; args: string[]; options: Record<string, unknown> }> = [];
  const spawnFn = ((command: string, args: string[], options: Record<string, unknown>) => {
    spawned.push({ command, args, options });
    return { on: () => undefined, unref: () => undefined };
  }) as unknown as UpdateServiceOptions['spawnFn'];
  const exits: number[] = [];
  const service = makeService({
    appDir,
    fetchFn,
    spawnFn,
    shutdown: (exitCode) => { exits.push(exitCode); },
    applyOverride: () => undefined,
  });
  await service.install();
  await service.finishAndRestart();
  assert.equal(spawned.length, 1);
  assert.equal(spawned[0].args[0], path.join(appDir, 'src', 'standaloneServer.ts'));
  assert.equal(spawned[0].options.cwd, appDir);
  assert.equal(spawned[0].options.detached, true);
  const childEnv = spawned[0].options.env as NodeJS.ProcessEnv;
  assert.equal(childEnv.NODE_ENV, 'production');
  assert.equal(childEnv.PORT, '3000');
  assert.deepEqual(exits, [0]);
});

test('createUpdateRouter espone check/status/install e mappa gli errori in JSON', async () => {
  const fakeService = {
    check: async (force: boolean) => ({
      ok: true,
      currentVersion: '1.2.0',
      latestVersion: '1.2.1',
      updateAvailable: true,
      releaseUrl: null,
      releaseName: null,
      publishedAt: null,
      notes: null,
      platform: 'linux',
      arch: 'x64',
      canSelfUpdate: true,
      selfUpdateReason: null,
      assetName: ASSET_NAME,
      forced: force,
    }),
    getStatus: () => ({
      ok: true,
      phase: 'idle',
      inProgress: false,
      progress: null,
      downloadedBytes: 0,
      totalBytes: null,
      targetVersion: null,
      currentVersion: '1.2.0',
      error: null,
    }),
    install: async () => {
      throw new UpdateError(409, 'Aggiornamento già in corso.');
    },
    finishAndRestart: async () => undefined,
  } as unknown as UpdateService;
  const app = express();
  app.use('/api/update', createUpdateRouter(fakeService));
  const server = await new Promise<ReturnType<typeof app.listen>>((resolve) => {
    const listening = app.listen(0, '127.0.0.1', () => resolve(listening));
  });
  try {
    const address = server.address();
    assert.ok(address && typeof address === 'object');
    const base = `http://127.0.0.1:${(address as { port: number }).port}/api/update`;
    const checkRes = await fetch(`${base}/check?force=1`);
    assert.equal(checkRes.status, 200);
    const checkBody = (await checkRes.json()) as { ok: boolean; forced: boolean };
    assert.equal(checkBody.ok, true);
    assert.equal(checkBody.forced, true);
    const statusRes = await fetch(`${base}/status`);
    assert.equal(((await statusRes.json()) as { phase: string }).phase, 'idle');
    const installRes = await fetch(`${base}/install`, { method: 'POST' });
    assert.equal(installRes.status, 409);
    assert.deepEqual(await installRes.json(), { ok: false, error: 'Aggiornamento già in corso.' });
  } finally {
    await new Promise<void>((resolve) => server.close(() => resolve()));
  }
});
