#requires -Version 7.4
using namespace System.Security.Cryptography
using namespace System.Security.Cryptography.X509Certificates
# Only this one fresh hosted VM. Never add machine trust on a persistent host.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (!$IsWindows -or $env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_OS -cne 'Windows' -or
    $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or $env:ImageOS -cnotmatch '^win25(?:-[a-z0-9]+)?$' -or
    !$env:RUNNER_TEMP -or $env:GITHUB_RUN_ID -notmatch '^[0-9]+$' -or
    $env:GITHUB_EVENT_NAME -cne 'push' -or $env:GITHUB_REF_NAME -cne 'fix/t06-d04-job-local-trust-261201') {
    throw 'Requires this diagnostic topic in a fresh GitHub-hosted Windows 2025 job.'
}
$vm = Get-CimInstance -ClassName Win32_ComputerSystem
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$vm.HypervisorPresent -or $vm.Model -cne 'Virtual Machine' -or
    !$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Expected an already elevated, disposable Windows VM; no elevation is requested.'
}
Write-Host 'D04_JOBLOCAL_GUARD=github_hosted_win25_virtual_admin'
$runner = Join-Path $PSScriptRoot 'run-hosted.ps1'
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($runner, [ref]$tokens, [ref]$errors)
if ($errors) { throw 'The hosted runner must parse.' }
$helpers = @($ast.EndBlock.Statements | Where-Object {
    $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and
    $_.Name -cin @('Start-Step','Stop-Step','Wait-Step','Write-CaProgress','New-JobCertificates')
})
if ($helpers.Count -ne 5) { throw 'The original bounded helpers and synthetic issuer factory are required.' }
. ([scriptblock]::Create(($helpers | ForEach-Object { $_.Extent.Text }) -join [Environment]::NewLine))
$id = [guid]::NewGuid().ToString('N')
$dir = Join-Path $env:RUNNER_TEMP "d04-certutil-$id"
[void](New-Item -ItemType Directory -Path $dir)
$publicCert = Join-Path $dir 'issuer.cer'
# Only the factory's two synthetic outputs are accepted; no WSL child is started.
function Invoke-Guest([string]$Name, [string[]]$Argv, [int]$Seconds, [string]$Stdin) {
    if ($Name -ceq 'write job leaf certificate' -and $Argv[-1] -ceq 'umask 077; cat > /d04/runtime/cert.pem') {
        $file = 'cert.pem'
    } elseif ($Name -ceq 'write job leaf key' -and $Argv[-1] -ceq 'umask 077; cat > /d04/runtime/key.pem') {
        $file = 'key.pem'
    } else { throw 'Unexpected synthetic issuer output.' }
    [IO.File]::WriteAllText((Join-Path $dir $file), $Stdin, [Text.Encoding]::ASCII)
}
function Invoke-ProbeStep([string]$Name, [string]$Program, [string[]]$Argv, [int]$Seconds) {
    $process = Start-Step $Program $Argv
    try { return Wait-Step $process $Name $Seconds } finally { $process.Process.Dispose() }
}
function Assert-StrictWinHttp([string]$Stage, [string]$Mode) {
    # Each observation uses a fresh process and new WinHTTP session.
    $result = Invoke-ProbeStep "WinHTTP $Stage" $client @($Mode) 20
    $expected = if ($Mode -ceq 'positive') { 'WinHTTP accepted with default TLS and read HTTP 204.' } else {
        'WinHTTP rejected untrusted CA (12175/INVALID_CA) with default TLS.'
    }
    if ($result.Trim() -cne $expected) { throw 'WinHTTP returned an unexpected witness result.' }
    Write-Host "D04_JOBLOCAL_WINHTTP=${Stage}: $expected"
}
$nativeLabels = @()
$server = $null
$root = $userRoot = $null
$primary = $cleanup = $null
$ownedAttempt = $false
$stage = 'prepare'
try {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -or !$vs) { throw 'MSVC x86 and a Windows SDK are required.' }
    & (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
    if ($env:VSCMD_ARG_TGT_ARCH -cne 'x86') { throw 'Expected MSVC x86.' }
    $client = Join-Path $dir 'probe.exe'
    [void](Invoke-ProbeStep 'compile strict x86 probe' (Get-Command cl.exe -CommandType Application -TotalCount 1).Source @(
        '/nologo', '/W4', '/TC', '/O1', '/Fe:probe.exe', (Join-Path $PSScriptRoot 'certutil-winhttp-probe.c'), '/link', 'winhttp.lib') 45)
    if (!(Test-Path -LiteralPath $client -PathType Leaf)) { throw 'WinHTTP control missing.' }
    $stage = 'generate synthetic identity'
    $identity = New-JobCertificates
    $root = "Cert:\LocalMachine\Root\$($identity.Thumb)"
    $userRoot = "Cert:\CurrentUser\Root\$($identity.Thumb)"
    if ($identity.Thumb -cnotmatch '^[0-9A-F]{40}$' -or $identity.Sha256 -cnotmatch '^[0-9A-F]{64}$' -or
        (Test-Path -LiteralPath $root) -or (Test-Path -LiteralPath $userRoot)) { throw 'Synthetic CA not uniquely fresh.' }
    Write-Host 'D04_JOBLOCAL_PRECHECK=exact_root_absent_in_both_stores'
    $certificate = [X509Certificate2]::new([IO.File]::ReadAllBytes($publicCert))
    try {
        if ($certificate.HasPrivateKey -or $certificate.Thumbprint -cne $identity.Thumb -or
            $certificate.GetCertHashString('SHA256') -cne $identity.Sha256) { throw 'Synthetic public CA failed digest verification.' }
    } finally { $certificate.Dispose() }

    $stage = 'start isolated loopback TLS'
    $server = Start-Step (Get-Command node.exe -CommandType Application -TotalCount 1).Source @(
        (Join-Path $PSScriptRoot 'certutil-loopback.cjs'))
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while (!(Test-Path -LiteralPath (Join-Path $dir 'ready'))) {
        if ($server.Process.HasExited -or $clock.Elapsed.TotalSeconds -ge 12) { throw 'Owned TLS server did not become ready.' }
        Start-Sleep -Milliseconds 100
    }
    $stage = 'before import'
    Assert-StrictWinHttp before_import negative
    $stage = 'ephemeral VM certutil import'
    $ownedAttempt = $true
    $certutil = Join-Path $env:SystemRoot 'System32/certutil.exe'
    Write-Host 'D04_JOBLOCAL_STAGE=machine_addstore_begin'
    [void](Invoke-ProbeStep 'certutil job-local machine root import' $certutil @('-f','-addstore','Root',$publicCert) 30)
    Write-Host 'D04_JOBLOCAL_STAGE=machine_addstore_end'
    $installed = Get-Item -LiteralPath $root
    try {
        if ($installed.GetCertHashString('SHA256') -cne $identity.Sha256) { throw 'Refusing a nonmatching installed root.' }
    } finally { $installed.Dispose() }
    $stage = 'trusted TLS'
    Assert-StrictWinHttp trusted positive
} catch {
    $cause = $_.Exception
    $primary = if ($cause.Data['D04Safe']) { $cause.Message } else { "$stage failed ($($cause.GetType().Name))." }
    [Console]::Error.WriteLine("D04_JOBLOCAL_PRIMARY_FAILURE=$primary")
} finally {
    if ($ownedAttempt) {
        try {
            if (Test-Path -LiteralPath $root) {
                $installed = Get-Item -LiteralPath $root
                try {
                    if ($installed.GetCertHashString('SHA256') -cne $identity.Sha256) { throw 'Refusing a nonmatching root.' }
                } finally { $installed.Dispose() }
                [void](Invoke-ProbeStep 'remove exact synthetic root from disposable machine store' $certutil @('-f','-delstore','Root',$identity.Thumb) 30)
            }
            if ((Test-Path -LiteralPath $root) -or (Test-Path -LiteralPath $userRoot)) { throw 'Exact synthetic CA remains trusted.' }
            Write-Host 'D04_JOBLOCAL_CLEANUP=exact_synthetic_ca_absent_in_both_stores'
            Assert-StrictWinHttp after_removal negative
        } catch {
            $cleanup = 'Exact disposable-VM root cleanup and strict post-removal negative could not both be verified.'
            [Console]::Error.WriteLine("D04_JOBLOCAL_CLEANUP_FAILURE=$cleanup")
        }
    }
    if ($server) {
        if (!$server.Process.HasExited) { $server.Process.Kill($true) }
        if (!$server.Process.WaitForExit(3000)) { throw 'Owned TLS process remained after termination.' }
        $server.Process.Dispose()
    }
    Remove-Item -LiteralPath $dir -Recurse -Force
}
if ($primary -or $cleanup) { throw 'Focused certutil and strict WinHTTP trust probe failed.' }
Write-Host 'D04_JOBLOCAL_RESULT=strict_negative_positive_negative'
