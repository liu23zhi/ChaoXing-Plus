#requires -Version 7.4
# Package first; no test credential, live database or private key is an input.
[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('legacy','current')][string]$ProviderProfile)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$IsWindows -or $env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
    $env:RUNNER_OS -cne 'Windows' -or !$env:RUNNER_TEMP -or !$env:GITHUB_WORKSPACE) {
    throw 'Run only on a fresh GitHub-hosted Windows runner.'
}
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).ProviderPath
if ($repo -ine (Resolve-Path $env:GITHUB_WORKSPACE).ProviderPath) { throw 'Expected first-party workspace.' }
$provider = (Resolve-Path (Join-Path $repo '.d04-owned-provider')).ProviderPath
$pins = @{
    legacy = '82a8017e48d9051a13f878691bd188b70ab254d8'
    current = 'a04db1d49b72ecc1c8c53ffe8162c28a99fd395c'
}
$revision = & git -C $provider rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or "$revision".Trim() -cne $pins[$ProviderProfile]) {
    throw 'Unexpected D04 provider checkout.'
}
Write-Host "D04_PROFILE=$ProviderProfile"
$review = Join-Path $provider 'internal/service/testdata/d04-v1.1-review.txt'
if ((Get-FileHash -LiteralPath $review).Hash -ine 'e9c967cd8432aa719b6f3055548dbd7ec16055b54180ce7198813ba98dfd35d9') {
    throw 'D04 draft fixture bytes differ from the reviewed notice.'
}
$scratch = (New-Item -ItemType Directory (Join-Path $env:RUNNER_TEMP ('d04-package-' + [guid]::NewGuid().ToString('N')))).FullName
try {
    $rootfs = Join-Path $scratch 'd04-rootfs.tar'
    $binary = Join-Path $scratch 'provider.test'
    $overlay = Join-Path $scratch 'overlay.json'
    $mapping = @{}
    $mapping[(Join-Path $provider 'internal/api/zz_d04_hosted_test.go')] = Join-Path $PSScriptRoot 'provider_test.go'
    $mapping[(Join-Path $provider 'internal/api/zz_d04_profile_test.go')] = Join-Path $PSScriptRoot "provider_${ProviderProfile}_test.go"
    [IO.File]::WriteAllText($overlay, (@{Replace=$mapping} | ConvertTo-Json))
    $oldOS,$oldArch,$oldCgo = $env:GOOS,$env:GOARCH,$env:CGO_ENABLED
    try {
        $env:GOOS='linux'; $env:GOARCH='amd64'; $env:CGO_ENABLED='0'
        & go -C $provider test -p 2 -mod=readonly -c "-overlay=$overlay" -o $binary ./internal/api
        if ($LASTEXITCODE -ne 0) { throw 'Linux provider build failed.' }
    } finally {
        $env:GOOS=$oldOS; $env:GOARCH=$oldArch; $env:CGO_ENABLED=$oldCgo
    }
    $archive = Join-Path $scratch 'crane.tar.gz'
    Invoke-WebRequest -Uri 'https://github.com/google/go-containerregistry/releases/download/v0.22.1/go-containerregistry_Windows_x86_64.tar.gz' -OutFile $archive
    if ((Get-FileHash -LiteralPath $archive).Hash -ine '0e073ea8192c3b8442ec8aaf44d53c1050a09084669fae3a6ceb0f2026cf8b21') {
        throw 'Unexpected OCI export tool archive.'
    }
    & tar.exe -xzf $archive -C $scratch crane.exe
    if ($LASTEXITCODE -ne 0) { throw 'Cannot extract the pinned export tool.' }
    $image = 'library/mariadb@sha256:4817c4f8ac0c9141f6fe42337ec256b7a88dc9461e37be725528688066567e9d'
    & (Join-Path $scratch 'crane.exe') export --platform linux/amd64 ("index.docker.io/" + $image) $rootfs
    if ($LASTEXITCODE -ne 0) { throw 'Cannot export the pinned official MariaDB Linux image.' }
    & python (Join-Path $PSScriptRoot 'append-rootfs.py') $rootfs $binary (Join-Path $PSScriptRoot 'linux-entry.sh') $review
    if ($LASTEXITCODE -ne 0) { throw 'Cannot stage the public synthetic fixture.' }
    & (Join-Path $PSScriptRoot 'run-hosted.ps1') -Rootfs $rootfs -ProviderProfile $ProviderProfile
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
Write-Host "D04_RESULT=${ProviderProfile}:PASS"
