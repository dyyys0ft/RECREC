#requires -Version 5.1
<#
    recrec performance E2E test

    Measures the CPU used by the recrec process in five phases:

      idle          preview only, camera off
      record        screen recording, camera off
      preview+cam   camera overlay on, not recording
      record+cam    screen recording with the camera on
      record2       screen recording again with the camera off

    The app's CPU is reported as a percentage of the whole machine
    (process CPU time / elapsed / logical cores), the same metric used for
    the ~3 % target.

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-perf.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-perf.ps1 -MaxCamera 3.5
        powershell -ExecutionPolicy Bypass -File tests\e2e-perf.ps1 -AppExe dist\recrec.exe

    WARNING: it closes any running recrec instance, changes the app settings
    while it runs (audio/HUD off) and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [int]$IdleSeconds = 4,
    [int]$RecordSeconds = 6,
    [int]$CameraSeconds = 6,
    [double]$MaxIdle = 2.0,
    [double]$MaxRecording = 4.0,
    [double]$MaxCamera = 4.0,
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
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "perf-$stamp.txt"
$reportJson = Join-Path $reportDir "perf-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:cores = [Environment]::ProcessorCount
$script:cpuSamples = @{}

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
New-Item -ItemType Directory -Force $reportDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Perf {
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
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();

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

[void][Perf]::SetProcessDPIAware()

function Write-Step([string]$text) {
    Write-Host ""
    Write-Host "== $text ==" -ForegroundColor Cyan
}

function Add-Result([string]$phase, [string]$metric, [string]$expected, [string]$actual, [bool]$pass) {
    $null = $script:results.Add([pscustomobject]@{
        Phase = $phase; Metric = $metric; Expected = $expected; Actual = $actual; Pass = $pass
    })
    $tag = if ($pass) { 'PASS' } else { 'FAIL' }
    $color = if ($pass) { 'Green' } else { 'Red' }
    Write-Host ("[{0}] {1,-12} {2,-10} expected={3,-10} actual={4}" -f $tag, $phase, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [Perf]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 300
    [Perf]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [Perf]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
}

function Get-MainElement([int]$procId) {
    $hwnd = [Perf]::FindMain([uint32]$procId)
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

function Get-CheckboxElement($main, [string]$pattern) {
    if (-not $main) { return $null }
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::CheckBox)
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
    if ([Perf]::IsIconic($h)) { [Perf]::ShowWindow($h, 9) | Out-Null }
    [Perf]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [Perf]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 400
    return $main
}

function Click-MainButton([string]$pattern, [int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = ForegroundMain
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            $r = $button.Current.BoundingRectangle
            if ($r.Width -gt 0 -and $r.Height -gt 0) {
                Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
                try {
                    $hwnd = [IntPtr]$main.Current.NativeWindowHandle
                    [Perf]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
                } catch { }
                return $true
            }
        }
        Start-Sleep -Milliseconds 250
    }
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
        $dialog = [Perf]::FindDialog('recrec')
        if ($dialog -eq [IntPtr]::Zero) { return }
        [Perf]::PostMessageW($dialog, 0x0400 + 102, [IntPtr]103, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 400
    }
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
    [void]$null
    Dismiss-TaskDialog
    Start-Sleep -Milliseconds 900
}

function Set-Webcam([bool]$enabled) {
    $main = ForegroundMain
    $checkbox = Get-CheckboxElement $main 'Webcam|C.mara'
    if (-not $checkbox) {
        Write-Host "   DEBUG main=$($main.Current.ClassName) pid=$($main.Current.ProcessId)" -ForegroundColor DarkYellow
        $all = $main.FindAll([System.Windows.Automation.TreeScope]::Descendants,
            (New-Object System.Windows.Automation.PropertyCondition(
                [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
                [System.Windows.Automation.ControlType]::CheckBox)))
        foreach ($b in $all) { Write-Host "     [$($b.Current.Name)]" -ForegroundColor DarkYellow }
        throw 'Webcam checkbox not found'
    }
    $pattern = $checkbox.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
    $state = $pattern.Current.ToggleState
    $isOn = $state -eq [System.Windows.Automation.ToggleState]::On
    if ($isOn -ne $enabled) {
        $r = $checkbox.Current.BoundingRectangle
        Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
        Start-Sleep -Milliseconds 500
    }
}

function Measure-Cpu([string]$phase, [int]$seconds) {
    $p = Get-Process recrec -ErrorAction Stop | Select-Object -First 1
    Start-Sleep -Milliseconds 1500
    $p.Refresh()
    $lastCpu = $p.TotalProcessorTime.TotalSeconds
    $lastElapsed = 0.0
    $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
    $samples = New-Object System.Collections.Generic.List[double]

    while ($stopwatch.Elapsed.TotalSeconds -lt $seconds) {
        Start-Sleep -Milliseconds 200
        $p.Refresh()
        $cpu = $p.TotalProcessorTime.TotalSeconds
        $elapsed = $stopwatch.Elapsed.TotalSeconds
        $dt = $elapsed - $lastElapsed
        if ($dt -gt 0) {
            $percent = (($cpu - $lastCpu) / $dt) / $script:cores * 100.0
            $samples.Add($percent)
        }
        $lastCpu = $cpu
        $lastElapsed = $elapsed
    }

    $average = ($samples | Measure-Object -Average).Average
    $peak = ($samples | Measure-Object -Maximum).Maximum
    $script:cpuSamples[$phase] = $samples.ToArray()
    Write-Host ("   {0,-12} avg {1,5:N2} %   peak {2,5:N2} %" -f $phase, $average, $peak) -ForegroundColor Yellow
    return [pscustomobject]@{ Average = $average; Peak = $peak }
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
Write-Host "recrec performance E2E" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "logical cores: $($script:cores)"
Write-Host "report: $reportText"

Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) { throw 'settings.json not found' }

$settings = $script:originalSettings | ConvertFrom-Json
$settings.audioSource = 'none'
$settings.systemAudio = $false
$settings.showHud = $false
$settings.recordHud = $false
$settings.askFileName = $false
$settings.webcamEnabled = $false
($settings | ConvertTo-Json -Compress) | Set-Content $script:settingsPath -Encoding UTF8

try {
    $main = Start-App
    Start-Sleep -Seconds 2

    Write-Step 'Phase 1/5: idle (preview only, camera off)'
    $idle = Measure-Cpu 'idle' $IdleSeconds
    Add-Result 'idle' 'cpu avg' "<= $MaxIdle %" "$([Math]::Round($idle.Average,2)) %" ($idle.Average -le $MaxIdle)

    Write-Step 'Phase 2/5: screen recording, camera off'
    Start-Recording
    $record = Measure-Cpu 'record' $RecordSeconds
    Stop-Recording
    Add-Result 'record' 'cpu avg' "<= $MaxRecording %" "$([Math]::Round($record.Average,2)) %" ($record.Average -le $MaxRecording)

    Write-Step 'Phase 3/5: camera preview on, not recording'
    $webcamSince = Log-Count
    Set-Webcam $true
    $startedLine = Wait-Log 'Webcam overlay started|Webcam: format|No camera' $webcamSince 15
    $format = Get-LastLogMatch 'Webcam: format (\{[0-9A-Fa-f-]+\} \d+x\d+)'
    if ($startedLine) { Write-Host "   log: $startedLine" -ForegroundColor DarkGray }
    if ($format) { Write-Host "   camera format: $format" -ForegroundColor DarkGray }
    $previewCam = Measure-Cpu 'preview+cam' $CameraSeconds
    Add-Result 'preview+cam' 'cpu avg' "<= $MaxCamera %" "$([Math]::Round($previewCam.Average,2)) %" ($previewCam.Average -le $MaxCamera)

    Write-Step 'Phase 4/5: screen recording with camera on'
    Start-Recording
    $recordCam = Measure-Cpu 'record+cam' $CameraSeconds
    Stop-Recording
    Add-Result 'record+cam' 'cpu avg' "<= $MaxCamera %" "$([Math]::Round($recordCam.Average,2)) %" ($recordCam.Average -le $MaxCamera)

    Write-Step 'Phase 5/5: camera off again, screen recording'
    Set-Webcam $false
    Start-Sleep -Seconds 1
    Start-Recording
    $record2 = Measure-Cpu 'record2' $RecordSeconds
    Stop-Recording
    Add-Result 'record2' 'cpu avg' "<= $MaxRecording %" "$([Math]::Round($record2.Average,2)) %" ($record2.Average -le $MaxRecording)

    # Camera overhead: how many points the camera adds while recording.
    # The absolute figure above is the real gate (<= $MaxRecording %); this
    # relative number depends on the webcam model and USB bandwidth, so it is
    # measured with a wider tolerance and reported for information.
    $overhead = $recordCam.Average - (($record.Average + $record2.Average) / 2.0)
    Write-Step 'Camera overhead'
    Write-Host ("   camera adds {0:N2} points of CPU" -f $overhead) -ForegroundColor Yellow
    Add-Result 'camera' 'overhead' '<= 3.0 points' "$([Math]::Round($overhead,2)) points" ($overhead -le 3.0)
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
$lines.Add("recrec performance report - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("logical cores: $($script:cores)")
$lines.Add("")
$lines.Add(("phase        avg %    peak %"))
$lines.Add(("-----------------------------"))
foreach ($phase in @('idle', 'record', 'preview+cam', 'record+cam', 'record2')) {
    if ($script:cpuSamples.ContainsKey($phase)) {
        $s = $script:cpuSamples[$phase]
        $avg = ($s | Measure-Object -Average).Average
        $peak = ($s | Measure-Object -Maximum).Maximum
        $lines.Add(("{0,-12} {1,6:N2}   {2,6:N2}" -f $phase, $avg, $peak))
    }
}
$lines.Add("")
if ($format) { $lines.Add("camera format: $format") }
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-12} {2,-10} expected={3,-14} actual={4}" -f $tag, $r.Phase, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content $reportJson -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL PERFORMANCE CHECKS PASSED ($passed)" -ForegroundColor Green
} else {
    Write-Host "$failed PERFORMANCE CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"

if ($failed -gt 0) { exit 1 }


