#requires -Version 7.2
# Build only. The result accepts six synthetic Gin responses on a private pipe.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (!$IsWindows) { throw 'The T07 script inspect fixture requires Windows and MSVC x86.' }

$repo = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../..')).FullName
$out = Get-Item -LiteralPath $OutputDirectory
if (!$out.PSIsContainer -or ($out.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
    $out.FullName.Equals($repo, [StringComparison]::OrdinalIgnoreCase) -or
    $out.FullName.StartsWith(($repo.TrimEnd('\') + '\'), [StringComparison]::OrdinalIgnoreCase) -or
    @(Get-ChildItem -LiteralPath $out.FullName -Force).Count) {
    throw 'Use an existing empty, non-redirected scratch directory outside the checkout.'
}

$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) { throw 'MSVC x86 and the Windows SDK are required.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation | Out-Host
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Wrong MSVC target architecture.' }
$cl = (Get-Command cl.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source

$source = Join-Path $repo 'windows/native-source'
$files = @('tests/home-tests.c', 'memory.c', 'json.c', 'options.c', 'config-store.c',
    'device-quota.c', 'aux-device-sn.c', 'adapter-account.c', 'script-lease.c', 'audit.c') |
    ForEach-Object { (Get-Item -LiteralPath (Join-Path $source $_)).FullName }
$flags = @('/nologo', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/O1', '/Gy', '/MT',
    '/GS-', '/Gs9999999', '/Zl', '/Fe:owned-script-inspect-wire.exe')
$link = @('/link', '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:HomeScriptInspectMatrixTestMain',
    '/MACHINE:X86', '/INCREMENTAL:NO', '/OPT:REF', 'kernel32.lib', 'user32.lib', 'gdi32.lib',
    'shell32.lib', 'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib',
    'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'version.lib')
Push-Location -LiteralPath $out.FullName
try {
    & $cl @flags @files @link | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "T07 script inspect wire fixture build exited $LASTEXITCODE." }
    (Get-Item -LiteralPath (Join-Path $out.FullName 'owned-script-inspect-wire.exe')).FullName
} finally {
    Pop-Location
}
