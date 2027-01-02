#requires -Version 7.2
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'Requires Windows MSVC x86.' }
$out = (Get-Item -LiteralPath $OutputDirectory -ErrorAction Stop).FullName
if (@(Get-ChildItem -LiteralPath $out -Force).Count) { throw 'Use an empty scratch build directory.' }
$src = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../../../windows/native-source')).FullName
Write-Host 'D04_BUILD_STAGE=tools'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or -not $vs) { throw 'MSVC x86 and a Windows SDK are required.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Wrong MSVC target.' }
$pin = Join-Path $out 'd04-ci-pin.h'
$previousPin = $env:D04_PROVIDER_ORIGIN
Push-Location -LiteralPath $out
try {
    Write-Host 'D04_BUILD_STAGE=pin'
    $env:D04_PROVIDER_ORIGIN = 'https://127.0.0.1:37441'
    & (Join-Path $src 'write-native-d04-pin.ps1') -OutputPath $pin
    $units = @('memory.c','json.c','options.c','config-store.c','device-quota.c','aux-device-sn.c','adapter-account.c','script-lease.c','audit.c','browser-session.c','browser-extension.c','account-window.c') |
        ForEach-Object { Join-Path $src $_ }
    Write-Host 'D04_BUILD_STAGE=compile'
    & cl.exe /nologo /TC /utf-8 /DUNICODE /D_UNICODE /O1 /Gy /GS- /Gs9999999 /Zl ("/FI" + $pin) /Fe:client.exe `
        (Join-Path $PSScriptRoot 'native-client.c') @units /link /MACHINE:X86 /INCREMENTAL:NO /OPT:REF /NODEFAULTLIB `
        /ENTRY:D04ClientMain /SUBSYSTEM:CONSOLE kernel32.lib user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib advapi32.lib winhttp.lib comdlg32.lib ws2_32.lib iphlpapi.lib version.lib
    if ($LASTEXITCODE -ne 0) { throw "Native D04 client compile/link exit $LASTEXITCODE." }
} finally {
    Pop-Location
    $env:D04_PROVIDER_ORIGIN = $previousPin
}
