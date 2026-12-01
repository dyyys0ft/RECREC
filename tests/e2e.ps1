#requires -Version 5.1
<#
    recrec E2E tests

    Records the screen, a window and a region with the real app, cuts one
    recording mid-way, and validates the resulting MP4 files with ffprobe/ffmpeg:

      * resolution is always the screen canvas (e.g. 1920x1080)
      * the selected source is really inside the canvas (content bounds)
      * a window resize during recording is followed (content grows)
      * a killed recording is still playable and how much was saved
      * the files decode without errors and frames are not black

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e.ps1 -AppExe dist\recrec.exe
        powershell -ExecutionPolicy Bypass -File tests\e2e.ps1 -KeepSettings -ScreenSeconds 10

    WARNING: it closes any running recrec instance, changes the app settings
    while it runs (audio/HUD off) and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [int]$ScreenSeconds = 6,
    [int]$WindowSeconds = 3,
    [int]$RegionSeconds = 5,
    [int]$CutSeconds = 6,
    [switch]$KeepSettings
)

$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------------------
# Setup
# ---------------------------------------------------------------------------
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$projectRoot = Split-Path -Parent $scriptRoot
if (-not $AppExe) { $AppExe = Join-Path $projectRoot 'build\Release\recrec.exe' }
elseif (-not [System.IO.Path]::IsPathRooted($AppExe)) { $AppExe = Join-Path $projectRoot $AppExe }

$script:appExe = (Resolve-Path $AppExe).Path
$script:settingsPath = Join-Path $env:LOCALAPPDATA 'Recrec\settings.json'
$script:logPath = Join-Path $env:LOCALAPPDATA 'Recrec\recrec.log'
$reportDir = Join-Path $projectRoot 'test-results'
$framesDir = Join-Path $reportDir 'frames'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "e2e-$stamp.txt"
$reportJson = Join-Path $reportDir "e2e-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null

foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool was not found in PATH"
    }
}
if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
New-Item -ItemType Directory -Force $reportDir | Out-Null
New-Item -ItemType Directory -Force $framesDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class E2E {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, IntPtr e);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int ht, uint f);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }

    public static string ClassOf(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }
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

    public static IntPtr FindTitlePrefix(string prefix) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            var text = TextOf(h);
            if (text.Length > 0 && text.StartsWith(prefix, StringComparison.Ordinal)) { found = h; return false; }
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

[void][E2E]::SetProcessDPIAware()
$canvasW = [E2E]::GetSystemMetrics(0)
$canvasH = [E2E]::GetSystemMetrics(1)

# ---------------------------------------------------------------------------
# Small helpers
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
    Write-Host ("[{0}] {1,-8} {2,-18} expected={3,-16} actual={4}" -f $tag, $test, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [E2E]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 300
    [E2E]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [E2E]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
}

function Shot([string]$path) {
    $b = New-Object System.Drawing.Bitmap $canvasW, $canvasH
    $g = [System.Drawing.Graphics]::FromImage($b)
    $g.CopyFromScreen(0, 0, 0, 0, $b.Size)
    $b.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $b.Dispose()
}

function Get-PickerRect([IntPtr]$hwnd) {
    $r = New-Object E2E+RECT
    [E2E]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    return $r
}

function Get-MainElement([int]$procId) {
    # Avoid the desktop wide UIA tree walk: enumerating every top level window
    # times out whenever any app on the machine is busy. EnumWindows is cheap
    # and AutomationElement.FromHandle only touches our own window.
    $hwnd = [E2E]::FindClassForProcess([uint32]$procId, 'WinUIDesktopWin32WindowClass')
    if ($hwnd -eq [IntPtr]::Zero) { return $null }
    try { return [System.Windows.Automation.AutomationElement]::FromHandle($hwnd) }
    catch { return $null }
}

function Get-ButtonElement($main, [string]$pattern) {
    if (-not $main) { return $null }
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Button)
    $buttons = $main.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
    foreach ($b in $buttons) {
        if ($b.Current.Name -match $pattern) { return $b }
    }
    return $null
}

function ForegroundMain($main) {
    $fresh = Get-MainElement $script:proc.Id
    if ($fresh) { $main = $fresh }
    if (-not $main) { return }
    $h = [IntPtr]::Zero
    try { $h = [IntPtr]$main.Current.NativeWindowHandle } catch { return }
    if ($h -eq [IntPtr]::Zero) { return }
    if ([E2E]::IsIconic($h)) { [E2E]::ShowWindow($h, 9) | Out-Null }
    # A resized window can cover the app; make it topmost so the click lands.
    [E2E]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [E2E]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 500
}

function Get-ButtonNames($main) {
    if (-not $main) { return '(no main window)' }
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Button)
    $names = @()
    foreach ($b in $main.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)) {
        $names += $b.Current.Name
    }
    return ($names -join ' | ')
}

function Click-MainButton($main, [string]$pattern, [int]$timeoutSec = 12) {    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        # The UI element can go stale when the window was hidden (picker); get
        # a fresh one every time.
        $fresh = Get-MainElement $script:proc.Id
        if ($fresh) { $main = $fresh }
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            # Invoke through UI Automation when the handler returns quickly.
            # Buttons that open a modal window (the source picker) block the
            # UIA call until that window closes, so they get a mouse click.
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
                # Leave the app as a normal window again.
                try {
                    $hwnd = [IntPtr]$main.Current.NativeWindowHandle
                    [E2E]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
                } catch { }
                return $true
            }
        }
        Start-Sleep -Milliseconds 250
    }
    Write-Host "   button '$pattern' not found; buttons on screen: $(Get-ButtonNames (Get-MainElement $script:proc.Id))" -ForegroundColor DarkYellow
    return $false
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
        Start-Sleep -Milliseconds 250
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
    # TaskDialogIndirect: TDM_CLICK_BUTTON = WM_USER + 102. Button 103 = Cancelar.
    for ($i = 0; $i -lt 15; $i++) {
        $dialog = [E2E]::FindDialog('recrec')
        if ($dialog -eq [IntPtr]::Zero) { return $true }
        [E2E]::PostMessageW($dialog, 0x0400 + 102, [IntPtr]103, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 400
    }
    return $false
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
            if ($main -and (Get-ButtonElement $main 'Choose source|Elegir fuente')) {
                return $main
            }
        }
    }
    throw 'The recrec UI did not become ready'
}

function Get-RecordingFolder {
    if (-not (Test-Path $script:settingsPath)) { throw 'settings.json not found' }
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

function Start-Recording($main) {
    ForegroundMain $main
    $since = Log-Count
    if (-not (Click-MainButton $main 'Start recording|Iniciar grabaci')) {
        throw 'Start button not found'
    }
    $line = Wait-Log 'UI: recording started|Start requested' $since 25
    if (-not $line) { throw 'Recording did not start (no log line)' }
}

function Stop-Recording($main) {
    ForegroundMain $main
    $since = Log-Count
    if (-not (Click-MainButton $main 'Stop recording|Detener grabaci')) {
        throw 'Stop button not found'
    }
    $line = Wait-Log 'Recorder: finalized|Recorder: finalize failed' $since 45
    if (-not $line) { throw 'Recording did not finalize (no log line)' }
    Start-Sleep -Milliseconds 900
}

function Open-Picker($main) {
    ForegroundMain $main
    if (-not (Click-MainButton $main 'Choose source|Elegir fuente')) {
        throw 'Choose source button not found'
    }
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline) {
        $picker = [E2E]::FindClass('RecrecSourcePicker')
        if ($picker -ne [IntPtr]::Zero) { return $picker }
        Start-Sleep -Milliseconds 300
    }
    throw 'Source picker did not open'
}

function Click-PickerTab([IntPtr]$picker, [int]$index) {
    $r = Get-PickerRect $picker
    $x = $r.L + 8 + 127 + 222 * $index
    $y = $r.T + 31 + 31
    Click $x $y
}

function Click-PickerCard([IntPtr]$picker, [int]$index) {
    $r = Get-PickerRect $picker
    $col = $index % 3
    $row = [int][Math]::Floor($index / 3)
    $x = $r.L + 8 + 162 + 298 * $col
    $y = $r.T + 31 + 157 + 204 * $row
    Click $x $y
}

function Click-PickerOk([IntPtr]$picker) {
    $r = Get-PickerRect $picker
    $clientW = ($r.R - $r.L) - 16
    $clientH = ($r.B - $r.T) - 39
    Click ($r.L + 8 + $clientW - 180) ($r.T + 31 + $clientH - 36)
}

function Drag-Region([int]$left, [int]$top, [int]$right, [int]$bottom) {
    [E2E]::SetCursorPos($left, $top) | Out-Null
    Start-Sleep -Milliseconds 400
    [E2E]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 250
    $steps = 12
    for ($i = 1; $i -le $steps; $i++) {
        $x = [int]($left + ($right - $left) * $i / $steps)
        $y = [int]($top + ($bottom - $top) * $i / $steps)
        [E2E]::SetCursorPos($x, $y) | Out-Null
        Start-Sleep -Milliseconds 60
    }
    Start-Sleep -Milliseconds 300
    [E2E]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 800
}

# ---------------------------------------------------------------------------
# Media analysis
# ---------------------------------------------------------------------------
function Get-AudioInfo([string]$path) {
    $json = (& ffprobe -v error -select_streams a:0 -count_packets `
        -show_entries stream=codec_name,sample_rate,channels,nb_read_packets `
        -of json $path) -join "`n"
    $obj = $null
    try { $obj = $json | ConvertFrom-Json } catch { }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) { return $null }
    $stream = $obj.streams[0]

    $lastPts = 0.0
    $raw = @(& ffprobe -v error -select_streams a:0 -show_entries packet=pts_time -of csv=p=0 $path)
    foreach ($line in $raw) {
        $text = "$line".Trim()
        if ($text -eq '' -or $text -eq 'N/A') { continue }
        $value = 0.0
        if ([double]::TryParse($text, [System.Globalization.NumberStyles]::Float,
                [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value)) {
            $lastPts = $value
        }
    }

    return [pscustomobject]@{
        Codec = [string]$stream.codec_name
        SampleRate = [int]$stream.sample_rate
        Channels = [int]$stream.channels
        Packets = [int]$stream.nb_read_packets
        LastPts = $lastPts
    }
}

function Get-AudioErrors([string]$path) {
    $output = cmd /c "ffmpeg -v error -i `"$path`" -map 0:a:0 -f null - 2>&1"
    $lines = @($output -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
    return @($lines | Where-Object { $_ -match 'corrupt|invalid data|Error while|decode|could not' })
}

function Get-VideoInfo([string]$path) {
    $probe = {
        param([bool]$countFrames)
        $probeArgs = @('-v', 'error', '-select_streams', 'v:0')
        if ($countFrames) { $probeArgs += '-count_frames' }
        $probeArgs += @('-show_entries',
            'stream=width,height,codec_name,pix_fmt,avg_frame_rate,nb_read_frames', '-of', 'json', $path)
        return (& ffprobe @probeArgs) -join "`n"
    }

    $json = & $probe $true
    $obj = $null
    try { $obj = $json | ConvertFrom-Json } catch { }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0 -or
        [int]$obj.streams[0].width -eq 0) {
        $json = & $probe $false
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
        Width = [int]$stream.width
        Height = [int]$stream.height
        Codec = [string]$stream.codec_name
        PixFmt = [string]$stream.pix_fmt
        Fps = [string]$stream.avg_frame_rate
        Frames = [int]$stream.nb_read_frames
        Duration = $duration
    }
}

function Get-DecodeErrors([string]$path) {
    # cmd keeps native stderr as text (no PowerShell NativeCommandError).
    $output = cmd /c "ffmpeg -v error -i `"$path`" -f null - 2>&1"
    $lines = @($output -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
    $corrupt = @($lines | Where-Object {
        $_ -match 'corrupt|invalid data|Error while decoding|decode_slice|missing picture|concealing|could not find codec|moov atom|Truncating|partial file'
    })
    $warnings = @($lines | Where-Object { $corrupt -notcontains $_ })
    return [pscustomobject]@{ Corrupt = $corrupt; Warnings = $warnings; All = $lines }
}

function Get-DtsIssues([string]$path) {    $raw = @(& ffprobe -v error -select_streams v:0 -show_entries packet=dts_time -of csv=p=0 $path)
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

function Get-FrameStats([string]$video, [double]$at, [string]$png) {
    if (Test-Path $png) { Remove-Item $png -Force }
    & ffmpeg -v error -ss $at -i $video -frames:v 1 -y $png 2>$null
    if (-not (Test-Path $png)) { return $null }

    $bmp = [System.Drawing.Bitmap]::FromFile($png)
    $w = $bmp.Width; $h = $bmp.Height
    $sum = 0.0; $sum2 = 0.0; $n = 0
    $minX = $w; $minY = $h; $maxX = -1; $maxY = -1
    $step = 8
    for ($y = 0; $y -lt $h; $y += $step) {
        for ($x = 0; $x -lt $w; $x += $step) {
            $c = $bmp.GetPixel($x, $y)
            $lum = 0.2126 * $c.R + 0.7152 * $c.G + 0.0722 * $c.B
            $sum += $lum; $sum2 += $lum * $lum; $n++
            if (($c.R -gt 8) -or ($c.G -gt 8) -or ($c.B -gt 8)) {
                if ($x -lt $minX) { $minX = $x }
                if ($x -gt $maxX) { $maxX = $x }
                if ($y -lt $minY) { $minY = $y }
                if ($y -gt $maxY) { $maxY = $y }
            }
        }
    }
    $bmp.Dispose()

    $mean = $sum / $n
    $variance = [Math]::Max(0.0, ($sum2 / $n) - ($mean * $mean))
    $std = [Math]::Sqrt($variance)
    $contentW = 0; $contentH = 0; $centerX = 0; $centerY = 0
    if ($maxX -ge 0) {
        $contentW = $maxX - $minX + $step
        $contentH = $maxY - $minY + $step
        $centerX = [int](($minX + $maxX) / 2)
        $centerY = [int](($minY + $maxY) / 2)
    }
    return [pscustomobject]@{
        Width = $w; Height = $h; Mean = [Math]::Round($mean, 1); Std = [Math]::Round($std, 1)
        ContentW = $contentW; ContentH = $contentH; CenterX = $centerX; CenterY = $centerY
    }
}

function Test-VideoQuality([string]$test, [string]$path, [int]$expectedSeconds) {
    $info = Get-VideoInfo $path
    $decode = Get-DecodeErrors $path
    $dts = Get-DtsIssues $path

    Add-Result $test 'resolution' "$canvasW x $canvasH" "$($info.Width) x $($info.Height)" `
        ($info.Width -eq $canvasW -and $info.Height -eq $canvasH)
    Add-Result $test 'codec' 'h264' $info.Codec ($info.Codec -eq 'h264')
    Add-Result $test 'pixel format' 'yuv420p' $info.PixFmt ($info.PixFmt -eq 'yuv420p')
    Add-Result $test 'decode errors' '0 corrupt' "$($decode.Corrupt.Count)" ($decode.Corrupt.Count -eq 0)
    Add-Result $test 'dts monotonic' '0 non-increasing' "$($dts.Issues) of $($dts.Packets)" ($dts.Issues -eq 0)
    if ($decode.Warnings.Count -gt 0) {
        Write-Host "   note: $($decode.Warnings.Count) muxer/timestamp warning(s) (informational)" -ForegroundColor DarkYellow
    }

    $minDuration = [Math]::Max(1.0, $expectedSeconds * 0.8)
    Add-Result $test 'duration' ">= $([Math]::Round($minDuration,1))s" "$([Math]::Round($info.Duration,2))s" `
        ($info.Duration -ge $minDuration)

    $fps = 10.0
    if ($info.Fps -match '^(\d+)/(\d+)$') {
        $num = [double]$Matches[1]; $den = [double]$Matches[2]
        if ($den -gt 0 -and $num -gt 0) { $fps = $num / $den }
    }
    $expectedFrames = [int]($info.Duration * $fps * 0.7)
    Add-Result $test 'frames' ">= $expectedFrames" "$($info.Frames)" ($info.Frames -ge $expectedFrames)

    $mid = [Math]::Round($info.Duration * 0.5, 2)
    $stats = Get-FrameStats $path $mid (Join-Path $framesDir "$test-mid.png")
    Add-Result $test 'image content' 'mean>10 std>8' `
        "$($stats.Mean) / $($stats.Std)" ($stats -and $stats.Mean -gt 10 -and $stats.Std -gt 8)

    return [pscustomobject]@{ Info = $info; Stats = $stats; Errors = $errors }
}

# ---------------------------------------------------------------------------
# Main flow
# ---------------------------------------------------------------------------
Write-Host "recrec E2E tests" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "canvas: ${canvasW}x${canvasH}"
Write-Host "report: $reportText"

Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) {
    throw 'settings.json not found; run recrec once before the tests'
}

# Deterministic test settings: no audio prompt, no HUD over the capture.
$settings = $script:originalSettings | ConvertFrom-Json
$settings.audioSource = 'none'
$settings.systemAudio = $false
$settings.showHud = $false
$settings.recordHud = $false
$settings.askFileName = $false
$settings.webcamEnabled = $false
$settings.outputHeight = 0
($settings | ConvertTo-Json -Compress) | Set-Content $script:settingsPath -Encoding UTF8

try {
    # -----------------------------------------------------------------------
    # 1) Screen
    # -----------------------------------------------------------------------
    Write-Step '1/5 Screen recording'
    $main = Start-App
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    Start-Recording $main
    Start-Sleep -Seconds $ScreenSeconds
    Stop-Recording $main
    $screenFile = Get-NewRecording $before
    if (-not $screenFile) { throw 'Screen recording file not found' }
    Write-Host "file: $($screenFile.FullName)"
    $screen = Test-VideoQuality 'screen' $screenFile.FullName $ScreenSeconds
    if ($screen.Stats) {
        Add-Result 'screen' 'canvas coverage' '>=95% of both sides' `
            "$([Math]::Round(100*$screen.Stats.ContentW/$canvasW))% x $([Math]::Round(100*$screen.Stats.ContentH/$canvasH))%" `
            ($screen.Stats.ContentW -ge $canvasW * 0.95 -and $screen.Stats.ContentH -ge $canvasH * 0.95)
    } else {
        Add-Result 'screen' 'canvas coverage' 'frame readable' 'no frame' $false
    }

    # -----------------------------------------------------------------------
    # 2) Window (with a resize while recording)
    # -----------------------------------------------------------------------
    Write-Step '2/5 Window recording (resized while recording)'
    $picker = Open-Picker $main
    Click-PickerTab $picker 1
    Start-Sleep -Milliseconds 800
    Click-PickerCard $picker 0
    Start-Sleep -Milliseconds 600
    Click-PickerOk $picker
    Start-Sleep -Seconds 5

    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    # The recording timeline starts when the app logs "UI: recording started",
    # so time everything from here and sample the video with these offsets.
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Start-Recording $main
    Start-Sleep -Milliseconds 1500
    $title = Get-LastLogMatch 'Start requested: (.+)$'
    if (-not $title) { throw 'Recorded window title not found in the log' }
    $prefix = $title.Substring(0, [Math]::Min(10, $title.Length))
    $windowHandle = [E2E]::FindTitlePrefix($prefix)
    Write-Host "window: $title (hwnd=$windowHandle)"
    $tSmall = 3.0
    $tLarge = 5.0
    if ($windowHandle -ne [IntPtr]::Zero) {
        # Restore first: SetWindowPos does not un-maximize a maximized window.
        [E2E]::ShowWindow($windowHandle, 9) | Out-Null
        Start-Sleep -Milliseconds 800
        [E2E]::SetWindowPos($windowHandle, [IntPtr]::Zero, 120, 120, 1000, 800, 0x0004) | Out-Null
        Start-Sleep -Seconds 3
        [E2E]::SetWindowPos($windowHandle, [IntPtr]::Zero, 120, 120, 1500, 950, 0x0004) | Out-Null
        Start-Sleep -Seconds 3
    }
    Stop-Recording $main
    $windowFile = Get-NewRecording $before
    if (-not $windowFile) { throw 'Window recording file not found' }
    $window = Test-VideoQuality 'window' $windowFile.FullName 4

    # Sample relative to the end of the video: the last ~3 s show the large
    # window, the 3 s before that the small one. This does not depend on how
    # long it took to find the window or to start the recording.
    $windowDuration = (Get-VideoInfo $windowFile.FullName).Duration
    $tLarge = [Math]::Max(0.5, $windowDuration - 1.0)
    $tSmall = [Math]::Max(0.5, $windowDuration - 4.0)
    Write-Host "file: $($windowFile.FullName) (video $([Math]::Round($windowDuration,1))s, samples at $([Math]::Round($tSmall,1))s / $([Math]::Round($tLarge,1))s)"

    $small = Get-FrameStats $windowFile.FullName $tSmall (Join-Path $framesDir 'window-small.png')
    $large = Get-FrameStats $windowFile.FullName $tLarge (Join-Path $framesDir 'window-large.png')
    if ($small -and $large) {
        Add-Result 'window' 'content centered' '|cx-960| <= 60' "$($small.CenterX)" `
            ([Math]::Abs($small.CenterX - [int]($canvasW / 2)) -le 60)
        Add-Result 'window' 'resize follows window' 'large > small + 100px' `
            "small=$($small.ContentW) large=$($large.ContentW)" `
            ($large.ContentW -gt $small.ContentW + 100)
    } else {
        Add-Result 'window' 'resize follows window' '2 frames readable' 'frame missing' $false
    }

    # -----------------------------------------------------------------------
    # 3) Region
    # -----------------------------------------------------------------------
    Write-Step '3/5 Region recording'
    $picker = Open-Picker $main
    Click-PickerTab $picker 3
    Start-Sleep -Milliseconds 800
    Click-PickerCard $picker 0
    Start-Sleep -Milliseconds 600
    Click-PickerOk $picker
    $since = Log-Count
    $dimmer = [IntPtr]::Zero
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        $dimmer = [E2E]::FindClass('RecrecRegionDimmer')
        if ($dimmer -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 250
    }
    if ($dimmer -eq [IntPtr]::Zero) { throw 'Region selector did not open' }
    Start-Sleep -Milliseconds 800
    Drag-Region 200 200 800 600
    $regionLine = Wait-Log 'Region: up' $since 15
    if (-not $regionLine) { throw 'Region selection was not applied' }
    Start-Sleep -Seconds 3

    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    Start-Recording $main
    Start-Sleep -Seconds $RegionSeconds
    Stop-Recording $main
    $regionFile = Get-NewRecording $before
    if (-not $regionFile) { throw 'Region recording file not found' }
    Write-Host "file: $($regionFile.FullName)"
    $region = Test-VideoQuality 'region' $regionFile.FullName $RegionSeconds

    $regionMid = Get-FrameStats $regionFile.FullName ([Math]::Round($region.Info.Duration * 0.5, 2)) `
        (Join-Path $framesDir 'region-mid.png')
    if ($regionMid) {
        $expectedRegionWidth = [int]($canvasH * 600 / 400)
        Add-Result 'region' 'region fitted to canvas' "$expectedRegionWidth x $canvasH" `
            "$($regionMid.ContentW) x $($regionMid.ContentH)" `
            ([Math]::Abs($regionMid.ContentW - $expectedRegionWidth) -le 40 -and
             [Math]::Abs($regionMid.ContentH - $canvasH) -le 20)
        Add-Result 'region' 'region centered' '|cx-960| <= 60' "$($regionMid.CenterX)" `
            ([Math]::Abs($regionMid.CenterX - [int]($canvasW / 2)) -le 60)
    } else {
        Add-Result 'region' 'region fitted to canvas' 'frame readable' 'no frame' $false
    }

    # -----------------------------------------------------------------------
    # 4) Cut-off (kill mid-recording)
    # -----------------------------------------------------------------------
    Write-Step '4/5 Interrupted recording (process killed)'
    $main = Start-App
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    Start-Recording $main
    $started = Get-Date
    Start-Sleep -Seconds $CutSeconds
    Kill-App
    $elapsed = ((Get-Date) - $started).TotalSeconds
    Start-Sleep -Milliseconds 800

    $cutFile = Get-NewRecording $before
    if (-not $cutFile) { throw 'Interrupted recording file not found' }
    Write-Host "file: $($cutFile.FullName)"
    $cutInfo = Get-VideoInfo $cutFile.FullName
    $cutErrors = Get-DecodeErrors $cutFile.FullName
    $cutDts = Get-DtsIssues $cutFile.FullName
    $cutStats = $null
    if ($cutInfo.Duration -gt 0.5) {
        $cutStats = Get-FrameStats $cutFile.FullName ([Math]::Round($cutInfo.Duration * 0.5, 2)) `
            (Join-Path $framesDir 'cutoff-mid.png')
    }

    Add-Result 'cutoff' 'file written' '> 0 bytes' "$($cutFile.Length)" ($cutFile.Length -gt 0)
    Add-Result 'cutoff' 'resolution' "$canvasW x $canvasH" "$($cutInfo.Width) x $($cutInfo.Height)" `
        ($cutInfo.Width -eq $canvasW -and $cutInfo.Height -eq $canvasH)
    Add-Result 'cutoff' 'saved vs elapsed' '>= 75% of elapsed' `
        "$([Math]::Round($cutInfo.Duration,1))s of $([Math]::Round($elapsed,1))s" `
        ($cutInfo.Duration -ge $elapsed * 0.75)
    Add-Result 'cutoff' 'decode errors' '0 corrupt' "$($cutErrors.Corrupt.Count)" ($cutErrors.Corrupt.Count -eq 0)
    Add-Result 'cutoff' 'dts monotonic' '0 non-increasing' "$($cutDts.Issues) of $($cutDts.Packets)" ($cutDts.Issues -eq 0)
    Add-Result 'cutoff' 'last frame readable' 'non-black' `
        "$($cutStats.Mean) / $($cutStats.Std)" ($cutStats -and $cutStats.Mean -gt 10)

    Write-Host ("cutoff summary: recorded {0:N1}s, media {1:N1}s, missing {2:N1}s ({3:N0}%)" -f `
        $elapsed, $cutInfo.Duration, ($elapsed - $cutInfo.Duration), `
        (100.0 * $cutInfo.Duration / [Math]::Max(0.1, $elapsed))) -ForegroundColor Yellow

    # -----------------------------------------------------------------------
    # 5) Audio track (system audio on)
    # -----------------------------------------------------------------------
    Write-Step '5/5 Audio track'
    Kill-App
    $audioSettings = $script:originalSettings | ConvertFrom-Json
    $audioSettings.audioSource = 'default'
    $audioSettings.systemAudio = $true
    $audioSettings.showHud = $false
    $audioSettings.recordHud = $false
    $audioSettings.askFileName = $false
    $audioSettings.webcamEnabled = $false
    ($audioSettings | ConvertTo-Json -Compress) | Set-Content $script:settingsPath -Encoding UTF8

    $main = Start-App
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    Start-Recording $main
    Start-Sleep -Seconds 5
    Stop-Recording $main
    [void](Dismiss-TaskDialog)
    Start-Sleep -Milliseconds 800

    $audioFile = Get-NewRecording $before
    if (-not $audioFile) { throw 'Audio recording file not found' }
    Write-Host "file: $($audioFile.FullName)"
    $audio = Get-AudioInfo $audioFile.FullName
    if ($audio) {
        Add-Result 'audio' 'codec' 'aac' $audio.Codec ($audio.Codec -eq 'aac')
        Add-Result 'audio' 'sample rate' '48000' "$($audio.SampleRate)" ($audio.SampleRate -eq 48000)
        Add-Result 'audio' 'channels' '2' "$($audio.Channels)" ($audio.Channels -eq 2)
        Add-Result 'audio' 'packets' '> 0' "$($audio.Packets)" ($audio.Packets -gt 0)

        $audioVideo = Get-VideoInfo $audioFile.FullName
        $delta = [Math]::Abs($audioVideo.Duration - $audio.LastPts)
        Add-Result 'audio' 'length matches video' '<= 0.6s' "$([Math]::Round($delta,2))s" ($delta -le 0.6)

        $audioErrors = Get-AudioErrors $audioFile.FullName
        Add-Result 'audio' 'decode errors' '0 corrupt' "$($audioErrors.Count)" ($audioErrors.Count -eq 0)
    } else {
        Add-Result 'audio' 'stream' 'aac 48000 Hz stereo' 'missing' $false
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
$lines.Add("recrec E2E report - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("canvas: ${canvasW}x${canvasH}")
$lines.Add("")
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-8} {2,-18} expected={3,-16} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content $reportJson -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL TESTS PASSED ($passed checks)" -ForegroundColor Green
} else {
    Write-Host "$failed CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"
Write-Host "frames: $framesDir"

if ($failed -gt 0) { exit 1 }

