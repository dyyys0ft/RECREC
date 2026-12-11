#requires -Version 5.1
<#
    End-to-end test for the local upload ledger and recovery queue.

    It starts a local HTTPS S3-like server, points RECREC at it through a
    temporary settings file, seeds two pending videos and verifies that both
    reach "uploaded" in uploads.json. Then it forces the mock server to fail,
    verifies that a recovery task (status failed + error + nextRetryAt) is
    created, restores the server and verifies that the retry uploads the file.

    The user's real settings.json and uploads.json are never touched: the app
    honors RECREC_SETTINGS_PATH and RECREC_UPLOAD_HISTORY_PATH.
#>
param(
    [string]$AppExe = "",
    [int]$Port = 9443
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $AppExe) { $AppExe = Join-Path $root "build\Release\recrec.exe" }
if (-not (Test-Path $AppExe)) { throw "App not found: $AppExe" }

$work = Join-Path $env:TEMP "recrec-e2e-upload"
$videos = Join-Path $work "videos"
$objects = Join-Path $work "objects"
$settingsPath = Join-Path $work "settings.json"
$historyPath = Join-Path $work "uploads.json"
$modeFile = Join-Path $work "mode.txt"
$logFile = Join-Path $work "requests.jsonl"
$serverScript = Join-Path $PSScriptRoot "mock-r2-server.cjs"
$openssl = "C:\Program Files\Git\usr\bin\openssl.exe"
$node = (Get-Command node -ErrorAction Stop).Source

$oldSettingsOverride = $env:RECREC_SETTINGS_PATH
$oldHistoryOverride = $env:RECREC_UPLOAD_HISTORY_PATH
$wasRunning = $null -ne (Get-Process recrec -ErrorAction SilentlyContinue | Select-Object -First 1)
$server = $null
$app = $null
$thumbprint = $null
$passed = 0
$failed = 0
function Pass($name) { Write-Host "PASS $name" -ForegroundColor Green; $script:passed++ }
function Fail($name, $detail = "") { Write-Host "FAIL $name  $detail" -ForegroundColor Red; $script:failed++ }

function Write-JsonFile($path, $value) {
    $json = $value | ConvertTo-Json -Depth 12
    [System.IO.File]::WriteAllText($path, $json,
        (New-Object System.Text.UTF8Encoding($false)))
}

function Read-History {
    if (-not (Test-Path $historyPath)) { return $null }
    try { return Get-Content $historyPath -Raw | ConvertFrom-Json } catch { return $null }
}

function Stop-Recrec {
    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 700
}

function Start-Recrec {
    $env:RECREC_SETTINGS_PATH = $settingsPath
    $env:RECREC_UPLOAD_HISTORY_PATH = $historyPath
    $script:app = Start-Process -FilePath $AppExe `
        -WorkingDirectory (Split-Path -Parent $AppExe) -PassThru
    Start-Sleep -Milliseconds 500
}

function Wait-History($paths, $status, $seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) {
        $history = Read-History
        if ($history) {
            $ok = $true
            foreach ($path in $paths) {
                $record = @($history.records | Where-Object { $_.path -eq $path }) |
                    Select-Object -First 1
                if (-not $record -or $record.status -ne $status) { $ok = $false; break }
            }
            if ($ok) { return $history }
        }
        Start-Sleep -Milliseconds 400
    }
    return $null
}

function Get-Requests {
    if (-not (Test-Path $logFile)) { return @() }
    @(Get-Content $logFile | ForEach-Object { $_ | ConvertFrom-Json })
}

function Add-PendingRecord($records, [string]$videoPath) {
    $file = Get-Item $videoPath
    return @($records) + [ordered]@{
        path = $file.FullName
        key = ""
        url = ""
        status = "pending"
        error = ""
        size = $file.Length
        updatedAt = [int][double]::Parse((Get-Date -UFormat %s))
        uploadedAt = 0
        nextRetryAt = 0
        attempts = 0
    }
}

try {
    if (Get-Process recrec -ErrorAction SilentlyContinue) {
        $tail = Get-Content (Join-Path $env:LOCALAPPDATA "Recrec\recrec.log") -Tail 25 -ErrorAction SilentlyContinue
        $lastRec = $tail | Where-Object { $_ -match "REC:" } | Select-Object -Last 1
        if ($lastRec -and $lastRec -match "^(\d\d):(\d\d):(\d\d)") {
            $last = (Get-Date).Date.AddHours([int]$matches[1]).AddMinutes([int]$matches[2]).AddSeconds([int]$matches[3])
            if (((Get-Date) - $last).TotalSeconds -lt 15) {
                throw "RECREC is recording right now. Stop the recording before running the E2E test."
            }
        }
        Stop-Recrec
    }

    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $videos, $objects | Out-Null
    Set-Content -Path $modeFile -Value "ok" -NoNewline

    $ffmpeg = (Get-Command ffmpeg -ErrorAction SilentlyContinue).Source
    if (-not $ffmpeg) {
        $ffmpeg = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Links\ffmpeg.exe"
    }
    if (-not (Test-Path $ffmpeg)) { throw "ffmpeg not found" }

    $videoA = Join-Path $videos "e2e-upload-a.mp4"
    $videoB = Join-Path $videos "e2e-upload-b.mp4"
    $videoC = Join-Path $videos "e2e-upload-c.mp4"
    foreach ($video in @($videoA, $videoB, $videoC)) {
        & $ffmpeg -hide_banner -loglevel error -y -f lavfi `
            -i "color=c=0x101014:s=320x240:r=10:d=1" -c:v libx264 `
            -pix_fmt yuv420p $video
        if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed for $video" }
    }

    if (-not (Test-Path $openssl)) { throw "openssl not found at $openssl" }
    $oldEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $openssl req -x509 -newkey rsa:2048 -nodes `
        -keyout (Join-Path $work "key.pem") `
        -out (Join-Path $work "cert.pem") -days 1 `
        -subj "/CN=127.0.0.1" `
        -addext "subjectAltName=IP:127.0.0.1" 2>&1 | Out-Null
    $ErrorActionPreference = $oldEap
    if ($LASTEXITCODE -ne 0) { throw "openssl failed" }
    $imported = Import-Certificate -FilePath (Join-Path $work "cert.pem") `
        -CertStoreLocation "Cert:\CurrentUser\Root"
    $thumbprint = $imported.Thumbprint

    $serverArgs = @(
        '"' + $serverScript + '"',
        "--port", "$Port",
        "--key", '"' + (Join-Path $work "key.pem") + '"',
        "--cert", '"' + (Join-Path $work "cert.pem") + '"',
        "--mode-file", '"' + $modeFile + '"',
        "--objects-dir", '"' + $objects + '"',
        "--log-file", '"' + $logFile + '"'
    ) -join " "
    $server = Start-Process -FilePath $node -ArgumentList $serverArgs `
        -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $work "server.out") `
        -RedirectStandardError (Join-Path $work "server.err")

    $ready = $false
    for ($i = 0; $i -lt 40; $i++) {
        try {
            $health = Invoke-WebRequest -Uri "https://127.0.0.1:$Port/__health" `
                -UseBasicParsing -TimeoutSec 2
            if ($health.StatusCode -eq 200) { $ready = $true; break }
        } catch { }
        Start-Sleep -Milliseconds 250
    }
    if (-not $ready) { throw "mock R2 server did not start: " + (Get-Content (Join-Path $work "server.err") -Raw -ErrorAction SilentlyContinue) }

    $settings = [ordered]@{
        outputDir = $videos
        fps = 30
        outputHeight = 0
        language = "en"
        webOptimize = $false
        checkForUpdates = $false
        cloudEnabled = $true
        cloudCopyLink = $false
        cloudEndpoint = "https://127.0.0.1:$Port"
        cloudBucket = "recrec"
        cloudAccessKey = "e2e-access"
        cloudSecretKey = "e2e-secret"
        cloudPublicBase = "https://127.0.0.1:$Port"
        cloudPrefix = "recrec"
        cloudAdminPassword = ""
    }
    Write-JsonFile $settingsPath $settings

    $records = Add-PendingRecord @() $videoA
    $records = Add-PendingRecord $records $videoB
    Write-JsonFile $historyPath ([ordered]@{ version = 1; records = $records })

    Start-Recrec
    $history = Wait-History @($videoA, $videoB) "uploaded" 45
    if ($history) { Pass "two pending videos were uploaded" }
    else {
        $current = Read-History
        Fail "two pending videos were uploaded" (($current.records | Select-Object path,status,error | ConvertTo-Json -Compress))
    }

    $requests = Get-Requests
    $videoPuts = @($requests | Where-Object { $_.method -eq "PUT" -and $_.url -match "\.mp4$" -and $_.mode -eq "ok" })
    if ($videoPuts.Count -ge 2) { Pass "mock R2 received both video PUTs" }
    else { Fail "mock R2 received both video PUTs" ("count=" + $videoPuts.Count) }

    # Recovery path: fail the next upload, then let the retry succeed.
    Stop-Recrec
    Set-Content -Path $modeFile -Value "fail" -NoNewline
    $history = Read-History
    $records = @($history.records | ForEach-Object { $_ })
    $records = Add-PendingRecord $records $videoC
    Write-JsonFile $historyPath ([ordered]@{ version = 1; records = $records })

    Start-Recrec
    $failedHistory = $null
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline) {
        $candidate = Read-History
        if ($candidate) {
            $record = @($candidate.records | Where-Object { $_.path -eq $videoC }) | Select-Object -First 1
            if ($record -and $record.status -eq "failed") { $failedHistory = $candidate; break }
        }
        Start-Sleep -Milliseconds 400
    }
    if ($failedHistory) {
        $record = @($failedHistory.records | Where-Object { $_.path -eq $videoC }) | Select-Object -First 1
        Pass "failed upload became a recovery task"
        if ($record.error -and $record.attempts -ge 1 -and $record.nextRetryAt -gt 0) {
            Pass "recovery task stores error, attempts and retry time"
        } else { Fail "recovery task stores error, attempts and retry time" ($record | ConvertTo-Json -Compress) }
    } else {
        Fail "failed upload became a recovery task"
    }

    Stop-Recrec
    Set-Content -Path $modeFile -Value "ok" -NoNewline
    $history = Read-History
    foreach ($record in $history.records) {
        if ($record.path -eq $videoC) { $record.nextRetryAt = 0 }
    }
    Write-JsonFile $historyPath $history
    Start-Recrec
    $retried = Wait-History @($videoC) "uploaded" 45
    if ($retried) { Pass "recovery task uploaded after retry" }
    else { Fail "recovery task uploaded after retry" }

    Write-Host ""
    Write-Host ("E2E upload history: {0} passed, {1} failed" -f $passed, $failed)
}
finally {
    Stop-Recrec
    if ($server) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
    if ($thumbprint) {
        Get-ChildItem "Cert:\CurrentUser\Root\$thumbprint" -ErrorAction SilentlyContinue |
            Remove-Item -Force -ErrorAction SilentlyContinue
    }
    if ($null -eq $oldSettingsOverride) { Remove-Item Env:RECREC_SETTINGS_PATH -ErrorAction SilentlyContinue }
    else { $env:RECREC_SETTINGS_PATH = $oldSettingsOverride }
    if ($null -eq $oldHistoryOverride) { Remove-Item Env:RECREC_UPLOAD_HISTORY_PATH -ErrorAction SilentlyContinue }
    else { $env:RECREC_UPLOAD_HISTORY_PATH = $oldHistoryOverride }
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
    if ($wasRunning) {
        $installed = Join-Path $env:LOCALAPPDATA "Programs\recrec\recrec.exe"
        if (Test-Path $installed) { Start-Process -FilePath $installed | Out-Null }
    }
}

if ($failed -gt 0) { exit 1 }
exit 0