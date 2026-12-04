#requires -Version 7.2
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory, [switch]$ConsentPipeFixture, [switch]$D16VisiblePipeFixture)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (!$IsWindows) { throw 'The T07 fixture requires Windows MSVC x86.' }
$out = Get-Item -LiteralPath $OutputDirectory
if (!$out.PSIsContainer -or ($out.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
    @(Get-ChildItem -LiteralPath $out.FullName -Force).Count) {
    throw 'Use an empty, non-redirected scratch build directory.'
}
$source = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../../../windows/native-source')).FullName
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) { throw 'MSVC x86 and the Windows SDK are required.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Wrong MSVC target architecture.' }

Push-Location -LiteralPath $out.FullName
try {
    $args = @(
        '/nologo', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/O1', '/Gy', '/MT', '/Fe:t07-winhttp-client.exe',
        (Join-Path $PSScriptRoot 'native-client.c'), (Join-Path $source 'json.c'),
        '/link', '/SUBSYSTEM:CONSOLE', '/MACHINE:X86', '/INCREMENTAL:NO', '/OPT:REF', 'user32.lib', 'gdi32.lib'
    )
    if ($ConsentPipeFixture -or $D16VisiblePipeFixture) { $args = @('/DCX_T07_OWNED_CONSENT_PIPE') + $args }
    if ($D16VisiblePipeFixture) { $args = @('/DCX_T07_D16_VISIBLE_PIPE', '/DCX_OWNED_ISOLATED_LAUNCHER_TEST') + $args }
    & cl.exe @args
    if ($LASTEXITCODE -ne 0) { throw "T07 native fixture build exited $LASTEXITCODE." }
    (Get-Item -LiteralPath (Join-Path $out.FullName 't07-winhttp-client.exe')).FullName
} finally {
    Pop-Location
}
