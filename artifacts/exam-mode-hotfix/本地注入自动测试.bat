@echo off
setlocal
cd /d "%~dp0"
echo Starting automatic local injection test. No script URL is required.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\local-inject-launch.ps1" -Mode auto
if errorlevel 1 (
  echo.
  echo Local injection test launcher failed. Read the message above.
  pause
)
