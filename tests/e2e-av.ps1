#requires -Version 5.1
<#
    recrec E2E: camera / audio / microphone combinations

    Eight end-to-end tests that exercise the real app:

      T1  camera on, move the overlay twice, mic + system audio
      T2  camera on, no audio at all
      T3  camera off, microphone only
      T4  camera off, system audio only (loopback)
      T5  camera on + overlay moved, then the app is killed
      T6  camera off + microphone, then the app is killed
      T7  camera turned on/off live while recording, overlay moved
      T8  mic + system audio toggled live from the HUD while recording

    Each recording is validated with ffprobe/ffmpeg: canvas resolution,
    codec, decode errors, DTS monotonicity, duration, audio track and the
    camera ring position inside the recorded frames.

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-av.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-av.ps1 -AppExe dist\recrec.exe
        powershell -ExecutionPolicy Bypass -File tests\e2e-av.ps1 -Only T1,T5

    WARNING: closes any running recrec instance, changes the app settings
    while it runs and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [string[]]$Only = @(),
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
$framesDir = Join-Path $reportDir 'av-frames'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "av-$stamp.txt"
$reportJson = Join-Path $reportDir "av-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:main = $null
$script:testName = ''
$script:testBefore = @()
$script:overlaySize = 220

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH" }
}
New-Item -ItemType Directory -Force $reportDir | Out-Null
New-Item -ItemType Directory -Force $framesDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Av {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, IntPtr e);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int ht, uint f);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }

    public static string ClassOf(IntPtr h) {{ var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }}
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
    public static string TextOf(IntPtr h) { var s = new StringBuilder(512); GetWindowTextW(h, s, 512); return s.ToString(); }

    public static IntPtr FindClass(string className) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == className) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static IntPtr FindDialog(string title) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == "#32770" && TextOf(h) == title) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@

[void][Av]::SetProcessDPIAware()
$canvasW = [Av]::GetSystemMetrics(0)
$canvasH = [Av]::GetSystemMetrics(1)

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
    Write-Host ("[{0}] {1,-4} {2,-22} expected={3,-18} actual={4}" -f $tag, $test, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [Av]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 300
    [Av]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [Av]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
}

function Get-WindowRect([IntPtr]$hwnd) {
    $r = New-Object Av+RECT
    [Av]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    return $r
}

function Get-MainElement([int]$procId) {
    $hwnd = [Av]::FindMain([uint32]$procId)
    if ($hwnd -eq [IntPtr]::Zero) { return $null }
    try { return [System.Windows.Automation.AutomationElement]::FromHandle($hwnd) } catch { return $null }
}

function Get-ControlElement($main, $controlType, [string]$pattern) {
    if (-not $main) { return $null }
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty, $controlType)
    foreach ($b in $main.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)) {
        if ($b.Current.Name -match $pattern) { return $b }
    }
    return $null
}

function Get-ButtonElement($main, [string]$pattern) {
    return Get-ControlElement $main ([System.Windows.Automation.ControlType]::Button) $pattern
}

function Get-CheckboxElement($main, [string]$pattern) {
    return Get-ControlElement $main ([System.Windows.Automation.ControlType]::CheckBox) $pattern
}

function ForegroundMain {
    $main = Get-MainElement $script:proc.Id
    if (-not $main) { return $null }
    $h = [IntPtr]::Zero
    try { $h = [IntPtr]$main.Current.NativeWindowHandle } catch { return $main }
    if ($h -eq [IntPtr]::Zero) { return $main }
    if ([Av]::IsIconic($h)) { [Av]::ShowWindow($h, 9) | Out-Null }
    [Av]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [Av]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 450
    return $main
}

function Click-MainButton([string]$pattern, [int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = ForegroundMain
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            if ($pattern -notmatch 'Choose|Elegir') {
                try {
                    $invoke = $button.GetCurrentPattern(
                        [System.Windows.Automation.InvokePattern]::Pattern)
                    $invoke.Invoke()
                    Start-Sleep -Milliseconds 500
                    return $true
                }
                catch { }
            }

            $r = $button.Current.BoundingRectangle
            if ($r.Width -gt 0 -and $r.Height -gt 0) {
                Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
                try {
                    $hwnd = [IntPtr]$main.Current.NativeWindowHandle
                    [Av]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
                } catch { }
                return $true
            }
        }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

function Click-Checkbox([string]$pattern) {
    $main = ForegroundMain
    $box = Get-CheckboxElement $main $pattern
    if (-not $box) { return $false }
    $r = $box.Current.BoundingRectangle
    Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
    try {
        $hwnd = [IntPtr]$main.Current.NativeWindowHandle
        [Av]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
    } catch { }
    Start-Sleep -Milliseconds 600
    return $true
}

function Log-Count {
    if (-not (Test-Path $script:logPath)) { return 0 }
    return @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue).Count
}

function Wait-Log([string]$pattern, [int]$since, [int]$timeoutSec = 25) {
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

function Get-LastLogMatch([string]$pattern) {
    if (-not (Test-Path $script:logPath)) { return $null }
    $match = Select-String -Path $script:logPath -Pattern $pattern -Encoding UTF8 | Select-Object -Last 1
    if (-not $match) { return $null }
    return $match.Matches[0].Groups[1].Value
}

function Kill-App {
    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 900
}

function Dismiss-TaskDialog {
    for ($i = 0; $i -lt 15; $i++) {
        $dialog = [Av]::FindDialog('recrec')
        if ($dialog -eq [IntPtr]::Zero) { return }
        [Av]::PostMessageW($dialog, 0x0400 + 102, [IntPtr]103, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 400
    }
}

function Write-TestSettings([string]$audioSource, [bool]$systemAudio,
    [bool]$webcam, [bool]$hud) {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = $audioSource
    $settings.systemAudio = $systemAudio
    $settings.webcamEnabled = $webcam
    $settings.showHud = $hud
    $settings.recordHud = $false
    $settings.askFileName = $false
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
            if ($main -and (Get-ButtonElement $main 'Choose source|Elegir fuente')) { return $main }
        }
    }
    throw 'The recrec UI did not become ready'
}

function Get-RecordingFolder {
    return (Get-Content $script:settingsPath -Raw -Encoding UTF8 | ConvertFrom-Json).outputDir
}

function Get-Recordings {
    $folder = Get-RecordingFolder
    if (-not (Test-Path $folder)) { return @() }
    return @(Get-ChildItem $folder -Filter *.mp4 -File | Sort-Object LastWriteTime)
}

function Get-NewRecording([string[]]$before) {
    $files = Get-Recordings
    $new = @($files | Where-Object { $before -notcontains $_.FullName })
    if ($new.Count -eq 0) { return $null }
    return $new[$new.Count - 1]
}

function Start-Recording {
    $since = Log-Count
    if (-not (Click-MainButton 'Start recording|Iniciar grabaci')) { throw 'Start button not found' }
    $line = Wait-Log 'UI: recording started|Start requested' $since 25
    if (-not $line) { throw 'Recording did not start' }
}

function Stop-Recording {
    $since = Log-Count
    if (-not (Click-MainButton 'Stop recording|Detener grabaci')) { throw 'Stop button not found' }
    $line = Wait-Log 'Recorder: finalized|Recorder: finalize failed' $since 45
    if (-not $line) { throw 'Recording did not finalize' }
    Dismiss-TaskDialog
    Start-Sleep -Milliseconds 900
}

function Wait-Until($stopwatch, [double]$seconds) {
    while ($stopwatch.Elapsed.TotalSeconds -lt $seconds) {
        Start-Sleep -Milliseconds 100
    }
}

function Wait-Overlay([int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $overlay = [Av]::FindClass('RecrecWebcamOverlay')
        if ($overlay -ne [IntPtr]::Zero) { return $overlay }
        Start-Sleep -Milliseconds 200
    }
    return [IntPtr]::Zero
}

function Move-Overlay([int]$left, [int]$top) {
    $overlay = [Av]::FindClass('RecrecWebcamOverlay')
    if ($overlay -eq [IntPtr]::Zero) { return $null }

    $rect = Get-WindowRect $overlay
    $width = $rect.R - $rect.L
    $height = $rect.B - $rect.T
    $startX = [int](($rect.L + $rect.R) / 2)
    $startY = [int](($rect.T + $rect.B) / 2)
    $targetX = $left + [int]($width / 2)
    $targetY = $top + [int]($height / 2)

    [Av]::SetCursorPos($startX, $startY) | Out-Null
    Start-Sleep -Milliseconds 300
    [Av]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 200
    for ($i = 1; $i -le 10; $i++) {
        $x = [int]($startX + ($targetX - $startX) * $i / 10)
        $y = [int]($startY + ($targetY - $startY) * $i / 10)
        [Av]::SetCursorPos($x, $y) | Out-Null
        Start-Sleep -Milliseconds 40
    }
    Start-Sleep -Milliseconds 200
    [Av]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    return Get-WindowRect $overlay
}

function Click-HudButton([string]$action) {
    $hud = [Av]::FindClass('RecrecHudWindow')
    if ($hud -eq [IntPtr]::Zero) { return $false }
    $rect = Get-WindowRect $hud
    $x = [int](($rect.L + $rect.R) / 2)
    $y = switch ($action) {
        'mic'    { $rect.T + 63 }
        'system' { $rect.T + 101 }
        'pause'  { $rect.T + 139 }
        'stop'   { $rect.T + 177 }
        default  { return $false }
    }
    Click $x $y
    return $true
}

# ---------------------------------------------------------------------------
# Media helpers
# ---------------------------------------------------------------------------
function Get-VideoInfo([string]$path) {
    $json = (& ffprobe -v error -select_streams v:0 -count_frames `
        -show_entries stream=width,height,codec_name,pix_fmt,avg_frame_rate,nb_read_frames `
        -of json $path) -join "`n"
    $obj = $null
    try { $obj = $json | ConvertFrom-Json } catch { }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) {
        $json = (& ffprobe -v error -select_streams v:0 `
            -show_entries stream=width,height,codec_name,pix_fmt,avg_frame_rate `
            -of json $path) -join "`n"
        $obj = $json | ConvertFrom-Json
    }
    $stream = $obj.streams[0]
    # Video stream duration, not the container: the container reports the
    # longest track, so a stretched audio track would hide the A/V desync.
    $durationText = ((& ffprobe -v error -select_streams v:0 -show_entries stream=duration `
        -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    if (-not $durationText) {
        $durationText = ((& ffprobe -v error -show_entries format=duration `
            -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    }
    $duration = 0.0
    [void][double]::TryParse($durationText,
        [System.Globalization.NumberStyles]::Float,
        [System.Globalization.CultureInfo]::InvariantCulture, [ref]$duration)
    return [pscustomobject]@{
        Width = [int]$stream.width; Height = [int]$stream.height
        Codec = [string]$stream.codec_name; PixFmt = [string]$stream.pix_fmt
        Fps = [string]$stream.avg_frame_rate; Frames = [int]$stream.nb_read_frames
        Duration = $duration
    }
}

function Get-DecodeErrors([string]$path) {
    $output = cmd /c "ffmpeg -v error -i `"$path`" -f null - 2>&1"
    $lines = @($output -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
    return [pscustomobject]@{
        Corrupt = @($lines | Where-Object {
            $_ -match 'corrupt|invalid data|Error while decoding|decode_slice|missing picture|concealing|moov atom|Truncating|partial file'
        })
    }
}

function Get-DtsIssues([string]$path) {
    $raw = @(& ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 $path)
    $times = New-Object System.Collections.Generic.List[double]
    foreach ($line in $raw) {
        $text = "$line".Trim()
        if ($text -eq '' -or $text -eq 'N/A') { continue }
        $value = 0.0
        if ([double]::TryParse($text, [System.Globalization.NumberStyles]::Float,
                [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value)) {
            $times.Add($value)
        }
    }
    $issues = 0
    for ($i = 1; $i -lt $times.Count; $i++) {
        if ($times[$i] -le $times[$i - 1]) { $issues++ }
    }
    return [pscustomobject]@{ Packets = $times.Count; Issues = $issues }
}

function Get-AudioInfo([string]$path) {
    $json = (& ffprobe -v error -select_streams a:0 -count_packets `
        -show_entries stream=codec_name,sample_rate,channels,nb_read_packets `
        -of json $path) -join "`n"
    $obj = $null
    try { $obj = $json | ConvertFrom-Json } catch { }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) { return $null }
    $stream = $obj.streams[0]
    return [pscustomobject]@{
        Codec = [string]$stream.codec_name
        SampleRate = [int]$stream.sample_rate
        Channels = [int]$stream.channels
        Packets = [int]$stream.nb_read_packets
    }
}

function Get-FrameFile([string]$video, [double]$at, [string]$name) {
    $png = Join-Path $framesDir "$($script:testName)-$name.png"
    if (Test-Path $png) { Remove-Item $png -Force }
    & ffmpeg -v error -ss $at -i $video -frames:v 1 -y $png 2>$null
    if (-not (Test-Path $png)) { return $null }
    return $png
}

# Counts pixels close to the webcam accent colour (139, 92, 246) around a
# point and returns the count plus the centroid of those pixels.
function Get-RingInfo([string]$png, [int]$centerX, [int]$centerY, [int]$size = 240) {
    if (-not $png -or -not (Test-Path $png)) { return $null }
    $bmp = [System.Drawing.Bitmap]::FromFile($png)
    $half = [int]($size / 2)
    $x0 = [Math]::Max(0, $centerX - $half)
    $y0 = [Math]::Max(0, $centerY - $half)
    $x1 = [Math]::Min($bmp.Width - 1, $centerX + $half)
    $y1 = [Math]::Min($bmp.Height - 1, $centerY + $half)

    $count = 0
    $sumX = 0.0
    $sumY = 0.0
    for ($y = $y0; $y -le $y1; $y += 2) {
        for ($x = $x0; $x -le $x1; $x += 2) {
            $c = $bmp.GetPixel($x, $y)
            if ([Math]::Abs($c.R - 139) -le 38 -and
                [Math]::Abs($c.G - 92) -le 38 -and
                [Math]::Abs($c.B - 246) -le 38) {
                $count++
                $sumX += $x
                $sumY += $y
            }
        }
    }
    $bmp.Dispose()

    $cx = if ($count -gt 0) { [int]($sumX / $count) } else { -1 }
    $cy = if ($count -gt 0) { [int]($sumY / $count) } else { -1 }
    return [pscustomobject]@{ Count = $count; CenterX = $cx; CenterY = $cy }
}

function Test-VideoBasics([string]$test, [string]$path, [double]$minDuration) {
    $info = Get-VideoInfo $path
    $decode = Get-DecodeErrors $path
    $dts = Get-DtsIssues $path

    Add-Result $test 'resolution' "$canvasW x $canvasH" "$($info.Width) x $($info.Height)" `
        ($info.Width -eq $canvasW -and $info.Height -eq $canvasH)
    Add-Result $test 'codec' 'h264 / yuv420p' "$($info.Codec) / $($info.PixFmt)" `
        ($info.Codec -eq 'h264' -and $info.PixFmt -eq 'yuv420p')
    Add-Result $test 'decode errors' '0 corrupt' "$($decode.Corrupt.Count)" ($decode.Corrupt.Count -eq 0)
    Add-Result $test 'dts monotonic' '0 non-increasing' "$($dts.Issues) of $($dts.Packets)" ($dts.Issues -eq 0)
    Add-Result $test 'duration' ">= $([Math]::Round($minDuration,1))s" "$([Math]::Round($info.Duration,2))s" `
        ($info.Duration -ge $minDuration)
    return $info
}

function Test-Audio([string]$test, [string]$path, [bool]$expected, [int]$expectedChannels = 0) {
    $audio = Get-AudioInfo $path
    if (-not $expected) {
        Add-Result $test 'audio track' 'absent' $(if ($audio) { 'present' } else { 'absent' }) ($null -eq $audio)
        return
    }
    if (-not $audio) {
        Add-Result $test 'audio track' 'aac present' 'missing' $false
        return
    }
    Add-Result $test 'audio codec' 'aac' $audio.Codec ($audio.Codec -eq 'aac')
    Add-Result $test 'audio packets' '> 0' "$($audio.Packets)" ($audio.Packets -gt 0)
    if ($expectedChannels -gt 0) {
        Add-Result $test 'audio channels' "$expectedChannels" "$($audio.Channels)" ($audio.Channels -eq $expectedChannels)
    }
}

function Assert-Ring([string]$test, [string]$video, [double]$at, [int]$centerX, [int]$centerY,
    [bool]$expected, [string]$tag) {
    $png = Get-FrameFile $video $at $tag
    $ring = Get-RingInfo $png $centerX $centerY
    if (-not $ring) {
        Add-Result $test "camera $tag" 'frame readable' 'missing' $false
        return
    }
    if ($expected) {
        $distance = 0
        if ($ring.Count -gt 0) {
            $distance = [Math]::Sqrt([Math]::Pow($ring.CenterX - $centerX, 2) +
                [Math]::Pow($ring.CenterY - $centerY, 2))
        }
        Add-Result $test "camera $tag" ">=300 px, offset<=30" `
            "$($ring.Count) px, offset $([Math]::Round($distance))" `
            ($ring.Count -ge 300 -and $distance -le 30)
    } else {
        Add-Result $test "camera $tag" '<120 px' "$($ring.Count) px" ($ring.Count -lt 120)
    }
}

# A looping 440 Hz tone makes the WASAPI loopback produce real audio packets
# (a completely silent desktop can deliver none).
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
        $value = [int16]([Math]::Sin(2.0 * [Math]::PI * $freq * $i / $sampleRate) * 8000)
        $writer.Write($value)
    }
    $writer.Close()
    $stream.Close()
}

function Start-Tone([double]$seconds = 15) {
    try {
        $path = Join-Path $env:TEMP "recrec-tone.wav"
        New-ToneWav $path $seconds
        $player = New-Object System.Media.SoundPlayer $path
        $player.PlayLooping()
        return $player
    } catch {
        Write-Host "   note: tone unavailable ($($_.Exception.Message))" -ForegroundColor DarkYellow
        return $null
    }
}

# ---------------------------------------------------------------------------
# Test runner
# ---------------------------------------------------------------------------
function Begin-Test([string]$name, [string]$audioSource, [bool]$systemAudio,
    [bool]$webcam, [bool]$hud) {
    Write-Step $name
    Kill-App
    Write-TestSettings $audioSource $systemAudio $webcam $hud
    $script:main = Start-App
    Start-Sleep -Seconds 2
    $script:testName = $name
    $script:testBefore = @(Get-Recordings | ForEach-Object { $_.FullName })
    if ($webcam) {
        $overlay = Wait-Overlay 12
        if ($overlay -eq [IntPtr]::Zero) { throw 'Camera overlay did not start' }
        Start-Sleep -Milliseconds 500
    }
}

function End-Test {
    $file = Get-NewRecording $script:testBefore
    if (-not $file) { throw 'Recording file not found' }
    Write-Host "file: $($file.FullName)" -ForegroundColor DarkGray
    return $file
}

function Should-Run([string]$name) {
    if ($Only.Count -eq 0) { return $true }
    return ($Only -contains $name)
}

# Default overlay positions used by the camera tests (over the dark editor
# area, away from the recrec window and the HUD).
$positionA = @{ Left = 1500; Top = 640 }
$positionB = @{ Left = 430; Top = 640 }
$centerA = @{ X = $positionA.Left + 110; Y = $positionA.Top + 110 }
$centerB = @{ X = $positionB.Left + 110; Y = $positionB.Top + 110 }

Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) { throw 'settings.json not found; run recrec once first' }

try {
    # -----------------------------------------------------------------------
    # T1: camera on + move overlay + mic + system audio
    # -----------------------------------------------------------------------
    if (Should-Run 'T1') {
        Begin-Test 'T1' 'default' $true $true $false
        $tone = Start-Tone 20
        try {
            Start-Recording
            $sw = [System.Diagnostics.Stopwatch]::StartNew()
            Wait-Until $sw 1.0
            $rectA = Move-Overlay $positionA.Left $positionA.Top
            Wait-Until $sw 3.0
            $rectB = Move-Overlay $positionB.Left $positionB.Top
            Wait-Until $sw 5.6
            Stop-Recording
        }
        finally {
            if ($tone) { $tone.Stop() }
        }
        $file = End-Test
        Test-VideoBasics 'T1' $file.FullName 4.0 | Out-Null
        Test-Audio 'T1' $file.FullName $true 2
        Assert-Ring 'T1' $file.FullName 2.8 $centerA.X $centerA.Y $true 'atA'
        Assert-Ring 'T1' $file.FullName 5.0 $centerB.X $centerB.Y $true 'atB'
        if ($rectA) {
            Add-Result 'T1' 'overlay moved (window)' "$($positionA.Left),$($positionA.Top)" `
                "$($rectA.L),$($rectA.T)" `
                ([Math]::Abs($rectA.L - $positionA.Left) -le 12 -and [Math]::Abs($rectA.T - $positionA.Top) -le 12)
        }
    }

    # -----------------------------------------------------------------------
    # T2: camera on, no audio
    # -----------------------------------------------------------------------
    if (Should-Run 'T2') {
        Begin-Test 'T2' 'none' $false $true $false
        $overlay = [Av]::FindClass('RecrecWebcamOverlay')
        $rect = Get-WindowRect $overlay
        $centerX = [int](($rect.L + $rect.R) / 2)
        $centerY = [int](($rect.T + $rect.B) / 2)
        Start-Recording
        Start-Sleep -Seconds 4
        Stop-Recording
        $file = End-Test
        $info = Test-VideoBasics 'T2' $file.FullName 3.0
        Test-Audio 'T2' $file.FullName $false
        Assert-Ring 'T2' $file.FullName ([Math]::Round($info.Duration * 0.5, 2)) $centerX $centerY $true 'default'
    }

    # -----------------------------------------------------------------------
    # T3: camera off, microphone only
    # -----------------------------------------------------------------------
    if (Should-Run 'T3') {
        Begin-Test 'T3' 'default' $false $false $false
        Add-Result 'T3' 'camera overlay' 'absent' `
            $(if ([Av]::FindClass('RecrecWebcamOverlay') -ne [IntPtr]::Zero) { 'present' } else { 'absent' }) `
            ([Av]::FindClass('RecrecWebcamOverlay') -eq [IntPtr]::Zero)
        Start-Recording
        Start-Sleep -Seconds 4
        Stop-Recording
        $file = End-Test
        Test-VideoBasics 'T3' $file.FullName 3.0 | Out-Null
        Test-Audio 'T3' $file.FullName $true
    }

    # -----------------------------------------------------------------------
    # T4: camera off, system audio only
    # -----------------------------------------------------------------------
    if (Should-Run 'T4') {
        Begin-Test 'T4' 'none' $true $false $false
        Add-Result 'T4' 'camera overlay' 'absent' `
            $(if ([Av]::FindClass('RecrecWebcamOverlay') -ne [IntPtr]::Zero) { 'present' } else { 'absent' }) `
            ([Av]::FindClass('RecrecWebcamOverlay') -eq [IntPtr]::Zero)
        $tone = Start-Tone 15
        try {
            Start-Recording
            Start-Sleep -Seconds 4
            Stop-Recording
        }
        finally {
            if ($tone) { $tone.Stop() }
        }
        $file = End-Test
        Test-VideoBasics 'T4' $file.FullName 3.0 | Out-Null
        Test-Audio 'T4' $file.FullName $true
    }

    # -----------------------------------------------------------------------
    # T5: camera on + move, killed while recording
    # -----------------------------------------------------------------------
    if (Should-Run 'T5') {
        Begin-Test 'T5' 'default' $true $true $false
        $tone = Start-Tone 20
        try {
            Start-Recording
            $sw = [System.Diagnostics.Stopwatch]::StartNew()
            Wait-Until $sw 1.0
            $rectA = Move-Overlay $positionA.Left $positionA.Top
            Wait-Until $sw 4.5
            $elapsed = $sw.Elapsed.TotalSeconds
            Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force
            Start-Sleep -Milliseconds 900
        }
        finally {
            if ($tone) { $tone.Stop() }
        }
        $file = End-Test
        $info = Get-VideoInfo $file.FullName
        $decode = Get-DecodeErrors $file.FullName
        $dts = Get-DtsIssues $file.FullName
        Add-Result 'T5' 'resolution' "$canvasW x $canvasH" "$($info.Width) x $($info.Height)" `
            ($info.Width -eq $canvasW -and $info.Height -eq $canvasH)
        Add-Result 'T5' 'saved vs elapsed' '>= 70%' `
            "$([Math]::Round($info.Duration,1))s of $([Math]::Round($elapsed,1))s" `
            ($info.Duration -ge $elapsed * 0.70)
        Add-Result 'T5' 'decode errors' '0 corrupt' "$($decode.Corrupt.Count)" ($decode.Corrupt.Count -eq 0)
        Add-Result 'T5' 'dts monotonic' '0 non-increasing' "$($dts.Issues)" ($dts.Issues -eq 0)
        Test-Audio 'T5' $file.FullName $true 2
        if ($info.Duration -gt 0.8) {
            Assert-Ring 'T5' $file.FullName ([Math]::Round($info.Duration * 0.8, 2)) $centerA.X $centerA.Y $true 'atA'
        }
    }

    # -----------------------------------------------------------------------
    # T6: camera off + microphone, killed while recording
    # -----------------------------------------------------------------------
    if (Should-Run 'T6') {
        Begin-Test 'T6' 'default' $false $false $false
        Start-Recording
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        Wait-Until $sw 4.5
        $elapsed = $sw.Elapsed.TotalSeconds
        Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force
        Start-Sleep -Milliseconds 900
        $file = End-Test
        $info = Get-VideoInfo $file.FullName
        $decode = Get-DecodeErrors $file.FullName
        Add-Result 'T6' 'resolution' "$canvasW x $canvasH" "$($info.Width) x $($info.Height)" `
            ($info.Width -eq $canvasW -and $info.Height -eq $canvasH)
        Add-Result 'T6' 'saved vs elapsed' '>= 70%' `
            "$([Math]::Round($info.Duration,1))s of $([Math]::Round($elapsed,1))s" `
            ($info.Duration -ge $elapsed * 0.70)
        Add-Result 'T6' 'decode errors' '0 corrupt' "$($decode.Corrupt.Count)" ($decode.Corrupt.Count -eq 0)
        Test-Audio 'T6' $file.FullName $true
    }

    # -----------------------------------------------------------------------
    # T7: camera toggled live while recording + moved
    # -----------------------------------------------------------------------
    if (Should-Run 'T7') {
        Begin-Test 'T7' 'default' $false $false $false
        Start-Recording
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        Wait-Until $sw 1.0
        if (-not (Click-Checkbox 'Webcam|C.mara')) { throw 'Webcam checkbox not found' }
        $overlay = Wait-Overlay 10
        Add-Result 'T7' 'camera started live' 'overlay present' `
            $(if ($overlay -ne [IntPtr]::Zero) { 'present' } else { 'missing' }) ($overlay -ne [IntPtr]::Zero)
        if ($overlay -ne [IntPtr]::Zero) {
            Move-Overlay $positionA.Left $positionA.Top | Out-Null
        }
        Wait-Until $sw 4.8
        if (-not (Click-Checkbox 'Webcam|C.mara')) { throw 'Webcam checkbox not found' }
        Start-Sleep -Milliseconds 800
        Add-Result 'T7' 'camera stopped live' 'overlay absent' `
            $(if ([Av]::FindClass('RecrecWebcamOverlay') -ne [IntPtr]::Zero) { 'present' } else { 'absent' }) `
            ([Av]::FindClass('RecrecWebcamOverlay') -eq [IntPtr]::Zero)
        Wait-Until $sw 6.6
        Stop-Recording
        $file = End-Test
        $info = Test-VideoBasics 'T7' $file.FullName 4.5
        Test-Audio 'T7' $file.FullName $true
        Assert-Ring 'T7' $file.FullName 0.6 $centerA.X $centerA.Y $false 'offStart'
        Assert-Ring 'T7' $file.FullName 4.6 $centerA.X $centerA.Y $true 'onLive'
        Assert-Ring 'T7' $file.FullName 6.4 $centerA.X $centerA.Y $false 'offEnd'
    }

    # -----------------------------------------------------------------------
    # T8: mic + system audio toggled live from the HUD
    # -----------------------------------------------------------------------
    if (Should-Run 'T8') {
        Begin-Test 'T8' 'default' $true $false $true
        $logStart = Log-Count
        Start-Recording
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        Wait-Until $sw 1.5
        $hud = [Av]::FindClass('RecrecHudWindow')
        Add-Result 'T8' 'hud visible' 'present' `
            $(if ($hud -ne [IntPtr]::Zero) { 'present' } else { 'missing' }) ($hud -ne [IntPtr]::Zero)
        Click-HudButton 'system' | Out-Null
        Wait-Until $sw 3.0
        Click-HudButton 'mic' | Out-Null
        Wait-Until $sw 4.5
        Click-HudButton 'system' | Out-Null
        Wait-Until $sw 6.0
        Click-HudButton 'mic' | Out-Null
        Wait-Until $sw 7.4
        Stop-Recording
        $file = End-Test
        $info = Test-VideoBasics 'T8' $file.FullName 6.0
        Test-Audio 'T8' $file.FullName $true 2
        $newLines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue |
            Select-Object -Skip $logStart)
        $unexpected = @($newLines | Where-Object { $_ -match 'Unexpected stop' })
        Add-Result 'T8' 'kept recording' 'no unexpected stop' `
            $(if ($unexpected.Count -gt 0) { 'unexpected stop' } else { 'clean' }) ($unexpected.Count -eq 0)
    }
}
finally {
    Kill-App
    if (-not $KeepSettings -and $script:originalSettings) {
        Set-Content $script:settingsPath $script:originalSettings -Encoding UTF8
        Write-Host "settings restored" -ForegroundColor DarkGray
    }
}

# ---------------------------------------------------------------------------
# Report
# ---------------------------------------------------------------------------
Write-Step 'Results'
$passed = @($script:results | Where-Object { $_.Pass }).Count
$failed = @($script:results | Where-Object { -not $_.Pass }).Count

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("recrec camera/audio E2E - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("canvas: ${canvasW}x${canvasH}")
$lines.Add("")
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-4} {2,-22} expected={3,-18} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content $reportJson -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL CAMERA/AUDIO TESTS PASSED ($passed checks)" -ForegroundColor Green
} else {
    Write-Host "$failed CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"
Write-Host "frames: $framesDir"

if ($failed -gt 0) { exit 1 }



