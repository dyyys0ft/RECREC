#requires -Version 5.1
<#
    recrec system audio E2E: is the computer audio really saved?

      S1  system audio with a tone playing            -> tone in the whole file
      S2  tone, then system audio toggled OFF from the HUD for 3 s, then ON
                                                      -> tone, silence, tone
      S3  tone, then the playback stops (source silent) -> tone, then silence

    Every case checks the MP4 audio track (AAC 48 kHz stereo), that its length
    matches the video, the level of each second and the capture summary the app
    writes to the log (0 discontinuities).

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio-suspend.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio-suspend.ps1 -Only S1,S2
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio-suspend.ps1 -AppExe dist\recrec.exe

    WARNING: closes any running recrec instance, changes the app settings while
    it runs and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [string[]]$Only = @(),
    [switch]$KeepSettings
)

$ErrorActionPreference = 'Stop'

$Only = @($Only | ForEach-Object { $_ -split ',' } |
    ForEach-Object { $_.Trim().ToUpperInvariant() } | Where-Object { $_ })

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$projectRoot = Split-Path -Parent $scriptRoot
if (-not $AppExe) { $AppExe = Join-Path $projectRoot 'build\Release\recrec.exe' }
elseif (-not [System.IO.Path]::IsPathRooted($AppExe)) { $AppExe = Join-Path $projectRoot $AppExe }
$script:appExe = (Resolve-Path $AppExe).Path

$script:settingsPath = Join-Path $env:LOCALAPPDATA 'Recrec\settings.json'
$script:logPath = Join-Path $env:LOCALAPPDATA 'Recrec\recrec.log'
$reportDir = Join-Path $projectRoot 'test-results'
$wavDir = Join-Path $reportDir 'audio-suspend'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "audio-suspend-$stamp.txt"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:logSince = 0

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH" }
}
New-Item -ItemType Directory -Force $reportDir | Out-Null
New-Item -ItemType Directory -Force $wavDir | Out-Null

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Sus {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, IntPtr e);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int ht, uint f);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    public struct RECT { public int Left, Top, Right, Bottom; }

    public static string ClassOf(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }

    public static IntPtr FindClass(string className) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == className) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static IntPtr FindClassForProcess(uint pid, string className) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            uint owner; GetWindowThreadProcessId(h, out owner);
            if (owner == pid && ClassOf(h) == className) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@

[void][Sus]::SetProcessDPIAware()

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
function Write-Step([string]$text) {
    Write-Host ""
    Write-Host "== $text ==" -ForegroundColor Cyan
}

function Add-Result([string]$test, [string]$metric, [string]$expected, [string]$actual, [bool]$pass) {
    $null = $script:results.Add([pscustomobject]@{
        Test = $test; Metric = $metric; Expected = $expected; Actual = $actual; Pass = $pass
    })
    $tag = if ($pass) { 'PASS' } else { 'FAIL' }
    $color = if ($pass) { 'Green' } else { 'Red' }
    Write-Host ("[{0}] {1,-12} {2,-26} expected={3,-14} actual={4}" -f $tag, $test, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [Sus]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 250
    [Sus]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [Sus]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 450
}

function Get-MainElement([int]$procId) {
    $hwnd = [Sus]::FindClassForProcess([uint32]$procId, 'WinUIDesktopWin32WindowClass')
    if ($hwnd -eq [IntPtr]::Zero) { return $null }
    try { return [System.Windows.Automation.AutomationElement]::FromHandle($hwnd) } catch { return $null }
}

function Get-ButtonElement($main, [string]$pattern) {
    if (-not $main) { return $null }
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Button)
    foreach ($b in $main.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)) {
        if ($b.Current.Name -match $pattern) { return $b }
    }
    return $null
}

function ForegroundMain {
    $main = Get-MainElement $script:proc.Id
    if (-not $main) { return $null }
    $h = [IntPtr]::Zero
    try { $h = [IntPtr]$main.Current.NativeWindowHandle } catch { return $main }
    if ($h -eq [IntPtr]::Zero) { return $main }
    if ([Sus]::IsIconic($h)) { [Sus]::ShowWindow($h, 9) | Out-Null }
    [Sus]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [Sus]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 400
    return $main
}

function Click-MainButton([string]$pattern, [int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = ForegroundMain
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            try {
                $invoke = $button.GetCurrentPattern(
                    [System.Windows.Automation.InvokePattern]::Pattern)
                $invoke.Invoke()
                Start-Sleep -Milliseconds 400
                return $true
            }
            catch { }
            $r = $button.Current.BoundingRectangle
            if ($r.Width -gt 0 -and $r.Height -gt 0) {
                Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
                return $true
            }
        }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

# HUD buttons are at fixed offsets inside the HUD window.
function Click-HudButton([string]$action) {
    $hud = [Sus]::FindClass('RecrecHudWindow')
    if ($hud -eq [IntPtr]::Zero) { return $false }
    $rect = New-Object Sus+RECT
    [Sus]::GetWindowRect($hud, [ref]$rect) | Out-Null
    $x = [int](($rect.Left + $rect.Right) / 2)
    $y = switch ($action) {
        'mic'    { $rect.Top + 63 }
        'system' { $rect.Top + 101 }
        'pause'  { $rect.Top + 139 }
        'stop'   { $rect.Top + 177 }
        default  { return $false }
    }
    Click $x $y
    return $true
}

function Log-Count {
    if (-not (Test-Path $script:logPath)) { return 0 }
    return @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue).Count
}

function Wait-Log([string]$pattern, [int]$since, [int]$timeoutSec = 30) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        if (Test-Path $script:logPath) {
            $lines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue)
            if ($lines.Count -gt $since) {
                for ($i = $since; $i -lt $lines.Count; $i++) {
                    if ($lines[$i] -match $pattern) { return $lines[$i] }
                }
            }
        }
        Start-Sleep -Milliseconds 200
    }
    return $null
}

function Kill-App {
    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 900
}

function Write-TestSettings {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = 'none'      # system audio only
    $settings.systemAudio = $true
    $settings.webcamEnabled = $false
    $settings.showHud = $true           # needed to toggle audio live
    $settings.recordHud = $false
    $settings.askFileName = $false
    $settings.countdownSeconds = 0
    $settings.fps = 30
    $settings.outputHeight = 0
    ($settings | ConvertTo-Json -Compress) | Set-Content $script:settingsPath -Encoding UTF8
}

function Start-App {
    for ($attempt = 0; $attempt -lt 2; $attempt++) {
        Kill-App
        $script:proc = Start-Process -FilePath $script:appExe -PassThru
        $deadline = (Get-Date).AddSeconds(40)
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 500
            $script:proc.Refresh()
            if ($script:proc.HasExited) { break }
            $main = Get-MainElement $script:proc.Id
            if ($main -and (Get-ButtonElement $main 'Start recording|Iniciar grabaci')) { return $main }
        }
    }
    throw 'The recrec UI did not become ready'
}

function Get-Recordings {
    $folder = (Get-Content $script:settingsPath -Raw -Encoding UTF8 | ConvertFrom-Json).outputDir
    if (-not (Test-Path $folder)) { return @() }
    return @(Get-ChildItem $folder -Filter *.mp4 -File | Sort-Object LastWriteTime)
}

function Get-NewRecording([string[]]$before) {
    $new = @(Get-Recordings | Where-Object { $before -notcontains $_.FullName })
    if ($new.Count -eq 0) { return $null }
    return $new[$new.Count - 1]
}

function Start-Recording {
    $since = Log-Count
    $script:logSince = $since
    if (-not (Click-MainButton 'Start recording|Iniciar grabaci')) { throw 'Start button not found' }
    if (-not (Wait-Log 'UI: recording started|Start requested' $since 25)) { throw 'Recording did not start' }
}

function Stop-Recording {
    $since = Log-Count
    if (-not (Click-MainButton 'Stop recording|Detener grabaci')) { throw 'Stop button not found' }
    if (-not (Wait-Log 'Recorder: finalized|Recorder: finalize failed' $since 45)) { throw 'Recording did not finalize' }
    Start-Sleep -Milliseconds 900
}

function New-ToneWav([string]$path, [double]$seconds, [int]$freq = 440) {
    $sampleRate = 44100
    $count = [int]($sampleRate * $seconds)
    $stream = [System.IO.File]::Create($path)
    $writer = New-Object System.IO.BinaryWriter($stream)
    $writer.Write([char[]]'RIFF')
    $writer.Write([int](36 + $count * 2))
    $writer.Write([char[]]'WAVE')
    $writer.Write([char[]]'fmt ')
    $writer.Write([int]16)
    $writer.Write([int16]1)
    $writer.Write([int16]1)
    $writer.Write([int]$sampleRate)
    $writer.Write([int]($sampleRate * 2))
    $writer.Write([int16]2)
    $writer.Write([int16]16)
    $writer.Write([char[]]'data')
    $writer.Write([int]($count * 2))
    for ($i = 0; $i -lt $count; $i++) {
        $writer.Write([int16]([Math]::Sin(2.0 * [Math]::PI * $freq * $i / $sampleRate) * 26000))
    }
    $writer.Close()
    $stream.Close()
}

function Start-Tone([double]$seconds = 30) {
    try {
        $script:tonePath = Join-Path $env:TEMP 'recrec-tone-loop.wav'
        if (-not (Test-Path $script:tonePath)) {
            New-ToneWav $script:tonePath $seconds
        }
        $player = New-Object System.Media.SoundPlayer $script:tonePath
        $player.PlayLooping()
        return $player
    } catch { return $null }
}

function Get-Duration([string]$path) {
    # Video stream duration, not the container: the container reports the
    # longest track, so a stretched audio track would hide the A/V desync.
    $text = ((& ffprobe -v error -select_streams v:0 -show_entries stream=duration -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    if (-not $text) {
        $text = ((& ffprobe -v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    }
    $value = 0.0
    [void][double]::TryParse($text, [System.Globalization.NumberStyles]::Float,
        [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value)
    return $value
}

function Get-AudioInfo([string]$path) {
    $json = (& ffprobe -v error -select_streams a:0 -count_packets `
        -show_entries stream=codec_name,sample_rate,channels,nb_read_packets `
        -of json $path) -join "`n"
    try { $obj = $json | ConvertFrom-Json } catch { return $null }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) { return $null }
    $stream = $obj.streams[0]
    return [pscustomobject]@{
        Codec = [string]$stream.codec_name
        SampleRate = [int]$stream.sample_rate
        Channels = [int]$stream.channels
        Packets = [int]$stream.nb_read_packets
    }
}

# One RMS level (dBFS) per second of audio.
function Get-SecondLevels([string]$video, [string]$name) {
    $wav = Join-Path $wavDir "$name.wav"
    if (Test-Path $wav) { Remove-Item $wav -Force }
    & ffmpeg -v error -y -i $video -vn -ac 2 -ar 48000 -c:a pcm_s16le $wav 2>$null
    if (-not (Test-Path $wav)) { return @() }

    $levels = @()
    $output = & ffmpeg -v error -i $wav -af "asetnsamples=48000,astats=metadata=1:reset=1,ametadata=print:key=lavfi.astats.Overall.RMS_level:file=-" -f null - 2>&1
    foreach ($line in $output) {
        if ($line -match 'RMS_level=(-?[\d.]+|-inf)') {
            $value = -120.0
            if ($Matches[1] -ne '-inf') {
                [void][double]::TryParse($Matches[1], [System.Globalization.NumberStyles]::Float,
                    [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value)
            }
            $levels += $value
        }
    }
    return ,$levels
}

function Get-SessionSummary([string]$source) {
    $found = $null
    if (-not (Test-Path $script:logPath)) { return $null }
    $lines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue)
    $start = [Math]::Min($script:logSince, $lines.Count)
    for ($i = $start; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match "Audio: $source session ([\d.]+) s, (\d+) packets, (\d+) frames, (\d+) discontinuities, (\d+) gaps filled") {
            $found = [pscustomobject]@{
                Seconds = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
                Packets = [int]$Matches[2]
                Frames = [int]$Matches[3]
                Discontinuities = [int]$Matches[4]
                Gaps = [int]$Matches[5]
            }
        }
    }
    return $found
}

function Should-Run([string]$name) {
    if ($Only.Count -eq 0) { return $true }
    return ($Only -contains $name)
}

# ---------------------------------------------------------------------------
# Runner
# ---------------------------------------------------------------------------
function Run-SuspendTest {
    param(
        [string]$Name,
        [string[]]$Timeline                      # what happens while recording
    )

    Write-Step $Name
    Kill-App
    Write-TestSettings
    $script:main = Start-App
    Start-Sleep -Seconds 2
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })

    $tone = $null
    try {
        Start-Recording
        $sw = [System.Diagnostics.Stopwatch]::StartNew()

        # The script is a list of "at second -> action".
        foreach ($step in $Timeline) {
            $parts = $step -split ':', 2
            $at = [double]::Parse($parts[0], [System.Globalization.CultureInfo]::InvariantCulture)
            $action = $parts[1]
            $wait = $at - $sw.Elapsed.TotalSeconds
            if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }

            switch ($action) {
                'tone-on'   { $tone = Start-Tone 40 }
                'tone-off'  { if ($tone) { $tone.Stop(); $tone = $null } }
                'system'    {
                    if (-not (Click-HudButton 'system')) { throw 'HUD system button not found' }
                    Write-Host ("   {0:0.0}s  computer audio toggled" -f $sw.Elapsed.TotalSeconds) -ForegroundColor DarkGray
                }
            }
        }

        $wait = 9.0 - $sw.Elapsed.TotalSeconds
        if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
        Stop-Recording
    }
    finally {
        if ($tone) { $tone.Stop() }
    }

    $file = Get-NewRecording $before
    if (-not $file) { throw "$Name recording not found" }
    Write-Host "file: $($file.FullName)" -ForegroundColor DarkGray

    $audio = Get-AudioInfo $file.FullName
    $videoSeconds = Get-Duration $file.FullName
    $levels = Get-SecondLevels $file.FullName $Name
    $summary = Get-SessionSummary 'system'

    if (-not $audio) {
        Add-Result $Name 'audio stream' 'aac present' 'missing' $false
        return
    }
    Add-Result $Name 'audio codec' 'aac 48000 Hz 2 ch' `
        "$($audio.Codec) $($audio.SampleRate) $($audio.Channels)ch" `
        ($audio.Codec -eq 'aac' -and $audio.SampleRate -eq 48000 -and $audio.Channels -eq 2)
    Add-Result $Name 'audio packets' '> 0' "$($audio.Packets)" ($audio.Packets -gt 0)

    $audioSeconds = Get-Duration (Join-Path $wavDir "$Name.wav")
    $delta = [Math]::Abs($videoSeconds - $audioSeconds)
    Add-Result $Name 'audio length vs video' '<= 0.6 s' "$([Math]::Round($delta,2)) s" ($delta -le 0.6)

    Write-Host ("   per-second RMS (dB): " + (($levels | ForEach-Object { [int][Math]::Round($_) }) -join ' ')) -ForegroundColor DarkGray

    if ($summary) {
        Add-Result $Name 'capture discontinuities' '0' "$($summary.Discontinuities)" ($summary.Discontinuities -eq 0)
        Add-Result $Name 'capture seconds' '>= 8' "$([Math]::Round($summary.Seconds,1))" ($summary.Seconds -ge 8)
    }

    return [pscustomobject]@{ Name = $Name; Levels = $levels }
}

# ---------------------------------------------------------------------------
Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) { throw 'settings.json not found; run recrec once first' }

Write-Host "recrec system audio / suspend E2E" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "report: $reportText"

# Generate the tone once: writing a 30 s WAV from PowerShell takes a couple of
# seconds and would otherwise eat the first seconds of every recording.
$script:tonePath = Join-Path $env:TEMP 'recrec-tone-loop.wav'
if (-not (Test-Path $script:tonePath)) { New-ToneWav $script:tonePath 30 }

$levelsByTest = @{}
try {
    # S1 -------------------------------------------------------------------
    if (Should-Run 'S1') {
        $r = Run-SuspendTest -Name 'S1-tone' -Timeline @('0.2:tone-on')
        $l = $r.Levels
        $min = ($l[1..7] | Measure-Object -Minimum).Minimum
        Add-Result 'S1-tone' 'level seconds 1-7' '> -35 dB' "$([int][Math]::Round($min)) dB" ($min -gt -35)
    }

    # S2 -------------------------------------------------------------------
    if (Should-Run 'S2') {
        $r = Run-SuspendTest -Name 'S2-mute' -Timeline @('0.2:tone-on', '3.0:system', '6.0:system')
        $l = $r.Levels
        if ($l.Count -ge 9) {
            # 1 s sample away from both toggles so the edge of the fade does not
            # land inside the measured second.
            Add-Result 'S2-mute' 'second 1 (before)' '> -35 dB' "$([int][Math]::Round($l[1])) dB" ($l[1] -gt -35)
            Add-Result 'S2-mute' 'second 5 (muted)' '< -55 dB' "$([int][Math]::Round($l[5])) dB" ($l[5] -lt -55)
            Add-Result 'S2-mute' 'second 8 (after)' '> -35 dB' "$([int][Math]::Round($l[8])) dB" ($l[8] -gt -35)
        }
        else {
            Add-Result 'S2-mute' 'levels' '9 seconds' "$($l.Count)" $false
        }
    }

    # S3 -------------------------------------------------------------------
    if (Should-Run 'S3') {
        $r = Run-SuspendTest -Name 'S3-silence' -Timeline @('0.2:tone-on', '4.0:tone-off')
        $l = $r.Levels
        if ($l.Count -ge 8) {
            Add-Result 'S3-silence' 'second 2 (playing)' '> -35 dB' "$([int][Math]::Round($l[2])) dB" ($l[2] -gt -35)
            Add-Result 'S3-silence' 'second 6 (silent source)' '< -55 dB' "$([int][Math]::Round($l[6])) dB" ($l[6] -lt -55)
        }
        else {
            Add-Result 'S3-silence' 'levels' '8 seconds' "$($l.Count)" $false
        }
    }
}
finally {
    Kill-App
    if (-not $KeepSettings -and $script:originalSettings) {
        Set-Content $script:settingsPath $script:originalSettings -Encoding UTF8
        Write-Host "settings restored" -ForegroundColor DarkGray
    }
}

Write-Step 'Results'
$passed = @($script:results | Where-Object { $_.Pass }).Count
$failed = @($script:results | Where-Object { -not $_.Pass }).Count

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("recrec system audio / suspend report - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("")
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-12} {2,-26} expected={3,-14} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL SYSTEM AUDIO TESTS PASSED ($passed checks)" -ForegroundColor Green
} else {
    Write-Host "$failed CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"
Write-Host "wavs: $wavDir"
if ($failed -gt 0) { exit 1 }

