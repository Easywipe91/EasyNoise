; EasyNoise installer (Inno Setup 6), built by the GitHub action.
; Per-user installation (no administrator needed), so EasyNoise can update itself.

#ifndef MyVersion
  #define MyVersion "0.0.0"
#endif
#ifndef SourceExe
  #define SourceExe "..\build_x64\RelWithDebInfo\EasyNoise.exe"
#endif
#ifndef OutDir
  #define OutDir "..\out"
#endif

[Setup]
AppId={{B3F7A1D2-6C48-4E19-9A5B-7D2E8C1F4A63}
AppName=EasyNoise
AppVersion={#MyVersion}
AppVerName=EasyNoise {#MyVersion}
AppPublisher=Easywipe91
AppPublisherURL=https://github.com/Easywipe91/EasyNoise
AppSupportURL=https://github.com/Easywipe91/EasyNoise/issues
DefaultDirName={localappdata}\Programs\EasyNoise
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#OutDir}
OutputBaseFilename=EasyNoise-Setup
SetupIconFile={#SourcePath}\..\app\easynoise.ico
UninstallDisplayIcon={app}\EasyNoise.exe
UninstallDisplayName=EasyNoise
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=no

[Languages]
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
de.Autostart=Mit Windows starten (im Hintergrund)
en.Autostart=Start with Windows (in the background)
de.DeleteSettings=Auch die Einstellungen von EasyNoise löschen?
en.DeleteSettings=Also delete the EasyNoise settings?

[Tasks]
Name: "autostart"; Description: "{cm:Autostart}"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "{#SourceExe}"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\EasyNoise"; Filename: "{app}\EasyNoise.exe"
Name: "{userdesktop}\EasyNoise"; Filename: "{app}\EasyNoise.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "EasyNoise"; \
  ValueData: """{app}\EasyNoise.exe"" --tray"; Tasks: autostart; Flags: uninsdeletevalue

[Run]
Filename: "{app}\EasyNoise.exe"; Description: "{cm:LaunchProgram,EasyNoise}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\EasyNoise.exe"; Parameters: "--tray"; Flags: nowait skipifnotsilent

[UninstallRun]
; closes EasyNoise and removes the autostart entry
Filename: "{app}\EasyNoise.exe"; Parameters: "--uninstall"; Flags: waituntilterminated runhidden; RunOnceId: "EasyNoiseCleanup"

[UninstallDelete]
; leftovers of the automatic updates (EasyNoise.exe.old, .new, .failed ...)
Type: filesandordirs; Name: "{app}"

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
  Exe: String;
begin
  Result := '';
  // Running already? Close it cleanly first.
  Exe := ExpandConstant('{app}\EasyNoise.exe');
  if FileExists(Exe) then
    Exec(Exe, '--quit', '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usPostUninstall) and not UninstallSilent then
    if MsgBox(CustomMessage('DeleteSettings'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      DelTree(ExpandConstant('{userappdata}\EasyNoise'), True, True, True);
end;
