# WSL1 may unregister a distribution while retaining its entire NTFS tree.
# Contain that tree in a new job-only volume. Never traverse it from Windows.
# This script only defines helpers. The hosted runner guard lives in run-hosted.ps1.
function Assert-FreshJobDisk($Image, $Disk, [string]$Expected) {
    # Require a unique association from the *new file*. Never select a disk
    # by enumeration, drive letter, a caller-provided number, or RAW alone.
    if (!$Image.Attached -or $Image.ImagePath -ine $Expected -or
        $Image.DevicePath -ine ('\\.\PhysicalDrive' + $Disk.Number) -or
        $Disk.IsBoot -ne $false -or $Disk.IsSystem -ne $false -or
        $Disk.IsOffline -ne $false -or $Disk.IsReadOnly -ne $false -or
        $Disk.PartitionStyle -ine 'RAW' -or $Disk.NumberOfPartitions -ne 0 -or
        $Disk.BusType -notin @('File Backed Virtual', '15') -or
        $Disk.Size -ne 4GB -or $Image.Size -ne $Disk.Size) {
        throw 'Refusing disk that does not match the blank, file-backed job image.'
    }
}

function Assert-JobImage($State) {
    if (!$State.Owned -or $State.Id -cnotmatch '^[a-f0-9]{32}$' -or
        $State.Directory -cne (Join-Path $State.Parent ('cx-d04-media-' + $State.Id)) -or
        $State.File -cne (Join-Path $State.Directory 'guest.vhdx') -or
        (Get-GuestPathState $State.Directory) -cne 'directory' -or
        (Get-GuestPathState $State.File) -cne 'file') {
        throw 'Job image identity mismatch.'
    }
    $file = Get-Item -LiteralPath $State.File -Force -ErrorAction Stop
    if ($file.LinkType -or $file.FullName -ine $State.File -or $file.Length -le 0) {
        throw 'Refusing linked or unexpected job image.'
    }
}

function New-GuestVolume($State) {
    if (!$IsWindows -or $env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
        $State.Id -cnotmatch '^[a-f0-9]{32}$' -or $State.Owned) { throw 'Expected a fresh hosted job.' }
    $State.Directory = Join-Path $State.Parent ('cx-d04-media-' + $State.Id)
    $State.File = Join-Path $State.Directory 'guest.vhdx'
    if ($State.File -cnotmatch '^[A-Za-z]:\\[A-Za-z0-9_.\\ -]+$') { throw 'Unexpected job image location.' }
    [void](New-Item -ItemType Directory -Path $State.Directory -ErrorAction Stop)
    $State.Owned = $true
    if ((Get-GuestPathState $State.Directory) -cne 'directory' -or
        (Get-GuestPathState $State.File) -cne 'absent') { throw 'Expected a new, empty volume directory.' }

    # DiskPart is used only for exclusive file creation, never to select,
    # clear or format a disk. All storage operations below use object identity.
    $instruction = Join-Path $dir 'create-volume.txt'
    [IO.File]::WriteAllLines($instruction, [string[]]@(
        ('create vdisk file="' + $State.File + '" maximum=4096 type=expandable'), 'exit'
    ), [Text.Encoding]::ASCII)
    Invoke-Step 'create isolated job image' (Join-Path $env:SystemRoot 'System32/diskpart.exe') @('/s', $instruction) 60
    $State.Created = $true
    Assert-JobImage $State
    Write-Host 'D04_VOLUME=created'
    $script:stage = 'attach job image'
    $State.MountAttempted = $true
    $null = Mount-DiskImage -ImagePath $State.File -NoDriveLetter -Access ReadWrite -ErrorAction Stop
    $image = Get-DiskImage -ImagePath $State.File -ErrorAction Stop
    $disks = @($image | Get-Disk -ErrorAction Stop)
    if ($disks.Count -ne 1) { throw 'Ambiguous image association.' }
    $disk = $disks[0]
    $script:stage = 'validate isolated blank disk'
    Assert-FreshJobDisk $image $disk $State.File
    Write-Host 'D04_VOLUME=blank-file-backed'
    $script:stage = 'partition isolated image'
    $partition = $disk | Initialize-Disk -PartitionStyle GPT -PassThru -ErrorAction Stop |
        New-Partition -UseMaximumSize -AssignDriveLetter -ErrorAction Stop
    if ($partition.DiskNumber -ne $disk.Number -or [string]$partition.DriveLetter -notmatch '^[A-Z]$') {
        throw 'Unexpected job partition.'
    }
    $label = 'D04-' + $State.Id.Substring(0,12)
    $script:stage = 'create guest NTFS'
    $volume = Format-Volume -Partition $partition -FileSystem NTFS -NewFileSystemLabel $label -Confirm:$false -ErrorAction Stop
    if ($volume.FileSystemLabel -cne $label -or $volume.FileSystem -ine 'NTFS' -or
        $volume.DriveLetter -ne $partition.DriveLetter) { throw 'Unexpected job volume.' }
    $State.Guest = Join-Path ($partition.DriveLetter + ':\') ('guest-' + $State.Id)
    if ((Get-GuestPathState $State.Guest) -cne 'absent') { throw 'Guest path already exists.' }
    Write-Host 'D04_VOLUME=mounted-ntfs'
}

function Remove-GuestVolume($State) {
    if (!$State.Owned) { return }
    if ($State.Created) {
        Assert-JobImage $State
        if ($State.MountAttempted) {
            $image = Get-DiskImage -ImagePath $State.File -ErrorAction Stop
            if ($image.ImagePath -ine $State.File) { throw 'Job image changed before detach.' }
            if ($image.Attached) {
                $null = Dismount-DiskImage -ImagePath $State.File -ErrorAction Stop
            }
            $image = Get-DiskImage -ImagePath $State.File -ErrorAction Stop
            if ($image.ImagePath -ine $State.File -or $image.Attached -ne $false) {
                throw 'Job image is still attached.'
            }
            Write-Host 'D04_VOLUME=detached'
        }
        Assert-JobImage $State
        [IO.File]::Delete($State.File)
        if ((Get-GuestPathState $State.File) -cne 'absent') { throw 'Job image remains.' }
    }
    # The only other path we remove is our empty staging directory.
    if ((Get-GuestPathState $State.Directory) -cne 'directory') { throw 'Unexpected volume staging directory.' }
    Wait-GuestRemoval $State.Directory 5
    if ((Get-GuestPathState $State.Directory) -cne 'absent') { throw 'Job volume directory remains.' }
    $State.Owned = $false
    Write-Host 'D04_VOLUME=released'
}
