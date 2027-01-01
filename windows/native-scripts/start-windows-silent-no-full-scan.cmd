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
if not exist "%CXPLUS_EXE%" (echo [windows] chaoxing_plus.exe is missing next to this launcher.& echo [windows] Build it with: windows\native-source\build-windows.cmd& exit /b 9009)
set "CXPLUS_FIRST_ARG=%~1"
if defined CXPLUS_FIRST_ARG (echo [windows] This local shortcut takes no arguments. 1>&2& exit /b 2)
:local_client
rem Return as soon as the independent GUI starts.
start "" "%CXPLUS_EXE%" --open-local-client common
exit /b %ERRORLEVEL%
