#requires -Version 7.4
using namespace System.Security.Cryptography
using namespace System.Security.Cryptography.X509Certificates

# An owned Windows client against a real, isolated Linux provider. Never run on a workstation.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Rootfs,
    [Parameter(Mandatory)][ValidateSet('legacy','current')][string]$ProviderProfile
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$IsWindows -or $env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_OS -cne 'Windows' -or
    $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or $env:ImageOS -cnotmatch '^win25(?:-[a-z0-9]+)?$' -or
    $env:GITHUB_RUN_ID -notmatch '^[0-9]+$' -or !$env:RUNNER_TEMP -or !$env:GITHUB_WORKSPACE) {
    throw 'D04 requires a disposable GitHub-hosted Windows 2025 job.'
}
$vm = Get-CimInstance -ClassName Win32_ComputerSystem
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$vm.HypervisorPresent -or $vm.Model -cne 'Virtual Machine' -or
    !$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'D04 requires an already elevated disposable Windows VM; do not request elevation.'
}
Write-Host 'D04_JOBLOCAL_GUARD=github_hosted_win25_virtual_admin'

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
[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
public static extern uint GetFileAttributesW(string path);
[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
[return: System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.Bool)]
public static extern bool RemoveDirectoryW(string path);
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
$caPath = $userCaPath = $null
$trustAttempted = $false
$importAttempted = $false
$guestDrained = $false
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
function Get-BuildFailureLabel([string]$Diagnostic) {
    # Extract only fixed stage names, compiler codes, known source basenames and
    # numeric locations. A tool's message, command line or path may contain data.
    $phase = 'startup'
    $codes = [Collections.Generic.List[string]]::new()
    foreach ($line in $Diagnostic -split '\r?\n') {
        if ($line -cmatch '^D04_BUILD_STAGE=(tools|pin|compile)$') { $phase = $Matches[1]; continue }
        if ($codes.Count -ge 6 -or $line -cnotmatch '\b(?:C|D|LNK|RC)[0-9]{4}\s*:') { continue }
        $label = $Matches[0].TrimEnd(':').TrimEnd()
        if ($line -cmatch '(?:^|[\\/])((?:native-client|home|adapter-account|account-window|audit|json|memory|options|config-store|device-quota|script-lease|browser-session|browser-extension)\.(?:c|h|obj)(?:\([0-9]{1,6}(?:,[0-9]{1,4})?\))?)\s*:') {
            $label += '@' + $Matches[1]
        }
        if (!$codes.Contains($label)) { $codes.Add($label) }
    }
    return "D04_BUILD_FAILURE phase=$phase codes=$($codes -join ',')"
}
function Wait-Step($Step, [string]$Name, [int]$Seconds) {
    if (!$Step.Process.WaitForExit(1000 * $Seconds)) {
        try { $Step.Process.Kill($true) } catch {}
        Stop-Step $Name "timed out after ${Seconds}s"
    }
    if (!$Step.Out.Wait(5000) -or !$Step.Err.Wait(5000)) { Stop-Step $Name 'output pipes did not close' }
    if ($Step.Process.ExitCode -ne 0) {
        $diagnostic = ($Step.Err.Result + "`n" + $Step.Out.Result).Replace("`0",'')
        if ($Name -eq 'build native WinHTTP client') {
            Write-Warning (Get-BuildFailureLabel $diagnostic)
        } elseif ($Name -like '*WinHTTP*') {
            foreach ($line in $diagnostic -split '\r?\n') {
                if ($line -cmatch '^FAIL (.+)$' -and $nativeLabels -ccontains $Matches[1]) { Write-Warning $line }
            }
        } elseif ($Name -eq 'provider and Linux DB final assertions') {
            foreach ($line in $diagnostic -split '\r?\n') {
                if ($line -cmatch '^D04_PROVIDER_FAILURE=(preflight|db_init|db_start|default_notice|provider|evidence)$' -or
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

# Both noninteractive CurrentUser import routes time out on this runner image.
# The already guarded disposable VM may temporarily trust only this job's
# freshly generated public CA through supported certutil machine-store actions.
function Remove-ExactJobCa([hashtable]$Identity) {
    if (Test-Path -LiteralPath $caPath) {
        $installed = Get-Item -LiteralPath $caPath
        try {
            if ($installed.GetCertHashString('SHA256') -cne $Identity.Sha256) {
                throw 'Refusing to remove a nonmatching root certificate.'
            }
        } finally { $installed.Dispose() }
        Invoke-Step 'remove exact disposable job machine CA' $certutil @('-f','-delstore','Root',$Identity.Thumb) 30
    }
    if ((Test-Path -LiteralPath $caPath) -or (Test-Path -LiteralPath $userCaPath)) {
        throw 'Job CA still present after exact cleanup.'
    }
}

function Stop-ProviderClient([Diagnostics.Process]$Process) {
    # wsl --terminate stops the guest, but our Windows launcher may still be exiting.
    if (!$Process.WaitForExit(5000)) {
        try { $Process.Kill($true) }
        catch [InvalidOperationException] { if (!$Process.HasExited) { throw } }
        if (!$Process.WaitForExit(5000)) { Stop-Step 'reap job provider client' 'did not exit' }
    }
}

# Older wsl.exe writes UTF-16LE on a redirected pipe. Our generated names
# contain only ASCII; accept only a whole matching line in either encoding.
function Test-GuestListed([string]$Listing, [string]$Name) {
    $clean = $Listing.Replace("`0", '').TrimStart([char[]]@([char]0xFEFF, [char]0xFFFD))
    return ($clean -split '\r?\n') -icontains $Name
}

# Query without launching another guest command. Never stop an unrelated distro.
function Test-JobGuestRunning {
    $list = Start-Step $wsl @('--list','--running','--quiet')
    try {
        $raw = [string](Wait-Step $list 'inspect running WSL instances' 10)
        return Test-GuestListed $raw $distro
    } finally { $list.Process.Dispose() }
}
function Wait-JobGuestStopped {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $stopped = 0
    while ($stopped -lt 2) {
        if ($timer.Elapsed.TotalSeconds -ge 30) { Stop-Step 'wait for private WSL1 shutdown' 'timed out' }
        if (Test-JobGuestRunning) { $stopped = 0 } else { $stopped++ }
        if ($stopped -lt 2) { Start-Sleep -Milliseconds 500 }
    }
}

# Exact final-component metadata: a junction/symlink is itself present, even if dangling.
# Only Win32 FILE_NOT_FOUND and PATH_NOT_FOUND count as absence; other errors fail closed.
function Get-GuestPathState([string]$Path) {
    $attrs = [CxD04.Wsl]::GetFileAttributesW($Path)
    if ($attrs -eq [uint32]::MaxValue) {
        $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        if ($code -in @(2,3)) { return 'absent' }
        return "unreadable_$code"
    }
    if ($attrs -band [IO.FileAttributes]::ReparsePoint) { return 'reparse' }
    if ($attrs -band [IO.FileAttributes]::Directory) { return 'directory' }
    return 'file'
}

# Unregister can leave an empty rootfs stub. Remove only that exact ordinary
# child and its empty install directory. Never enumerate, follow links, or recurse.
function Wait-GuestRemoval([string]$InstallPath,[int]$Seconds) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $rootfsPath = Join-Path $InstallPath 'rootfs'
    $state = Get-GuestPathState $InstallPath
    for (;;) {
        if ($state -ceq 'absent') { return }
        if ($state -cne 'directory') { Stop-Step 'verify WSL1 install cleanup' "install=$state" }
        $rootfsWin32 = 'not_attempted'
        $rootfsState = Get-GuestPathState $rootfsPath
        if ($rootfsState -notin @('absent','directory')) {
            Stop-Step 'verify WSL1 install cleanup' "rootfs=$rootfsState"
        }
        if ($rootfsState -ceq 'directory') {
            $rootfsRemoved = [CxD04.Wsl]::RemoveDirectoryW($rootfsPath)
            $rootfsWin32 = if ($rootfsRemoved) { 0 } else { [Runtime.InteropServices.Marshal]::GetLastWin32Error() }
        }
        $removed = [CxD04.Wsl]::RemoveDirectoryW($InstallPath)
        $win32 = if ($removed) { 0 } else { [Runtime.InteropServices.Marshal]::GetLastWin32Error() }
        $state = Get-GuestPathState $InstallPath
        if ($state -ceq 'absent') { return }
        if ($state -cne 'directory') { Stop-Step 'verify WSL1 install cleanup' "install=$state delete_win32=$win32" }
        if ($win32 -notin @(0,2,3,32,145) -or
            ($rootfsWin32 -is [int] -and $rootfsWin32 -notin @(0,2,3,32,145)) -or
            $timer.Elapsed.TotalSeconds -ge $Seconds) {
            $rootfs = Get-GuestPathState $rootfsPath
            # Classify only known top-level components. No directory traversal,
            # filenames from the guest, file contents or best-effort tree deletion.
            $residue = @()
            if ($rootfs -ceq 'directory') {
                foreach ($part in @('d04','mnt','tmp','run','etc','usr','var','home','root','dev','proc','sys')) {
                    $kind = Get-GuestPathState (Join-Path $rootfsPath $part)
                    if ($kind -cne 'absent') { $residue += "${part}:$kind" }
                }
            }
            Stop-Step 'verify WSL1 install cleanup' "install=$state delete_win32=$win32 rootfs=$rootfs rootfs_delete_win32=$rootfsWin32 retained=$($residue -join ',')"
        }
        Start-Sleep -Milliseconds 250
        $state = Get-GuestPathState $InstallPath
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
    $readyDir = (New-Item -ItemType Directory -Path (Join-Path $dir 'ready')).FullName
    Invoke-Step 'WinHTTP native ready queue invariants' $client @('--ready-probe',$readyDir) 30
    Write-Host 'D04_READY_PROBE=PASS'
    [void](New-Item -ItemType Directory -Path $guest)
    $guestOwned = $true
    $importAttempted = $true
    Invoke-Step 'import disposable WSL1 rootfs' $wsl @('--import',$distro,$guest,$archive.FullName,'--version','1') 240
    Invoke-Guest 'prepare fresh private Linux runtime' @('/bin/sh','-ec',
        'umask 077; mkdir -m 700 /d04/runtime; chmod 700 /d04/provider.test /d04/linux-entry.sh') 30
    $stage = 'generate job TLS identity'
    $identity = New-JobCertificates
    $thumb = $identity.Thumb
    $caPath = "Cert:\LocalMachine\Root\$thumb"
    $userCaPath = "Cert:\CurrentUser\Root\$thumb"
    if ($thumb -cnotmatch '^[0-9A-F]{40}$' -or $identity.Sha256 -cnotmatch '^[0-9A-F]{64}$' -or
        (Test-Path -LiteralPath $caPath) -or (Test-Path -LiteralPath $userCaPath)) {
        throw 'Job CA already trusted before control.'
    }
    $public = [X509Certificate2]::new([IO.File]::ReadAllBytes($publicCert))
    try {
        if ($public.HasPrivateKey -or $public.Thumbprint -cne $thumb -or
            $public.GetCertHashString('SHA256') -cne $identity.Sha256) { throw 'Unexpected job public CA digest.' }
    } finally { $public.Dispose() }
    Write-Host 'D04_JOBLOCAL_PRECHECK=exact_root_absent_in_both_stores'
    $stage = 'start Linux provider and wait for readiness'
    $server = Start-Step $wsl ($linux + @('/d04/linux-entry.sh',$ProviderProfile))
    $ready = Start-Step $wsl ($linux + @('/bin/sh','-ec','until test -f /d04/runtime/ready; do sleep 1; done'))
    try {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (!$ready.Process.WaitForExit(400)) {
            if ($server.Process.HasExited) {
                [void](Wait-Step $server 'provider and Linux DB final assertions' 3)
                throw 'Provider exited before readiness.'
            }
            if ($clock.Elapsed.TotalSeconds -ge 180) { throw 'Timeout waiting for Linux SQL/HTTPS readiness (180s).' }
        }
        [void](Wait-Step $ready 'wait for ready Linux provider' 3)
    } finally {
        try { if (!$ready.Process.HasExited) { $ready.Process.Kill($true) } } finally { $ready.Process.Dispose() }
    }
    Write-Host 'D04: Linux socket SQL and loopback HTTPS provider signaled readiness.'

    Invoke-Step 'untrusted WinHTTP negative control' $client @('--expect-untrusted') 45
    Write-Host 'D04_TLS_BEFORE=INVALID_CA'
    $trustAttempted = $true
    Write-Host 'D04_STAGE=job_local_root_import begin'
    Invoke-Step 'trust exact synthetic CA in disposable job machine store' $certutil @('-f','-addstore','Root',$publicCert) 30
    $installed = Get-Item -LiteralPath $caPath
    try {
        if ($installed.GetCertHashString('SHA256') -cne $identity.Sha256) {
            Stop-Step 'verify disposable job machine trust' 'CA digest mismatched'
        }
    } finally { $installed.Dispose() }
    Write-Host 'D04_STAGE=job_local_root_import verified'
    Write-Host 'D04_STAGE=trusted_native_probe begin'
    Invoke-Step 'trusted native WinHTTP and provider path' $client @('--probe',$dataDir) 120
    Write-Host 'D04_STAGE=trusted_native_probe passed'
    Remove-ExactJobCa $identity
    Write-Host 'D04_JOBLOCAL_CLEANUP=exact_synthetic_ca_absent_in_both_stores'
    Invoke-Step 'post-removal untrusted WinHTTP negative control' $client @('--expect-untrusted') 45
    Write-Host 'D04_TLS_AFTER=INVALID_CA'
    Invoke-Guest 'finish provider assertions' @('/usr/bin/touch','/d04/runtime/done') 15
    $stage = 'provider and Linux DB final assertions'
    $providerOutput = Wait-Step $server 'provider and Linux DB final assertions' 60
    $guestDrained = $providerOutput -cmatch '(?m)^D04_GUEST_DRAINED=1\r?$'
    if (!$guestDrained) { Stop-Step $stage 'guest did not confirm SQL and private state cleanup' }
    Write-Host 'D04_GUEST_DRAINED=1'
    if ($providerOutput -cnotmatch '(?m)^D04_PROVIDER_PROFILE=(legacy|current)\r?$' -or $Matches[1] -cne $ProviderProfile) {
        Stop-Step $stage 'wrong provider fixture'
    }
    if ($ProviderProfile -ceq 'current') {
        if ($providerOutput -cnotmatch '(?m)^D04_DEFAULT_V10_DENIED=1\r?$') {
            Stop-Step $stage 'missing default notice negative control'
        }
        Write-Host 'D04_DEFAULT_V10_DENIED=1'
    }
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
        try { Remove-ExactJobCa $identity }
        catch { $cleanErrors.Add($_.Exception.Message) }
    }
    if ($importAttempted) {
        try {
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) {
                # On success the guest has removed its key and quiesced. Do not
                # restart it just before unregistering it.
                if (!$guestDrained) {
                    try { Invoke-Guest 'unlink job leaf key' @('/bin/rm','-f','--','/d04/runtime/key.pem') 15 }
                    catch { $cleanErrors.Add('Could not remove the guest TLS key before shutdown.') }
                }
                if (Test-JobGuestRunning) {
                    try { Invoke-Step 'terminate job distro' $wsl @('--terminate',$distro) 30 }
                    catch {
                        if (Test-JobGuestRunning) { $cleanErrors.Add('Guest failed to terminate.') }
                        else { Write-Host 'D04: guest stopped before the termination request completed.' }
                    }
                }
            }
        } catch { $cleanErrors.Add($_.Exception.Message) }
    }
    if ($server) {
        try { Stop-ProviderClient $server.Process }
        catch { $cleanErrors.Add('Could not reap job provider client process.') }
        finally { $server.Process.Dispose() }
    }
    if ($importAttempted) {
        try {
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) {
                try { Wait-JobGuestStopped }
                catch { $cleanErrors.Add('Private guest shutdown could not be verified before unregister.') }
                Invoke-Step 'unregister job distro' $wsl @('--unregister',$distro) 60
            }
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) { throw 'Job distro still registered.' }
        } catch { $cleanErrors.Add($_.Exception.Message) }
    }
    $guestRemoved = !$guestOwned
    if ($guestOwned) {
        try {
            if ([CxD04.Wsl]::WslIsDistributionRegistered($distro)) { throw 'Job distro still registered.' }
            Wait-GuestRemoval $guest 90
            $guestRemoved = $true
        } catch {
            $cause = $_.Exception
            $cleanErrors.Add($(if ($cause.Data['D04Safe']) { $cause.Message } else { 'Owned WSL1 install cleanup not verified.' }))
        }
    }
    if ($dirOwned) {
        try {
            if (!$separateGuest -and (!$guestRemoved -or (Get-GuestPathState $guest) -cne 'absent')) {
                throw 'Guest removal incomplete.'
            }
            # Only our Windows scratch can be recursed into, after guest absence is established.
            if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
            if (Test-Path -LiteralPath $dir) { throw 'Owned Windows scratch still present.' }
        } catch { $cleanErrors.Add('Owned Windows scratch not fully removed.') }
    }
    if ($cleanErrors.Count) { [Console]::Error.WriteLine('D04_CLEANUP_FAILURE=' + ($cleanErrors -join '; ')) }
}
if ($primary) { throw "D04 primary failure: $primary" }
if ($cleanErrors.Count) { throw 'D04 cleanup failed; see the separate cleanup result.' }
Write-Host 'D04_CLEANUP=PASS'
