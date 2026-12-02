#requires -Version 5.1
<#
    recrec audio quality E2E

    Records a continuous 440 Hz tone through the real app and checks that the
    audio is continuous (no dropouts), in four configurations:

      A  system audio only (loopback)
      B  microphone only (tone played through the speakers)
      C  microphone + system audio
      D  microphone + system audio while the screen encoder is under load
      E  same as D at 60 fps (heavier encoder backpressure)
      F  system audio only while the PC is silent (loopback sends no packets)
      G  system audio at 50 % speaker volume (level must not follow it)

    For every file it reports codec/format, duration vs video, volume and the
    silent gaps detected inside the tone (a dropout shows up as a gap).

    Usage:
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio.ps1
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio.ps1 -Only A,C
        powershell -ExecutionPolicy Bypass -File tests\e2e-audio.ps1 -AppExe dist\recrec.exe

    WARNING: closes any running recrec instance, changes the app settings
    while it runs and restores them at the end.
#>
param(
    [string]$AppExe = "",
    [string[]]$Only = @(),
    [int]$Seconds = 8,
    [switch]$KeepSettings
)

$ErrorActionPreference = 'Stop'

# Allow both "-Only A,C" (one string when launched with -File) and
# "-Only A -Only C".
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
$wavDir = Join-Path $reportDir 'audio'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$reportText = Join-Path $reportDir "audio-$stamp.txt"
$reportJson = Join-Path $reportDir "audio-$stamp.json"
$script:results = New-Object System.Collections.ArrayList
$script:proc = $null
$script:originalSettings = $null
$script:testName = ''
$script:testBefore = @()
$script:logSince = 0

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
public static class AudioE2E {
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
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();

    public static string ClassOf(IntPtr h) { var s = new StringBuilder(256); GetClassNameW(h, s, 256); return s.ToString(); }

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

# Animated windows used by the "under load" variant.
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Threading;
using System.Windows.Forms;

public static class AudioStressWindows
{
    class StressForm : Form
    {
        public StressForm()
        {
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint, true);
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
            for (int i = 0; i < n; i++)
            {
                var form = new StressForm();
                form.FormBorderStyle = FormBorderStyle.None;
                form.ShowInTaskbar = false;
                form.StartPosition = FormStartPosition.Manual;
                form.Bounds = new Rectangle(10 + (i % 4) * 470, 10 + (i / 4) * 350, width, height);
                form.Paint += OnPaint;
                lock (gate) { forms.Add(form); }
                form.Show();
            }
            timer = new System.Windows.Forms.Timer();
            timer.Interval = 30;
            timer.Tick += (s, e) =>
            {
                phase = (phase + 7) % 360;
                lock (gate) { foreach (var f in forms) if (!f.IsDisposed) f.Invalidate(); }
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
            e.Graphics.FillRectangle(background, 0, 0, form.Width, form.Height);
        int barX = (p * 5) % Math.Max(1, form.Width - 120);
        e.Graphics.FillRectangle(Brushes.White, barX, 24, 120, form.Height - 48);
    }

    public static IntPtr[] Handles()
    {
        lock (gate)
        {
            var list = new List<IntPtr>();
            foreach (var f in forms) if (f.IsHandleCreated && !f.IsDisposed) list.Add(f.Handle);
            return list.ToArray();
        }
    }

    public static void Stop()
    {
        var currentTimer = timer;
        timer = null;
        if (currentTimer != null) { try { currentTimer.Stop(); currentTimer.Dispose(); } catch { } }
        List<Form> copy;
        lock (gate) { copy = new List<Form>(forms); forms.Clear(); }
        foreach (var form in copy)
        {
            try { if (form.IsHandleCreated && !form.IsDisposed) form.BeginInvoke(new Action(() => form.Close())); } catch { }
        }
        var currentThread = thread;
        thread = null;
        if (currentThread != null) currentThread.Join(2500);
    }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing

# Default render endpoint volume, used by scenario G: loopback capture follows
# the Windows output volume, so the app must cancel it out.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorComObject { }
[ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDeviceEnumerator {
  int EnumAudioEndpoints(int f, int s, out IntPtr c);
  int GetDefaultAudioEndpoint(int f, int role, out IMMDevice d);
  int GetDevice(string id, out IMMDevice d);
  int RegisterEndpointNotificationCallback(IntPtr cb);
  int UnregisterEndpointNotificationCallback(IntPtr cb);
}
[ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevice {
  int Activate(ref Guid iid, int ctx, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object o);
  int OpenPropertyStore(int access, out IntPtr store);
  int GetId(out IntPtr id);
  int GetState(out int state);
}
[ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAudioEndpointVolume {
  int RegisterControlChangeNotify(IntPtr cb);
  int UnregisterControlChangeNotify(IntPtr cb);
  int GetChannelCount(out uint n);
  int SetMasterVolumeLevel(float db, ref Guid ctx);
  int SetMasterVolumeLevelScalar(float level, ref Guid ctx);
  int GetMasterVolumeLevel(out float db);
  int GetMasterVolumeLevelScalar(out float level);
  int SetChannelVolumeLevel(uint ch, float db, ref Guid ctx);
  int SetChannelVolumeLevelScalar(uint ch, float level, ref Guid ctx);
  int GetChannelVolumeLevel(uint ch, out float db);
  int GetChannelVolumeLevelScalar(uint ch, out float level);
  int SetMute(bool mute, ref Guid ctx);
  int GetMute(out bool mute);
}
public static class RenderVolume
{
    static IAudioEndpointVolume Get()
    {
        var e = (IMMDeviceEnumerator)(new MMDeviceEnumeratorComObject());
        IMMDevice d; Marshal.ThrowExceptionForHR(e.GetDefaultAudioEndpoint(0, 1, out d));
        Guid iid = typeof(IAudioEndpointVolume).GUID;
        object o; Marshal.ThrowExceptionForHR(d.Activate(ref iid, 1, IntPtr.Zero, out o));
        return (IAudioEndpointVolume)o;
    }
    public static float GetLevel() { float v; Get().GetMasterVolumeLevelScalar(out v); return v; }
    public static void SetLevel(float v) { var g = Guid.Empty; Get().SetMasterVolumeLevelScalar(v, ref g); }
    public static bool GetMute() { bool m; Get().GetMute(out m); return m; }
    public static void SetMute(bool m) { var g = Guid.Empty; Get().SetMute(m, ref g); }
}
'@

[void][AudioE2E]::SetProcessDPIAware()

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
    Write-Host ("[{0}] {1,-4} {2,-24} expected={3,-16} actual={4}" -f $tag, $test, $metric, $expected, $actual) -ForegroundColor $color
}

function Click([int]$x, [int]$y) {
    [AudioE2E]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 300
    [AudioE2E]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [AudioE2E]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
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
    if ([AudioE2E]::IsIconic($h)) { [AudioE2E]::ShowWindow($h, 9) | Out-Null }
    [AudioE2E]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [AudioE2E]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 450
    return $main
}

function Click-MainButton([string]$pattern, [int]$timeoutSec = 12) {
    $deadline = (Get-Date).AddSeconds($timeoutSec)
    while ((Get-Date) -lt $deadline) {
        $main = ForegroundMain
        $button = Get-ButtonElement $main $pattern
        if ($button) {
            # UIA Invoke works even if the window is not the active one.
            try {
                $invoke = $button.GetCurrentPattern(
                    [System.Windows.Automation.InvokePattern]::Pattern)
                $invoke.Invoke()
                Start-Sleep -Milliseconds 500
                return $true
            }
            catch { }

            $r = $button.Current.BoundingRectangle
            if ($r.Width -gt 0 -and $r.Height -gt 0) {
                Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2))
                try {
                    $hwnd = [IntPtr]$main.Current.NativeWindowHandle
                    [AudioE2E]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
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

# Reads the per-capture session summary the app writes to the log. This proves
# the WASAPI pipeline itself kept up, independently of the audio content.
function Get-SessionSummaries {
    $found = @()
    if (-not (Test-Path $script:logPath)) { return $found }
    $lines = @(Get-Content $script:logPath -Encoding UTF8 -ErrorAction SilentlyContinue)
    $start = [Math]::Min($script:logSince, $lines.Count)
    for ($i = $start; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match 'Audio: (system|mic) session ([\d.]+) s, (\d+) packets, (\d+) frames, (\d+) discontinuities, (\d+) gaps filled') {
            $found += [pscustomobject]@{
                Source = $Matches[1]
                Seconds = [double]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
                Packets = [int]$Matches[3]
                Frames = [int]$Matches[4]
                Discontinuities = [int]$Matches[5]
                Gaps = [int]$Matches[6]
            }
        }
    }
    return $found
}

function Kill-App {    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 900
}

function Dismiss-TaskDialog {
    for ($i = 0; $i -lt 15; $i++) {
        $dialog = [AudioE2E]::FindDialog('recrec')
        if ($dialog -eq [IntPtr]::Zero) { return }
        [AudioE2E]::PostMessageW($dialog, 0x0400 + 102, [IntPtr]103, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 400
    }
}

function Write-TestSettings([string]$audioSource, [bool]$systemAudio, [int]$fps = 30) {
    $settings = $script:originalSettings | ConvertFrom-Json
    $settings.audioSource = $audioSource
    $settings.systemAudio = $systemAudio
    # The "Microphone" check box: these scenarios want the microphone on
    # unless the audioSource wrapper says otherwise (none/loopback = no mic).
    $settings.microphoneEnabled = ($audioSource -ne 'none' -and $audioSource -ne 'loopback')
    $settings.webcamEnabled = $false
    $settings.showHud = $false
    $settings.recordHud = $false
    $settings.askFileName = $false
    $settings.fps = $fps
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
    $script:logSince = $since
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
        # Loud enough that Windows' "communications" ducking (which lowers
        # playback while a microphone is in use) still leaves a clear tone.
        $writer.Write([int16]([Math]::Sin(2.0 * [Math]::PI * $freq * $i / $sampleRate) * 26000))
    }
    $writer.Close()
    $stream.Close()
}

function Start-Tone([double]$seconds = 20) {
    try {
        $path = Join-Path $env:TEMP 'recrec-tone.wav'
        New-ToneWav $path $seconds
        $player = New-Object System.Media.SoundPlayer $path
        $player.PlayLooping()
        return $player
    } catch { return $null }
}

function Get-VideoInfo([string]$path) {
    # Duration of the VIDEO stream, not the container: ffprobe's format
    # duration is the longest track, so a stretched audio track would be
    # compared against itself and the A/V desync would pass unnoticed.
    $durationText = ((& ffprobe -v error -select_streams v:0 -show_entries stream=duration -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    if (-not $durationText) {
        $durationText = ((& ffprobe -v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 $path) -join '').Trim()
    }
    $duration = 0.0
    [void][double]::TryParse($durationText, [System.Globalization.NumberStyles]::Float,
        [System.Globalization.CultureInfo]::InvariantCulture, [ref]$duration)
    return [pscustomobject]@{ Duration = $duration }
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

# Extracts the audio, measures its level and counts silent gaps inside the tone.
function Get-AudioQuality([string]$video, [string]$name) {
    $wav = Join-Path $wavDir "$name.wav"
    if (Test-Path $wav) { Remove-Item $wav -Force }
    & ffmpeg -v error -y -i $video -vn -ac 2 -ar 48000 -c:a pcm_s16le $wav 2>$null
    if (-not (Test-Path $wav)) { return $null }

    $volume = 0.0
    $meanVolume = 0.0
    $volOutput = cmd /c "ffmpeg -i `"$wav`" -af volumedetect -f null - 2>&1"
    foreach ($line in ($volOutput -split "`r?`n")) {
        if ($line -match 'max_volume:\s*(-?[\d.]+) dB') {
            $volume = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
        }
        if ($line -match 'mean_volume:\s*(-?[\d.]+) dB') {
            $meanVolume = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
        }
    }

    $duration = (Get-VideoInfo $wav).Duration
    # Detect gaps relative to the tone we actually got: a microphone can
    # capture the tone 20 dB lower than the loopback, and a fixed -40 dB
    # threshold would report the quiet tone itself as silence.
    $noiseDb = [Math]::Max(-55.0, $volume - 20.0)
    $noiseText = $noiseDb.ToString('0.#', [System.Globalization.CultureInfo]::InvariantCulture)
    $silenceOutput = cmd /c "ffmpeg -i `"$wav`" -af silencedetect=noise=${noiseText}dB:d=0.04 -f null - 2>&1"
    $starts = New-Object System.Collections.Generic.List[double]
    $ends = New-Object System.Collections.Generic.List[double]
    foreach ($line in ($silenceOutput -split "`r?`n")) {
        if ($line -match 'silence_start:\s*(-?[\d.]+)') {
            $starts.Add([double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture))
        }
        elseif ($line -match 'silence_end:\s*(-?[\d.]+)') {
            $ends.Add([double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture))
        }
    }

    $gaps = New-Object System.Collections.Generic.List[double]
    for ($i = 0; $i -lt [Math]::Min($starts.Count, $ends.Count); $i++) {
        $start = $starts[$i]
        $end = $ends[$i]
        if ($start -lt 0.6 -or $end -gt $duration - 0.6) { continue }
        if ($end - $start -ge 0.04) { $gaps.Add($end - $start) }
    }

    return [pscustomobject]@{
        Wav = $wav
        MaxVolume = $volume
        MeanVolume = $meanVolume
        Gaps = $gaps.ToArray()
        GapCount = $gaps.Count
        MaxGap = if ($gaps.Count -gt 0) { ($gaps | Measure-Object -Maximum).Maximum } else { 0.0 }
    }
}

function Should-Run([string]$name) {
    if ($Only.Count -eq 0) { return $true }
    return ($Only -contains $name)
}

# ---------------------------------------------------------------------------
# Runner
# ---------------------------------------------------------------------------
function Run-AudioTest {
    param(
        [string]$Name,
        [string]$AudioSource,
        [bool]$SystemAudio,
        [int]$Fps,
        [bool]$Load,
        [bool]$MicContentCheck,
        [bool]$PlayTone = $true,
        [bool]$ExpectSilence = $false,
        [double]$MinToneDb = -38.0
    )

    Write-Step "$Name"
    Kill-App
    Write-TestSettings $AudioSource $SystemAudio $Fps
    $script:main = Start-App
    Start-Sleep -Seconds 2
    $script:testName = $Name
    $before = @(Get-Recordings | ForEach-Object { $_.FullName })
    $script:testBefore = $before

    $tone = if ($PlayTone) { Start-Tone ($Seconds + 10) } else { $null }
    $handles = @()
    if ($Load) {
        [AudioStressWindows]::Start(8, 380, 240)
        Start-Sleep -Seconds 2
        $handles = [AudioStressWindows]::Handles()
    }

    try {
        Start-Recording
        if ($Load) {
            $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
            $tick = 0
            while ($stopwatch.Elapsed.TotalSeconds -lt $Seconds) {
                for ($i = 0; $i -lt $handles.Count; $i++) {
                    $phase = $stopwatch.Elapsed.TotalSeconds * 2.2 + $i * 0.7
                    $x = [int][Math]::Max(0, 10 + ($i % 4) * 470 + 55 * [Math]::Sin($phase))
                    $y = [int][Math]::Max(0, 10 + [int]($i / 4) * 350 + 55 * [Math]::Cos($phase * 1.3))
                    [AudioE2E]::SetWindowPos($handles[$i], [IntPtr]::Zero, $x, $y,
                        0, 0, 0x0001 -bor 0x0004 -bor 0x0010) | Out-Null
                }
                Start-Sleep -Milliseconds 25
                $tick++
            }
        }
        else {
            Start-Sleep -Seconds $Seconds
        }
        Stop-Recording
    }
    finally {
        if ($tone) { $tone.Stop() }
        if ($Load) { [AudioStressWindows]::Stop() }
    }

    $file = Get-NewRecording $before
    if (-not $file) { throw "$Name recording not found" }
    Write-Host "file: $($file.FullName)" -ForegroundColor DarkGray

    # Capture level checks: the app logs one summary per endpoint.
    foreach ($summary in (Get-SessionSummaries)) {
        $label = if ($summary.Source -eq 'system') { 'system' } else { 'mic' }
        Add-Result $Name "$label discontinuities" '0' "$($summary.Discontinuities)" ($summary.Discontinuities -eq 0)
        if ($ExpectSilence) {
            # Silence can arrive two ways: the endpoint delivers silent
            # packets (common), or it delivers nothing and the capture fills
            # the gap itself. Either keeps the track in sync.
            Add-Result $Name "$label silent fill" 'gaps > 0 or packets > 0' "$($summary.Gaps) gaps, $($summary.Packets) packets" (($summary.Gaps -gt 0) -or ($summary.Packets -gt 0))
        }
        else {
            Add-Result $Name "$label capture gaps" '0' "$($summary.Gaps)" ($summary.Gaps -eq 0)
            Add-Result $Name "$label packets" '> 0' "$($summary.Packets)" ($summary.Packets -gt 0)
        }
        Add-Result $Name "$label capture seconds" ">= $($Seconds - 1)" `
            "$([Math]::Round($summary.Seconds,1))" ($summary.Seconds -ge ($Seconds - 1))
    }

    $video = Get-VideoInfo $file.FullName
    $audio = Get-AudioInfo $file.FullName
    $quality = Get-AudioQuality $file.FullName $Name

    if (-not $audio) {
        Add-Result $Name 'audio stream' 'aac present' 'missing' $false
        return
    }
    if (-not $quality) {
        Add-Result $Name 'audio extracted' 'wav readable' 'failed' $false
        return
    }
    Add-Result $Name 'audio codec' 'aac 48000 Hz 2 ch' `
        "$($audio.Codec) $($audio.SampleRate) $($audio.Channels)ch" `
        ($audio.Codec -eq 'aac' -and $audio.SampleRate -eq 48000 -and $audio.Channels -eq 2)
    Add-Result $Name 'audio packets' '> 0' "$($audio.Packets)" ($audio.Packets -gt 0)
    $delta = [Math]::Abs($video.Duration - (Get-VideoInfo $quality.Wav).Duration)
    Add-Result $Name 'length matches video' '<= 0.6s' "$([Math]::Round($delta,2))s" ($delta -le 0.6)

    $contentOk = $true
    if ($ExpectSilence) {
        # Mean, not max: a stray click or notification during the recording
        # must not fail the check, while real audio playing would raise it.
        Add-Result $Name 'silence kept in sync' 'mean <= -60 dB' "$($quality.MeanVolume) dB (max $($quality.MaxVolume) dB)" ($quality.MeanVolume -le -60.0)
        return
    }
    if ($MicContentCheck -and $quality.MaxVolume -lt $MinToneDb) {
        $contentOk = $false
        Write-Host "   note: the microphone did not pick up the tone (max $($quality.MaxVolume) dB); content check skipped" -ForegroundColor DarkYellow
    }
    else {
        Add-Result $Name 'tone level' "> $MinToneDb dB" "$($quality.MaxVolume) dB" ($quality.MaxVolume -gt $MinToneDb)
    }

    if ($contentOk) {
        if ($MicContentCheck) {
            Write-Host "   gaps: $($quality.GapCount) (max $([Math]::Round($quality.MaxGap*1000)) ms) - informational, microphone pickup" -ForegroundColor DarkGray
        }
        else {
            Add-Result $Name 'dropouts in tone' '0 gaps >= 40 ms' "$($quality.GapCount) (max $([Math]::Round($quality.MaxGap*1000)) ms)" `
                ($quality.GapCount -eq 0)
        }
    }
    else {
        Write-Host "   gaps: $($quality.GapCount) (max $([Math]::Round($quality.MaxGap*1000)) ms) - informational" -ForegroundColor DarkGray
    }
}

Kill-App
if (Test-Path $script:settingsPath) {
    $script:originalSettings = Get-Content $script:settingsPath -Raw -Encoding UTF8
}
if (-not $script:originalSettings) { throw 'settings.json not found; run recrec once first' }

Write-Host "recrec audio quality E2E" -ForegroundColor White
Write-Host "app: $($script:appExe)"
Write-Host "report: $reportText"

try {
    if (Should-Run 'A') {
        Run-AudioTest -Name 'A-system' -AudioSource 'none' -SystemAudio $true -Fps 30 -Load $false -MicContentCheck $false
    }
    if (Should-Run 'B') {
        Run-AudioTest -Name 'B-mic' -AudioSource 'default' -SystemAudio $false -Fps 30 -Load $false -MicContentCheck $true
    }
    if (Should-Run 'C') {
        Run-AudioTest -Name 'C-both' -AudioSource 'default' -SystemAudio $true -Fps 30 -Load $false -MicContentCheck $false
    }
    if (Should-Run 'D') {
        Run-AudioTest -Name 'D-both-load' -AudioSource 'default' -SystemAudio $true -Fps 30 -Load $true -MicContentCheck $false
    }
    if (Should-Run 'E') {
        Run-AudioTest -Name 'E-both-load60' -AudioSource 'default' -SystemAudio $true -Fps 60 -Load $true -MicContentCheck $false
    }
    if (Should-Run 'G') {
        # Windows applies the output volume before the loopback tap. At 50 %
        # that used to cost ~10 dB; the app must cancel it out.
        $script:originalVolume = [RenderVolume]::GetLevel()
        $script:originalMute = [RenderVolume]::GetMute()
        try {
            [RenderVolume]::SetMute($false)
            [RenderVolume]::SetLevel([float]0.5)
            Run-AudioTest -Name 'G-volume50' -AudioSource 'none' -SystemAudio $true -Fps 30 -Load $false -MicContentCheck $false -MinToneDb -10.0
        }
        finally {
            [RenderVolume]::SetLevel([float]$script:originalVolume)
            [RenderVolume]::SetMute($script:originalMute)
        }
    }
    if (Should-Run 'F') {
        # Nothing playing: the loopback endpoint delivers no packets at all.
        # The capture must still produce an audio track as long as the video.
        Run-AudioTest -Name 'F-silence' -AudioSource 'none' -SystemAudio $true -Fps 30 -Load $false -MicContentCheck $false -PlayTone $false -ExpectSilence $true
    }
}
finally {
    [AudioStressWindows]::Stop()
    if ($script:originalVolume -ne $null) {
        [RenderVolume]::SetLevel([float]$script:originalVolume)
        [RenderVolume]::SetMute($script:originalMute)
    }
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
$lines.Add("recrec audio quality report - $stamp")
$lines.Add("app: $($script:appExe)")
$lines.Add("")
foreach ($r in $script:results) {
    $tag = if ($r.Pass) { 'PASS' } else { 'FAIL' }
    $lines.Add(("[{0}] {1,-12} {2,-22} expected={3,-16} actual={4}" -f $tag, $r.Test, $r.Metric, $r.Expected, $r.Actual))
}
$lines.Add("")
$lines.Add("Summary: $passed passed, $failed failed")
$lines | Set-Content $reportText -Encoding UTF8
$script:results | ConvertTo-Json -Depth 4 | Set-Content $reportJson -Encoding UTF8

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL AUDIO TESTS PASSED ($passed checks)" -ForegroundColor Green
} else {
    Write-Host "$failed AUDIO CHECK(S) FAILED ($passed passed)" -ForegroundColor Red
}
Write-Host "report: $reportText"
Write-Host "wavs: $wavDir"
if ($failed -gt 0) { exit 1 }

