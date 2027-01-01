@echo off
setlocal
set "CXPLUS_ROOT=%~dp0."
set "CXPLUS_EXE=%~dp0chaoxing_plus.exe"
if exist "%~dp0..\native-source\build-windows.ps1" (
  set "CXPLUS_ROOT=%~dp0..\.."
  set "CXPLUS_EXE=%~dp0..\native-build\bin\chaoxing_plus.exe"
)
for %%d in ("%CXPLUS_ROOT%") do set "CXPLUS_ROOT=%%~fd"
cd /d "%CXPLUS_ROOT%" || exit /b 1
rem Native entry: single x86 EXE, no Node/PowerShell dependency (GUI subsystem, no console).
if not exist "%CXPLUS_EXE%" (echo [windows] chaoxing_plus.exe is missing next to this launcher.& echo [windows] Build it with: windows\native-source\build-windows.cmd& exit /b 9009)
set "CXPLUS_FIRST_ARG=%~1"
if not defined CXPLUS_SCRIPT_BOOTSTRAP_B64 if not defined CXPLUS_FIRST_ARG goto local_client
start "" "%CXPLUS_EXE%" %*
rem Keep this window open after the launcher finishes (set CXPLUS_NO_PAUSE=1 to skip).
if /i not "%CXPLUS_NO_PAUSE%"=="1" pause
exit /b 0

:local_client
rem Return as soon as the independent GUI starts.
start "" "%CXPLUS_EXE%" --open-local-client choose
exit /b %ERRORLEVEL%
