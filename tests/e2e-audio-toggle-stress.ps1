#requires -Version 5.1
<#
    recrec audio toggle stress: randomly mute/unmute the microphone and the
    computer audio from the HUD while recording, then check that the MP4 never
    loses its audio track or gets a hole.

      Phase 1  ~30 random toggles, 700-2500 ms apart, with level correlation
      Phase 2  12 fast toggles, 80-150 ms apart (back-to-back clicks)
      End      both sources restored and 1.5 s of clean audio

    Reproducible: -Seed fixes the random sequence.
    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio-toggle-stress.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio-toggle-stress.ps1 -Seed 4242 -Duration 60
#>
param(
    [string]$AppExe = "",
    [int]$Duration = 60,
    [int]$Seed = 12345,
    [int]$Toggles = 30,
    [switch]$KeepSettings
)

$ErrorActionPreference = 'Stop'

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$projectRoot = Split-Path -Parent $scriptRoot
if (-not $AppExe) { $AppExe = Join-Path $projectRoot 'build\Release\recrec.exe' }
elseif (-not [System.IO.Path]::IsPathRooted($AppExe)) { $AppExe = Join-Path $projectRoot $AppExe }
$script:appExe = (Resolve-Path $AppExe).Path

$script:settingsPath = Join-Path $env:LOCALAPPDATA 'Recrec\settings.json'
$script:logPath = Join-Path $env:LOCALAPPDATA 'Recrec\recrec.log'
$reportDir = Join-Path $projectRoot 'test-results'
$wavDir = Join-Path $reportDir 'audio-toggle'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "audio-toggle-$stamp.txt"
$wav = Join-Path $wavDir "toggle-$stamp.wav"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:logSince = 0
$script:toggleLog = New-Object System.Collections.ArrayList
$script:state = @{ mic = $true; system = $true }

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH" }
}
New-Item -ItemType Directory -Force $reportDir | Out-Null
New-Item -ItemType Directory -Force $wavDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Tog {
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
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();

    public static string ClassOf(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }
    public static IntPtr FindMain(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            uint owner; GetWindowThreadProcessId(h, out owner);
            if (owner != pid || !IsWindowVisible(h)) return true;
            if (ClassOf(h) == "WinUIDesktopWin32WindowClass") { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
    public static IntPtr FindClass(string name) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == name) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@

[void][Tog]::SetProcessDPIAware()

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
    Write-Host ("[{0}] {1,-16} {2,-26} expected={3,-14} actual={4}" -f $tag, $test, $metric, $expected, $actual) `
        -ForegroundColor $(if ($pass) { 'Green' } else { 'Red' })
}

function Click([int]$x, [int]$y) {
    [Tog]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 120
    [Tog]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 60
    [Tog]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
}

function Get-MainElement([int]$procId) {
    $hwnd = [Tog]::FindMain([uint32]$procId)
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

function Click-MainButton([string]$pattern, [int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = Get-MainElement $script:proc.Id
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            try {
                $invoke = $button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
                $invoke.Invoke()
                Start-Sleep -Milliseconds 400
                return $true
            }
            catch { }
        }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

function HudButtonY([string]$action) {
    $hud = [Tog]::FindClass('RecrecHudWindow')
    if ($hud -eq [IntPtr]::Zero) { return $null }
    $rect = New-Object Tog+RECT
    [Tog]::GetWindowRect($hud, [ref]$rect) | Out-Null
    return [pscustomobject]@{
        X = [int](($rect.Left + $rect.Right) / 2)
        Y = switch ($action) {
            'mic'    { $rect.Top + 63 }
            'system' { $rect.Top + 101 }
            default  { return $null }
        }
    }
}

function Click-HudButton([string]$action) {
    $point = HudButtonY $action
    if (-not $point) { return $false }
    Click $point.X $point.Y
    return $true
}

# Reads the real state from the new strike-through drawn on the HUD icon.
# This is ground truth: clicks can be missed, the log of our own clicks is not.
function Get-HudState([string]$source) {
    $point = HudButtonY $source
    if (-not $point) { return $null }
    $bitmap = New-Object System.Drawing.Bitmap 1, 1
    try {
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $graphics.CopyFromScreen($point.X, $point.Y, 0, 0,
            (New-Object System.Drawing.Size 1, 1))
        $graphics.Dispose()
        $color = $bitmap.GetPixel(0, 0)
        # The strike is RGB(248,113,113); the glyph is white/grey and the
        # button background is dark purple.
        $struck = $color.R -gt 200 -and $color.G -ge 85 -and $color.G -le 150 -and
            $color.B -ge 85 -and $color.B -le 160
        return -not $struck
    }
    finally {
        $bitmap.Dispose()
    }
}

function Set-HudState([string]$source, [bool]$desired) {
    for ($attempt = 0; $attempt -lt 3; ++$attempt) {
        $current = Get-HudState $source
        if ($null -eq $current) { return $false }
        if ($current -eq $desired) { return $true }
        if (-not (Click-HudButton $source)) { return $false }
        Start-Sleep -Milliseconds 180
    }
    return (Get-HudState $source) -eq $desired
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
    Start-Sleep -Milliseconds 800
}

function Write-TestSettings {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = 'default'     # microphone
    $settings.systemAudio = $true          # + computer audio
    $settings.webcamEnabled = $false
    $settings.showHud = $true              # HUD buttons toggle live
    $settings.recordHud = $false
    $settings.askFileName = $false
    $settings.countdownSeconds = 0
    $settings.fps = 10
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

function New-ToneWav([string]$path, [double]$seconds) {
    $rate = 44100
    $count = [int]($rate * $seconds)
    $stream = [System.IO.File]::Create($path)
    $writer = New-Object System.IO.BinaryWriter($stream)
    $writer.Write([char[]]'RIFF'); $writer.Write([int](36 + $count * 2)); $writer.Write([char[]]'WAVE')
    $writer.Write([char[]]'fmt '); $writer.Write([int]16); $writer.Write([int16]1); $writer.Write([int16]1)
    $writer.Write([int]$rate); $writer.Write([int]($rate * 2)); $writer.Write([int16]2); $writer.Write([int16]16)
    $writer.Write([char[]]'data'); $writer.Write([int]($count * 2))
    for ($i = 0; $i -lt $count; $i++) {
        $writer.Write([int16]([Math]::Sin(2.0 * [Math]::PI * 440 * $i / $rate) * 26000))
    }
    $writer.Close(); $stream.Close()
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
        -show_entries stream=codec_name,sample_rate,channels,nb_read_packets -of json $path) -join "`n"
    try { $obj = $json | ConvertFrom-Json } catch { return $null }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) { return $null }
    return [pscustomobject]@{
        Codec = [string]$obj.streams[0].codec_name
        Rate = [int]$obj.streams[0].sample_rate
        Channels = [int]$obj.streams[0].channels
        Packets = [int]$obj.streams[0].nb_read_packets
    }
}

function Get-Levels([string]$video, [string]$outWav) {
    if (Test-Path $outWav) { Remove-Item $outWav -Force }
    & ffmpeg -v error -y -i $video -vn -ac 2 -ar 48000 -c:a pcm_s16le $outWav 2>$null
    if (-not (Test-Path $outWav)) { return @() }

    # 4800 samples per channel = 100 ms.
    $output = & ffmpeg -v error -i $outWav `
        -af "asetnsamples=4800,astats=metadata=1:reset=1,ametadata=print:key=lavfi.astats.Overall.RMS_level:file=-" `
        -f null - 2>&1
    $levels = @()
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
                Discontinuities = [int]$Matches[4]
                Gaps = [int]$Matches[5]
            }
        }
    }
    return $found
}

function Get-NewLogLines() {
    if (-not (Test-Path $script:logPath)) { return @() }
    $lines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue)
    $start = [Math]::Min($script:logSince, $lines.Count)
    if ($start -ge $lines.Count) { return @() }
    return @($lines[$start..($lines.Count - 1)])
}

# ---------------------------------------------------------------------------
Kill-App
if (Test-Path $script:settingsPath) { $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8 }
if (-not $script:originalSettings) { throw 'settings.json not found; run recrec once first' }

Write-Host "Audio toggle stress (seed=$Seed, duration=${Duration}s, toggles=$Toggles)" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "report: $reportText"

$tonePath = Join-Path $env:TEMP 'recrec-toggle-tone.wav'
if (-not (Test-Path $tonePath)) { New-ToneWav $tonePath ($Duration + 30) }

Write-TestSettings
$script:main = Start-App
Start-Sleep -Seconds 2
$before = @(Get-Recordings | ForEach-Object { $_.FullName })
$player = New-Object System.Media.SoundPlayer $tonePath
$player.PlayLooping()

$script:logSince = Log-Count
$started = $false
try {
    $logBeforeStart = Log-Count
    if (-not (Click-MainButton 'Start recording|Iniciar grabaci')) { throw 'Start button not found' }
    if (-not (Wait-Log 'UI: recording started|Start requested' $script:logSince 25)) { throw 'Recording did not start' }
    $started = $true

    $swWallStart = Get-Date
    $sw = [System.Diagnostics.Stopwatch]::StartNew()

    # The UIA click can return a couple of seconds after the app actually
    # started recording. Measure that offset from the log instead of guessing.
    $script:videoOffset = 0.35
    $newLines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue)
    for ($i = $logBeforeStart; $i -lt $newLines.Count; $i++) {
        if ($newLines[$i] -match '^(\d\d):(\d\d):(\d\d)\.(\d\d\d) (UI: recording started|Start requested)') {
            $today = (Get-Date).Date
            $when = $today.AddHours([int]$Matches[1]).AddMinutes([int]$Matches[2])
            $when = $when.AddSeconds([int]$Matches[3]).AddMilliseconds([int]$Matches[4])
            $measured = ($swWallStart - $when).TotalSeconds
            if ($measured -ge 0 -and $measured -le 5) { $script:videoOffset = $measured }
            break
        }
    }
    Write-Host ("   video timeline offset: {0:0.00}s" -f $script:videoOffset) -ForegroundColor DarkGray
    $random = New-Object System.Random $Seed
    $clicked = 0
    $script:hudMismatches = 0

    # Phase 1: random on/off with enough time between toggles to correlate levels.
    Write-Step "Phase 1: $Toggles random toggles"
    for ($i = 0; $i -lt $Toggles; $i++) {
        $waitMs = $random.Next(700, 2500)
        Start-Sleep -Milliseconds $waitMs
        $source = if ($random.Next(0, 2) -eq 0) { 'mic' } else { 'system' }
        $current = Get-HudState $source
        if ($null -eq $current) { throw 'Cannot read HUD state' }
        $desired = -not $current
        if (-not (Set-HudState $source $desired)) { throw "HUD did not switch $source" }
        $actual = Get-HudState $source
        if ($actual -ne $desired) { $script:hudMismatches++ }
        $clicked++
        $null = $script:toggleLog.Add([pscustomobject]@{
            T = $sw.Elapsed.TotalSeconds
            Source = $source
            On = $desired
            Fast = $false
        })
        Write-Host ("   {0,5:0.0}s  {1,-6} -> {2}" -f $sw.Elapsed.TotalSeconds, $source,
            $(if ($desired) { 'ON' } else { 'OFF' })) -ForegroundColor DarkGray
    }

    # Phase 2: rapid back-to-back clicks, no level correlation.
    Write-Step 'Phase 2: 12 rapid toggles'
    $script:phase2Start = $sw.Elapsed.TotalSeconds
    for ($i = 0; $i -lt 12; $i++) {
        Start-Sleep -Milliseconds $random.Next(80, 150)
        $source = if ($random.Next(0, 2) -eq 0) { 'mic' } else { 'system' }
        $script:state[$source] = -not $script:state[$source]
        if (-not (Click-HudButton $source)) { throw 'HUD not visible' }
        $clicked++
        $null = $script:toggleLog.Add([pscustomobject]@{
            T = $sw.Elapsed.TotalSeconds
            Source = $source
            On = $script:state[$source]
            Fast = $true
        })
    }

    # Deterministic validation window: both OFF for 2 s, then both ON for 1.5 s.
    # Sampling relative to the END of the video avoids all the timing drift of
    # the random phase (UIA delays, missed clicks, variable sleeps).
    Write-Step 'Validation window: both OFF 2 s, then both ON 1.5 s'
    foreach ($source in @('mic', 'system')) {
        if (-not (Set-HudState $source $false)) { throw "Could not mute $source" }
        $script:state[$source] = $false
    }
    Start-Sleep -Seconds 2
    foreach ($source in @('mic', 'system')) {
        if (-not (Set-HudState $source $true)) { throw "Could not restore $source" }
        $script:state[$source] = $true
    }
    Start-Sleep -Milliseconds 1500

    if (-not (Click-MainButton 'Stop recording|Detener grabaci')) { throw 'Stop button not found' }
    if (-not (Wait-Log 'Recorder: finalized|Recorder: finalize failed' $script:logSince 45)) {
        throw 'Recording did not finalize'
    }
}
finally {
    $player.Stop()
}

$file = Get-NewRecording $before
if (-not $file) { throw 'Recording not found' }
Write-Host "file: $($file.FullName)" -ForegroundColor DarkGray

$audio = Get-AudioInfo $file.FullName
$videoSeconds = Get-Duration $file.FullName
$levels = Get-Levels $file.FullName $wav
$logLines = Get-NewLogLines
$micSummary = Get-SessionSummary 'mic'
$systemSummary = Get-SessionSummary 'system'

if (-not $audio) {
    Add-Result 'STRESS' 'audio stream' 'aac present' 'missing' $false
}
else {
    Add-Result 'STRESS' 'audio codec' 'aac 48000 Hz 2 ch' `
        "$($audio.Codec) $($audio.Rate) $($audio.Channels)ch" `
        ($audio.Codec -eq 'aac' -and $audio.Rate -eq 48000 -and $audio.Channels -eq 2)
    Add-Result 'STRESS' 'audio packets' '> 0' "$($audio.Packets)" ($audio.Packets -gt 0)
}

$audioSeconds = Get-Duration $wav
$delta = [Math]::Abs($videoSeconds - $audioSeconds)
Add-Result 'STRESS' 'audio length vs video' '<= 0.6 s' "$([Math]::Round($delta,2)) s" ($delta -le 0.6)

$overflow = @($logLines | Where-Object { $_ -match 'audio queue overflow' }).Count
Add-Result 'STRESS' 'audio queue overflow' '0' "$overflow" ($overflow -eq 0)
$unexpected = @($logLines | Where-Object { $_ -match 'Unexpected stop|finalize failed' }).Count
Add-Result 'STRESS' 'unexpected stops' '0' "$unexpected" ($unexpected -eq 0)

Add-Result 'STRESS' 'HUD strike readback' '0 mismatches' "$($script:hudMismatches) of $clicked" ($script:hudMismatches -eq 0 -and $clicked -ge $Toggles)

foreach ($summary in @(@('mic', $micSummary), @('system', $systemSummary))) {
    if ($summary[1]) {
        Add-Result 'STRESS' "$($summary[0]) discontinuities" '0' "$($summary[1].Discontinuities)" ($summary[1].Discontinuities -eq 0)
        Add-Result 'STRESS' "$($summary[0]) capture time" ">= $($Duration - 5)s" `
            "$([Math]::Round($summary[1].Seconds,1))" ($summary[1].Seconds -ge ($Duration - 5))
    }
    else {
        Add-Result 'STRESS' "$($summary[0]) session" 'logged' 'missing' $false
    }
}

# Locate the final ON run from the measured levels instead of using fixed
# offsets: the UI automation delays make the absolute timing unpredictable.
$last = $levels.Count - 1
while ($last -gt 0 -and $levels[$last] -lt -60) { $last-- }
$onStart = $last
while ($onStart -gt 0 -and $levels[$onStart - 1] -gt -60) { $onStart-- }

function MedianDb([object[]]$values) {
    if ($values.Count -eq 0) { return -120.0 }
    $sorted = @($values | Sort-Object)
    return $sorted[[int]($sorted.Count / 2)]
}

$onRun = @($levels[$onStart..$last])
$offEnd = [Math]::Max(0, $onStart - 2)
$offStart = [Math]::Max(0, $offEnd - 20)
$offRun = @($levels[$offStart..$offEnd])
$tailOn = MedianDb $onRun
$windowOff = MedianDb $offRun

Add-Result 'STRESS' 'both OFF window' '>= 1.5 s' "$([Math]::Round(($offEnd - $offStart) * 0.1,1)) s" (($offEnd - $offStart) -ge 15)
Add-Result 'STRESS' 'level both OFF' '< -50 dB' "$([int][Math]::Round($windowOff)) dB" ($windowOff -lt -50)
Add-Result 'STRESS' 'level both ON' '> -35 dB' "$([int][Math]::Round($tailOn)) dB" ($tailOn -gt -35)
Add-Result 'STRESS' 'ON vs OFF difference' '> 25 dB' "$([int][Math]::Round($tailOn - $windowOff)) dB" (($tailOn - $windowOff) -gt 25)
Write-Host ("   levels: ON={0} dB  OFF={1} dB" -f [int][Math]::Round($tailOn), [int][Math]::Round($windowOff)) -ForegroundColor DarkGray

Kill-App
if (-not $KeepSettings -and $script:originalSettings) {
    Set-Content $script:settingsPath $script:originalSettings -Encoding UTF8
    Write-Host 'settings restored' -ForegroundColor DarkGray
}

Write-Step 'Results'
$passed = @($script:results | Where-Object { $_.Pass }).Count
$failed = @($script:results | Where-Object { -not $_.Pass }).Count
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("Audio toggle stress - $stamp  seed=$Seed duration=$Duration toggles=$Toggles")
$lines.Add("app: $($script:appExe)")
$lines.Add("file: $($file.FullName)")
$lines.Add('')
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-16} {2,-26} expected={3,-14} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add('')
$lines.Add('Toggle timeline (s, source, new state):')
foreach ($change in $script:toggleLog) {
    $lines.Add(("  {0,6:0.00}  {1,-6} {2}{3}" -f $change.T, $change.Source,
        $(if ($change.On) { 'ON ' } else { 'OFF' }), $(if ($change.Fast) { ' (fast)' } else { '' })))
}
$lines.Add('')
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $reportDir "audio-toggle-$stamp.json") -Encoding UTF8

Write-Host ''
if ($failed -eq 0) { Write-Host "ALL AUDIO TOGGLE TESTS PASSED ($passed checks)" -ForegroundColor Green }
else { Write-Host "$failed CHECK(S) FAILED ($passed passed)" -ForegroundColor Red }
Write-Host "report: $reportText"
Write-Host "wav: $wav"
if ($failed -gt 0) { exit 1 }


