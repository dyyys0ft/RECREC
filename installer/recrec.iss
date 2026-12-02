#define AppName "recrec"
#define AppVersion "1.0.14"
#define AppPublisher "recrec"
#define AppExe "recrec.exe"

; Two builds come from this file:
;   - default: one self-contained .exe (offline, but Windows Defender scans the
;     whole file before the first run, so it takes ~20 s on a cold machine).
;   - PAYLOAD: a tiny setup.exe plus a "payload" folder next to it. The setup
;     starts instantly and the big files are copied at install time.
#ifdef PAYLOAD
#define WhisperFlags "external ignoreversion recursesubdirs createallsubdirs"
#define RuntimeFlags "external deleteafterinstall"
#else
#define WhisperFlags "ignoreversion recursesubdirs createallsubdirs"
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

[CustomMessages]
spanish.OptionalGroup=Componentes opcionales
english.OptionalGroup=Optional components
spanish.WhisperTask=Transcripción local con Whisper: convierte el audio en texto (66 MB)
english.WhisperTask=Local transcription with Whisper: turns audio into text (66 MB)

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "whisper"; Description: "{cm:WhisperTask}"; GroupDescription: "{cm:OptionalGroup}"

[Files]
Source: "..\dist\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\Microsoft.WindowsAppRuntime.Bootstrap.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\config\settings.json"; DestDir: "{app}\config"; Flags: ignoreversion
Source: "..\dist\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
; ffmpeg is not bundled any more: transcription now extracts audio with Media
; Foundation. A local ffmpeg (if present) is still used as a fallback.
Source: "..\dist\tools\*"; DestDir: "{app}\tools"; Excludes: "ffmpeg\*,ffmpeg\**"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "..\dist\README.md"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
; Whisper is optional: only copied when the task is ticked. Without it the
; app shows "Audio to text" disabled.
#ifndef PAYLOAD
Source: "payload\whisper\*"; DestDir: "{app}\assets\whisper"; Flags: ignoreversion recursesubdirs createallsubdirs; Tasks: whisper
; Windows App Runtime prerequisite (only installed when missing).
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
; Upgrading with the Whisper task unticked removes the engine installed by a
; previous version, so the app goes back to "Audio to text" disabled.
Type: filesandordirs; Name: "{app}\assets\whisper"; Check: IsWhisperDisabled

[Code]
function IsWhisperDisabled(): Boolean;
begin
  Result := not WizardIsTaskSelected('whisper');
end;

#ifdef PAYLOAD
// The payload build keeps whisper outside the setup; copy it here so the
// installer stays tiny (and Windows Defender does not scan 130 MB to start).
procedure CopyWhisperPayload();
var
  source, target: String;
  rec: TFindRec;
  copied: Integer;
begin
  source := ExpandConstant('{src}\payload\whisper');
  target := ExpandConstant('{app}\assets\whisper');
  Log('Payload: copying whisper from ' + source);
  if not DirExists(source) then
  begin
    Log('Payload: whisper folder not found');
    Exit;
  end;

  ForceDirectories(target);
  copied := 0;
  if FindFirst(source + '\*', rec) then
  begin
    try
      repeat
        if (rec.Attributes and FILE_ATTRIBUTE_DIRECTORY) = 0 then
        begin
          if CopyFile(source + '\' + rec.Name, target + '\' + rec.Name, False) then
            Inc(copied);
        end;
      until not FindNext(rec);
    finally
      FindClose(rec);
    end;
  end;
  Log('Payload: copied ' + IntToStr(copied) + ' whisper files');
end;
#endif

procedure CurStepChanged(CurStep: TSetupStep);
begin
#ifdef PAYLOAD
  if CurStep = ssInstall then
  begin
    if WizardIsTaskSelected('whisper') then
      CopyWhisperPayload();
  end;
#endif
end;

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




















