@echo off
setlocal
rem Build the browser extension in Windows, without WSL or Bash.
if not exist "%~dp0build-browser.ps1" (
    echo Missing build-browser.ps1 next to this script. 1>&2
    exit /b 1
)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0build-browser.ps1"
exit /b %ERRORLEVEL%
