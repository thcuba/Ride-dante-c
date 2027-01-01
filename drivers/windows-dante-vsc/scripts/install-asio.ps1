<#
.SYNOPSIS
    Registra il driver ASIO 2.3 (dante_vsc_asio.dll) come CLSID COM e sotto
    HKLM\SOFTWARE\ASIO, cosi' che l'host ASIO ("Dante Virtual Soundcard ASIO") lo
    carichi tramite CoCreateInstance.

.DESCRIPTION
    Esegue regsvr32 /s sulla DLL compilata. Richiede privilegi di amministratore
    (scrittura in HKLM\SOFTWARE\Classes e HKLM\SOFTWARE\ASIO).
    Per rimuovere la registrazione usare uninstall.ps1.

.PARAMETER Dll
    Percorso della DLL ASIO. Default: build\obj\dante_vsc_asio.dll.
#>
[CmdletBinding()]
param([string]$Dll)

$ErrorActionPreference = 'Stop'
$moduleRoot = Split-Path -Parent $PSScriptRoot
if (-not $Dll) { $Dll = Join-Path $moduleRoot 'build\obj\dante_vsc_asio.dll' }
if (-not (Test-Path $Dll)) { throw "DLL non trovata: $Dll (eseguire prima scripts\build.ps1)" }
$Dll = (Resolve-Path $Dll).Path

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Servono privilegi di amministratore: riaprire PowerShell come Amministratore.'
}

& regsvr32.exe /s /n /i "$Dll"
if ($LASTEXITCODE -ne 0) { throw "regsvr32 fallito (exit $LASTEXITCODE)" }

$clsid = '{23463FA0-3DFF-423D-AE86-6F2EE4661A75}'
if (Test-Path "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\$clsid") {
    Write-Host "[dante-vsc] ASIO registrato: $Dll"
    Write-Host "[dante-vsc] CLSID $clsid ; chiave HKLM\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO"
    Write-Host '[dante-vsc] Nell''host ASIO la DLL e'' "Dante Virtual Soundcard ASIO" (canali 0..64 per direzione via DANTE_ASIO_*_CHANNELS, default 16+16; 44.1..192 kHz, default 48000; buffer potenze di due 32..2048 frame, preferito 512).'
} else {
    throw 'Registrazione non rilevata in HKLM\SOFTWARE\Classes\CLSID dopo regsvr32.'
}
