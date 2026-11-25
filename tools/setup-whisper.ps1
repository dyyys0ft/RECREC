# Instala el motor local de transcripcion (whisper.cpp + modelo ggml) en
# %LOCALAPPDATA%\Recrec\whisper. Solo hace falta ejecutarlo una vez.
#
#   powershell -ExecutionPolicy Bypass -File tools\setup-whisper.ps1
#
# El motor no se ejecuta en segundo plano: recrec solo lanza whisper-cli.exe
# cuando pulsas "Audio a texto..." y termina al acabar la transcripcion.

param(
    [string]$Model = "ggml-base.bin",
    [string]$Release = "v1.9.2"
)

$ErrorActionPreference = "Stop"
$dest = Join-Path $env:LOCALAPPDATA "Recrec\whisper"
New-Item -ItemType Directory -Path $dest -Force | Out-Null

$zip = Join-Path $env:TEMP "whisper-bin-x64.zip"
$url = "https://github.com/ggml-org/whisper.cpp/releases/download/$Release/whisper-bin-x64.zip"

if (-not (Get-ChildItem $dest -Filter "whisper-cli.exe" -Recurse -ErrorAction SilentlyContinue)) {
    Write-Host "Descargando whisper.cpp $Release..."
    Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
    $temp = Join-Path $env:TEMP "recrec-whisper-extract"
    if (Test-Path $temp) { Remove-Item $temp -Recurse -Force }
    Expand-Archive -Path $zip -DestinationPath $temp -Force

    $exe = Get-ChildItem $temp -Filter "whisper-cli.exe" -Recurse | Select-Object -First 1
    if (-not $exe) { throw "No se encontro whisper-cli.exe en el paquete." }
    Copy-Item (Join-Path $exe.DirectoryName "*") $dest -Recurse -Force
    Remove-Item $temp -Recurse -Force
}

$modelPath = Join-Path $dest $Model
if (-not (Test-Path $modelPath)) {
    Write-Host "Descargando modelo $Model (puede tardar)..."
    Invoke-WebRequest -Uri "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$Model" `
        -OutFile $modelPath -UseBasicParsing
}

Write-Host ""
Write-Host "Listo. Motor instalado en: $dest"
Get-ChildItem $dest -Filter "whisper-cli.exe" | Select-Object -First 1 FullName
Get-ChildItem $dest -Filter "ggml-*.bin" | Select-Object FullName, Length
