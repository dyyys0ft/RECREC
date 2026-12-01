#requires -Version 5.1
<#
    recrec stress E2E

    Records the screen while many animated windows move (and resize) at once,
    then validates that the recording engine survives the load:

      S1  windows moving, no camera/audio (video engine stress)
      S2  windows moving + camera + microphone + system audio
      S3  hammer: 12 windows, faster movement + resizing + camera + audio

    For each test it reports:
      * app CPU average/peak
      * UI responsiveness probes (0 hangs expected)
      * recording duration vs elapsed, fps and the largest gap between frames
      * decode errors, DTS monotonicity
      * slow encoder writes / watchdog / unexpected stop log lines

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-stress.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-stress.ps1 -Only S1
        powershell -ExecutionPolicy Bypass -File tests\e2e-stress.ps1 -AppExe dist\recrec.exe

    WARNING: closes any running recrec instance, changes the app settings
    while it runs (fps 30) and restores them at the end.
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
$framesDir = Join-Path $reportDir 'stress-frames'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "stress-$stamp.txt"
$reportJson = Join-Path $reportDir "stress-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:cores = [Environment]::ProcessorCount
$script:mainHwnd = [IntPtr]::Zero

if (-not (Test-Path $script:appExe)) { throw "App not found: $($script:appExe)" }
foreach ($tool in @('ffmpeg', 'ffprobe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool not found in PATH" }
}
New-Item -ItemType Directory -Force $reportDir | Out-Null
New-Item -ItemType Directory -Force $framesDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -AssemblyName System.Windows.Forms

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Stress {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, IntPtr e);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int ht, uint f);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll", SetLastError=true)]
    public static extern IntPtr SendMessageTimeoutW(IntPtr h, uint msg, IntPtr w, IntPtr l, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);

    public static bool Responsive(IntPtr hwnd, uint timeoutMs) {
        if (hwnd == IntPtr.Zero) return false;
        IntPtr result;
        return SendMessageTimeoutW(hwnd, 0, IntPtr.Zero, IntPtr.Zero, 2, timeoutMs, out result) != IntPtr.Zero;
    }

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

    public static IntPtr FindDialog(string title) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr l) {
            if (!IsWindowVisible(h)) return true;
            if (ClassOf(h) == "#32770") { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@

# Animated WinForms windows that repaint their whole surface ~30 times per
# second, so the captured screen changes constantly.
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Threading;
using System.Windows.Forms;

public static class StressWindows
{
    class StressForm : Form
    {
        public StressForm()
        {
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer |
                ControlStyles.AllPaintingInWmPaint, true);
        }
    }

    static readonly List<Form> forms = new List<Form>();
    static readonly object gate = new object();
    static Thread thread;
    static System.Windows.Forms.Timer timer;
    static volatile int phase;
    static int count;

    public static void Start(int n, int width, int height)
    {
        Stop();
        count = n;
        thread = new Thread(() =>
        {
            Application.EnableVisualStyles();
            int columns = 4;
            for (int i = 0; i < n; i++)
            {
                var form = new StressForm();
                form.FormBorderStyle = FormBorderStyle.None;
                form.ShowInTaskbar = false;
                form.StartPosition = FormStartPosition.Manual;
                form.BackColor = Color.FromArgb(18, 18, 26);
                int column = i % columns;
                int row = i / columns;
                form.Bounds = new Rectangle(10 + column * 470, 10 + row * 350, width, height);
                form.Paint += OnPaint;
                lock (gate) { forms.Add(form); }
                form.Show();
            }
            timer = new System.Windows.Forms.Timer();
            timer.Interval = 30;
            timer.Tick += (s, e) =>
            {
                phase = (phase + 7) % 360;
                lock (gate)
                {
                    foreach (var form in forms)
                    {
                        if (!form.IsDisposed) form.Invalidate();
                    }
                }
            };
            timer.Start();
            Application.Run();
            if (timer != null) { timer.Dispose(); timer = null; }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.IsBackground = true;
        thread.Start();
    }

    static void OnPaint(object sender, PaintEventArgs e)
    {
        var form = (Form)sender;
        int p = phase;
        using (var background = new SolidBrush(Color.FromArgb(255, (p * 3) % 255, 50, 110)))
        {
            e.Graphics.FillRectangle(background, 0, 0, form.Width, form.Height);
        }
        int barX = (p * 5) % Math.Max(1, form.Width - 120);
        e.Graphics.FillRectangle(Brushes.White, barX, 24, 120, form.Height - 48);
        using (var font = new Font("Segoe UI", 20, FontStyle.Bold))
        using (var brush = new SolidBrush(Color.Black))
        {
            e.Graphics.DrawString("STRESS", font, brush, 16, 16);
        }
    }

    public static IntPtr[] Handles()
    {
        lock (gate)
        {
            var list = new List<IntPtr>();
            foreach (var form in forms)
            {
                if (form.IsHandleCreated && !form.IsDisposed) list.Add(form.Handle);
            }
            return list.ToArray();
        }
    }

    public static void Stop()
    {
        var currentTimer = timer;
        timer = null;
        if (currentTimer != null)
        {
            try { currentTimer.Stop(); currentTimer.Dispose(); } catch { }
        }
        List<Form> copy;
        lock (gate) { copy = new List<Form>(forms); forms.Clear(); }
        foreach (var form in copy)
        {
            try
            {
                if (form.IsHandleCreated && !form.IsDisposed)
                    form.BeginInvoke(new Action(() => form.Close()));
            }
            catch { }
        }
        var currentThread = thread;
        thread = null;
        if (currentThread != null) currentThread.Join(2500);
    }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing

[void][Stress]::SetProcessDPIAware()
$canvasW = [Stress]::GetSystemMetrics(0)
$canvasH = [Stress]::GetSystemMetrics(1)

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
    Write-Host ("[{0}] {1,-3} {2,-24} expected={3,-16} actual={4}" -f $tag, $test, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [Stress]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 300
    [Stress]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [Stress]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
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

function Get-MainElement([int]$procId) {
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ProcessIdProperty, $procId)
    foreach ($w in [System.Windows.Automation.AutomationElement]::RootElement.FindAll(
            [System.Windows.Automation.TreeScope]::Children, $cond)) {
        if ($w.Current.ClassName -eq 'WinUIDesktopWin32WindowClass') { return $w }
    }
    return $null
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
    $script:mainHwnd = $h
    if ([Stress]::IsIconic($h)) { [Stress]::ShowWindow($h, 9) | Out-Null }
    [Stress]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [Stress]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 450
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
                    [Stress]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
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

function Dismiss-TaskDialog {
    for ($i = 0; $i -lt 15; $i++) {
        $dialog = [Stress]::FindDialog('recrec')
        if ($dialog -eq [IntPtr]::Zero) { return }
        [Stress]::PostMessageW($dialog, 0x0400 + 102, [IntPtr]103, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 400
    }
}

function Write-TestSettings([string]$audioSource, [bool]$systemAudio, [bool]$webcam) {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = $audioSource
    $settings.systemAudio = $systemAudio
    $settings.webcamEnabled = $webcam
    $settings.showHud = $false
    $settings.recordHud = $false
    $settings.askFileName = $false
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
    $line = Wait-Log 'Recorder: finalized|Recorder: finalize failed' $since 60
    if (-not $line) { throw 'Recording did not finalize (possible hang)' }
    Dismiss-TaskDialog
    Start-Sleep -Milliseconds 900
}

# Loops the stress windows while sampling CPU and probing the app UI.
function Invoke-StressLoop([int]$seconds, [int]$windowCount, [int]$moveDelayMs) {
    $handles = [StressWindows]::Handles()
    $process = Get-Process recrec -ErrorAction Stop | Select-Object -First 1
    $cores = $script:cores
    $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
    $samples = New-Object System.Collections.Generic.List[double]
    $probes = 0
    $probeFailures = 0
    $lastCpu = $process.TotalProcessorTime.TotalSeconds
    $lastSampleTime = 0.0
    $lastProbeTime = 0.0
    $tick = 0

    while ($stopwatch.Elapsed.TotalSeconds -lt $seconds) {
        $t = $stopwatch.Elapsed.TotalSeconds
        for ($i = 0; $i -lt $handles.Count; $i++) {
            $phase = $t * 2.2 + $i * 0.7
            $amplitude = 55 + 8 * $i
            $baseX = 10 + ($i % 4) * 470
            $baseY = 10 + [int]($i / 4) * 350
            $x = [int][Math]::Max(0, $baseX + $amplitude * [Math]::Sin($phase))
            $y = [int][Math]::Max(0, $baseY + $amplitude * [Math]::Cos($phase * 1.3))
            if (($tick % 70) -eq 0 -and ($i % 3) -eq 0) {
                $width = 360 + (($tick / 10) % 2) * 90
                [Stress]::SetWindowPos($handles[$i], [IntPtr]::Zero, $x, $y,
                    $width, 250, 0x0004 -bor 0x0010) | Out-Null
            } else {
                [Stress]::SetWindowPos($handles[$i], [IntPtr]::Zero, $x, $y,
                    0, 0, 0x0001 -bor 0x0004 -bor 0x0010) | Out-Null
            }
        }

        $now = $stopwatch.Elapsed.TotalSeconds
        if ($now - $lastSampleTime -ge 0.3) {
            $process.Refresh()
            $cpu = $process.TotalProcessorTime.TotalSeconds
            $dt = $now - $lastSampleTime
            if ($dt -gt 0) {
                $samples.Add((($cpu - $lastCpu) / $dt) / $cores * 100.0)
            }
            $lastCpu = $cpu
            $lastSampleTime = $now
        }

        if ($now - $lastProbeTime -ge 1.0) {
            $lastProbeTime = $now
            $probes++
            if (-not [Stress]::Responsive($script:mainHwnd, 1500)) { $probeFailures++ }
        }

        Start-Sleep -Milliseconds $moveDelayMs
        $tick++
    }

    $average = ($samples | Measure-Object -Average).Average
    $peak = ($samples | Measure-Object -Maximum).Maximum
    Write-Host ("   app CPU: avg {0:N2} %  peak {1:N2} %  | UI probes {2}, failures {3}" -f `
        $average, $peak, $probes, $probeFailures) -ForegroundColor Yellow
    return [pscustomobject]@{
        Average = $average; Peak = $peak; Probes = $probes; ProbeFailures = $probeFailures
        Samples = $samples.ToArray(); Elapsed = $stopwatch.Elapsed.TotalSeconds
    }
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

function Get-FrameGaps([string]$path) {
    $raw = @(& ffprobe -v error -select_streams v:0 -show_entries packet=pts_time -of csv=p=0 $path)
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
    $maxGap = 0.0
    $sum = 0.0
    $count = 0
    for ($i = 1; $i -lt $times.Count; $i++) {
        $delta = $times[$i] - $times[$i - 1]
        if ($delta -gt 0) {
            if ($delta -gt $maxGap) { $maxGap = $delta }
            $sum += $delta
            $count++
        }
    }
    $average = if ($count -gt 0) { $sum / $count } else { 0.0 }
    return [pscustomobject]@{ MaxGap = $maxGap; AverageGap = $average; Count = $times.Count }
}

function Get-DecodeErrors([string]$path) {
    $output = cmd /c "ffmpeg -v error -i `"$path`" -f null - 2>&1"
    $lines = @($output -split "`r?`n" | Where-Object { $_.Trim().Length -gt 0 })
    return @($lines | Where-Object {
        $_ -match 'corrupt|invalid data|Error while decoding|decode_slice|missing picture|concealing|moov atom|Truncating|partial file'
    })
}

function Get-AudioInfo([string]$path) {
    $json = (& ffprobe -v error -select_streams a:0 -count_packets `
        -show_entries stream=codec_name,channels,nb_read_packets -of json $path) -join "`n"
    $obj = $null
    try { $obj = $json | ConvertFrom-Json } catch { }
    if (-not $obj -or -not $obj.streams -or $obj.streams.Count -eq 0) { return $null }
    return [pscustomobject]@{
        Codec = [string]$obj.streams[0].codec_name
        Channels = [int]$obj.streams[0].channels
        Packets = [int]$obj.streams[0].nb_read_packets
    }
}

# ---------------------------------------------------------------------------
# Test runner
# ---------------------------------------------------------------------------
function Run-StressTest {
    param(
        [string]$Name,
        [string]$AudioSource,
        [bool]$SystemAudio,
        [bool]$Webcam,
        [int]$Windows,
        [int]$Seconds,
        [int]$MoveDelayMs,
        [double]$MaxCpu,
        [double]$MaxGap,
        [int]$MinFps
    )

    Write-Step "$Name ($Windows windows, ${Seconds}s)"
    Kill-App
    Write-TestSettings $AudioSource $SystemAudio $Webcam
    $script:main = Start-App
    Start-Sleep -Seconds 2
    $script:mainHwnd = [IntPtr]$script:main.Current.NativeWindowHandle
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    $logStart = Log-Count

    $tone = $null
    if ($SystemAudio) { $tone = Start-Tone ($Seconds + 20) }

    [StressWindows]::Start($Windows, 380, 240)
    Start-Sleep -Seconds 2
    $handleCount = ([StressWindows]::Handles()).Count
    Add-Result $Name 'stress windows' "$Windows" "$handleCount" ($handleCount -eq $Windows)

    try {
        Start-Recording
        $image = Invoke-StressLoop $Seconds $Windows $MoveDelayMs
    }
    finally {
        if ($tone) { $tone.Stop() }
    }
    $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
    Stop-Recording
    $finalizeSeconds = $stopwatch.Elapsed.TotalSeconds
    [StressWindows]::Stop()
    Start-Sleep -Milliseconds 800

    $file = Get-NewRecording $before
    if (-not $file) { throw "$Name recording file not found" }
    Write-Host "file: $($file.FullName)" -ForegroundColor DarkGray

    $info = Get-VideoInfo $file.FullName
    $gaps = Get-FrameGaps $file.FullName
    $errors = Get-DecodeErrors $file.FullName
    $audio = Get-AudioInfo $file.FullName

    Add-Result $Name 'app cpu avg' "<= $MaxCpu %" "$([Math]::Round($image.Average,2)) %" ($image.Average -le $MaxCpu)
    Add-Result $Name 'app cpu peak' '<= 35 %' "$([Math]::Round($image.Peak,2)) %" ($image.Peak -le 35)
    Add-Result $Name 'UI responsive' '0 failures' "$($image.ProbeFailures)/$($image.Probes)" ($image.ProbeFailures -eq 0)
    Add-Result $Name 'resolution' "$canvasW x $canvasH" "$($info.Width) x $($info.Height)" `
        ($info.Width -eq $canvasW -and $info.Height -eq $canvasH)
    Add-Result $Name 'duration' ">= $([Math]::Round($Seconds*0.85,1))s" "$([Math]::Round($info.Duration,2))s" `
        ($info.Duration -ge $Seconds * 0.85)
    $fpsValue = 0.0
    if ($info.Fps -match '^(\d+)/(\d+)$') {
        $num = [double]$Matches[1]
        $den = [double]$Matches[2]
        if ($den -gt 0) { $fpsValue = $num / $den }
    }
    Add-Result $Name 'fps' ">= $MinFps" "$([Math]::Round($fpsValue,1))" ($fpsValue -ge $MinFps)
    Add-Result $Name 'max frame gap' "<= $MaxGap s" "$([Math]::Round($gaps.MaxGap,3))s" ($gaps.MaxGap -le $MaxGap)
    Add-Result $Name 'average frame gap' '<= 0.2 s' "$([Math]::Round($gaps.AverageGap,3))s" ($gaps.AverageGap -le 0.2)
    Add-Result $Name 'decode errors' '0 corrupt' "$($errors.Count)" ($errors.Count -eq 0)
    Add-Result $Name 'finalize time' '<= 10 s' "$([Math]::Round($finalizeSeconds,1))s" ($finalizeSeconds -le 10)

    if ($SystemAudio -or $AudioSource -ne 'none') {
        Add-Result $Name 'audio track' 'aac present' `
            $(if ($audio) { "$($audio.Codec) $($audio.Packets) pk" } else { 'missing' }) ($null -ne $audio -and $audio.Codec -eq 'aac')
    }

    $newLines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue |
        Select-Object -Skip $logStart)
    $slowWrites = @($newLines | Where-Object { $_ -match 'slow WriteSample' })
    $watchdog = @($newLines | Where-Object { $_ -match 'WATCHDOG' })
    $unexpected = @($newLines | Where-Object { $_ -match 'Unexpected stop' })
    Add-Result $Name 'slow encoder writes' '<= 2' "$($slowWrites.Count)" ($slowWrites.Count -le 2)
    Add-Result $Name 'no-frame watchdog' '0' "$($watchdog.Count)" ($watchdog.Count -eq 0)
    Add-Result $Name 'unexpected stops' '0' "$($unexpected.Count)" ($unexpected.Count -eq 0)

    return [pscustomobject]@{ File = $file; Info = $info; Gaps = $gaps; Image = $image; Audio = $audio }
}

function Should-Run([string]$name) {
    if ($Only.Count -eq 0) { return $true }
    return ($Only -contains $name)
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) { throw 'settings.json not found; run recrec once first' }

Write-Host "recrec stress E2E" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "canvas: ${canvasW}x${canvasH}"
Write-Host "report: $reportText"

try {
    if (Should-Run 'S1') {
        Run-StressTest -Name 'S1' -AudioSource 'none' -SystemAudio $false -Webcam $false `
            -Windows 8 -Seconds 10 -MoveDelayMs 30 -MaxCpu 5.0 -MaxGap 0.6 -MinFps 22 | Out-Null
    }

    if (Should-Run 'S2') {
        Run-StressTest -Name 'S2' -AudioSource 'default' -SystemAudio $true -Webcam $true `
            -Windows 8 -Seconds 10 -MoveDelayMs 30 -MaxCpu 8.0 -MaxGap 0.6 -MinFps 22 | Out-Null
    }

    if (Should-Run 'S3') {
        Run-StressTest -Name 'S3' -AudioSource 'default' -SystemAudio $true -Webcam $true `
            -Windows 12 -Seconds 12 -MoveDelayMs 20 -MaxCpu 9.0 -MaxGap 1.0 -MinFps 18 | Out-Null
    }
}
finally {
    [StressWindows]::Stop()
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
$lines.Add("recrec stress report - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("canvas: ${canvasW}x${canvasH}  cores: $($script:cores)")
$lines.Add("")
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-3} {2,-24} expected={3,-16} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content $reportJson -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL STRESS TESTS PASSED ($passed checks)" -ForegroundColor Green
} else {
    Write-Host "$failed STRESS CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"

if ($failed -gt 0) { exit 1 }


