#requires -Version 7.2
# Build-only opt-in receipt fixture. The resulting executable is not launched here.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (!$IsWindows) { throw 'The T07 wire fixture requires Windows and MSVC x86.' }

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
$files = @('tests/ordinary-receipts-tests.c', 'tests/ordinary-receipts-native-uuid.c', 'memory.c', 'json.c', 'config-store.c') |
    ForEach-Object { (Get-Item -LiteralPath (Join-Path $source $_)).FullName }
$flags = @('/nologo', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/O1', '/Gy', '/MT',
    '/GS-', '/Gs9999999', '/Zl', '/DCX_OWNED_NATIVE_BROWSER_EXPORT', '/Fe:ordinary-native-batches.exe')
$link = @('/link', '/SUBSYSTEM:CONSOLE', '/MACHINE:X86', '/INCREMENTAL:NO', '/OPT:REF',
    '/NODEFAULTLIB', '/ENTRY:OrdinaryReceiptsTestMain', 'kernel32.lib', 'user32.lib', 'gdi32.lib', 'advapi32.lib', 'shell32.lib')

Push-Location -LiteralPath $out.FullName
try {
    & $cl @flags @files @link | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "T07 native browser wire fixture build exited $LASTEXITCODE." }
    (Get-Item -LiteralPath (Join-Path $out.FullName 'ordinary-native-batches.exe')).FullName
} finally {
    Pop-Location
}
