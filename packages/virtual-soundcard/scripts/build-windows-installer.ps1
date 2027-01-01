<#
.SYNOPSIS
  Prepara lo stage di produzione standalone e compila l'installer grafico Windows (.exe)
  per AES67 Virtual Soundcard con Inno Setup 6.

.EXAMPLE
  pwsh -File packages/virtual-soundcard/scripts/build-windows-installer.ps1 -Version 1.0.0

.EXAMPLE
  pwsh -File packages/virtual-soundcard/scripts/build-windows-installer.ps1 -Version 1.0.0 -NodeExePath "C:\Program Files\nodejs\node.exe"
#>
param(
  [string]$Version = '1.0.0',
  [string]$NodeVersion = '22.24.0',
  [string]$NodeExePath = '',
  [int]$Port = 3001,
  [switch]$SkipBundledNode,
  [switch]$SkipNpmBuild,
  [switch]$SkipDriverBuild,
  [string]$SignCertPath = '',
  [string]$SignCertPassword = ''
)

$ErrorActionPreference = 'Stop'

if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$') {
  throw "Versione non valida: $Version"
}
if ($Port -lt 1024 -or $Port -gt 65535) {
  throw "Porta non valida: $Port"
}
if ($NodeVersion -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') {
  throw "Versione Node non valida: $NodeVersion"
}
$parsedNodeVer = [version]$NodeVersion
if ($parsedNodeVer -lt [version]'22.18.0') {
  throw "Versione Node troppo vecchia ($NodeVersion): usare Node.js >= 22.18.0 per eseguire src/standaloneServer.ts nativamente senza flag."
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$PkgRoot = Resolve-Path (Join-Path $ScriptDir '..')
$BuildRoot = Join-Path $PkgRoot 'build-win'
$StageDir = Join-Path $BuildRoot 'stage'
$OutDir = Join-Path $BuildRoot 'out'
$IssPath = Join-Path $PkgRoot 'deploy\windows\vsoundcard.iss'

Write-Host "[INFO] Package root: $PkgRoot" -ForegroundColor Cyan
Write-Host "[INFO] Versione installer: $Version (porta $Port)" -ForegroundColor Cyan

# 0. Gate di isolamento: nessun import relativo esterno al modulo standalone
Push-Location $PkgRoot
try {
  node scripts/check-isolation.mjs
  if ($LASTEXITCODE -ne 0) {
    throw "Verifica isolamento fallita (codice $LASTEXITCODE)."
  }
} finally {
  Pop-Location
}

# 1. Build console web standalone
if (-not $SkipNpmBuild) {
  Push-Location $PkgRoot
  try {
    if (Test-Path (Join-Path $PkgRoot 'package-lock.json')) {
      npm ci --no-audit --no-fund
    } else {
      npm install --no-audit --no-fund
    }
    npm run build
  } finally {
    Pop-Location
  }
}

if (-not (Test-Path (Join-Path $PkgRoot 'dist\index.html'))) {
  throw "Build console web mancante (packages\virtual-soundcard\dist\index.html non trovato)."
}

# 2. Preparazione directory di staging pulita
if (Test-Path $StageDir) {
  Remove-Item -Path $StageDir -Recurse -Force
}
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

# Copia solo gli artefatti necessari al runtime produzione standalone
Copy-Item -Path (Join-Path $PkgRoot 'dist') -Destination (Join-Path $StageDir 'dist') -Recurse
Copy-Item -Path (Join-Path $PkgRoot 'src') -Destination (Join-Path $StageDir 'src') -Recurse
Copy-Item -Path (Join-Path $PkgRoot 'package.json') -Destination (Join-Path $StageDir 'package.json')
$VersionJson = @{ version = $Version } | ConvertTo-Json -Compress
Set-Content -Path (Join-Path $StageDir 'version.json') -Value $VersionJson -Encoding ASCII
Copy-Item -Path (Join-Path $PkgRoot 'tsconfig.json') -Destination (Join-Path $StageDir 'tsconfig.json')
Copy-Item -Path (Join-Path $PkgRoot 'README.md') -Destination (Join-Path $StageDir 'README.md')
Copy-Item -Path (Join-Path $PkgRoot 'deploy\windows\launcher.ps1') -Destination (Join-Path $StageDir 'launcher.ps1')
Copy-Item -Path (Join-Path $PkgRoot 'deploy\windows\start-vsoundcard.vbs') -Destination (Join-Path $StageDir 'start-vsoundcard.vbs')
Copy-Item -Path (Join-Path $PkgRoot 'deploy\windows\app-icon.ico') -Destination (Join-Path $StageDir 'app-icon.ico')

# Rimuovi file di test dallo stage di produzione
Get-ChildItem -Path $StageDir -Recurse -Filter '*.test.ts' | Remove-Item -Force

# Installa solo dipendenze di produzione nello stage
Push-Location $StageDir
try {
  npm install --omit=dev --no-audit --no-fund
} finally {
  Pop-Location
}

# 2b. Driver ASIO nativo (dante_vsc_asio.dll): compilato dai sorgenti del repository e incluso nello stage
$DriversRoot = Resolve-Path (Join-Path $PkgRoot '..\..\drivers\windows-dante-vsc')
$DriverDll = Join-Path $DriversRoot 'build\obj\dante_vsc_asio.dll'
if (-not $SkipDriverBuild) {
  $DriverBuildScript = Join-Path $DriversRoot 'scripts\build.ps1'
  if (-not (Test-Path $DriverBuildScript)) {
    throw "Script di build del driver ASIO nativo non trovato: $DriverBuildScript"
  }
  Write-Host "[INFO] Compilazione driver ASIO nativo (dante_vsc_asio.dll)..." -ForegroundColor Cyan
  & $DriverBuildScript -SkipKernel
  if ($LASTEXITCODE -ne 0) {
    throw "Build del driver ASIO nativo fallita (codice $LASTEXITCODE)."
  }
}
if (-not (Test-Path $DriverDll)) {
  throw "Driver ASIO nativo mancante: $DriverDll (eseguire drivers\windows-dante-vsc\scripts\build.ps1 -SkipKernel)."
}
$StageDrivers = Join-Path $StageDir 'drivers'
New-Item -ItemType Directory -Path $StageDrivers -Force | Out-Null
Copy-Item -Path $DriverDll -Destination (Join-Path $StageDrivers 'dante_vsc_asio.dll') -Force
Write-Host "[INFO] Driver ASIO nativo incluso nello stage: drivers\dante_vsc_asio.dll" -ForegroundColor Cyan

# 3. Runtime Node.js 22 portatile (con verifica SHA-256 ufficiale)
if (-not $SkipBundledNode) {
  $RuntimeDir = Join-Path $StageDir 'runtime'
  New-Item -ItemType Directory -Path $RuntimeDir -Force | Out-Null

  if ($NodeExePath) {
    if (-not (Test-Path $NodeExePath)) {
      throw "NodeExePath non trovato: $NodeExePath"
    }
    Write-Host "[INFO] Inclusione runtime Node.js locale: $NodeExePath" -ForegroundColor Cyan
    $localNodeVerText = (& $NodeExePath -v).Trim().TrimStart('v')
    if ([version]$localNodeVerText -lt [version]'22.18.0') {
      throw "NodeExePath ha versione ${localNodeVerText}: usare Node.js >= 22.18.0 per eseguire src/standaloneServer.ts nativamente."
    }
    Copy-Item -Path $NodeExePath -Destination (Join-Path $RuntimeDir 'node.exe') -Force
  } else {
    $nodeZipName = "node-v$NodeVersion-win-x64.zip"
    $nodeBaseUrl = "https://nodejs.org/dist/v$NodeVersion"
    $tmpZip = Join-Path $BuildRoot $nodeZipName
    $tmpSums = Join-Path $BuildRoot 'SHASUMS256.txt'
    $tmpExtract = Join-Path $BuildRoot 'node-extract'

    Write-Host "[INFO] Download Node.js $NodeVersion portatile da nodejs.org..." -ForegroundColor Cyan
    Invoke-WebRequest -Uri "$nodeBaseUrl/$nodeZipName" -OutFile $tmpZip
    Invoke-WebRequest -Uri "$nodeBaseUrl/SHASUMS256.txt" -OutFile $tmpSums

    $expectedLine = Get-Content $tmpSums | Where-Object { $_ -match "\s$([regex]::Escape($nodeZipName))$" } | Select-Object -First 1
    if (-not $expectedLine) {
      throw "Checksum SHA-256 per $nodeZipName non trovato in SHASUMS256.txt."
    }
    $expectedHash = ($expectedLine -split '\s+')[0].ToLowerInvariant()
    $actualHash = (Get-FileHash -Path $tmpZip -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($expectedHash -ne $actualHash) {
      throw "Verifica SHA-256 fallita per $nodeZipName (atteso $expectedHash, ottenuto $actualHash)."
    }
    Write-Host "[INFO] Verifica SHA-256 Node.js OK." -ForegroundColor Green

    if (Test-Path $tmpExtract) {
      Remove-Item -Path $tmpExtract -Recurse -Force
    }
    Expand-Archive -Path $tmpZip -DestinationPath $tmpExtract -Force
    $extractedNode = Join-Path $tmpExtract "node-v$NodeVersion-win-x64\node.exe"
    Copy-Item -Path $extractedNode -Destination (Join-Path $RuntimeDir 'node.exe') -Force
  }
}

# 4. Compilazione installer con Inno Setup 6 (ISCC.exe)
$isccCandidates = @(
  (Get-Command ISCC.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -ErrorAction SilentlyContinue),
  "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
  "${env:ProgramFiles}\Inno Setup 6\ISCC.exe",
  (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
) | Where-Object { $_ -and (Test-Path $_) }

$IsccExe = $isccCandidates | Select-Object -First 1
if (-not $IsccExe) {
  throw "Inno Setup 6 (ISCC.exe) non trovato. Installalo da https://jrsoftware.org/isinfo.php oppure tramite 'choco install innosetup' (o 'winget install JRSoftware.InnoSetup')."
}

Write-Host "[INFO] Compilazione installer con $IsccExe..." -ForegroundColor Cyan
& $IsccExe `
  "/DMyAppVersion=$Version" `
  "/DStageDir=$StageDir" `
  "/DOutputDir=$OutDir" `
  "/DAppPort=$Port" `
  $IssPath

if ($LASTEXITCODE -ne 0) {
  throw "ISCC.exe terminato con errore (codice $LASTEXITCODE)."
}

$InstallerExe = Get-ChildItem -Path $OutDir -Filter "AES67VirtualSoundcard-Setup-$Version-x64.exe" | Select-Object -First 1
if (-not $InstallerExe) {
  throw "Installer generato non trovato in $OutDir."
}

# 5. Firma Authenticode opzionale (evita avvisi Windows SmartScreen)
if ($SignCertPath) {
  $signtool = Get-Command signtool.exe -ErrorAction SilentlyContinue
  if (-not $signtool) {
    Write-Warning "signtool.exe non trovato: salto la firma digitale."
  } else {
    Write-Host "[INFO] Firma Authenticode in corso..." -ForegroundColor Cyan
    $signArgs = @('sign', '/fd', 'SHA256', '/tr', 'http://timestamp.digicert.com', '/td', 'SHA256', '/f', $SignCertPath)
    if ($SignCertPassword) {
      $signArgs += @('/p', $SignCertPassword)
    }
    $signArgs += $InstallerExe.FullName
    & $signtool.Source @signArgs
    if ($LASTEXITCODE -ne 0) {
      throw "Firma digitale fallita (codice $LASTEXITCODE)."
    }
  }
}

Write-Host "[OK] Installer Windows creato: $($InstallerExe.FullName)" -ForegroundColor Green
