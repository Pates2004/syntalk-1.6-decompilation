#define ReleaseVersion "1.4.135"
#define VoiceClsid "{{D5A5A8B1-3B18-46E7-8BF3-59FE39F7C5CB}"
#define TokenRoot "SOFTWARE\Microsoft\Speech\Voices\Tokens\"
#define RuntimeX86 "windowsdesktop-runtime-10.0.16-win-x86.exe"
#define RuntimeX64 "windowsdesktop-runtime-10.0.16-win-x64.exe"
#define AppName "Neurosoft SynTalk SAPI 5 " + TargetArch
#define TokenKey TokenRoot + "SynTalkSapi5" + TargetArch

#if TargetArch == "x64"
  #define TokenRegistry "HKLM64"
  #define ComFile "Syntalk.Sapi5Engine.comhost.dll"
  #define ComBitness "64bit"
  #define SetupAppId "{{8F365DB3-6F2B-46AA-A263-0404B553472D}"
#else
  #define TokenRegistry "HKLM32"
  #define ComFile "Syntalk.Sapi5Engine.x86.comhost.dll"
  #define ComBitness "32bit"
  #define SetupAppId "{{39D94DFE-B297-4418-A7BA-60A6274B2B65}"
#endif

[Setup]
AppId={#SetupAppId}
AppName={#AppName}
AppVersion={#ReleaseVersion}
AppPublisher=SynTalk SAPI 5 Adapter
DefaultDirName={autopf}\SynTalk SAPI5 {#TargetArch}
DisableDirPage=yes
DisableProgramGroupPage=yes
#if TargetArch == "x64"
ArchitecturesAllowed=x64compatible and x86compatible
ArchitecturesInstallIn64BitMode=x64compatible
#else
ArchitecturesAllowed=x86compatible
#endif
PrivilegesRequired=admin
WizardStyle=modern
OutputBaseFilename=SynTalk-SAPI5-{#TargetArch}-Setup
Compression=lzma2/max
SolidCompression=yes
SetupLogging=yes
VersionInfoVersion={#ReleaseVersion}
VersionInfoDescription={#AppName}
MinVersion=10.0.17763

[Languages]
Name: "polish"; MessagesFile: "compiler:Languages\Polish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
polish.RuntimeError=Nie udało się zainstalować środowiska .NET Desktop 10 %1. Kod błędu: %2.
english.RuntimeError=Could not install the .NET 10 Desktop Runtime for %1. Error code: %2.
polish.RuntimeStatus=Instalowanie środowiska .NET Desktop 10 %1…
english.RuntimeStatus=Installing the .NET 10 Desktop Runtime for %1…
polish.SettingsShortcut=Ustawienia SynTalk SAPI 5 %1
english.SettingsShortcut=SynTalk SAPI 5 Settings %1

[Dirs]
Name: "{app}\Settings"; Permissions: users-modify
Name: "{app}\Settings\Audio"; Permissions: users-modify

[Icons]
Name: "{commonprograms}\{cm:SettingsShortcut,{#TargetArch}}"; Filename: "{app}\Panel\Syntalk.ControlPanel.exe"; WorkingDir: "{app}\Panel"

[Files]
#if TargetArch == "x64"
Source: "{#PrereqRoot}\{#RuntimeX64}"; Flags: dontcopy
#else
Source: "{#PrereqRoot}\{#RuntimeX86}"; Flags: dontcopy
#endif
Source: "{#PayloadRoot}\Common\*"; DestDir: "{app}\Common"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#PayloadRoot}\{#TargetArch}\*"; Excludes: "{#ComFile},*.manifest,*.pdb"; DestDir: "{app}\{#TargetArch}"; Flags: ignoreversion
Source: "{#PayloadRoot}\{#TargetArch}\{#ComFile}"; DestDir: "{app}\{#TargetArch}"; Flags: ignoreversion regserver {#ComBitness}
Source: "{#PayloadRoot}\Panel-{#TargetArch}\*"; DestDir: "{app}\Panel"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\packaging\Test-Voice.ps1"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{app}\Common\Syntalk.LegacyHost.exe"
Type: files; Name: "{app}\Common\Syntalk.LegacyHost.dll"
Type: files; Name: "{app}\Common\Syntalk.LegacyHost.deps.json"
Type: files; Name: "{app}\Common\Syntalk.LegacyHost.runtimeconfig.json"
Type: files; Name: "{app}\Common\runtime\SynTalk.dll"
Type: files; Name: "{app}\Common\runtime\SynTalk.ocx"
Type: files; Name: "{app}\Common\runtime\SPEECH.DLL"
Type: files; Name: "{app}\Common\runtime\MSVCRT.DLL"
Type: files; Name: "{app}\{#TargetArch}\NAudio.Core.dll"

[Registry]
Root: {#TokenRegistry}; Subkey: "{#TokenKey}"; ValueType: string; ValueName: ""; ValueData: "{#AppName}"; Flags: uninsdeletekey
Root: {#TokenRegistry}; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "CLSID"; ValueData: "{#VoiceClsid}"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "415"; ValueData: "{#AppName}"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Language"; ValueData: "415"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Gender"; ValueData: "Male"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Age"; ValueData: "Adult"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Name"; ValueData: "{#AppName}"
Root: {#TokenRegistry}; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Vendor"; ValueData: "Neurosoft"

[Code]
function HasFramework(const InstallRoot, Framework, LibraryFile: String): Boolean;
var
  RuntimeRoot: String;
  Entry: TFindRec;
begin
  Result := False;
  if InstallRoot = '' then Exit;
  RuntimeRoot := AddBackslash(InstallRoot) + 'shared\' + Framework + '\';
  if not FindFirst(RuntimeRoot + '10.0.*', Entry) then Exit;
  try
    repeat
      if (Pos('-', Entry.Name) = 0) and FileExists(RuntimeRoot + Entry.Name + '\' + LibraryFile) then
      begin
        Result := True;
        Exit;
      end;
    until not FindNext(Entry);
  finally
    FindClose(Entry);
  end;
end;

function HasRuntime(const InstallRoot: String): Boolean;
begin
  Result := HasFramework(InstallRoot, 'Microsoft.NETCore.App', 'coreclr.dll') and
    HasFramework(InstallRoot, 'Microsoft.WindowsDesktop.App', 'System.Windows.Forms.dll');
end;

function IsRuntimeInstalled(const Arch, ProgramFiles: String; RegistryRoot: Integer): Boolean;
var
  InstallRoot: String;
begin
  Result := HasRuntime(ProgramFiles + '\dotnet');
  if Result then Exit;
  if RegQueryStringValue(RegistryRoot, 'SOFTWARE\dotnet\Setup\InstalledVersions\' + Arch,
      'InstallLocation', InstallRoot) then
    Result := HasRuntime(InstallRoot);
end;

procedure EnsureRuntime(const Arch, FileName, ProgramFiles: String; RegistryRoot: Integer;
  var NeedsRestart: Boolean);
var
  ExitCode: Integer;
begin
  if IsRuntimeInstalled(Arch, ProgramFiles, RegistryRoot) then Exit;
  WizardForm.PreparingLabel.Caption := FmtMessage(CustomMessage('RuntimeStatus'), [Arch]);
  ExtractTemporaryFile(FileName);
  if not Exec(ExpandConstant('{tmp}\') + FileName, '/install /quiet /norestart', '',
      SW_HIDE, ewWaitUntilTerminated, ExitCode) then
    RaiseException(FmtMessage(CustomMessage('RuntimeError'), [Arch, IntToStr(ExitCode)]));
  if (ExitCode = 3010) or (ExitCode = 1641) then NeedsRestart := True
  else if (ExitCode <> 0) or not IsRuntimeInstalled(Arch, ProgramFiles, RegistryRoot) then
    RaiseException(FmtMessage(CustomMessage('RuntimeError'), [Arch, IntToStr(ExitCode)]));
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  try
#if TargetArch == "x64"
    EnsureRuntime('x64', '{#RuntimeX64}', ExpandConstant('{commonpf64}'), HKLM64, NeedsRestart);
#else
    EnsureRuntime('x86', '{#RuntimeX86}', ExpandConstant('{commonpf32}'), HKLM32, NeedsRestart);
#endif
  except
    Result := GetExceptionMessage;
  end;
end;
