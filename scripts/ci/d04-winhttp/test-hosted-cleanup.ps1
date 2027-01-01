#requires -Version 7.4
# Exercises only owned temporary NTFS paths and a disposable child. Never starts WSL or changes trust.
[CmdletBinding()]
param([string]$Harness = (Join-Path $PSScriptRoot 'run-hosted.ps1'))
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$IsWindows) { throw 'Requires Windows filesystem semantics.' }

. (Join-Path $PSScriptRoot 'job-volume.ps1')
$source = [IO.File]::ReadAllText($Harness)
$ast = [Management.Automation.Language.Parser]::ParseInput($source, [ref]$null, [ref]$null)
$interop = $ast.Find({ param($n) $n -is [Management.Automation.Language.CommandAst] -and
    $n.Extent.Text -like 'Add-Type -Namespace CxD04 -Name Wsl -MemberDefinition*' }, $false)
& ([scriptblock]::Create($interop.Extent.Text))
foreach ($fn in $ast.FindAll({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
    $n.Name -in @('Stop-Step','Get-GuestPathState','Wait-GuestRemoval','Stop-ProviderClient','Test-GuestListed','Get-BuildFailureLabel') }, $false)) {
    . ([scriptblock]::Create($fn.Extent.Text))
}

$failed = [Collections.Generic.List[string]]::new()
function Test-OwnedCase([string]$Label,[scriptblock]$Body) {
    try { & $Body; Write-Host "PASS $Label" }
    catch { $failed.Add($Label); Write-Host "FAIL ${Label}: $($_.Exception.Message)" }
}
function Assert-Refusal([string]$Path,[string]$Reason) {
    try { Wait-GuestRemoval $Path 0 }
    catch {
        if ($_.Exception.Message -clike "*$Reason*") { return }
        throw
    }
    throw 'Expected cleanup to refuse removing this path.'
}

$tmp = [IO.Path]::Combine([IO.Path]::GetTempPath(), ('d04-cleanup-regression-' + [guid]::NewGuid().ToString('N')))
[void][IO.Directory]::CreateDirectory($tmp)
$junction = Join-Path $tmp 'guest-link'
$dangling = Join-Path $tmp 'missing-target-link'
$rootfsLink = $null
try {
    Test-OwnedCase 'only the exact freshly attached blank virtual disk can be initialized' {
        $image = @{Attached=$true; ImagePath='fixture.vhdx'; DevicePath='\\.\PhysicalDrive7'; Size=4GB}
        $disk = @{Number=7; BusType='File Backed Virtual'; IsBoot=$false; IsSystem=$false; IsOffline=$false;
            IsReadOnly=$false; Size=4GB; NumberOfPartitions=0; PartitionStyle='RAW'}
        Assert-FreshJobDisk $image $disk 'fixture.vhdx'
        $wrong = @{Number=8; BusType='SATA'; IsBoot=$true; IsSystem=$true; IsReadOnly=$true; IsOffline=$true;
            PartitionStyle='GPT'; NumberOfPartitions=1; Size=8GB}
        foreach ($key in $wrong.Keys) {
            $bad = $disk.Clone()
            $bad[$key] = $wrong[$key]
            $refused = $false
            try { Assert-FreshJobDisk $image $bad 'fixture.vhdx' } catch { $refused = $true }
            if (!$refused) { throw "Accepted wrong $key." }
        }
        $refused = $false
        try { Assert-FreshJobDisk $image $disk 'other.vhdx' } catch { $refused = $true }
        if (!$refused) { throw 'Accepted unrelated image.' }
    }
    Test-OwnedCase 'a replaced image path cannot remove a sibling file' {
        $uid = [guid]::NewGuid().ToString('N')
        $folder = [IO.Directory]::CreateDirectory((Join-Path $tmp "cx-d04-media-$uid")).FullName
        $canary = Join-Path $folder 'keep'
        [IO.File]::WriteAllText($canary, 'owned test fixture')
        $state = @{Parent=$tmp; Directory=$folder; Id=$uid; File=$canary; Owned=$true; Created=$true; MountAttempted=$false}
        $refused = $false
        try { Remove-GuestVolume $state } catch { $refused = $true }
        if (!$refused -or [IO.File]::ReadAllText($canary) -cne 'owned test fixture') { throw 'Replaced path was not rejected.' }
    }
    Test-OwnedCase 'compile errors retain only a bounded allowlisted label' {
        $sample = @(
            'D04_BUILD_STAGE=tools',
            'D04_BUILD_STAGE=compile',
            'D:\private\native-client.c(77,2): error C2065: secret name',
            'native-client.obj : error LNK2019: private symbol',
            'native-client.obj : error LNK2019: duplicate',
            'D:\private\other.c(10): fatal error C1083: private path',
            'D04_BUILD_STAGE=unknown'
        )
        $label = Get-BuildFailureLabel ($sample -join [Environment]::NewLine)
        if ($label -cne 'D04_BUILD_FAILURE phase=compile codes=C2065@native-client.c(77,2),LNK2019@native-client.obj,C1083') {
            throw 'Unsafe or inaccurate compiler diagnostic.'
        }
        $many = (1..20 | ForEach-Object { "error C$(1000 + $_): private text" }) -join [Environment]::NewLine
        if ((Get-BuildFailureLabel $many) -cne 'D04_BUILD_FAILURE phase=startup codes=C1001,C1002,C1003,C1004,C1005,C1006') {
            throw 'Compiler diagnostic limit is not enforced.'
        }
    }
    Test-OwnedCase 'absent and proven empty owned directory' {
        $path = Join-Path $tmp 'empty'
        Wait-GuestRemoval $path 0
        [void][IO.Directory]::CreateDirectory($path)
        Wait-GuestRemoval $path 0
        if (Test-Path -LiteralPath $path) { throw 'Empty path was not removed.' }
    }
    Test-OwnedCase 'discard an ordinary empty retained rootfs stub then its install directory' {
        $path = Join-Path $tmp 'empty-install'
        [void][IO.Directory]::CreateDirectory((Join-Path $path 'rootfs'))
        Wait-GuestRemoval $path 0
        if (Test-Path -LiteralPath $path) { throw 'Empty retained rootfs or install path was not removed.' }
    }
    Test-OwnedCase 'nonempty rootfs retained and reported without recursion' {
        $path = Join-Path $tmp 'guest'
        $rootfs = [IO.Directory]::CreateDirectory((Join-Path $path 'rootfs'))
        $entry = Join-Path $rootfs.FullName 'keep'
        [IO.File]::WriteAllText($entry, 'owned test fixture')
        Assert-Refusal $path 'delete_win32=145 rootfs=directory'
        if ([IO.File]::ReadAllText($entry) -cne 'owned test fixture') { throw 'Guest entry changed.' }
    }
    Test-OwnedCase 'unexpected file retained' {
        $path = Join-Path $tmp 'regular-file'
        [IO.File]::WriteAllText($path, 'owned test fixture')
        Assert-Refusal $path 'install=file'
        if (![IO.File]::Exists($path)) { throw 'File was removed.' }
    }
    Test-OwnedCase 'junction itself and target retained' {
        $target = [IO.Directory]::CreateDirectory((Join-Path $tmp 'target'))
        [void](New-Item -ItemType Junction -Path $junction -Target $target.FullName)
        $entry = Join-Path $target.FullName 'keep'
        [IO.File]::WriteAllText($entry, 'owned test fixture')
        Assert-Refusal $junction 'install=reparse'
        if (!(Test-Path -LiteralPath $junction) -or ![IO.File]::Exists($entry)) { throw 'Junction or target was removed.' }
    }
    Test-OwnedCase 'dangling junction is not treated as absent' {
        $target = [IO.Directory]::CreateDirectory((Join-Path $tmp 'target-unused'))
        [void](New-Item -ItemType Junction -Path $dangling -Target $target.FullName)
        [IO.Directory]::Delete($target.FullName, $false)
        Assert-Refusal $dangling 'install=reparse'
        if (!([IO.File]::GetAttributes($dangling) -band [IO.FileAttributes]::ReparsePoint)) { throw 'Junction was removed.' }
    }
    Test-OwnedCase 'direct rootfs junction and its target are not followed' {
        $path = [IO.Directory]::CreateDirectory((Join-Path $tmp 'linked-install')).FullName
        $target = [IO.Directory]::CreateDirectory((Join-Path $tmp 'linked-target')).FullName
        $script:rootfsLink = Join-Path $path 'rootfs'
        [void](New-Item -ItemType Junction -Path $rootfsLink -Target $target)
        $entry = Join-Path $target 'protected'
        [IO.File]::WriteAllText($entry, 'owned test fixture')
        Assert-Refusal $path 'rootfs=reparse'
        if ((Get-GuestPathState $rootfsLink) -cne 'reparse' -or ![IO.File]::Exists($entry)) {
            throw 'Direct rootfs junction or its target was removed.'
        }
    }
    Test-OwnedCase 'live owned provider child is reaped' {
        $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'pwsh.exe'))
        $start.UseShellExecute = $false
        foreach ($entry in @('-NoProfile','-NonInteractive','-Command','Start-Sleep -Seconds 60')) { $start.ArgumentList.Add($entry) }
        $child = [Diagnostics.Process]::Start($start)
        try {
            if ($child.HasExited) { throw 'Child did not stay alive for cleanup.' }
            Stop-ProviderClient $child
            if (!$child.HasExited) { throw 'Child was not reaped.' }
        } finally {
            if (!$child.HasExited) { $child.Kill($true); [void]$child.WaitForExit(5000) }
            $child.Dispose()
        }
    }
    Test-OwnedCase 'running guest check matches only this job in narrow and wide listings' {
        $name = 'cx-d04-fixture'
        $list = "other`r`n$name`r`n"
        $wide = [Text.Encoding]::UTF8.GetString([Text.Encoding]::Unicode.GetBytes("`u{FEFF}$name`r`n"))
        if (!(Test-GuestListed $list $name) -or !(Test-GuestListed $wide $name) -or
            (Test-GuestListed "$name-extra`r`n" $name) -or (Test-GuestListed '' $name)) {
            throw 'Running guest check did not match the exact private name.'
        }
    }
    Test-OwnedCase 'finally terminates, reaps, checks for shutdown, then unregisters' {
        $terminate = $source.IndexOf("@('--terminate',`$distro)")
        $reap = $source.IndexOf('Stop-ProviderClient $server.Process')
        $wait = $source.IndexOf('try { Wait-JobGuestStopped }')
        $unregister = $source.IndexOf("@('--unregister',`$distro)")
        if (!($terminate -ge 0 -and $terminate -lt $reap -and $reap -lt $wait -and $wait -lt $unregister)) {
            throw 'Owned provider client must be reaped between termination and unregister.'
        }
    }
} finally {
    # Delete only fixture junctions themselves before cleaning our ordinary scratch.
    foreach ($link in @($junction,$dangling,$rootfsLink)) {
        if (!$link) { continue }
        try { [IO.Directory]::Delete($link,$false) } catch [IO.DirectoryNotFoundException] {}
    }
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
if ($failed.Count) { throw "$($failed.Count) owned WSL cleanup checks failed." }
Write-Host '13 owned cleanup and diagnostic checks passed; WSL, trust, and system policy were not touched.'
