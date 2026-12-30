@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0internal\start-exam-sandbox.ps1"
if errorlevel 1 (
  echo.
  echo Failed to prepare the exam sandbox. Read the message above.
  pause
)
