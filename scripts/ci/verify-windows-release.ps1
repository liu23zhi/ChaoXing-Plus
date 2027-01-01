#requires -Version 7.2
# Post-copy verification of the full Windows 7.0.1 native release directory.
# Pure ASCII only (safe for Windows PowerShell 5.1 and pwsh 7+).
[CmdletBinding()]
param(
    [string]$BuildRoot = 'windows/native-build',
    [string]$PackageJsonPath = 'package.json',
    [string]$ArchiveChecker = 'scripts/ci/release_archive.py',
    [string]$VerifierSource = 'windows/share-file/verify-release.mjs'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$build = (Resolve-Path -LiteralPath $BuildRoot).Path
$version = (Get-Content -LiteralPath $PackageJsonPath -Raw -Encoding utf8 | ConvertFrom-Json).version
if ([string]::IsNullOrWhiteSpace($version)) { throw 'Missing version in package.json' }

$forbiddenZip = Join-Path $build ("chaoxing-plus-$version-windows.zip")
if (Test-Path -LiteralPath $forbiddenZip) {
    throw "Native release must not generate an archive in build root: $forbiddenZip"
}

$releaseSource = Join-Path $build 'release'
if (-not (Test-Path -LiteralPath $releaseSource -PathType Container)) {
    throw "Release directory is missing: $releaseSource"
}

$scratchBase = if (-not [string]::IsNullOrWhiteSpace($env:RUNNER_TEMP)) {
    $env:RUNNER_TEMP
} else {
    [IO.Path]::GetTempPath()
}
$copied = Join-Path $scratchBase ('cx-release-verify-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $copied -Force | Out-Null

try {
    Copy-Item -LiteralPath $releaseSource -Destination $copied -Recurse
    $package = Join-Path $copied 'release'

    Write-Host '[release-verify] Checking root SHA256SUMS.txt via verify-release.mjs'
    & node (Join-Path $package 'verify-release.mjs')
    if ($LASTEXITCODE -ne 0) { throw "Root release verify-release.mjs failed: $LASTEXITCODE" }

    $required = @(
        'release-info.json',
        'SHA256SUMS.txt',
        'verify-release.mjs',
        'single-file\chaoxing_plus.exe',
        'multi-file\start-windows.cmd',
        'multi-file\start-windows-debug.cmd',
        'multi-file\start-windows-silent.cmd',
        'multi-file\start-windows-silent-debug.cmd',
        'multi-file\start-windows-silent-no-full-scan.cmd',
        'multi-file\start-windows-silent-no-full-scan-debug.cmd',
        'multi-file\windows\share-file\config.example.json',
        'multi-file\chaoxing_plus.exe',
        'multi-file\chaoxing_plus.com',
        'multi-file\assets\windows-bootstrap.js',
        'multi-file\assets\chaoxing-plus.windows.js',
        'multi-file\assets\trampoline.js',
        'multi-file\assets\vendor\sweetalert2.min.css',
        'multi-file\winmm-proxy.dll',
        'multi-file\wininet-proxy.dll',
        'multi-file\crypt32-proxy.dll',
        'multi-file\iphlpapi-proxy.dll',
        'multi-file\oleacc-proxy.dll',
        'multi-file\package-to-single\chaoxing_plus.exe',
        'multi-file\release-info.json',
        'multi-file\SHA256SUMS.txt',
        'multi-file\verify-release.mjs'
    )
    foreach ($item in $required) {
        if (-not (Test-Path -LiteralPath (Join-Path $package $item) -PathType Leaf)) {
            throw "Release package is missing required file: $item"
        }
    }

    $forbidden = @(
        'multi-file\README.md',
        'multi-file\docs',
        'chaoxing_plus.exe',
        'start-windows.cmd',
        'windows\node-source\main.mjs',
        'start-windows-node.cmd',
        'start-windows-node-silent.cmd',
        'runtime\node.exe'
    )
    foreach ($item in $forbidden) {
        if (Test-Path -LiteralPath (Join-Path $package $item)) {
            throw "Native release package must not contain legacy or doc path: $item"
        }
    }

    function Invoke-BoundedSelfCheck {
        param(
            [Parameter(Mandatory = $true)][string]$FilePath,
            [Parameter(Mandatory = $true)][string]$Label,
            [int]$TimeoutMs = 60000
        )
        $psi = [System.Diagnostics.ProcessStartInfo]::new()
        $psi.FileName = $FilePath
        $psi.Arguments = '--self-check --quiet --no-disk-write'
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $proc = [System.Diagnostics.Process]::Start($psi)
        try {
            if (-not $proc.WaitForExit($TimeoutMs)) {
                try { $proc.Kill($true) } catch { }
                throw "$Label timed out after ${TimeoutMs}ms"
            }
            if ($proc.ExitCode -ne 0) {
                throw "$Label failed with exit code $($proc.ExitCode)"
            }
        } finally {
            $proc.Dispose()
        }
    }

    Write-Host '[release-verify] Running single-file self-check'
    Invoke-BoundedSelfCheck -FilePath (Join-Path $package 'single-file\chaoxing_plus.exe') -Label 'Single-file native self-check'

    Write-Host '[release-verify] Checking multi-file SHA256SUMS.txt and self-checks'
    & node (Join-Path $package 'multi-file\verify-release.mjs')
    if ($LASTEXITCODE -ne 0) { throw "Multi-file verify-release.mjs failed: $LASTEXITCODE" }

    Invoke-BoundedSelfCheck -FilePath (Join-Path $package 'multi-file\chaoxing_plus.exe') -Label 'Multi-file GUI self-check'

    Push-Location -LiteralPath (Join-Path $package 'multi-file')
    try {
        $resolved = @(Get-Command .\chaoxing_plus -CommandType Application)[0].Source
        if ([IO.Path]::GetExtension($resolved) -ine '.com') {
            throw "Extensionless multi-file entrypoint did not resolve to .com: $resolved"
        }
        & .\chaoxing_plus --self-check --quiet --no-disk-write
        if ($LASTEXITCODE -ne 0) { throw "Multi-file console helper (.com) self-check failed: $LASTEXITCODE" }
    } finally {
        Pop-Location
    }

    Invoke-BoundedSelfCheck -FilePath (Join-Path $package 'multi-file\package-to-single\chaoxing_plus.exe') -Label 'Multi-file package-to-single wrapper self-check'

    Write-Host '[release-verify] Verifying in-memory ZIP parity via release_archive.py'
    $pythonCmd = Get-Command python3 -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $pythonCmd) {
        $pythonCmd = Get-Command python -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    }
    if (-not $pythonCmd) { throw 'Python 3 is required to run release_archive.py parity check' }

    $checkerDir = Split-Path -Parent (Resolve-Path -LiteralPath $ArchiveChecker).Path
    $verifierAbs = (Resolve-Path -LiteralPath $VerifierSource).Path
    $pyCode = @'
import hashlib, io, os, sys, zipfile
from pathlib import Path
sys.path.insert(0, os.environ["CX_CHECKER_DIR"])
import release_archive as ra
root = Path(os.environ["CX_PACKAGE_DIR"])
version = os.environ["CX_RELEASE_VERSION"]
verifier = Path(os.environ["CX_VERIFIER_SRC"]).read_bytes()
buf = io.BytesIO()
with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    for p in sorted(root.rglob("*")):
        if p.is_file():
            zf.write(p, p.relative_to(root).as_posix())
blob = buf.getvalue()
digest = "sha256:" + hashlib.sha256(blob).hexdigest()
count = ra.inspect_package(blob, version, digest, verifier)
print(f"[release-verify] release_archive.inspect_package passed: version={version} files={count} digest={digest}")
'@
    $env:CX_CHECKER_DIR = $checkerDir
    $env:CX_PACKAGE_DIR = $package
    $env:CX_RELEASE_VERSION = $version
    $env:CX_VERIFIER_SRC = $verifierAbs
    try {
        & $pythonCmd.Source -B -c $pyCode
        if ($LASTEXITCODE -ne 0) { throw "release_archive.py parity check failed: $LASTEXITCODE" }
    } finally {
        Remove-Item Env:CX_CHECKER_DIR, Env:CX_PACKAGE_DIR, Env:CX_RELEASE_VERSION, Env:CX_VERIFIER_SRC -ErrorAction SilentlyContinue
    }

    Write-Host "[release-verify] PASS: Windows $version full release verified."
} finally {
    if (Test-Path -LiteralPath $copied) {
        Remove-Item -LiteralPath $copied -Recurse -Force -ErrorAction SilentlyContinue
    }
}
