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
if not defined CXPLUS_SCRIPT_BOOTSTRAP_B64 if not defined CXPLUS_FIRST_ARG goto local_client
for %%d in ("%CXPLUS_EXE%") do set "CXPLUS_EXE_DIR=%%~dpd"
rem Optional URL/quoted PowerShell input and additional CLI options pass through.
rem Multi-file debug builds do not support --stage-boot.
start "" /wait "%CXPLUS_EXE%" --exam-test --console --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm %*
set "EXIT_CODE=%ERRORLEVEL%"
rem Keep this window open after the launcher finishes (set CXPLUS_NO_PAUSE=1 to skip).
if /i not "%CXPLUS_NO_PAUSE%"=="1" pause
exit /b %EXIT_CODE%

:local_client
rem Use the normal Windows open action and preserve its result.
"%CXPLUS_EXE%" --open-local-client auto --console
set "EXIT_CODE=%ERRORLEVEL%"
if /i not "%CXPLUS_NO_PAUSE%"=="1" pause
exit /b %EXIT_CODE%
