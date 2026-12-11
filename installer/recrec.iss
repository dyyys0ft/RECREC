#define AppName "recrec"
#define AppVersion "1.0.26"
#define AppPublisher "recrec"
#define AppExe "recrec.exe"

; Two builds come from this file:
;   - default: one self-contained .exe (offline, but Windows Defender scans the
;     whole file before the first run, so it takes ~20 s on a cold machine).
;   - PAYLOAD: a tiny setup.exe plus a "payload" folder next to it. The setup
;     starts instantly and the big files are copied at install time.
#ifdef PAYLOAD
#define RuntimeFlags "external deleteafterinstall"
#else
#define RuntimeFlags "deleteafterinstall"
#endif

[Setup]
AppId={{9E2C4F71-3B5A-4C2E-9D1A-7F6B8C0D2E31}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={localappdata}\Programs\recrec
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\dist\installer
#ifdef PAYLOAD
OutputBaseFilename=recrec-setup
#else
OutputBaseFilename=recrec-setup-{#AppVersion}
#endif
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
AppMutex=Local\recrec-single-instance
CloseApplications=yes
CloseApplicationsFilter={#AppExe}
RestartApplications=no
UsePreviousAppDir=yes
UsePreviousTasks=yes
UsePreviousLanguage=yes
#if FileExists("..\assets\recrec.ico")
SetupIconFile=..\assets\recrec.ico
#elif FileExists("..\assets\logo.ico")
SetupIconFile=..\assets\logo.ico
#endif

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\dist\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\Microsoft.WindowsAppRuntime.Bootstrap.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\config\settings.json"; DestDir: "{app}\config"; Flags: ignoreversion
Source: "..\dist\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
; ffmpeg is not bundled any more: transcription now extracts audio with Media
; Foundation. A local ffmpeg (if present) is still used as a fallback.
Source: "..\dist\tools\*"; DestDir: "{app}\tools"; Excludes: "ffmpeg\*,ffmpeg\**"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "..\dist\README.md"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
; Windows App Runtime prerequisite (only installed when missing).
#ifndef PAYLOAD
Source: "payload\WindowsAppRuntimeInstall-x64.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall
#endif
; In PAYLOAD mode the big files stay outside the setup and are copied from the
; "payload" folder next to it (see [Code] and [Run]).

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
; The runtime installer needs elevation, so it is launched through the shell
; (UAC) and only when the Windows App Runtime 1.7 is not registered yet.
#ifdef PAYLOAD
Filename: "{src}\payload\WindowsAppRuntimeInstall-x64.exe"; Parameters: "--quiet"; StatusMsg: "Installing Windows App Runtime..."; Flags: shellexec runhidden waituntilterminated; Check: not IsWindowsAppRuntime17Installed
#else
Filename: "{tmp}\WindowsAppRuntimeInstall-x64.exe"; Parameters: "--quiet"; StatusMsg: "Installing Windows App Runtime..."; Flags: shellexec runhidden waituntilterminated; Check: not IsWindowsAppRuntime17Installed
#endif
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait

[UninstallDelete]
Type: filesandordirs; Name: "{app}\config"
Type: filesandordirs; Name: "{app}\assets"
Type: filesandordirs; Name: "{app}\tools"

[InstallDelete]
; Remove the old Whisper engine from previous versions. RECREC now uses Hex.
Type: filesandordirs; Name: "{app}\assets\whisper"

[Code]

function IsWindowsAppRuntime17Installed(): Boolean;
var
  names: TArrayOfString;
  index: Integer;
begin
  Result := False;
  if RegGetSubkeyNames(HKCU,
      'Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppModel\Repository\Packages',
      names) then
  begin
    for index := 0 to GetArrayLength(names) - 1 do
    begin
      if Pos('Microsoft.WindowsAppRuntime.1.7_', names[index]) = 1 then
      begin
        Result := True;
        Exit;
      end;
    end;
  end;
end;













