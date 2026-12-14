; Pellic installer (Inno Setup 6). Build with:
;   ISCC.exe /DAppVersion=0.1.0.7 installer\pellic.iss
; Optional: /DExePath=<Pellic.exe> /DLicensePath=<LICENSE> /DOutputDir=<dir>
#ifndef AppVersion
  #error Pass the version with /DAppVersion=x.y.z.n
#endif
#ifndef ExePath
  #define ExePath "..\build\Pellic.exe"
#endif
#ifndef LicensePath
  #define LicensePath "..\LICENSE"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

; Keep in sync with src/core/settings.cpp (kRunValueName) and src/app.cpp (kCoordinatorClassName).
#define RunValueName "Pellic"
#define CoordinatorClass "Pellic_Coordinator_Wnd"

[Setup]
AppId={{6B0F7C0A-2E4D-4C55-9B7A-5D8E3A1F90C4}
AppName=Pellic
AppVersion={#AppVersion}
AppPublisher=Pellic
DefaultDirName={localappdata}\Programs\Pellic
DefaultGroupName=Pellic
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=Pellic-Setup-{#AppVersion}
LicenseFile={#LicensePath}
UninstallDisplayIcon={app}\Pellic.exe
VersionInfoVersion={#AppVersion}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "japanese"; MessagesFile: "compiler:Languages\Japanese.isl"

[CustomMessages]
english.SnipKeyGroup=Print Screen key:
english.SnipKeyTask=Turn off Snipping Tool's Print Screen shortcut so the key opens Pellic (Strongly Recommended)
japanese.SnipKeyGroup=PrtScr キー:
japanese.SnipKeyTask=Snipping Tool の PrtScr ショートカットを無効にして、PrtScr キーで Pellic を使う (強く推奨)

[Tasks]
Name: "autostart"; Description: "Start Pellic when Windows starts"; GroupDescription: "Startup:"; Flags: unchecked
Name: "disablesnipkey"; Description: "{cm:SnipKeyTask}"; GroupDescription: "{cm:SnipKeyGroup}"

[Files]
Source: "{#ExePath}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#LicensePath}"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Pellic"; Filename: "{app}\Pellic.exe"

[Registry]
; Same value the app writes from its own settings window, so both agree on one entry.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#RunValueName}"; ValueData: """{app}\Pellic.exe"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\Pellic.exe"; Description: "Launch Pellic"; Flags: nowait postinstall skipifsilent

; Captures (Pictures\Pellic) and settings (%LOCALAPPDATA%\Pellic) are never listed here, so the
; uninstaller leaves them in place.

[Code]
const
  WM_CLOSE = $0010;
  SnipKey = 'Control Panel\Keyboard';
  SnipValue = 'PrintScreenKeyForSnippingEnabled';
  PellicInstallerKey = 'Software\Pellic\Installer';
  SnipPrevValue = 'PrevPrintScreenKeyForSnipping';

function FindWindowByClass(ClassName: String; WindowName: LongInt): HWND;
  external 'FindWindowW@user32.dll stdcall';
function PostMessageW(hWnd: HWND; Msg: UINT; wParam: LongInt; lParam: LongInt): Integer;
  external 'PostMessageW@user32.dll stdcall';
function IsWindow(hWnd: HWND): Integer;
  external 'IsWindow@user32.dll stdcall';

{ Pellic's hidden coordinator window treats WM_CLOSE as a normal exit: it removes the tray icon,
  unhooks PrintScreen and releases every window. Returns True when no instance is left. }
function ClosePellic: Boolean;
var
  Wnd: HWND;
  Waited: Integer;
begin
  Wnd := FindWindowByClass('{#CoordinatorClass}', 0);
  if Wnd = 0 then
  begin
    Result := True;
    Exit;
  end;
  PostMessageW(Wnd, WM_CLOSE, 0, 0);
  Waited := 0;
  while (Waited < 5000) and (IsWindow(Wnd) <> 0) do
  begin
    Sleep(100);
    Waited := Waited + 100;
  end;
  Result := IsWindow(Wnd) = 0;
end;


function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not ClosePellic then
    Result := 'Pellic is still running (possibly as administrator). Exit it from the tray icon and run Setup again.';
end;

function InitializeUninstall: Boolean;
begin
  Result := ClosePellic;
  if not Result then
    MsgBox('Pellic is still running (possibly as administrator). Exit it from the tray icon and run the uninstaller again.', mbError, MB_OK);
end;

{ Keep the app's own "launch at startup" setting in step with the Run value this installer writes,
  without touching any other setting. }
procedure SetLaunchAtStartupSetting;
var
  SettingsPath: String;
  Lines: TArrayOfString;
  I, Count: Integer;
  Found: Boolean;
begin
  SettingsPath := ExpandConstant('{localappdata}\Pellic\settings.ini');
  Count := 0;
  if FileExists(SettingsPath) and LoadStringsFromFile(SettingsPath, Lines) then
    Count := GetArrayLength(Lines);
  Found := False;
  for I := 0 to Count - 1 do
    if Pos('launch_at_startup=', Trim(Lines[I])) = 1 then
    begin
      Lines[I] := 'launch_at_startup=1';
      Found := True;
    end;
  if not Found then
  begin
    SetArrayLength(Lines, Count + 1);
    Lines[Count] := 'launch_at_startup=1';
  end;
  ForceDirectories(ExtractFilePath(SettingsPath));
  SaveStringsToFile(SettingsPath, Lines, False);
end;

{ Windows' "Use the Print Screen key to open screen capture" (per user). The previous state is
  remembered so the uninstaller can put it back; a reinstall over an already disabled key keeps
  the first record. Windows may apply it only after signing out. }
procedure DisableSnippingPrintScreen;
var
  Prev: Cardinal;
begin
  if RegQueryDWordValue(HKCU, SnipKey, SnipValue, Prev) then
  begin
    if Prev = 0 then
      Exit;
    RegWriteStringValue(HKCU, PellicInstallerKey, SnipPrevValue, IntToStr(Prev));
  end
  else
    RegWriteStringValue(HKCU, PellicInstallerKey, SnipPrevValue, 'missing');
  RegWriteDWordValue(HKCU, SnipKey, SnipValue, 0);
end;

{ Undo DisableSnippingPrintScreen, unless the setting was changed again since. }
procedure RestoreSnippingPrintScreen;
var
  Prev: String;
  Cur: Cardinal;
begin
  if not RegQueryStringValue(HKCU, PellicInstallerKey, SnipPrevValue, Prev) then
    Exit;
  if RegQueryDWordValue(HKCU, SnipKey, SnipValue, Cur) and (Cur = 0) then
  begin
    if Prev = 'missing' then
      RegDeleteValue(HKCU, SnipKey, SnipValue)
    else
      RegWriteDWordValue(HKCU, SnipKey, SnipValue, StrToIntDef(Prev, 1));
  end;
  RegDeleteValue(HKCU, PellicInstallerKey, SnipPrevValue);
  RegDeleteKeyIfEmpty(HKCU, PellicInstallerKey);
  RegDeleteKeyIfEmpty(HKCU, 'Software\Pellic');
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('autostart') then
    SetLaunchAtStartupSetting;
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('disablesnipkey') then
    DisableSnippingPrintScreen;
end;

{ The app's own settings window can also create the Run value, so remove it on uninstall whenever
  it points at this installation, not only when the installer task created it. }
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  RunKey, Value: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    RunKey := 'Software\Microsoft\Windows\CurrentVersion\Run';
    if RegQueryStringValue(HKCU, RunKey, '{#RunValueName}', Value) and
       (Pos(Lowercase(ExpandConstant('{app}')), Lowercase(Value)) > 0) then
      RegDeleteValue(HKCU, RunKey, '{#RunValueName}');
    RestoreSnippingPrintScreen;
  end;
end;
