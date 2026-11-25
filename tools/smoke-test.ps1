param(
    [string]$Exe = "$PSScriptRoot\..\build\Release\recrec.exe",
    [int]$Seconds = 6
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $Exe)) {
    throw "recrec.exe not found at $Exe"
}

Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Process -FilePath $Exe
Start-Sleep -Seconds 6

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$process = Get-Process recrec | Select-Object -First 1
$root = [System.Windows.Automation.AutomationElement]::FromHandle($process.MainWindowHandle)
if (-not $root) {
    throw "Could not attach to the recrec window."
}

function Find-ByName([string]$name) {
    $condition = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::NameProperty, $name)
    return $root.FindFirst(
        [System.Windows.Automation.TreeScope]::Descendants, $condition)
}

$start = Find-ByName "Start recording"
if (-not $start) {
    throw "Start recording button was not found."
}

$start.GetCurrentPattern(
    [System.Windows.Automation.InvokePattern]::Pattern).Invoke()
Write-Host "Recording..."
Start-Sleep -Seconds $Seconds

$stop = Find-ByName "Stop recording"
if (-not $stop) {
    throw "Stop recording button was not found."
}

$stop.GetCurrentPattern(
    [System.Windows.Automation.InvokePattern]::Pattern).Invoke()
Write-Host "Stopping..."
Start-Sleep -Seconds 5

$settingsPath = Join-Path $env:LOCALAPPDATA "Recrec\settings.json"
$settings = Get-Content $settingsPath -Raw | ConvertFrom-Json
$outputDir = $settings.outputDir

$file = Get-ChildItem $outputDir -Filter *.mp4 -File |
    Sort-Object LastWriteTime -Descending |
    Select-Object -First 1

if (-not $file) {
    throw "No MP4 was produced in $outputDir"
}

Write-Host ("Output: {0} ({1:N0} bytes)" -f $file.FullName, $file.Length)

$ffprobe = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Links\ffprobe.exe"
if (Test-Path $ffprobe) {
    & $ffprobe -v error -show_entries `
        stream=codec_name,width,height,avg_frame_rate,duration `
        -of csv=p=0 $file.FullName
}

$shell = New-Object -ComObject Shell.Application
$selected = $false
foreach ($window in $shell.Windows()) {
    try {
        if ($window.LocationURL -match [regex]::Escape($outputDir.Replace('\', '/'))) {
            foreach ($item in $window.Document.SelectedItems()) {
                if ($item.Path -eq $file.FullName) {
                    $selected = $true
                }
            }
        }
    } catch { }
}
Write-Host ("Explorer selected the new file: {0}" -f $selected)
