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
if not defined CXPLUS_SCRIPT_BOOTSTRAP_B64 if "%~1"=="" goto local_client
start "" "%CXPLUS_EXE%" --silent-scenario --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --quiet --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm --answer-mode manual --answer-key Ctrl+Alt+Shift+S --answer-threads 1 --hide-answer-dialog %* --stage-boot
rem Keep this window open after the launcher finishes (set CXPLUS_NO_PAUSE=1 to skip).
if /i not "%CXPLUS_NO_PAUSE%"=="1" pause
exit /b 0

:local_client
rem Use the normal Windows open action and preserve its result.
"%CXPLUS_EXE%" --open-local-client auto
set "EXIT_CODE=%ERRORLEVEL%"
if "%EXIT_CODE%"=="0" exit /b 0
if "%EXIT_CODE%"=="1" echo [windows] No matching CXExam.exe found. 1>&2
if not "%EXIT_CODE%"=="1" echo [windows] Cannot open the selected client. Exit code %EXIT_CODE%. 1>&2
if /i not "%CXPLUS_NO_PAUSE%"=="1" pause
exit /b %EXIT_CODE%
