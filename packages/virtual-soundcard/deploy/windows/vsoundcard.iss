; AES67 Virtual Soundcard — Installer Grafico Windows (Inno Setup 6)
; Compilare con: packages\virtual-soundcard\scripts\build-windows-installer.ps1
; (oppure ISCC.exe packages\virtual-soundcard\deploy\windows\vsoundcard.iss)

#ifndef MyAppName
  #define MyAppName "AES67 Virtual Soundcard"
#endif
#ifndef MyAppVersion
  #define MyAppVersion "1.0.0"
#endif
#ifndef MyAppPublisher
  #define MyAppPublisher "AES67 Virtual Soundcard"
#endif
#ifndef StageDir
  #define StageDir "..\..\build-win\stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\build-win\out"
#endif
#ifndef AppPort
  #define AppPort "3001"
#endif

[Setup]
AppId={{C3E9B4A1-5D28-4F76-9A12-7E4B6C8D2051}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=AES67VirtualSoundcard-Setup-{#MyAppVersion}-x64
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
UninstallDisplayName={#MyAppName}
UninstallDisplayIcon={app}\app-icon.ico
SetupIconFile=app-icon.ico
CloseApplications=yes

[Languages]
Name: "italian"; MessagesFile: "compiler:Languages\Italian.isl"

[Tasks]
Name: "desktopicon"; Description: "Crea un'icona sul Desktop"; GroupDescription: "Collegamenti:"
Name: "firewall"; Description: "Configura regole Windows Firewall LAN (UDP 9875, 5004-5020, 4440, 8700, 5353 mDNS e TCP {#AppPort} locale)"; GroupDescription: "Rete AES67 / Dante:"
Name: "autostart"; Description: "Avvia automaticamente il server locale all'accesso di Windows"; GroupDescription: "Avvio:"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort}"; WorkingDir: "{app}"; IconFilename: "{app}\app-icon.ico"
Name: "{group}\Arresta {#MyAppName}"; Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort} -Stop"; WorkingDir: "{app}"; IconFilename: "{app}\app-icon.ico"
Name: "{group}\Disinstalla {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort}"; WorkingDir: "{app}"; IconFilename: "{app}\app-icon.ico"; Tasks: desktopicon
Name: "{userstartup}\{#MyAppName}"; Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort} -NoBrowser"; WorkingDir: "{app}"; IconFilename: "{app}\app-icon.ico"; Tasks: autostart

[Run]
; Regole Windows Firewall limitate alla LAN privata/dominio e subnet locale
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - AES67 SAP (UDP 9875)"" dir=in action=allow protocol=UDP localport=9875 profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - AES67 RTP (UDP 5004-5020)"" dir=in action=allow protocol=UDP localport=5004-5020 profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - Dante ARC (UDP 4440)"" dir=in action=allow protocol=UDP localport=4440 profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - Dante ConMon (UDP 8700)"" dir=in action=allow protocol=UDP localport=8700 profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - mDNS Discovery (UDP 5353)"" dir=in action=allow protocol=UDP localport=5353 remoteip=LocalSubnet profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""AES67 Virtual Soundcard - UI (TCP {#AppPort})"" dir=in action=allow protocol=TCP localport={#AppPort} remoteip=LocalSubnet profile=private,domain"; Flags: runhidden waituntilterminated; Tasks: firewall

; Registra il driver ASIO nativo (COM in-process, CLSID + HKLM\SOFTWARE\ASIO) richiede privilegi admin (PrivilegesRequired=admin)
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\drivers\dante_vsc_asio.dll"""; StatusMsg: "Registrazione driver ASIO nativo (Dante Virtual Soundcard ASIO)..."; Flags: runhidden waituntilterminated

; Avvio immediato opzionale al termine dell'installazione
Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort}"; Description: "Avvia {#MyAppName}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
; Arresta eventuale server attivo e rimuove tutte le regole firewall create dal setup
Filename: "{sys}\regsvr32.exe"; Parameters: "/s /u ""{app}\drivers\dante_vsc_asio.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregDanteAsio"
Filename: "{sys}\wscript.exe"; Parameters: """{app}\start-vsoundcard.vbs"" -Port {#AppPort} -Stop"; Flags: runhidden waituntilterminated; RunOnceId: "StopVscServer"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - AES67 SAP (UDP 9875)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscSapRule"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - AES67 RTP (UDP 5004-5020)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscRtpRule"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - Dante ARC (UDP 4440)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscArcRule"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - Dante ConMon (UDP 8700)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscConMonRule"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - mDNS Discovery (UDP 5353)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscMdnsRule"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""AES67 Virtual Soundcard - UI (TCP {#AppPort})"""; Flags: runhidden waituntilterminated; RunOnceId: "DelVscUiRule"

[Code]
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    DataDir := ExpandConstant('{localappdata}\AES67VirtualSoundcard');
    if DirExists(DataDir) then
    begin
      if MsgBox('Vuoi eliminare anche i log e i dati locali salvati in:' + #13#10 + DataDir, mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      begin
        DelTree(DataDir, True, True, True);
      end;
    end;
  end;
end;
