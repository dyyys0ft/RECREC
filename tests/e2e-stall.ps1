#requires -Version 5.1
<#
    recrec stall / stuck-save E2E

    Verifies the two "the app must never freeze silently" guarantees using the
    test hooks compiled into the app:

      S1  encoder stall warning
          RECREC_TEST_ENCODER_STALL_MS stalls the frame path for N ms once.
          The UI must show a visible stall warning while no frames are
          encoded, announce the recovery, and the recording must still be
          finalized correctly.

      S2  stuck finalize rescue
          RECREC_TEST_FINALIZE_HANG makes Finalize() never return. The stop
          must NOT freeze the window: after 10 s the loader says the save is
          still running, after 45 s the UI is released with a message saying
          where the file is, the window stays responsive, and the fragmented
          MP4 written so far stays playable.

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-stall.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-stall.ps1 -Only S1
        powershell -ExecutionPolicy Bypass -File tests\e2e-stall.ps1 -StallMs 12000

    WARNING: closes any running recrec instance, changes the app settings
    while it runs and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [string[]]$Only = @(),
    [int]$StallMs = 15000,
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
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "stall-$stamp.txt"
$reportJson = Join-Path $reportDir "stall-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH" }
}
New-Item -ItemType Directory -Force $reportDir | Out-Null

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class StallE2E {
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
}
'@

function Log-Line([string]$text) {
    Write-Host $text
    Add-Content -Path $reportText -Value $text -Encoding UTF8
}

function Add-Result([string]$Name, [string]$expected, [string]$actual, [bool]$ok) {
    $entry = [pscustomobject]@{
        Test = $Name; Check = $expected; Actual = $actual; Pass = $ok
    }
    [void]$script:results.Add($entry)
    $tag = 'FAIL'
    if ($ok) { $tag = 'PASS' }
    Log-Line ("[{0}] {1,-32} expected={2,-24} actual={3}" -f $tag, $Name, $expected, $actual)
}

function Kill-App {
    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 900
}

function Save-Settings {
    if (Test-Path $script:settingsPath) {
        $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
    }
}

function Restore-Settings {
    if (-not $KeepSettings -and $script:originalSettings) {
        $script:originalSettings | Set-Content $script:settingsPath -Encoding UTF8
        Log-Line 'settings restored'
    }
}

function Write-TestSettings {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = 'none'
    $settings.systemAudio = $false
    $settings.webcamEnabled = $false
    $settings.showHud = $false
    $settings.recordHud = $false
    $settings.askFileName = $false
    $settings.fps = 15
    $settings.outputHeight = 0
    # H.264 keeps the fragmented (crash-safe) MP4 so the partial-file check in
    # S2 is meaningful; HEVC falls back to a regular MP4 on machines without
    # a hardware HEVC encoder.
    $settings.codec = 'h264'
    ($settings | ConvertTo-Json -Compress) | Set-Content $script:settingsPath -Encoding UTF8
}

function Get-MainElement([int]$procId) {
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ProcessIdProperty, $procId)
    foreach ($w in [System.Windows.Automation.AutomationElement]::RootElement.FindAll(
            [System.Windows.Automation.TreeScope]::Children, $cond)) {
        if ($w.Current.ClassName -eq 'WinUIDesktopWin32WindowClass') { return $w }
    }
    return $null
}

function ForegroundMain {
    $main = Get-MainElement $script:proc.Id
    if (-not $main) { return $null }
    $h = [IntPtr]::Zero
    try { $h = [IntPtr]$main.Current.NativeWindowHandle } catch { return $main }
    if ($h -eq [IntPtr]::Zero) { return $main }
    if ([StallE2E]::IsIconic($h)) { [StallE2E]::ShowWindow($h, 9) | Out-Null }
    [StallE2E]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [StallE2E]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 450
    return $main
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

function Click-MainButton([string]$pattern, [int]$timeoutSec = 20) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = ForegroundMain
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            try {
                $invoke = $button.GetCurrentPattern(
                    [System.Windows.Automation.InvokePattern]::Pattern)
                $invoke.Invoke()
                Start-Sleep -Milliseconds 500
                return $true
            } catch { }
        }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

function Wait-Text([string]$pattern, [int]$timeoutSec) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = Get-MainElement $script:proc.Id
        if ($main) {
            $cond = New-Object System.Windows.Automation.PropertyCondition(
                [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
                [System.Windows.Automation.ControlType]::Text)
            foreach ($t in $main.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)) {
                try {
                    if ($t.Current.Name -match $pattern) { return $t.Current.Name }
                } catch { }
            }
        }
        Start-Sleep -Milliseconds 300
    }
    return $null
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
        Start-Sleep -Milliseconds 250
    }
    return $null
}

function Log-Count {
    if (-not (Test-Path $script:logPath)) { return 0 }
    return @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue).Count
}

function Test-WindowResponsive([int]$timeoutMs = 1500) {
    $main = Get-MainElement $script:proc.Id
    if (-not $main) { return $false }
    try {
        $h = [IntPtr]$main.Current.NativeWindowHandle
        $result = [IntPtr]::Zero
        $ok = [StallE2E]::SendMessageTimeout($h, 0x0000, [IntPtr]::Zero, [IntPtr]::Zero, 2, $timeoutMs, [ref]$result)
        return [bool]$ok
    } catch { return $false }
}

function Start-App {
    param([string]$StallHook, [string]$HangHook)
    for ($attempt = 0; $attempt -lt 2; $attempt++) {
        Kill-App
        if ($StallHook) { $env:RECREC_TEST_ENCODER_STALL_MS = $StallHook } else { Remove-Item Env:RECREC_TEST_ENCODER_STALL_MS -ErrorAction SilentlyContinue }
        if ($HangHook) { $env:RECREC_TEST_FINALIZE_HANG = $HangHook } else { Remove-Item Env:RECREC_TEST_FINALIZE_HANG -ErrorAction SilentlyContinue }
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

function Get-LatestRecording {
    $folder = Get-RecordingFolder
    if (-not (Test-Path $folder)) { return $null }
    $files = @(Get-ChildItem $folder -Filter *.mp4 -File | Sort-Object LastWriteTime)
    if ($files.Count -eq 0) { return $null }
    return $files[-1]
}

function Get-VideoSeconds([string]$path) {
    $text = ((& ffprobe -v error -select_streams v:0 -show_entries stream=duration -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    $value = 0.0
    [void][double]::TryParse($text, [System.Globalization.NumberStyles]::Float,
        [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value)
    return $value
}

try {
    Log-Line "recrec stall / stuck-save E2E"
    Log-Line "app: $script:appExe"
    Log-Line "report: $reportText"
    Save-Settings
    Write-TestSettings

    if ($Only.Count -eq 0 -or $Only -contains 'S1') {
        Log-Line ''
        Log-Line '== S1-stall-warning =='
        $logBefore = Log-Count
        Start-App -StallHook "$StallMs"

        if (-not (Click-MainButton 'Start recording|Iniciar grabaci')) { throw 'Start button not found' }
        $startAt = Get-Date

        $warnText = Wait-Text 'Stalled \d+s|Atascada \d+s' ([int](($StallMs + 6000) / 1000))
        $shown = 'not shown'
        if ($warnText) { $shown = $warnText }
        Add-Result 'S1-stall-warning-visible' 'stall text shown' $shown ($null -ne $warnText)

        $recovered = Wait-Log 'WATCHDOG: frames resumed' $logBefore ([int]($StallMs / 1000 + 15))
        $rec = 'missing'
        if ($recovered) { $rec = 'logged' }
        Add-Result 'S1-recovery-logged' 'WATCHDOG: frames resumed' $rec ($null -ne $recovered)

        $recordSeconds = [int](($StallMs + 5000) / 1000)
        $elapsed = ((Get-Date) - $startAt).TotalSeconds
        if ($elapsed -lt $recordSeconds) { Start-Sleep -Seconds ([int]($recordSeconds - $elapsed)) }
        if (-not (Click-MainButton 'Stop recording|Detener grabaci')) { throw 'Stop button not found' }

        $finalized = Wait-Log 'Recorder: finalized' $logBefore 25
        $fin = 'missing'
        if ($finalized) { $fin = 'finalized' }
        Add-Result 'S1-finalize-after-stall' 'Recorder: finalized' $fin ($null -ne $finalized)

        $file = Get-LatestRecording
        $duration = 0.0
        $name = '<none>'
        if ($file) { $duration = Get-VideoSeconds $file.FullName; $name = $file.Name }
        Add-Result 'S1-file-playable' 'video stream > 3 s' ("$([Math]::Round($duration,1))s ($name)") ($duration -gt 3.0)
        Log-Line ("file: $name")
        Kill-App
    }

    if ($Only.Count -eq 0 -or $Only -contains 'S2') {
        Log-Line ''
        Log-Line '== S2-stuck-finalize-rescue =='
        $logBefore = Log-Count
        Start-App -HangHook '1'

        if (-not (Click-MainButton 'Start recording|Iniciar grabaci')) { throw 'Start button not found' }
        Start-Sleep -Seconds 6

        $stopAt = Get-Date
        if (-not (Click-MainButton 'Stop recording|Detener grabaci')) { throw 'Stop button not found' }

        $busy = Wait-Text 'Still saving|Sigue guardando' 25
        $b = 'not shown'
        if ($busy) { $b = $busy }
        Add-Result 'S2-slow-save-message' 'loader says still saving' $b ($null -ne $busy)

        $responsive = Test-WindowResponsive
        Add-Result 'S2-window-responsive' 'SendMessageTimeout answers' ($(if ($responsive) { 'responsive' } else { 'frozen' })) $responsive

        $rescueLog = Wait-Log 'finalize stuck for' $logBefore 40
        $r = 'missing'
        if ($rescueLog) { $r = $rescueLog }
        Add-Result 'S2-rescue-logged' 'WATCHDOG: finalize stuck' $r ($null -ne $rescueLog)

        $rescueText = Wait-Text 'Saving got stuck|guardado se atasc' 15
        $rt = 'not shown'
        if ($rescueText) { $rt = $rescueText }
        Add-Result 'S2-rescue-message-shown' 'rescue message visible' $rt ($null -ne $rescueText)

        $responsiveAfter = Test-WindowResponsive
        Add-Result 'S2-window-responsive-after-rescue' 'SendMessageTimeout answers' ($(if ($responsiveAfter) { 'responsive' } else { 'frozen' })) $responsiveAfter

        Start-Sleep -Seconds 2
        $file = Get-LatestRecording
        $duration = 0.0
        $name = '<none>'
        if ($file) { $duration = Get-VideoSeconds $file.FullName; $name = $file.Name }
        Add-Result 'S2-partial-file-playable' 'video stream > 2 s' ("$([Math]::Round($duration,1))s ($name)") ($duration -gt 2.0)
        Log-Line ("file: $name")
        Log-Line ("stuck-save wall time: " + [Math]::Round(((Get-Date) - $stopAt).TotalSeconds, 1) + "s (the worker stays hung by design)")
        Kill-App
    }
}
finally {
    Kill-App
    Remove-Item Env:RECREC_TEST_ENCODER_STALL_MS -ErrorAction SilentlyContinue
    Remove-Item Env:RECREC_TEST_FINALIZE_HANG -ErrorAction SilentlyContinue
    Restore-Settings
}

Log-Line ''
$failed = @($script:results | Where-Object { -not $_.Pass }).Count
if ($failed -eq 0) {
    Log-Line ("ALL STALL TESTS PASSED (" + $script:results.Count + " checks)")
} else {
    Log-Line ("$failed STALL CHECK(S) FAILED (" + ($script:results.Count - $failed) + " passed)")
}

$script:results | ConvertTo-Json | Set-Content $reportJson -Encoding UTF8
if ($failed -eq 0) { exit 0 } else { exit 1 }
