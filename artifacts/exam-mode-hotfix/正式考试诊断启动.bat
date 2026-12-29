@echo off
setlocal
cd /d "%~dp0"
echo Starting maximum-log diagnostic mode...
echo Tip: copy ONLY the TiKuHelper script URL (https://...) - never paste the PowerShell download command.
echo Optional host arguments from this command line are forwarded: %*
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\diagnose-launch.ps1" %*
echo.
echo Finished. Check the newest folder under your Desktop\ExamTest-Logs.
pause
