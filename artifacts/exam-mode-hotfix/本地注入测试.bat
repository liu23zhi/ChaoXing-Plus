@echo off
setlocal
cd /d "%~dp0"
echo Starting local injection test. No script URL is required.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\local-inject-launch.ps1" -Mode choose
if errorlevel 1 (
  echo.
  echo Local injection test launcher failed. Read the message above.
  pause
)
