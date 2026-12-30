@echo off
setlocal enabledelayedexpansion
set "ROOT=%USERPROFILE%\Desktop\ExamTest-Logs"
if not exist "%ROOT%" (
  echo No log directory exists yet. Run the diagnostic launcher first.
  pause
  exit /b 1
)
set "LATEST="
for /f "delims=" %%D in ('dir /b /ad /o-n "%ROOT%" 2^>nul') do if not defined LATEST set "LATEST=%%D"
if not defined LATEST (
  echo No diagnostic sessions found.
  pause
  exit /b 1
)
start "" explorer.exe "%ROOT%\%LATEST%"
