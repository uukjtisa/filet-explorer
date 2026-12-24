; Builds the installer: iscc installer\filet-explorer.iss
; Needs both CMake builds, scripts/build-mod.sh and scripts/build-market.sh first.
#define Version "0.2.0"
#define Root ".."

[Setup]
AppId={{6B0E0E5C-7C3E-4E0B-9E0F-5D1E4C6F2A71}
AppName=Filet-Explorer
AppVersion={#Version}
AppPublisher=Niccc2007
AppPublisherURL=https://github.com/uukjtisa/filet-explorer
AppSupportURL=https://github.com/uukjtisa/filet-explorer/issues
DefaultDirName={commonpf}\Filet-Explorer\setup
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableWelcomePage=no
AlwaysShowComponentsList=yes
LicenseFile={#Root}\LICENSE
OutputDir={#Root}\build\installer
OutputBaseFilename=Filet-Explorer-{#Version}-setup
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.22621
PrivilegesRequired=admin
CloseApplications=no
RestartApplications=no
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern dynamic
UninstallDisplayName=Filet-Explorer

[Messages]
WelcomeLabel2=This makes Windows 11's Explorer better: a home page, search that answers as you type, and tabs that move like a browser's.%n%nIt works through Windhawk, a free program that has to be on this PC already.
SelectComponentsLabel2=Pick the parts you want. You can run this again later to add one.
FinishedLabel=Filet-Explorer is on. Open a new Explorer window to see it.%n%nThe first index takes a few minutes, and search gets faster once it is done.

[Types]
Name: "custom"; Description: "Pick the parts"; Flags: iscustom

[Components]
Name: "home"; Description: "Home page, instant search and Recycle Bin"; Types: custom
Name: "explorer"; Description: "Browser-Like Explorer Tabs"; Types: custom
Name: "terminal"; Description: "Browser-Like Terminal Tabs (for Windows Terminal)"

[Files]
Source: "{#Root}\LICENSE"; DestDir: "{app}"
Source: "{#Root}\scripts\install.ps1"; DestDir: "{app}\scripts"
Source: "{#Root}\scripts\remove.ps1"; DestDir: "{app}\scripts"
Source: "{#Root}\scripts\install-market.ps1"; DestDir: "{app}\scripts"
Source: "{#Root}\build\Release\FiletExplorerIndex.exe"; DestDir: "{app}\build\Release"; Components: home
Source: "{#Root}\build\Release\FiletExplorerView.dll"; DestDir: "{app}\build\Release"; Components: home
Source: "{#Root}\build\Release\mod.dll"; DestDir: "{app}\build\Release"; Components: home
Source: "{#Root}\build\Release\mod32.dll"; DestDir: "{app}\build\Release"; Components: home
Source: "{#Root}\build32\Release\FiletExplorerView.dll"; DestDir: "{app}\build32\Release"; Components: home
Source: "{#Root}\explorer\icons\*.ico"; DestDir: "{app}\explorer\icons"; Components: home
Source: "{#Root}\explorer\mod\filet-explorer.wh.cpp"; DestDir: "{app}\explorer\mod"; Components: home
Source: "{#Root}\build\Release\explorer-browser-tabs.dll"; DestDir: "{app}\build\Release"; Components: explorer
Source: "{#Root}\publish\mods\explorer-browser-tabs.wh.cpp"; DestDir: "{app}\publish\mods"; Components: explorer
Source: "{#Root}\build\Release\terminal-browser-tabs.dll"; DestDir: "{app}\build\Release"; Components: terminal
Source: "{#Root}\publish\mods\terminal-browser-tabs.wh.cpp"; DestDir: "{app}\publish\mods"; Components: terminal

[Code]
const
  Site = 'https://windhawk.net';

function Installed(Mod_: String): Boolean;
begin
  Result := RegKeyExists(HKLM64, 'SOFTWARE\Windhawk\Engine\Mods\' + Mod_);
end;

function TerminalRuns: Boolean;
var
  Code: Integer;
begin
  Result := Exec(ExpandConstant('{cmd}'), '/c tasklist /fi "imagename eq WindowsTerminal.exe" | find /i "WindowsTerminal.exe" >nul', '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

function InitializeSetup: Boolean;
var
  Code: Integer;
begin
  Result := RegKeyExists(HKLM64, 'SOFTWARE\Windhawk\Engine');
  if not Result then
    if SuppressibleMsgBox('Filet-Explorer works through Windhawk, which isn''t on this PC yet.' + #13#10#13#10 +
        'Install Windhawk, then run this again. Open its website now?', mbConfirmation, MB_YESNO, IDNO) = IDYES then
      ShellExecAsOriginalUser('open', Site, '', '', SW_SHOWNORMAL, ewNoWait, Code);
end;

function NextButtonClick(Page: Integer): Boolean;
begin
  Result := True;
  if (Page = wpSelectComponents) and WizardIsComponentSelected('terminal') and TerminalRuns then
  begin
    SuppressibleMsgBox('Windows Terminal is open. Close it first, then press Next again.' + #13#10#13#10 +
      'Closing it ends whatever is running in its tabs. To leave it open, untick Terminal tabs.', mbInformation, MB_OK, IDOK);
    Result := False;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if WizardIsComponentSelected('terminal') and TerminalRuns then
    Result := 'Windows Terminal is open. Close it and try again, or leave out Terminal tabs.';
end;

{ The account that started this, even when another one gave the permission. }
function UserSid: String;
var
  Lines: TArrayOfString;
  Name: String;
  Code: Integer;
begin
  Result := '';
  Name := ExpandConstant('{commonappdata}\filet-explorer-user.txt');
  DeleteFile(Name);
  if ExecAsOriginalUser(ExpandConstant('{sysnative}\WindowsPowerShell\v1.0\powershell.exe'),
      '-NoProfile -Command "[IO.File]::WriteAllText(''' + Name + ''', [Security.Principal.WindowsIdentity]::GetCurrent().User.Value)"',
      '', SW_HIDE, ewWaitUntilTerminated, Code) and LoadStringsFromFile(Name, Lines) and (GetArrayLength(Lines) > 0) then
    if Pos('S-1-', Lines[0]) = 1 then
      Result := Trim(Lines[0]);
  DeleteFile(Name);
end;

function Script(Name, Args: String): Boolean;
var
  Code: Integer;
begin
  Result := Exec(ExpandConstant('{sysnative}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\scripts\') + Name + '" ' + Args,
    '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
  Log(Name + ' ' + Args + ': ' + IntToStr(Code));
end;

procedure CurStepChanged(Step: TSetupStep);
var
  Bad, Sid, Out_: String;
begin
  if Step <> ssPostInstall then
    exit;
  Out_ := ' -Log "' + ExpandConstant('{app}\setup.log') + '"';
  if WizardIsComponentSelected('home') then
  begin
    Sid := UserSid;
    if Sid <> '' then
      Sid := '-UserSid ' + Sid;
    if not Script('install.ps1', Sid + Out_) then
      Bad := Bad + #13#10 + '- Home page and search';
  end;
  if WizardIsComponentSelected('explorer') and not Script('install-market.ps1', '-Id explorer-browser-tabs' + Out_) then
    Bad := Bad + #13#10 + '- Explorer tabs';
  if WizardIsComponentSelected('terminal') and not Script('install-market.ps1', '-Id terminal-browser-tabs' + Out_) then
    Bad := Bad + #13#10 + '- Terminal tabs';
  if Bad <> '' then
    SuppressibleMsgBox('These parts couldn''t be installed:' + Bad + #13#10#13#10 + 'What went wrong is in ' + ExpandConstant('{app}\setup.log'), mbError, MB_OK, IDOK);
end;

function InitializeUninstall: Boolean;
begin
  Result := True;
  if Installed('terminal-browser-tabs') and TerminalRuns then
  begin
    SuppressibleMsgBox('Windows Terminal is open. Close it first, then uninstall again.' + #13#10#13#10 +
      'Closing it ends whatever is running in its tabs.', mbInformation, MB_OK, IDOK);
    Result := False;
  end;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step <> usUninstall then
    exit;
  Script('install-market.ps1', '-Id terminal-browser-tabs -Remove');
  Script('install-market.ps1', '-Id explorer-browser-tabs -Remove');
  Script('remove.ps1', '-FromSetup');
end;

[UninstallDelete]
Type: files; Name: "{app}\setup.log"
Type: dirifempty; Name: "{commonpf}\Filet-Explorer"
