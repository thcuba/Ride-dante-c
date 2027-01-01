<#
.SYNOPSIS
    Installa il driver WDM virtuale (dante_vsc_wdm.sys + INF) come dispositivo
    software root-enumerated ROOT\DanteVirtualSoundcard.

.DESCRIPTION
    ATTENZIONE: il pacchetto prodotto da build.ps1 NON e' firmato con un
    certificato valido per la produzione. Per caricarlo su Windows x64 serve:
      * una firma di test (certificato self-signed + test-signing attivo), oppure
      * una firma attestation/WHQL del driver package (.sys + .cat) tramite il
        Partner Center / Hardware Dev Center, oppure
      * un ambiente di test con bcdedit /set testsigning on (riavvio necessario).
    Questo script non disattiva il controllo firma e non modifica bcdedit: si
    limita a verificare i prerequisiti e a installare il pacchetto gia' firmato.

.PARAMETER DevCon
    Percorso di devcon.exe (WDK). Se omesso viene cercato in PATH e sotto WDK_DIR.
    Per un dispositivo root-enumerated devcon install <inf> <hwid> e' il metodo
    raccomandato; in alternativa viene usato pnputil /add-driver /install.

.PARAMETER Force
    Installa anche se la firma non risulta valida (solo se test-signing e' attivo).
#>
[CmdletBinding()]
param([string]$DevCon, [switch]$Force)

$ErrorActionPreference = 'Stop'
$moduleRoot = Split-Path -Parent $PSScriptRoot
$pkgDir = Join-Path $moduleRoot 'build\wdm'
$inf    = Join-Path $pkgDir 'dante_vsc_wdm.inf'
$sys    = Join-Path $pkgDir 'dante_vsc_wdm.sys'
$cat    = Join-Path $pkgDir 'dante_vsc_wdm.cat'
$hwid   = 'ROOT\DanteVirtualSoundcard'

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Servono privilegi di amministratore: riaprire PowerShell come Amministratore.'
}
foreach ($f in @($inf, $sys, $cat)) {
    if (-not (Test-Path $f)) { throw "File mancante: $f (eseguire prima scripts\build.ps1)" }
}

$sigSys = (Get-AuthenticodeSignature $sys).Status
$sigCat = (Get-AuthenticodeSignature $cat).Status
Write-Host "[dante-vsc] Firma .sys: $sigSys ; .cat: $sigCat"
if (($sigSys -ne 'Valid' -or $sigCat -ne 'Valid') -and -not $Force) {
    throw 'Pacchetto non firmato (o firma di test non attendibile). Firmare build\wdm\dante_vsc_wdm.sys e .cat con signtool, oppure usare -Force in un ambiente con test-signing attivo.'
}

if (-not $DevCon) {
    $cmd = Get-Command devcon.exe -ErrorAction SilentlyContinue
    if ($cmd) { $DevCon = $cmd.Source }
    elseif ($env:WDK_DIR) {
        $found = Get-ChildItem $env:WDK_DIR -Recurse -Filter devcon.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $DevCon = $found.FullName }
    }
}

if ($DevCon -and (Test-Path $DevCon)) {
    Write-Host "[dante-vsc] devcon install $inf $hwid"
    & $DevCon install $inf $hwid
    if ($LASTEXITCODE -ne 0) { throw "devcon install fallito (exit $LASTEXITCODE)" }
} else {
    Write-Warning 'devcon.exe non trovato: uso pnputil (potrebbe richiedere la creazione manuale del nodo ROOT\DanteVirtualSoundcard).'
    & pnputil.exe /add-driver $inf /install
    if ($LASTEXITCODE -ne 0) { throw "pnputil fallito (exit $LASTEXITCODE)" }
}
Write-Host '[dante-vsc] Driver installato. Verificare in Gestione dispositivi / Impostazioni > Audio.'
