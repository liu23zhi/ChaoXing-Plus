#requires -Version 7.4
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
$primary = $null
$stage = 'initialize disposable scratch'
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
function Stop-Step([string]$Name,[string]$Result) {
    $failure = [InvalidOperationException]::new("$Name $Result.")
    $failure.Data['D04Safe'] = $true
    throw $failure
}
function Write-CaProgress($Step) {
    # Best-effort drain only after terminating the isolated child at its original
    # deadline. Replay each exact stdout marker once, never stderr or raw text.
    try {
        if ($Step.Out.Wait(2000)) {
            $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
            foreach ($line in $Step.Out.Result -split '\r?\n') {
                if ($line -cmatch '^D04_CA_PROGRESS=(cert_digest|add_type|store_open|cryptui_import)_(begin|end)$' -and $seen.Add($line)) {
                    Write-Host $line
                }
            }
        }
    } catch {}
}
function Wait-Step($Step, [string]$Name, [int]$Seconds) {
    if (!$Step.Process.WaitForExit(1000 * $Seconds)) {
        try { $Step.Process.Kill($true) } catch {}
        if ($Name -ceq 'trust public CA for current test user') { Write-CaProgress $Step }
        Stop-Step $Name "timed out after ${Seconds}s"
    }
    if (!$Step.Out.Wait(5000) -or !$Step.Err.Wait(5000)) { Stop-Step $Name 'output pipes did not close' }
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
        Stop-Step $Name "exited $($Step.Process.ExitCode)"
    }
    return $Step.Out.Result
}
function Invoke-Step([string]$Name, [string]$Program, [string[]]$Argv, [int]$Seconds, [string]$Stdin = '') {
    $script:stage = $Name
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
        return @{ Thumb = $issuer.Thumbprint; Sha256 = $issuer.GetCertHashString([HashAlgorithmName]::SHA256) }
    } finally {
        if ($leaf) { $leaf.Dispose() }; if ($issuer) { $issuer.Dispose() }
        $leafKey.Dispose(); $issuerKey.Dispose()
    }
}

# Win32 CryptUIWizImport(CRYPTUI_WIZ_NO_UI): request no UI and fail closed if protected
# root policy denies it. Run in a bounded child, with only our DER cert and expected digest.
# Never approve OS prompts, change policy, or install in machine trust.
$importPublicCa = {
    $ErrorActionPreference = 'Stop'
    $ca = $root = $null
    function Write-ImportMarker([string]$Marker) {
        [Console]::Out.WriteLine("D04_CA_PROGRESS=$Marker")
        [Console]::Out.Flush()
    }
    try {
        Write-ImportMarker cert_digest_begin
        $ca = [Security.Cryptography.X509Certificates.X509Certificate2]::new([IO.File]::ReadAllBytes($args[0]))
        if ($ca.HasPrivateKey -or $args[1] -cnotmatch '^[0-9A-F]{64}$' -or $ca.GetCertHashString('SHA256') -cne $args[1]) { exit 13 }
        Write-ImportMarker cert_digest_end
        Write-ImportMarker add_type_begin
        Add-Type -Namespace D04 -Name Import -MemberDefinition @'
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential, CharSet=System.Runtime.InteropServices.CharSet.Unicode)]
public struct Source {
    public uint Size, Choice;
    public System.IntPtr Context;
    public uint Flags;
    public string Password;
}
[System.Runtime.InteropServices.DllImport("cryptui.dll", ExactSpelling=true, SetLastError=true)]
public static extern bool CryptUIWizImport(uint flags, System.IntPtr parent, System.IntPtr title, ref Source source, System.IntPtr store);
'@
        Write-ImportMarker add_type_end
        Write-ImportMarker store_open_begin
        $root = [Security.Cryptography.X509Certificates.X509Store]::new('Root','CurrentUser')
        $root.Open([Security.Cryptography.X509Certificates.OpenFlags]::OpenExistingOnly -bor
            [Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
        Write-ImportMarker store_open_end
        $src = [D04.Import+Source]::new()
        $src.Size = [Runtime.InteropServices.Marshal]::SizeOf($src)
        $src.Choice = 2 # CRYPTUI_WIZ_IMPORT_SUBJECT_CERT_CONTEXT
        $src.Context = $ca.Handle
        $src.Password = ''
        # NO_UI | NO_CHANGE_DEST_STORE | ALLOW_CERT; explicit current-user root handle.
        Write-ImportMarker cryptui_import_begin
        $imported = [D04.Import]::CryptUIWizImport(0x30001, 0, 0, [ref]$src, $root.StoreHandle)
        $code = if (!$imported) { [Runtime.InteropServices.Marshal]::GetLastWin32Error() } else { 0 }
        Write-ImportMarker cryptui_import_end
        if (!$imported) {
            if ($code -eq 0) { exit 1 }; exit $code
        }
    } finally {
        if ($root) { $root.Dispose() }
        if ($ca) { $ca.Dispose() }
    }
}

# Unregister can complete before WSL1 finishes deleting rootfs. Attempt ONLY an
# empty-directory delete of the owned install path. Never enumerate / recurse into it.
function Wait-GuestRemoval([string]$InstallPath,[int]$Seconds) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    for (;;) {
        if (!(Test-Path -LiteralPath $InstallPath)) { return }
        try { [IO.Directory]::Delete($InstallPath,$false) }
        catch [IO.DirectoryNotFoundException] {}
        catch [IO.IOException] {
            $win32 = $_.Exception.GetBaseException().HResult -band 65535
            if ($win32 -notin @(2,3,32,145)) { throw }
        }
        if (!(Test-Path -LiteralPath $InstallPath)) { return }
        if ($timer.Elapsed.TotalSeconds -ge $Seconds) { throw 'WSL1 install directory not removed by unregister before deadline.' }
        Start-Sleep -Milliseconds 250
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
    $stage = 'generate job TLS identity'
    $identity = New-JobCertificates
    $thumb = $identity.Thumb
    $caPath = "Cert:\CurrentUser\Root\$thumb"
    if (Test-Path -LiteralPath $caPath) { throw 'Job CA already trusted before control.' }
    $stage = 'start Linux provider and wait for readiness'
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
    Write-Host 'D04_STAGE=current_user_root_import begin'
    Invoke-Step 'trust public CA for current test user' (Join-Path $PSHOME 'pwsh.exe') @(
        '-NoProfile','-NonInteractive','-CommandWithArgs',$importPublicCa.ToString(),$publicCert,$identity.Sha256) 30
    if (!(Test-Path -LiteralPath $caPath)) { Stop-Step 'verify current-user trust' 'CA thumbprint missing' }
    Write-Host 'D04_STAGE=current_user_root_import verified'
    Write-Host 'D04_STAGE=trusted_native_probe begin'
    Invoke-Step 'trusted native WinHTTP and provider path' $client @('--probe',$dataDir) 120
    Write-Host 'D04_STAGE=trusted_native_probe passed'
    Invoke-Guest 'finish provider assertions' @('/usr/bin/touch','/d04/runtime/done') 15
    $stage = 'provider and Linux DB final assertions'
    $providerOutput = Wait-Step $server 'provider and Linux DB final assertions' 60
    if ($providerOutput -cnotmatch '(?m)^D04_PROVIDER_ASSERTIONS=PASS\r?$') {
        Stop-Step $stage 'exited without the final assertions marker'
    }
    if ($providerOutput -cnotmatch '(?m)^(D04_EVIDENCE enroll=1 accept=1 binding=1 status_zero=[01] status_queued=1 batch_posts=2 durable_receipts=1 withdraw=1 after_withdraw_diagnostics=0)\r?$') {
        Stop-Step $stage 'missing expected bounded aggregate evidence'
    }
    Write-Host $Matches[1]
    Write-Host 'D04: trusted native WinHTTP probe and Linux provider assertions passed.'
} catch {
    # Record the primary result before ANY cleanup. Only our own stage/result or the
    # exception type/HRESULT reaches logs; no arbitrary stdout, stderr or exception text.
    $cause = $_.Exception
    $primary = if ($cause.Data['D04Safe']) { $cause.Message } else {
        "$stage failed ($($cause.GetType().Name), HRESULT $($cause.HResult))."
    }
    [Console]::Error.WriteLine("D04_PRIMARY_FAILURE=$primary")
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
    if ($guestOwned) {
        try {
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) { throw 'Job distro still registered.' }
            Wait-GuestRemoval $guest 90
        } catch { $cleanErrors.Add('Owned WSL1 install directory did not finish unregister/removal.') }
    }
    if ($dirOwned) {
        try {
            if (!$separateGuest -and (Test-Path -LiteralPath $guest)) { throw 'Guest removal incomplete.' }
            # Only our Windows scratch can be recursed into, after guest absence is established.
            if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
            if (Test-Path -LiteralPath $dir) { throw 'Owned Windows scratch still present.' }
        } catch { $cleanErrors.Add('Owned Windows scratch not fully removed.') }
    }
    if ($cleanErrors.Count) { [Console]::Error.WriteLine('D04_CLEANUP_FAILURE=' + ($cleanErrors -join '; ')) }
}
if ($primary) { throw "D04 primary failure: $primary" }
if ($cleanErrors.Count) { throw 'D04 cleanup failed; see the separate cleanup result.' }
Write-Host 'D04: current-user trust, private distro and clean-room profile removed.'
