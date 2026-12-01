#requires -Version 7.2
using namespace System.Security.Cryptography
using namespace System.Security.Cryptography.X509Certificates

# An owned Windows client against a real, isolated Linux provider. Never run on a workstation.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Rootfs)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$IsWindows -or $env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_OS -cne 'Windows' -or
    $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or !$env:RUNNER_TEMP -or !$env:GITHUB_WORKSPACE) {
    throw 'D04 requires a disposable GitHub-hosted Windows job.'
}

$temp = (Get-Item -LiteralPath $env:RUNNER_TEMP).FullName.TrimEnd('\')
$workspace = (Get-Item -LiteralPath $env:GITHUB_WORKSPACE).FullName.TrimEnd('\')
$archive = Get-Item -LiteralPath $Rootfs
if ($archive.PSIsContainer -or $archive.Extension -ine '.tar' -or
    !$archive.FullName.StartsWith("$temp\", [StringComparison]::OrdinalIgnoreCase) -or
    $temp -ieq $workspace -or $temp.StartsWith("$workspace\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Expected a staged Linux rootfs tar under RUNNER_TEMP, outside the checkout.'
}

# No default-distro commands or host/global WSL changes. This API distinguishes a failed
# import that left a registration from one that never registered (even on localized hosts).
Add-Type -Namespace CxD04 -Name Wsl -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("wslapi.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode, ExactSpelling=true)]
[return: System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.Bool)]
public static extern bool WslIsDistributionRegistered(string distributionName);
'@
$id = [guid]::NewGuid().ToString('N')
$distro = "cx-d04-$id"
if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) { throw 'Distro name collision.' }
$wsl = Join-Path $env:SystemRoot 'System32/wsl.exe'
$certutil = Join-Path $env:SystemRoot 'System32/certutil.exe'
$linux = @('--distribution', $distro, '--user', 'root', '--cd', '/', '--exec')
$dir = Join-Path $temp "d04-$($id.Substring(0,12))"
$dirOwned = $false
$guest = Join-Path $dir 'guest'
$guestParent = $temp
$guestOwned = $false
$separateGuest = $false

# WSL1 stores Linux metadata in the installation filesystem. A hosted runner's D:
# may now be ReFS. In that case place ONLY the installation on local fixed NTFS.
function Get-LocalVolume([string]$Location) {
    $rootPath = [IO.Path]::GetPathRoot($Location)
    if ($rootPath -notmatch '^[a-zA-Z]:\\$') { throw 'D04 requires a local drive, not a share.' }
    return [IO.DriveInfo]::new($rootPath)
}
$volume = Get-LocalVolume $temp
if ($volume.DriveFormat -ine 'NTFS' -or $volume.DriveType -ne [IO.DriveType]::Fixed) {
    $userLocal = [Environment]::GetFolderPath([Environment+SpecialFolder]::LocalApplicationData)
    if (!$userLocal -or !$env:SystemRoot) { throw 'No disposable local system-volume profile for WSL1.' }
    $fallback = Get-Item -LiteralPath (Join-Path $userLocal 'Temp')
    if (!$fallback.PSIsContainer) { throw 'Local profile Temp is not a directory.' }
    $guestParent = $fallback.FullName.TrimEnd('\')
    $volume = Get-LocalVolume $guestParent
    if ($volume.DriveFormat -ine 'NTFS' -or $volume.DriveType -ne [IO.DriveType]::Fixed -or
        $volume.Name -ine [IO.Path]::GetPathRoot($env:SystemRoot) -or
        $guestParent -ieq $workspace -or $guestParent.StartsWith("$workspace\", [StringComparison]::OrdinalIgnoreCase)) {
        throw 'WSL1 needs a disposable, off-workspace directory on the current-user fixed NTFS system volume.'
    }
    $guest = Join-Path $guestParent "cx-d04-guest-$id"
    $separateGuest = $true
    Write-Host 'D04: staging only the WSL1 installation in disposable current-user NTFS Temp.'
}
for ($d = Get-Item -LiteralPath $guestParent; $null -ne $d; $d = $d.Parent) {
    if ($d.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Refusing a redirected WSL1 install directory.' }
}
$publicCert = Join-Path $dir 'job-ca.cer'
$caPath = $null
$trustAttempted = $false
$importAttempted = $false
$server = $null
$cleanErrors = [Collections.Generic.List[string]]::new()
# Only exact messages already present as literal assertion labels in the first-party source.
$nativeLabels = @([regex]::Matches([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'native-client.c')),
    '(?s)\brequire\((?:(?!;).)*?,\s*"([^"\r\n]+)"\s*\);') | ForEach-Object { $_.Groups[1].Value })

# ArgumentList (not shell interpolation) preserves spaces. Drain both pipes from launch;
# never stream private material, HTTP bodies, or service/database logs to an Actions job.
function Start-Step([string]$Program, [string[]]$Argv, [string]$Stdin = '') {
    $p = [Diagnostics.Process]::new()
    try {
        $s = $p.StartInfo
        $s.FileName = $Program
        $s.WorkingDirectory = $dir
        $s.UseShellExecute = $false
        $s.RedirectStandardInput = $s.RedirectStandardOutput = $s.RedirectStandardError = $true
        $s.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
        foreach ($argValue in $Argv) { $s.ArgumentList.Add($argValue) }
        if (!$p.Start()) { throw 'Could not start child process.' }
        $out = $p.StandardOutput.ReadToEndAsync()
        $err = $p.StandardError.ReadToEndAsync()
        # The only nonempty payloads here are a single small PEM certificate/key.
        if ($Stdin.Length) { $p.StandardInput.Write($Stdin) }
        $p.StandardInput.Close()
        return [pscustomobject]@{ Process = $p; Out = $out; Err = $err }
    } catch {
        try { if (!$p.HasExited) { $p.Kill($true) } } catch {}
        $p.Dispose()
        throw
    }
}
function Wait-Step($Step, [string]$Name, [int]$Seconds) {
    if (!$Step.Process.WaitForExit(1000 * $Seconds)) {
        try { $Step.Process.Kill($true) } catch {}
        throw "$Name timed out after ${Seconds}s."
    }
    if (!$Step.Out.Wait(5000) -or !$Step.Err.Wait(5000)) { throw "$Name output pipes did not close." }
    if ($Step.Process.ExitCode -ne 0) {
        $diagnostic = ($Step.Err.Result + "`n" + $Step.Out.Result).Replace("`0",'')
        if ($Name -like '*WinHTTP*') {
            foreach ($line in $diagnostic -split '\r?\n') {
                if ($line -cmatch '^FAIL (.+)$' -and $nativeLabels -ccontains $Matches[1]) { Write-Warning $line }
            }
        } elseif ($Name -eq 'provider and Linux DB final assertions') {
            foreach ($line in $diagnostic -split '\r?\n') {
                if ($line -cmatch '^D04_PROVIDER_FAILURE=(preflight|db_init|db_start|provider|evidence)$' -or
                    $line -cmatch '^D04_CHECK=[a-z_]{1,48}$') { Write-Warning $line }
            }
        } elseif ($Name -like '*WSL1*' -and $diagnostic -match '0x[0-9a-f]{8}\b') {
            Write-Warning ("WSL import HRESULT: " + $Matches[0])
        }
        throw "$Name exited $($Step.Process.ExitCode)."
    }
    return $Step.Out.Result
}
function Invoke-Step([string]$Name, [string]$Program, [string[]]$Argv, [int]$Seconds, [string]$Stdin = '') {
    $step = Start-Step $Program $Argv $Stdin
    try { [void](Wait-Step $step $Name $Seconds) } finally { $step.Process.Dispose() }
}
function Invoke-Guest([string]$Name, [string[]]$Argv, [int]$Seconds, [string]$Stdin = '') {
    Invoke-Step $Name $wsl ($linux + $Argv) $Seconds $Stdin
}

# Never import a CA supplied by the archive. Make a nonpersistent issuing key here, sign
# only one loopback leaf and dispose of that key before granting trust. Only the leaf key
# crosses an anonymous pipe, into mode-0700 Linux storage, never argv, environment or Git.
function New-JobCertificates {
    $issuerKey = [RSA]::Create(2048)
    $leafKey = [RSA]::Create(2048)
    $issuer = $null
    $leaf = $null
    try {
        $sha = [HashAlgorithmName]::SHA256
        $padding = [RSASignaturePadding]::Pkcs1
        $caReq = [CertificateRequest]::new("CN=CX D04 $id", $issuerKey, $sha, $padding)
        $caReq.CertificateExtensions.Add([X509BasicConstraintsExtension]::new($true, $true, 0, $true))
        $caReq.CertificateExtensions.Add([X509KeyUsageExtension]::new([X509KeyUsageFlags]::KeyCertSign, $true))
        $now = [DateTimeOffset]::UtcNow
        $issuer = $caReq.CreateSelfSigned($now.AddMinutes(-5), $now.AddHours(1))
        $leafReq = [CertificateRequest]::new('CN=127.0.0.1', $leafKey, $sha, $padding)
        $leafReq.CertificateExtensions.Add([X509BasicConstraintsExtension]::new($false, $false, 0, $true))
        $leafReq.CertificateExtensions.Add([X509KeyUsageExtension]::new(
            ([X509KeyUsageFlags]::DigitalSignature -bor [X509KeyUsageFlags]::KeyEncipherment), $true))
        $purpose = [OidCollection]::new()
        [void]$purpose.Add([Oid]::new('1.3.6.1.5.5.7.3.1'))
        $leafReq.CertificateExtensions.Add([X509EnhancedKeyUsageExtension]::new($purpose, $false))
        $names = [SubjectAlternativeNameBuilder]::new()
        $names.AddIpAddress([Net.IPAddress]::Loopback)
        $leafReq.CertificateExtensions.Add($names.Build())
        $leaf = $leafReq.Create($issuer, $now.AddMinutes(-4), $now.AddMinutes(50), [RandomNumberGenerator]::GetBytes(16))
        [IO.File]::WriteAllBytes($publicCert, $issuer.RawData)
        Invoke-Guest 'write job leaf certificate' @('/bin/sh','-ec','umask 077; cat > /d04/runtime/cert.pem') 20 $leaf.ExportCertificatePem()
        Invoke-Guest 'write job leaf key' @('/bin/sh','-ec','umask 077; cat > /d04/runtime/key.pem') 20 $leafKey.ExportPkcs8PrivateKeyPem()
        return $issuer.Thumbprint
    } finally {
        if ($leaf) { $leaf.Dispose() }; if ($issuer) { $issuer.Dispose() }
        $leafKey.Dispose(); $issuerKey.Dispose()
    }
}

try {
    [void](New-Item -ItemType Directory -Path $dir)
    $dirOwned = $true
    $bin = (New-Item -ItemType Directory -Path (Join-Path $dir 'bin')).FullName
    $dataDir = (New-Item -ItemType Directory -Path (Join-Path $dir 'profile')).FullName
    $client = Join-Path $bin 'client.exe'
    Invoke-Step 'build native WinHTTP client' (Join-Path $PSHOME 'pwsh.exe') @(
        '-NoProfile','-NonInteractive','-File',(Join-Path $PSScriptRoot 'build-client.ps1'),'-OutputDirectory',$bin) 180
    [void](Get-Item -LiteralPath $client)
    [void](New-Item -ItemType Directory -Path $guest)
    $guestOwned = $true
    $importAttempted = $true
    Invoke-Step 'import disposable WSL1 rootfs' $wsl @('--import',$distro,$guest,$archive.FullName,'--version','1') 240
    Invoke-Guest 'prepare fresh private Linux runtime' @('/bin/sh','-ec',
        'umask 077; mkdir -m 700 /d04/runtime; chmod 700 /d04/provider.test /d04/linux-entry.sh') 30
    $thumb = New-JobCertificates
    $caPath = "Cert:\CurrentUser\Root\$thumb"
    if (Test-Path -LiteralPath $caPath) { throw 'Job CA already trusted before control.' }
    $server = Start-Step $wsl ($linux + @('/d04/linux-entry.sh'))
    $ready = Start-Step $wsl ($linux + @('/bin/sh','-ec','until test -f /d04/runtime/ready; do sleep 1; done'))
    try {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (!$ready.Process.WaitForExit(400)) {
            if ($server.Process.HasExited) {
                [void](Wait-Step $server 'provider and Linux DB final assertions' 3)
                throw 'Provider exited before readiness.'
            }
            if ($clock.Elapsed.TotalSeconds -ge 90) { throw 'Timeout waiting for Linux SQL/HTTPS readiness (90s).' }
        }
        [void](Wait-Step $ready 'wait for ready Linux provider' 3)
    } finally {
        try { if (!$ready.Process.HasExited) { $ready.Process.Kill($true) } } finally { $ready.Process.Dispose() }
    }
    Write-Host 'D04: Linux socket SQL and loopback HTTPS provider signaled readiness.'

    Invoke-Step 'untrusted WinHTTP negative control' $client @('--expect-untrusted') 45
    Write-Host 'D04: WinHTTP rejected untrusted loopback TLS before trust.'
    $trustAttempted = $true
    Invoke-Step 'trust public CA for current test user' $certutil @('-f','-user','-addstore','Root',$publicCert) 30
    if (!(Test-Path -LiteralPath $caPath)) { throw 'Job CA missing from CurrentUser Root.' }
    Invoke-Step 'trusted native WinHTTP and provider path' $client @('--probe',$dataDir) 120
    Invoke-Guest 'finish provider assertions' @('/usr/bin/touch','/d04/runtime/done') 15
    $providerOutput = Wait-Step $server 'provider and Linux DB final assertions' 60
    if ($providerOutput -cnotmatch '(?m)^D04_PROVIDER_ASSERTIONS=PASS\r?$') {
        throw 'Provider exited without the final assertions marker.'
    }
    if ($providerOutput -cnotmatch '(?m)^(D04_EVIDENCE enroll=1 accept=1 binding=1 status_zero=[01] status_queued=1 batch_posts=2 durable_receipts=1 withdraw=1 after_withdraw_diagnostics=0)\r?$') {
        throw 'Provider did not emit the expected bounded aggregate evidence.'
    }
    Write-Host $Matches[1]
    Write-Host 'D04: trusted native WinHTTP probe and Linux provider assertions passed.'
} finally {
    # Every cleanup is independent; failure to remove or verify job state fails this job.
    if ($trustAttempted) {
        try {
            if (Test-Path -LiteralPath $caPath) {
                Invoke-Step 'remove current-user job CA' $certutil @('-f','-user','-delstore','Root',$thumb) 30
            }
            if (Test-Path -LiteralPath $caPath) { throw 'Job CA still present after cleanup.' }
        } catch { $cleanErrors.Add($_.Exception.Message) }
    }
    if ($importAttempted) {
        try {
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) {
                # Delete the leaf separately even when entry startup failed or the DB was stuck.
                try { Invoke-Guest 'unlink job leaf key' @('/bin/rm','-f','--','/d04/runtime/key.pem') 15 }
                catch { Write-Warning 'Leaf unlink failed; removing its entire disposable distro.' }
                # Unregister only our GUID. Termination also stops a stuck Linux DB/entry.
                try { Invoke-Step 'terminate job distro' $wsl @('--terminate',$distro) 30 }
                catch { Write-Warning 'Terminate failed; attempting independent unregister.' }
                Invoke-Step 'unregister job distro' $wsl @('--unregister',$distro) 60
            }
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) { throw 'Job distro still registered.' }
        } catch { $cleanErrors.Add($_.Exception.Message) }
    }
    if ($server) {
        try {
            if (!$server.Process.HasExited) { $server.Process.Kill($true) }
        } catch { $cleanErrors.Add('Could not stop job provider client process.') }
        finally { $server.Process.Dispose() }
    }
    $ownedPaths = @()
    if ($separateGuest -and $guestOwned) { $ownedPaths += $guest }
    if ($dirOwned) { $ownedPaths += $dir }
    foreach ($path in $ownedPaths) {
        try {
            # Do not traverse a still-registered Linux rootfs, including its symlinks.
            if (($path -eq $guest -or !$separateGuest) -and $importAttempted -and
                [CxD04.Wsl]::WslIsDistributionRegistered($distro)) {
                throw 'Refusing directory removal while the distro remains registered.'
            }
            if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
            if (Test-Path -LiteralPath $path) { throw 'Owned scratch still present.' }
        } catch { $cleanErrors.Add($_.Exception.Message) }
    }
    if ($cleanErrors.Count) { throw ('D04 cleanup failed: ' + ($cleanErrors -join '; ')) }
}
Write-Host 'D04: current-user trust, private distro and clean-room profile removed.'
