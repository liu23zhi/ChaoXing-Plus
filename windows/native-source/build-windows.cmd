@echo off
rem Native Windows build entry: no Git Bash required.
rem   build-windows.cmd [--skip-tests]
rem Steps: assets -> native x86 hosts -> runtime-only release directory -> verify.
rem Native release excludes documentation and ZIP archives.
setlocal EnableExtensions
cd /d "%~dp0..\.." || exit /b 1

set "SKIP_TESTS=0"
set "SINGLE_EXE=windows\native-build\release\single-file\chaoxing_plus.exe"
set "MULTI_EXE=windows\native-build\release\multi-file\chaoxing_plus.exe"
set "MULTI_CLI=windows\native-build\release\multi-file\chaoxing_plus.com"
set "PACKED_EXE=windows\native-build\release\multi-file\package-to-single\chaoxing_plus.exe"
set "PACKAGE_DIR=windows\native-build\release"

:parse
if "%~1"=="" goto checks
if /i "%~1"=="--skip-tests" (
  set "SKIP_TESTS=1"
  shift
  goto parse
)
if /i "%~1"=="-h" goto usage
if /i "%~1"=="--help" goto usage
echo [build-windows] unknown argument: %~1
exit /b 2

:usage
echo Usage: build-windows.cmd [--skip-tests]
echo   Builds native x86 variants and the runtime-only release directory.
exit /b 0

:checks
where node.exe >nul 2>nul
if errorlevel 1 (
  echo [build-windows] node.exe was not found on PATH.
  exit /b 2
)
where npm.cmd >nul 2>nul
if errorlevel 1 (
  echo [build-windows] npm.cmd was not found on PATH.
  exit /b 2
)
where powershell.exe >nul 2>nul
if errorlevel 1 (
  echo [build-windows] powershell.exe was not found on PATH.
  exit /b 2
)
set "NODE_MAJOR="
for /f "delims=" %%v in ('node -p "Number(process.versions.node.split('.')[0])"') do set "NODE_MAJOR=%%v"
if not defined NODE_MAJOR exit /b 2
if %NODE_MAJOR% LSS 22 (
  echo [build-windows] Node.js 22 or newer is required.
  exit /b 2
)

rem Probe the same Vite entry used by build.windows.mjs before running the build.
node -e "require('vite')" >nul 2>nul
if not errorlevel 1 goto build_assets
node "windows\native-source\restore-rolldown-binding.mjs"
if errorlevel 1 exit /b 1
node -e "require('vite')"
if errorlevel 1 (
  echo [build-windows] Vite still cannot load. See the error above. 1>&2
  exit /b 1
)

:build_assets
echo [build-windows] 1/4 building extension and Chrome75 injection assets
call npm run build:windows -- --release
if errorlevel 1 exit /b 1

echo [build-windows] 2/4 building single GUI + multi GUI, Console helper and extraction package
rem Declare the child non-interactive: this wrapper owns the only human-facing pause.
rem Without it the PS1 prompt throws in a -NonInteractive host and aborts steps 3/4.
set "CX_PAUSE_SAVED=%CX_CI_SKIP_BUILD_PAUSE%"
set "CX_CI_SKIP_BUILD_PAUSE=1"
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "windows\native-source\build-windows.ps1" -OutputDirectory "windows\native-build" -BuildConsole
set "PS1_RC=%ERRORLEVEL%"
set "CX_CI_SKIP_BUILD_PAUSE=%CX_PAUSE_SAVED%"
if not "%PS1_RC%"=="0" exit /b %PS1_RC%
if not exist "windows\native-build\bin\chaoxing_plus.exe" (
  echo [build-windows] native EXE was not produced.
  exit /b 1
)
if not exist "windows\native-build\bin\multi-file\chaoxing_plus.com" (
  echo [build-windows] Console helper was not produced.
  exit /b 1
)
if not exist "%SINGLE_EXE%" (
  echo [build-windows] standalone native EXE was not produced: %SINGLE_EXE%
  exit /b 1
)
if not exist "%MULTI_EXE%" (
  echo [build-windows] multi-file native EXE was not produced: %MULTI_EXE%
  exit /b 1
)

echo [build-windows] 3/4 generating the release directory (no docs or ZIP)
call npm run release:windows
if errorlevel 1 exit /b 1
if not exist "%PACKAGE_DIR%\single-file\chaoxing_plus.exe" (
  echo [build-windows] release package is missing single-file\chaoxing_plus.exe: %PACKAGE_DIR%
  exit /b 1
)
if not exist "%MULTI_CLI%" (
  echo [build-windows] release package is missing Console helper: %MULTI_CLI%
  exit /b 1
)
if not exist "%PACKED_EXE%" (
  echo [build-windows] release package is missing extraction launcher: %PACKED_EXE%
  exit /b 1
)

echo [build-windows] 4/4 verifying the package and both native entries
node "%PACKAGE_DIR%\verify-release.mjs"
if errorlevel 1 exit /b 1
rem Run the entries directly: cmd waits for GUI-subsystem EXEs, and the exit code
rem survives. Start-Process -Wait hangs on these binaries (measured, >5min) because
rem it also waits on the process tree the launcher leaves behind.
rem Smoke tests need a temp root the packaged launcher can actually write to.
rem On this machine the user's AppData temp is denied to that launcher (ACCESS_DENIED)
rem while the same directory is writable from PowerShell; a dedicated root under
rem native-build keeps the check about the package, not about %TEMP% policy.
set "SMOKE_TEMP=%CD%\windows\native-build\smoke-temp"
if exist "%SMOKE_TEMP%" rmdir /s /q "%SMOKE_TEMP%"
mkdir "%SMOKE_TEMP%" || exit /b 1
set "SMOKE_TEMP_SAVED=%TEMP%"
set "TEMP=%SMOKE_TEMP%"
set "TMP=%SMOKE_TEMP%"
"%SINGLE_EXE%" --self-check --quiet --no-disk-write
set "SMOKE_RC=%ERRORLEVEL%"
if not "%SMOKE_RC%"=="0" goto smoke_done
"%MULTI_CLI%" --self-check --quiet --no-disk-write
set "SMOKE_RC=%ERRORLEVEL%"
if not "%SMOKE_RC%"=="0" goto smoke_done
"%PACKED_EXE%" --self-check --quiet --no-disk-write
set "SMOKE_RC=%ERRORLEVEL%"
:smoke_done
set "TEMP=%SMOKE_TEMP_SAVED%"
set "TMP=%SMOKE_TEMP_SAVED%"
rmdir /s /q "%SMOKE_TEMP%" 2>nul
if not "%SMOKE_RC%"=="0" exit /b %SMOKE_RC%
node "%PACKAGE_DIR%\multi-file\verify-release.mjs"
if errorlevel 1 exit /b 1
if "%SKIP_TESTS%"=="0" (
  echo [build-windows] running release regression
  node --test --test-concurrency=4 --test-timeout=300000 scripts/windows-release-package.test.mjs
  if errorlevel 1 exit /b 1
)

echo [build-windows] single-file GUI EXE: %SINGLE_EXE%
echo [build-windows] multi-file GUI EXE: %MULTI_EXE%
echo [build-windows] multi-file command entry: %MULTI_CLI%
echo [build-windows] extraction package: %PACKED_EXE%
echo [build-windows] full package: %PACKAGE_DIR%
if not "%CX_CI_SKIP_BUILD_PAUSE%"=="1" pause
exit /b 0
