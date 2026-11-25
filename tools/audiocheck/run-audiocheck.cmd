@echo off
cd /d "%~dp0"
echo Recording 10 seconds: system audio + microphone (with a 440 Hz test tone)...
echo Reproductor: reproduce musica o video durante la grabacion para probar el audio del sistema.
echo.
recrec-audiocheck.exe --tone --seconds 10 %*
echo.
echo Reporte: %CD%\recrec-audiocheck-report
pause
