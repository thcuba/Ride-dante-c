<#
.SYNOPSIS
    Disinstalla il modulo Dante Virtual Soundcard: deregistra la DLL ASIO e
    rimuove il dispositivo WDM ROOT\DanteVirtualSoundcard.

.DESCRIPTION
    Richiede privilegi di amministratore. E'' idempotente: segnala e prosegue se
    una delle due parti non e' installata.

.PARAMETER DevCon
    Percorso di devcon.exe (opzionale). In mancanza si usa pnputil.
#>
[CmdletBinding()]
param([string]$DevCon)

$ErrorActionPreference = 'Continue'
$moduleRoot = Split-Path -Parent $PSScriptRoot
$dll = Join-Path $moduleRoot 'build\obj\dante_vsc_asio.dll'
$hwid = 'ROOT\DanteVirtualSoundcard'

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Servono privilegi di amministratore: riaprire PowerShell come Amministratore.'
}

# 1. ASIO COM
if (Test-Path $dll) {
    & regsvr32.exe /s /u /n "$((Resolve-Path $dll).Path)"
    Write-Host "[dante-vsc] ASIO: regsvr32 /u eseguito (exit $LASTEXITCODE)"
} else {
    Write-Host "[dante-vsc] ASIO: DLL non presente in $dll, rimozione chiavi non eseguibile senza binario."
}
$clsid = '{23463FA0-3DFF-423D-AE86-6F2EE4661A75}'
Remove-Item -Path "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\$clsid" -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item -Path 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\ASIO\Dante Virtual Soundcard ASIO' -Force -ErrorAction SilentlyContinue

# 2. Dispositivo WDM
if (-not $DevCon) {
    $cmd = Get-Command devcon.exe -ErrorAction SilentlyContinue
    if ($cmd) { $DevCon = $cmd.Source }
    elseif ($env:WDK_DIR) {
        $found = Get-ChildItem $env:WDK_DIR -Recurse -Filter devcon.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $DevCon = $found.FullName }
    }
}
if ($DevCon -and (Test-Path $DevCon)) {
    & $DevCon remove $hwid
    Write-Host "[dante-vsc] WDM: devcon remove $hwid (exit $LASTEXITCODE)"
} else {
    & pnputil.exe /remove-device $hwid 2>$null
    & pnputil.exe /delete-driver dante_vsc_wdm.inf /uninstall /force 2>$null
    Write-Host '[dante-vsc] WDM: rimozione via pnputil eseguita'
}
Write-Host '[dante-vsc] Disinstallazione completata.'
