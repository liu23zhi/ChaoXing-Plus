# Build the browser extension, not the Windows native host.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

if ($env:OS -ne 'Windows_NT') {
    [Console]::Error.WriteLine('This script requires Windows. On Linux, use ./build-browser.sh.')
    exit 1
}

try {
    $node = (Get-Command node.exe -CommandType Application -ErrorAction Stop).Path
    $npm = (Get-Command npm.cmd -CommandType Application -ErrorAction Stop).Path
} catch {
    [Console]::Error.WriteLine('Install Windows Node.js 22.12+ with npm and add it to PATH.')
    exit 1
}

function Invoke-Npm {
    & $npm @args
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

$platform = & $node -p 'process.platform'
if ($LASTEXITCODE -ne 0 -or $platform -ne 'win32') {
    [Console]::Error.WriteLine('Use Windows Node.js, not a WSL Node.js installation.')
    exit 1
}
& $node -e "const [major, minor] = process.versions.node.split('.').map(Number); process.exit(major > 22 || (major === 22 && minor >= 12) ? 0 : 1)"
if ($LASTEXITCODE -ne 0) {
    [Console]::Error.WriteLine('Node.js 22.12+ is required by the build dependencies.')
    exit 1
}

Push-Location -LiteralPath $PSScriptRoot
$previousScriptShell = $env:npm_config_script_shell
try {
    # Ignore npm script-shell settings that would hand off to Bash or WSL.
    $env:npm_config_script_shell = Join-Path $env:SystemRoot 'System32\cmd.exe'
    if (Test-Path -LiteralPath 'package-lock.json' -PathType Leaf) {
        Invoke-Npm ci
    } else {
        Invoke-Npm install
    }
    Invoke-Npm run typecheck
    Invoke-Npm run build

    foreach ($file in @('dist/manifest.json', 'dist/chaoxing-plus.js')) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
            [Console]::Error.WriteLine("Build output missing: $file")
            exit 1
        }
    }
    Write-Host "Browser extension built: $(Join-Path $PSScriptRoot 'dist')"
} finally {
    $env:npm_config_script_shell = $previousScriptShell
    Pop-Location
}
