#requires -Version 7.2
# Compile the standalone drivers, then leave their paths in this pwsh process.
# The caller runs the Node test list in the same step. No application is built.
[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (-not $IsWindows) { throw 'Use a Windows runner with the x86 MSVC toolchain.' }

function Resolve-Browser([string]$RelativePath) {
    foreach ($folder in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
        $candidate = Join-Path $folder $RelativePath
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    throw "Browser required for owned profile tests: $RelativePath"
}

$chrome = Resolve-Browser 'Google/Chrome/Application/chrome.exe'
$edge = Resolve-Browser 'Microsoft/Edge/Application/msedge.exe'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) { throw 'MSVC x86 build tools are missing.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Expected an x86 developer shell.' }

$cl = (Get-Command cl.exe -CommandType Application -TotalCount 1).Source
$rc = (Get-Command rc.exe -CommandType Application -TotalCount 1).Source
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$src = Join-Path $repo 'windows/native-source'
$scratch = (New-Item -ItemType Directory -Path (Join-Path $env:RUNNER_TEMP ('cx-modules-' + [guid]::NewGuid().ToString('N')))).FullName
$drivers = @{}

function Build-ModuleFixture([string]$Variable, [string]$Name, [string]$Entry, [string[]]$Modules, [switch]$Window) {
    $output = Join-Path $scratch ($Name + '.exe')
    $units = @(('tests/' + $Name + '.c'), 'memory.c') + @($Modules | ForEach-Object { $_ + '.c' })
    $sources = @($units | ForEach-Object { (Get-Item -LiteralPath (Join-Path $src $_)).FullName })
    $flags = @('/nologo', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/D_WIN32_WINNT=0x0601', '/DWINVER=0x0601',
        '/O1', '/Gy', '/GS-', '/Gs9999999', '/Zl', ('/I' + $src), ('/Fe:' + $output))
    $link = @('/NODEFAULTLIB', '/INCREMENTAL:NO', '/OPT:REF', '/MACHINE:X86', '/SUBSYSTEM:WINDOWS', ('/ENTRY:' + $Entry),
        'kernel32.lib', 'user32.lib', 'gdi32.lib', 'comdlg32.lib', 'shell32.lib', 'ole32.lib', 'oleaut32.lib',
        'uuid.lib', 'ws2_32.lib', 'advapi32.lib', 'iphlpapi.lib', 'version.lib')
    if ($Name -eq 'browser-session-tests') {
        # This test needs read-only access to the owned browser job after process handoff.
        $flags += '/DCX_TEST_OWNED_BROWSER_JOB'
    }
    if ($Window) {
        $link += @('/MANIFEST:EMBED', ('/MANIFESTINPUT:' + (Join-Path $src 'host.manifest')), 'account-icon.res')
    }
    Write-Host "Building owned x86 fixture: $Name"
    & $cl @flags @sources /link @link
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $output -PathType Leaf)) { throw "Could not build $Name." }
    $drivers[$Variable] = $output
}

Push-Location -LiteralPath $scratch
try {
    # Supply the same application icon for both class and window checks.
    $icon = (Get-Item -LiteralPath (Join-Path $repo 'windows/share-file/assets/app-icon.ico')).FullName.Replace('\', '\\')
    @('#include "resource.h"', ('CX_RESOURCE_APP_ICON ICON "' + $icon + '"')) |
        Set-Content -LiteralPath 'account-icon.rc' -Encoding Unicode
    & $rc /nologo ('/i' + $src) /foaccount-icon.res account-icon.rc
    if ($LASTEXITCODE -ne 0) { throw 'Could not embed the application icon.' }

    Build-ModuleFixture CX_NATIVE_ADAPTER_EXE adapter-account-tests WinMainCRTStartup @('json', 'adapter-account')
    Build-ModuleFixture CX_NATIVE_ACCOUNT_WINDOW_EXE account-window-tests WinMainCRTStartup @('json', 'adapter-account', 'account-window') -Window
    Build-ModuleFixture CX_NATIVE_BROWSER_SESSION_EXE browser-session-tests BrowserSessionTestMain @('json', 'browser-extension')
    Build-ModuleFixture CX_NATIVE_EXTENSION_CACHE_EXE extension-cache-tests ExtensionCacheTestMain @('json', 'adapter-account', 'browser-extension')
    Build-ModuleFixture CX_NATIVE_CONFIG_EXE config-store-tests ConfigStoreTestMain @('json', 'config-store')
    Build-ModuleFixture CX_NATIVE_AUDIT_EXE audit-tests AuditTestMain @('audit')
    Build-ModuleFixture CX_DISCOVERY_TEST_DRIVER discovery-cache-driver DiscoveryCacheDriverMain @('process', 'discovery')
    Build-ModuleFixture CX_NATIVE_JSON_EXE json-tests WinMainCRTStartup @('json')
    Build-ModuleFixture CX_NATIVE_TRANSPORT_EXE transport-tests TransportTestMain @()
    Build-ModuleFixture CX_NATIVE_DPI_EXE dpi-tests DpiTestMain @()
    Build-ModuleFixture CX_NATIVE_PROCESS_CHECK_EXE process-check-tests ProcessCheckTestMain @()
    Build-ModuleFixture CX_NATIVE_DIAGNOSTICS_EXE diagnostics-tests DiagnosticsTestMain @('json', 'options', 'config-store', 'diagnostics')
    Build-ModuleFixture CX_NATIVE_OWNED_MODULES_EXE owned-windows-modules OwnedWindowsModulesMain @('json', 'options', 'config-store', 'adapter-account')
} finally {
    Pop-Location
}

$drivers.CX_NATIVE_CACHE_EXE = $drivers.CX_DISCOVERY_TEST_DRIVER
foreach ($item in $drivers.GetEnumerator()) {
    [Environment]::SetEnvironmentVariable($item.Key, $item.Value, 'Process')
}
$env:CX_TEST_NATIVE_WINDOW = '1'
$env:CX_BROWSER_CHROME_PATH = $chrome
$env:CX_BROWSER_EDGE_PATH = $edge
$env:CX_OWNED_MODULES_DIR = $scratch
