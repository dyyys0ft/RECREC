param(
    [switch]$Run,
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if (-not $cmake) {
    $candidate = Join-Path $env:ProgramFiles "Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    if (Test-Path $candidate) {
        $cmake = $candidate
    } else {
        throw "CMake was not found. Install it or run from a Visual Studio developer prompt."
    }
} else {
    $cmake = $cmake.Source
}

$build = Join-Path $root "build"

& $cmake -S $root -B $build -G "Visual Studio 17 2022" -A x64
& $cmake --build $build --config $Configuration -- /m

$exe = Join-Path $build "$Configuration\recrec.exe"
Write-Host ""
Write-Host "Built: $exe" -ForegroundColor Green

if ($Run) {
    Start-Process -FilePath $exe
}
