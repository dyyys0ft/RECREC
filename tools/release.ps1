#requires -Version 5.1
<#
    Builds a release and publishes the update manifest.

      1. bumps the version in src/app/Version.h and installer/recrec.iss
      2. builds the app and copies the published files to dist
      3. compiles the Inno Setup installer
      4. writes dist\latest.json (version, URL, size, SHA-256, notes)
      5. optionally creates/updates a GitHub release with gh

    Examples:
        powershell -ExecutionPolicy Bypass -File tools\release.ps1 -Version 1.0.1 `
            -Repo yourname/recrec -Notes "Fix camera CPU usage"

        powershell -ExecutionPolicy Bypass -File tools\release.ps1 -Version 1.0.1 -SkipBuild
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Repo = "",
    [string]$BaseUrl = "",
    [string]$Notes = "",
    [switch]$SkipBuild,
    [switch]$NoUpload
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root 'dist'
$setupName = "recrec-setup-$Version.exe"
$setupPath = Join-Path $dist "installer\$setupName"
$manifestPath = Join-Path $dist 'latest.json'

if ($Version -notmatch '^\d+\.\d+\.\d+$') {
    throw "Version must look like 1.2.3 (got '$Version')"
}

$cmake = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$iscc = Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'
if (-not (Test-Path $cmake)) { throw "CMake not found at $cmake" }
if (-not (Test-Path $iscc)) { throw "Inno Setup ISCC not found at $iscc" }

$parts = $Version.Split('.')
Write-Host "==> version $Version" -ForegroundColor Cyan

# 1) Version header ---------------------------------------------------------
$versionHeader = Join-Path $root 'src\app\Version.h'
$content = Get-Content $versionHeader -Raw -Encoding UTF8
$content = $content -replace '#define RECREC_VERSION_MAJOR \d+', "#define RECREC_VERSION_MAJOR $($parts[0])"
$content = $content -replace '#define RECREC_VERSION_MINOR \d+', "#define RECREC_VERSION_MINOR $($parts[1])"
$content = $content -replace '#define RECREC_VERSION_PATCH \d+', "#define RECREC_VERSION_PATCH $($parts[2])"
$content = $content -replace '#define RECREC_VERSION_STRING "[^"]*"', "#define RECREC_VERSION_STRING ""$Version"""
$content = $content -replace '#define RECREC_VERSION_WIDE L"[^"]*"', "#define RECREC_VERSION_WIDE L""$Version"""
Set-Content $versionHeader $content -Encoding UTF8
Write-Host "   src/app/Version.h updated"

# 2) Installer version ------------------------------------------------------
$issPath = Join-Path $root 'installer\recrec.iss'
$iss = Get-Content $issPath -Raw -Encoding UTF8
$iss = $iss -replace '#define AppVersion "[^"]*"', "#define AppVersion ""$Version"""
Set-Content $issPath $iss -Encoding UTF8
Write-Host "   installer/recrec.iss updated"

# 3) Build ------------------------------------------------------------------
if (-not $SkipBuild) {
    Write-Host "==> building" -ForegroundColor Cyan
    Get-Process recrec -ErrorAction SilentlyContinue | Stop-Process -Force
    & $cmake -S $root -B (Join-Path $root 'build') | Out-Null
    & $cmake --build (Join-Path $root 'build') --config Release -- /m:4 /v:minimal
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
}

# 4) Copy published files ---------------------------------------------------
Write-Host "==> copying files to dist" -ForegroundColor Cyan
New-Item -ItemType Directory -Force (Join-Path $dist 'assets') | Out-Null
Copy-Item (Join-Path $root 'build\Release\recrec.exe') $dist -Force
$bootstrap = Join-Path $root 'build\Release\Microsoft.WindowsAppRuntime.Bootstrap.dll'
if (Test-Path $bootstrap) { Copy-Item $bootstrap $dist -Force }
Copy-Item (Join-Path $root 'assets\recrec.png') (Join-Path $dist 'assets') -Force
Copy-Item (Join-Path $root 'assets\recrec.ico') (Join-Path $dist 'assets') -Force

# 5) Installer --------------------------------------------------------------
Write-Host "==> compiling installer" -ForegroundColor Cyan
& $iscc (Join-Path $root 'installer\recrec.iss')
if ($LASTEXITCODE -ne 0) { throw 'Installer build failed' }
if (-not (Test-Path $setupPath)) { throw "Installer not found: $setupPath" }

# 5b) Fast installer: tiny setup + payload folder (starts instantly instead of
# waiting for Windows Defender to scan a 120 MB unsigned exe).
Write-Host "==> compiling fast installer (payload)" -ForegroundColor Cyan
& $iscc /DPAYLOAD (Join-Path $root 'installer\recrec.iss')
if ($LASTEXITCODE -ne 0) { throw 'Payload installer build failed' }

$payloadSetup = Join-Path $dist 'installer\recrec-setup.exe'
$payloadSource = Join-Path $root 'installer\payload'
$stage = Join-Path $dist "recrec_$Version"
$zipPath = Join-Path $dist "recrec_$Version.zip"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item $payloadSetup $stage -Force
Copy-Item $payloadSource (Join-Path $stage 'payload') -Recurse -Force
Copy-Item (Join-Path $dist 'README.md') (Join-Path $stage 'LEEME.md') -Force -ErrorAction SilentlyContinue
if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal
Write-Host "   fast installer: $zipPath" -ForegroundColor DarkGray

# 6) Manifest ---------------------------------------------------------------
$file = Get-Item $setupPath
$hash = (Get-FileHash $setupPath -Algorithm SHA256).Hash.ToLowerInvariant()
$url = ''
if ($BaseUrl) {
    $url = "$($BaseUrl.TrimEnd('/'))/$setupName"
} elseif ($Repo) {
    $url = "https://github.com/$Repo/releases/download/v$Version/$setupName"
} else {
    $url = "https://example.com/recrec/$setupName"
    Write-Host "   note: pass -Repo or -BaseUrl so the manifest has the real URL" -ForegroundColor Yellow
}

$manifest = [ordered]@{
    version = $Version
    url     = $url
    size    = $file.Length
    sha256  = $hash
    notes   = $Notes
}
$manifest | ConvertTo-Json -Depth 3 | Set-Content $manifestPath -Encoding UTF8

Write-Host ""
Write-Host "installer: $setupPath ($([Math]::Round($file.Length / 1MB, 1)) MB)" -ForegroundColor Green
Write-Host "sha256:    $hash"
Write-Host "manifest:  $manifestPath"
Write-Host "url:       $url"

# 7) GitHub release ---------------------------------------------------------
if ($Repo -and -not $NoUpload) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
        Write-Host "gh not found; upload these files manually:" -ForegroundColor Yellow
        Write-Host "  $setupPath"
        Write-Host "  $manifestPath"
        return
    }
    $tag = "v$Version"
    Write-Host "==> publishing GitHub release $tag" -ForegroundColor Cyan
    $notesText = if ($Notes) { $Notes } else { "recrec $Version" }
    & gh release create $tag $setupPath --title "recrec $Version" --notes $notesText
    if ($LASTEXITCODE -ne 0) { throw 'gh release create failed' }
    # Upload the manifest last: it must only point to an asset that exists.
    & gh release upload $tag $manifestPath --clobber
    if ($LASTEXITCODE -ne 0) { throw 'gh release upload (manifest) failed' }
    Write-Host "release published: https://github.com/$Repo/releases/tag/$tag" -ForegroundColor Green
} else {
    Write-Host ""
    Write-Host "Next: upload '$setupPath' and '$manifestPath' to your release host." -ForegroundColor Yellow
    Write-Host "The app downloads: <manifest url> and then the installer URL inside it." -ForegroundColor Yellow
}
