#requires -Version 7.2
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'Requires Windows and MSVC x86.' }

$repo = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../../..')).FullName
$temp = [IO.Path]::GetTempPath()
if ($env:GITHUB_ACTIONS -eq 'true') {
    if ($env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or $env:RUNNER_OS -ne 'Windows' -or
        $env:GITHUB_WORKSPACE -ne $repo -or !$env:RUNNER_TEMP) { throw 'Expected a hosted Windows checkout.' }
    $temp = $env:RUNNER_TEMP
}
$old = (Get-Item -LiteralPath (Join-Path $repo '.t06-old-client')).FullName
$pin = 'be11a38bf1db3f62d8d15442eaba9053d9d6d416'
$top = & git -C $old rev-parse --show-toplevel
if ($LASTEXITCODE -or (Get-Item -LiteralPath $top).FullName -ne $old) { throw 'Expected a separate baseline checkout.' }
$head = & git -C $old rev-parse HEAD
if ($LASTEXITCODE -or $head -cne $pin) { throw 'Unexpected baseline revision.' }
& git -C $old diff --quiet HEAD -- windows/native-source
if ($LASTEXITCODE) { throw 'Baseline native sources differ from the pin.' }

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or !$vs) { throw 'MSVC x86 with Windows SDK is required.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Wrong MSVC target.' }

$scratch = New-Item -ItemType Directory -Path (Join-Path $temp ('t06-offline-' + [guid]::NewGuid().ToString('N')))
function Build-Client($tree, $label) {
    $src = Join-Path $tree 'windows/native-source'
    $build = New-Item -ItemType Directory -Path (Join-Path $scratch.FullName $label)
    Push-Location -LiteralPath $build.FullName
    try {
        # Link the version's real storage/admission code, but only the driver's in-memory transport.
        & cl.exe /nologo /TC /utf-8 /DUNICODE /D_UNICODE /O1 /Gy /MT ("/I" + $src) /Fe:fixture.exe `
            (Join-Path $PSScriptRoot 'profile-upgrade.c') (Join-Path $src 'device-quota.c') `
            (Join-Path $src 'config-store.c') (Join-Path $src 'json.c') /link /MACHINE:X86 /INCREMENTAL:NO /OPT:REF user32.lib
        if ($LASTEXITCODE) { throw "$label fixture build failed ($LASTEXITCODE)." }
    } finally { Pop-Location }
}

$files = @('ordinary-modeled-slot.bin', 'owned-device-config.json')
function Assert-Profile($dir) {
    $entries = @(Get-ChildItem -LiteralPath $dir -Force)
    if ($entries.Count -ne $files.Count -or ($entries | Where-Object {
        $_.Name -cnotin $files -or $_.PSIsContainer -or ($_.Attributes -band [IO.FileAttributes]::ReparsePoint)
    })) { throw 'Unexpected files in the synthetic ordinary profile.' }
}

try {
    Build-Client $old 'old'
    Build-Client $repo 'new'
    $profileDir = (New-Item -ItemType Directory -Path (Join-Path $scratch.FullName 'profile')).FullName
    $saved = @{}
    Push-Location -LiteralPath $profileDir
    try {
        foreach ($key in 'USERPROFILE','HOME','APPDATA','LOCALAPPDATA','TEMP','TMP') {
            $saved[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
            [Environment]::SetEnvironmentVariable($key, $profileDir, 'Process')
        }
        & (Join-Path $scratch.FullName 'old/fixture.exe') seed
        if ($LASTEXITCODE) { throw "Baseline seed failed ($LASTEXITCODE)." }
        Assert-Profile $profileDir
        $before = @{}
        foreach ($file in $files) { $before[$file] = [IO.File]::ReadAllBytes((Join-Path $profileDir $file)) }
        $configHash = (Get-FileHash -LiteralPath 'owned-device-config.json' -Algorithm SHA256).Hash

        & (Join-Path $scratch.FullName 'new/fixture.exe') verify
        if ($LASTEXITCODE) { throw "Current verify failed ($LASTEXITCODE)." }
        Assert-Profile $profileDir
        foreach ($file in $files) {
            $after = [IO.File]::ReadAllBytes((Join-Path $profileDir $file))
            if (![Collections.StructuralComparisons]::StructuralEqualityComparer.Equals($before[$file], $after)) {
                throw "Upgrade changed $file."
            }
        }
        if ((Get-FileHash -LiteralPath 'owned-device-config.json' -Algorithm SHA256).Hash -cne $configHash) {
            throw 'Persisted configuration hash changed.'
        }
        Write-Host "PASS offline ordinary upgrade: config SHA256=$configHash unchanged; one unchanged modeled slot."
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key], 'Process') }
        Pop-Location
    }
} finally {
    Remove-Item -LiteralPath $scratch.FullName -Recurse -Force
}
