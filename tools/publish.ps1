#requires -Version 5.1
<#
    Publishes an already built release to GitHub Releases.

    Uploads the installer first and latest.json last, so the updater never
    sees a manifest that points at a missing asset. Re-running the script
    updates an existing release (assets are replaced).

    Authentication, in order:
      1. GH_TOKEN / GITHUB_TOKEN environment variable
      2. the token stored by Git Credential Manager (git credential fill)

    Examples:
        powershell -ExecutionPolicy Bypass -File tools\publish.ps1 -Version 1.0.15
        powershell -ExecutionPolicy Bypass -File tools\publish.ps1 -Version 1.0.15 -Notes "Fix ..."
#>
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Repo = "dyyys0ft/RECREC",
    [string]$Notes = "",
    [string]$NotesFile = "",
    [switch]$NoManifest
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root "dist"
$setupName = "recrec-setup-$Version.exe"
$setupPath = Join-Path $dist "installer\$setupName"
$manifestPath = Join-Path $dist "latest.json"
$tag = "v$Version"

if ($Version -notmatch "^\d+\.\d+\.\d+$") {
    throw "Version must look like 1.2.3 (got '$Version')"
}
if (-not (Test-Path $setupPath)) {
    throw "Installer not found: $setupPath (run tools\release.ps1 -Version $Version first)"
}
if (-not $NoManifest -and -not (Test-Path $manifestPath)) {
    throw "Manifest not found: $manifestPath (run tools\release.ps1 first)"
}

if (-not $NoManifest) {
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.version -ne $Version) {
        throw "latest.json is for version $($manifest.version), not $Version. Run tools\release.ps1 -Version $Version first."
    }
    if ($manifest.url -notmatch "v$([regex]::Escape($Version))/") {
        throw "latest.json URL does not point at v$Version : $($manifest.url)"
    }
}

# Locate gh even when the installer has not refreshed PATH yet.
$gh = (Get-Command gh -ErrorAction SilentlyContinue).Source
if (-not $gh) {
    $candidates = @(
        (Join-Path $env:ProgramFiles "GitHub CLI\gh.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "GitHub CLI\gh.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\GitHub CLI\gh.exe")
    )
    $gh = $candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
}
if (-not $gh) {
    throw "GitHub CLI not found. Install it with: winget install --id GitHub.cli"
}

# Reuse the GitHub token stored by Git Credential Manager when there is no
# GH_TOKEN in the environment.
if (-not $env:GH_TOKEN -and -not $env:GITHUB_TOKEN) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public class CredPublishHelper {
  [DllImport("advapi32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern bool CredRead(string target, int type, int reservedFlag, out IntPtr credentialPtr);
  [DllImport("advapi32.dll", SetLastError=true)]
  public static extern void CredFree(IntPtr cred);
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
  public struct CREDENTIAL {
    public uint Flags; public uint Type; public string TargetName; public string Comment;
    public System.Runtime.InteropServices.ComTypes.FILETIME LastWritten;
    public uint CredentialBlobSize; public IntPtr CredentialBlob;
    public uint Persist; public uint AttributeCount; public IntPtr Attributes;
    public string TargetAlias; public string UserName;
  }
}
'@
    $ptr = [IntPtr]::Zero
    if ([CredPublishHelper]::CredRead('git:https://github.com', 1, 0, [ref]$ptr)) {
        $cred = [Runtime.InteropServices.Marshal]::PtrToStructure($ptr, [type][CredPublishHelper+CREDENTIAL])
        $token = [Runtime.InteropServices.Marshal]::PtrToStringUni($cred.CredentialBlob, [int]($cred.CredentialBlobSize / 2))
        [CredPublishHelper]::CredFree($ptr)
        if ($token) { $env:GH_TOKEN = $token }
    }
}
if (-not $env:GH_TOKEN -and -not $env:GITHUB_TOKEN) {
    throw "No GitHub token. Set GH_TOKEN, or sign in once with: gh auth login"
}

& $gh api user --jq .login | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "GitHub authentication failed. Run: gh auth login"
}

$notesText = $Notes
if ($NotesFile) {
    if (-not (Test-Path $NotesFile)) { throw "Notes file not found: $NotesFile" }
    $notesText = Get-Content $NotesFile -Raw
}
if (-not $notesText) { $notesText = "recrec $Version" }

$tempNotes = Join-Path ([System.IO.Path]::GetTempPath()) "recrec-release-$Version.md"
Set-Content -Path $tempNotes -Value $notesText -Encoding UTF8

Write-Host "==> publishing $tag to $Repo" -ForegroundColor Cyan
Write-Host "    installer: $setupPath ($([Math]::Round((Get-Item $setupPath).Length / 1MB, 1)) MB)"

$previousPreference = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $gh release view $tag --repo $Repo 2>&1 | Out-Null
$exists = $LASTEXITCODE -eq 0
$ErrorActionPreference = $previousPreference

if ($exists) {
    Write-Host "    release exists; updating notes and assets"
    & $gh release edit $tag --repo $Repo --title "recrec $Version" --notes-file $tempNotes
    if ($LASTEXITCODE -ne 0) { throw "gh release edit failed" }
    & $gh release upload $tag $setupPath --repo $Repo --clobber
} else {
    & $gh release create $tag $setupPath --repo $Repo --title "recrec $Version" --notes-file $tempNotes
}
if ($LASTEXITCODE -ne 0) { throw "gh release upload (installer) failed" }

# The manifest goes last: it must only point at an asset that already exists.
if (-not $NoManifest) {
    & $gh release upload $tag $manifestPath --repo $Repo --clobber
    if ($LASTEXITCODE -ne 0) { throw "gh release upload (manifest) failed" }
}

Remove-Item $tempNotes -Force -ErrorAction SilentlyContinue
Write-Host "release published: https://github.com/$Repo/releases/tag/$tag" -ForegroundColor Green
Write-Host "manifest URL:      https://github.com/$Repo/releases/latest/download/latest.json" -ForegroundColor Green
