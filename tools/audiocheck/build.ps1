#requires -Version 5.1
# Builds recrec-audiocheck.exe (standalone, no runtime dependencies beyond the
# Windows SDK / VC++ runtime already used by recrec).
$ErrorActionPreference = 'Stop'

$vcvars = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$source = Join-Path $PSScriptRoot 'audiocheck.cpp'
$output = Join-Path $PSScriptRoot 'recrec-audiocheck.exe'

$command = 'call "' + $vcvars + '" >nul && cl /nologo /std:c++20 /EHsc /O2 /MD /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN "' +
    $source + '" /Fe:"' + $output + '" /link ole32.lib oleaut32.lib uuid.lib propsys.lib avrt.lib advapi32.lib'
cmd /c $command
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
if (-not (Test-Path $output)) { throw 'Output exe not found' }

$cmdPath = Join-Path $PSScriptRoot 'run-audiocheck.cmd'
@'
@echo off
cd /d "%~dp0"
echo Recording 10 seconds: system audio + microphone (with a 440 Hz test tone)...
echo Reproductor: reproduce musica o video durante la grabacion para probar el audio del sistema.
echo.
recrec-audiocheck.exe --tone --seconds 10 %*
echo.
echo Reporte: %CD%\recrec-audiocheck-report
pause
'@ | Set-Content $cmdPath -Encoding ASCII

Write-Host "Built: $output" -ForegroundColor Green
