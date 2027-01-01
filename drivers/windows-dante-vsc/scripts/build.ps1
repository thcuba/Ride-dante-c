<#
.SYNOPSIS
    Compila il modulo esterno Dante Virtual Soundcard (ASIO 2.3 DLL + driver WDM/PortCls WaveRT).

.DESCRIPTION
    Produce:
      build\obj\dante_vsc_asio.dll   driver ASIO (IASIO, COM, trasporto AES67/Dante in user mode)
      build\obj\test_core.exe        test unitari del core audio
      build\obj\test_asio_host.exe   test dell'host ASIO (carica la DLL e simula un host)
      build\wdm\dante_vsc_wdm.sys    driver WDM derivato da Microsoft SysVAD (MS-PL) + trasporto RTP/WSK (dante_transport.cpp)
      build\wdm\dante_vsc_wdm.inf    INF predisposto per la firma (release\amd64)
      build\wdm\*.cat                catalogo non firmato generato da Inf2Cat (solo verifica)

    Richiede Visual Studio Build Tools (MSVC x64) e Windows Driver Kit 10.0.26100 (o superiore).
    Il WDK puo' essere indicato con -WdkDir (radice dello SDK WDK, es. C:\Program Files (x86)\Windows Kits\10)
    oppure tramite la variabile d'ambiente WDK_DIR; in mancanza si tenta il path standard.

.PARAMETER WdkDir
    Cartella che contiene Include\10.0.26100.0\km, Lib\10.0.26100.0\km\x64, Include\wdf\kmdf\1.15 e bin\.

.PARAMETER Configuration
    Release (default, /O2) o Debug (/Od /Zi).

.PARAMETER SkipKernel
    Non compila il driver WDM (solo ASIO DLL e test).

.PARAMETER RunTests
    Esegue i test dopo la build.

.EXAMPLE
    .\scripts\build.ps1 -RunTests
#>
[CmdletBinding()]
param(
    [string]$WdkDir = $env:WDK_DIR,
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    [switch]$SkipKernel,
    [switch]$RunTests
)

$ErrorActionPreference = 'Stop'
$moduleRoot = Split-Path -Parent $PSScriptRoot
$buildRoot  = Join-Path $moduleRoot 'build'
$objDir     = Join-Path $buildRoot 'obj'
$wdmDir     = Join-Path $buildRoot 'wdm'
$srcDir     = Join-Path $moduleRoot 'src'
New-Item -ItemType Directory -Force -Path $objDir, $wdmDir | Out-Null

function Find-VcVars {
    $candidates = @()
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($inst) { $candidates += (Join-Path $inst 'VC\Auxiliary\Build\vcvars64.bat') }
    }
    if ($env:VSINSTALLDIR) { $candidates += (Join-Path $env:VSINSTALLDIR 'VC\Auxiliary\Build\vcvars64.bat') }
    $candidates += (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat')
    $candidates += (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat')
    foreach ($c in $candidates) { if ($c -and (Test-Path $c)) { return $c } }
    throw 'vcvars64.bat non trovato: installare Visual Studio Build Tools con il carico C++ x64.'
}

function Invoke-DevCmd {
    param([string]$VcVars, [string]$Commands)
    # Tutto in un unico cmd.exe: l'ambiente impostato da vcvars64.bat non sopravvive al processo.
    $tmp = Join-Path $env:TEMP ("dante_vsc_build_{0}.cmd" -f [Guid]::NewGuid().ToString('N'))
    $body = "@echo off`r`ncall `"$VcVars`" >nul 2>&1`r`nif errorlevel 1 exit /b 1`r`n$Commands`r`n"
    [IO.File]::WriteAllText($tmp, $body, [Text.Encoding]::ASCII)
    try {
        & $env:ComSpec /c "`"$tmp`""
        if ($LASTEXITCODE -ne 0) { throw "Comando di build fallito (exit $LASTEXITCODE)" }
    } finally { Remove-Item $tmp -Force -ErrorAction SilentlyContinue }
}

$vcvars = Find-VcVars
Write-Host "[dante-vsc] Visual Studio: $vcvars"

# ---------------------------------------------------------------------------
# 1. ASIO DLL + test (user mode)
# ---------------------------------------------------------------------------
$opt = if ($Configuration -eq 'Debug') { '/Od /Zi /D_DEBUG' } else { '/O2' }
$asioCmd = @"
cd /d "$moduleRoot"
cl /nologo /W3 /EHsc /std:c++17 /DNOMINMAX /DUNICODE /D_UNICODE /D_USRDLL /DASIODLL $opt /Fo"$objDir\\" src\core\audio_core.cpp src\asio\asio_backend.cpp src\asio\dante_asio.cpp /link /DLL /DEF:src\asio\dante_vsc_asio.def /SUBSYSTEM:WINDOWS /OUT:"$objDir\dante_vsc_asio.dll" winmm.lib ws2_32.lib ole32.lib advapi32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /EHsc /std:c++17 /DNOMINMAX $opt /Fo"$objDir\\" tests\test_core.cpp src\core\audio_core.cpp src\asio\asio_backend.cpp /link /SUBSYSTEM:CONSOLE /OUT:"$objDir\test_core.exe" ws2_32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /EHsc /std:c++17 /DNOMINMAX $opt /Fo"$objDir\\" tests\test_asio_host.cpp /link /SUBSYSTEM:CONSOLE /OUT:"$objDir\test_asio_host.exe" user32.lib
if errorlevel 1 exit /b 1
"@
Write-Host '[dante-vsc] Compilazione ASIO DLL e test...'
Invoke-DevCmd -VcVars $vcvars -Commands $asioCmd
Write-Host "[dante-vsc] OK: $objDir\dante_vsc_asio.dll"

# ---------------------------------------------------------------------------
# 2. Driver WDM kernel (PortCls/WaveRT + KMDF entry point)
# ---------------------------------------------------------------------------
if (-not $SkipKernel) {
    if (-not $WdkDir) {
        foreach ($root in @((Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'), 'C:\Program Files (x86)\Windows Kits\10')) {
            if ($root -and (Test-Path (Join-Path $root 'Include\10.0.26100.0\km\portcls.h'))) { $WdkDir = $root; break }
        }
    }
    if (-not $WdkDir) {
        throw 'WDK non trovato. Passare -WdkDir <radice WDK> oppure impostare WDK_DIR (include/km, include/wdf/kmdf, lib/km/x64, bin).'
    }
    $kmVer = '10.0.26100.0'
    $kmInc = Join-Path $WdkDir "Include\$kmVer\km"
    $kmLib = Join-Path $WdkDir "Lib\$kmVer\km\x64"
    $wdfInc = Join-Path $WdkDir 'Include\wdf\kmdf\1.15'
    $wdfLib = Join-Path $WdkDir 'Lib\wdf\kmdf\x64\1.15'
    $sharedInc = $null
    foreach ($cand in @($WdkDir, 'C:\Program Files (x86)\Windows Kits\10')) {
        $s = Join-Path $cand "Include\$kmVer\shared"
        if ($cand -and (Test-Path (Join-Path $s 'ks.h')) -and (Test-Path (Join-Path $s 'ws2def.h'))) { $sharedInc = $s; break }
    }
    foreach ($p in @($kmInc, $kmLib, $wdfInc, $wdfLib)) {
        if (-not (Test-Path $p)) { throw "WDK incompleto: manca $p" }
    }
    if (-not $sharedInc) { throw "Header condivisi ks.h/ws2def.h non trovati (serve il Windows SDK $kmVer oltre al WDK)" }
    # uuid.lib (NPI_WSK_INTERFACE_ID) sta nelle librerie um del Windows SDK
    $uuidLib = $null
    foreach ($cand in @($WdkDir, 'C:\Program Files (x86)\Windows Kits\10')) {
        if (-not $cand) { continue }
        $u = Join-Path $cand "Lib\$kmVer\um\x64\uuid.lib"
        if (Test-Path $u) { $uuidLib = $u; break }
    }
    if (-not $uuidLib) { throw "uuid.lib non trovata (serve il Windows SDK $kmVer oltre al WDK)" }

    # Sorgenti: base SysVAD (adattata, senza sideband/savedata/tonegenerator) + trasporto RTP WSK.
    $wdmSources = @(
        'src\wdm\adapter.cpp',
        'src\wdm\basetopo.cpp',
        'src\wdm\common.cpp',
        'src\wdm\hw.cpp',
        'src\wdm\kshelper.cpp',
        'src\wdm\dante_transport.cpp',
        'src\wdm\EndpointsCommon\AudioModuleHelper.cpp',
        'src\wdm\EndpointsCommon\MiniportAudioEngineNode.cpp',
        'src\wdm\EndpointsCommon\MiniportStreamAudioEngineNode.cpp',
        'src\wdm\EndpointsCommon\mintopo.cpp',
        'src\wdm\EndpointsCommon\minwavert.cpp',
        'src\wdm\EndpointsCommon\minwavertstream.cpp',
        'src\wdm\EndpointsCommon\NewDelete.cpp',
        'src\wdm\EndpointsCommon\speakertopo.cpp',
        'src\wdm\TabletAudioSample\micintopo.cpp'
    ) -join ' '
    $kopt = if ($Configuration -eq 'Debug') { '/Od /Zi' } else { '/O2' }
    $wdmCmd = @"
cd /d "$moduleRoot"
cl /nologo /c /kernel /W3 $kopt /D_AMD64_ /D_WIN32 /DUNICODE /D_UNICODE /DPC_IMPLEMENTATION /D_USE_WAVERT_ /D_NEW_DELETE_OPERATORS_ /DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP /I "$kmInc" /I "$sharedInc" /I "$wdfInc" /I "$kmInc\crt" /I "$srcDir\wdm" /I "$srcDir\wdm\EndpointsCommon" /I "$srcDir\wdm\TabletAudioSample" /Fo"$wdmDir\\" $wdmSources
if errorlevel 1 exit /b 1
rc /nologo /r /I "$kmInc" /I "$sharedInc" /fo "$wdmDir\TabletAudioSample.res" src\wdm\TabletAudioSample\TabletAudioSample.rc
if errorlevel 1 exit /b 1
link /nologo /DRIVER /SUBSYSTEM:NATIVE /ENTRY:GsDriverEntry /LIBPATH:"$kmLib" /LIBPATH:"$wdfLib" /OUT:"$wdmDir\dante_vsc_wdm.sys" /MAP:"$wdmDir\dante_vsc_wdm.map" "$wdmDir\adapter.obj" "$wdmDir\basetopo.obj" "$wdmDir\common.obj" "$wdmDir\hw.obj" "$wdmDir\kshelper.obj" "$wdmDir\dante_transport.obj" "$wdmDir\AudioModuleHelper.obj" "$wdmDir\MiniportAudioEngineNode.obj" "$wdmDir\MiniportStreamAudioEngineNode.obj" "$wdmDir\mintopo.obj" "$wdmDir\minwavert.obj" "$wdmDir\minwavertstream.obj" "$wdmDir\NewDelete.obj" "$wdmDir\speakertopo.obj" "$wdmDir\micintopo.obj" "$wdmDir\TabletAudioSample.res" portcls.lib stdunk.lib ksguid.lib wdmguid.lib libcntpr.lib ntoskrnl.lib ntstrsafe.lib BufferOverflowK.lib wdfdriverentry.lib wdfldr.lib wdm.lib hal.lib wmilib.lib netio.lib "$uuidLib"
if errorlevel 1 exit /b 1
"@
    Write-Host '[dante-vsc] Compilazione driver WDM (kernel)...'
    Invoke-DevCmd -VcVars $vcvars -Commands $wdmCmd
    Write-Host "[dante-vsc] OK: $wdmDir\dante_vsc_wdm.sys"

    # -----------------------------------------------------------------------
    # 3. INF: copia, stampa ($ARCH$/$KMDFVERSION$) e verifica
    # -----------------------------------------------------------------------
    $infStaged = Join-Path $wdmDir 'dante_vsc_wdm.inf'
    Copy-Item (Join-Path $srcDir 'wdm\dante_vsc_wdm.inf') $infStaged -Force
    $stampinf = Join-Path $WdkDir "bin\$kmVer\x64\stampinf.exe"
    if (-not (Test-Path $stampinf)) {
        $found = Get-ChildItem (Join-Path $WdkDir 'bin') -Recurse -Filter stampinf.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $stampinf = $found.FullName }
    }
    if (Test-Path $stampinf) {
        $today = (Get-Date).ToString('MM/dd/yyyy')
        & $stampinf -f $infStaged -a amd64 -d $today -v '1.0.0.0' -k '1.15' | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'stampinf fallito' }
        Write-Host "[dante-vsc] INF predisposto: $infStaged"
    } else { Write-Warning 'stampinf.exe non presente nel WDK: l''INF resta con i segnaposto $ARCH$/$KMDFVERSION$.' }

    $infverif = Get-ChildItem (Join-Path $WdkDir 'tools') -Recurse -Filter infverif.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($infverif -and (Test-Path $stampinf)) {
        $out = & $infverif.FullName /w $infStaged 2>&1
        if ($LASTEXITCODE -ne 0) { $out | ForEach-Object { Write-Warning $_ }; throw 'infverif ha segnalato errori nell''INF' }
        Write-Host '[dante-vsc] infverif: OK'
    }

    $inf2cat = Get-ChildItem (Join-Path $WdkDir 'bin') -Recurse -Filter Inf2Cat.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($inf2cat -and (Test-Path $stampinf)) {
        # Inf2Cat richiede il path in stile Windows e gira anche senza certificato: genera un .cat NON firmato.
        $p = Start-Process -FilePath $inf2cat.FullName -ArgumentList "/driver:$wdmDir", '/os:10_X64' -NoNewWindow -Wait -PassThru
        if ($p.ExitCode -eq 0) { Write-Host "[dante-vsc] Catalogo non firmato: $wdmDir\dante_vsc_wdm.cat (da firmare con signtool)" }
        else { Write-Warning "Inf2Cat exit $($p.ExitCode): catalogo non generato" }
    }
}

# ---------------------------------------------------------------------------
# 4. Test
# ---------------------------------------------------------------------------
if ($RunTests) {
    Write-Host '[dante-vsc] Esecuzione test...'
    # Eventuali variabili DANTE_ASIO_* dell'ambiente non devono influenzare i test del driver.
    $savedEnv = @{}
    Get-ChildItem Env: | Where-Object { $_.Name -like 'DANTE_ASIO_*' } | ForEach-Object { $savedEnv[$_.Name] = $_.Value; Remove-Item "Env:$($_.Name)" }
    # Il driver, senza DANTE_ASIO_CONFIG, legge %LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json
    # (file scritto da una Virtual Soundcard in esecuzione): puntiamo a un file inesistente
    # per forzare i default loopback e rendere il test indipendente dallo stato della macchina.
    $isolatedConfig = Join-Path $env:TEMP ("dante_vsc_test_" + [guid]::NewGuid().ToString('N') + ".json")
    try {
        $env:DANTE_ASIO_CONFIG = $isolatedConfig
        & "$objDir\test_core.exe"; if ($LASTEXITCODE -ne 0) { throw 'test_core fallito' }
        # Default loopback (nessun file): formato Int32.
        & "$objDir\test_asio_host.exe" "$objDir\dante_vsc_asio.dll"; if ($LASTEXITCODE -ne 0) { throw 'test_asio_host fallito (default)' }
        # Ogni formato PCM dichiarato dalla DLL deve essere gestito dall'host con il layout corretto.
        foreach ($fmt in @('int16', 'int24', 'int32', 'float32')) {
            Set-Content -LiteralPath $isolatedConfig -Value ('{"format":"' + $fmt + '"}') -Encoding ASCII
            & "$objDir\test_asio_host.exe" "$objDir\dante_vsc_asio.dll"; if ($LASTEXITCODE -ne 0) { throw "test_asio_host fallito (format=$fmt)" }
        }
    } finally {
        Remove-Item "Env:DANTE_ASIO_CONFIG" -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $isolatedConfig -ErrorAction SilentlyContinue
        foreach ($k in $savedEnv.Keys) { Set-Item "Env:$k" $savedEnv[$k] }
    }
    Write-Host '[dante-vsc] Tutti i test sono passati.'
}
Write-Host '[dante-vsc] Build completata.'
