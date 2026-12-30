$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = 'C:\ExamTest'
$hotfix = 'C:\TestFiles\hotfix'
$release = 'C:\TestFiles\release\chaoxing_plus.exe'
$vcRedist = Join-Path $hotfix 'VC_redist.x86.exe'
$log = Join-Path $root 'setup.log'
$desktop = [Environment]::GetFolderPath('Desktop')

New-Item -ItemType Directory -Path $root -Force | Out-Null
Start-Transcript -Path $log -Force | Out-Null

function Copy-ClientTree([string]$source, [string]$destination) {
    if (-not (Test-Path -LiteralPath (Join-Path $source 'CXExam.exe') -PathType Leaf)) {
        throw "Mapped client source is incomplete: $source"
    }
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    & robocopy.exe $source $destination /E /COPY:DAT /DCOPY:T /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed ($LASTEXITCODE): $source -> $destination"
    }
}

function Install-VCRedist {
    if (-not (Test-Path -LiteralPath $vcRedist -PathType Leaf)) {
        throw "Bundled VC++ x86 redistributable is missing: $vcRedist"
    }
    $localInstaller = Join-Path $root 'VC_redist.x86.exe'
    Copy-Item -LiteralPath $vcRedist -Destination $localInstaller -Force
    if ((Get-FileHash -LiteralPath $localInstaller -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $vcRedist -Algorithm SHA256).Hash) {
        throw 'VC_redist.x86.exe copy hash mismatch.'
    }
    $version = (Get-Item -LiteralPath $vcRedist).VersionInfo.FileVersion
    $installerLog = Join-Path $root 'vc-redist-install.log'
    Write-Host "Installing Microsoft Visual C++ Redistributable (x86) $version system-wide..."
    # Official Microsoft redistributable, silent system installer. Runtime DLLs
    # are installed by Microsoft into SysWOW64; never copied beside CXExam.
    $process = Start-Process -FilePath $localInstaller -ArgumentList @('/install','/quiet','/norestart','/log',$installerLog) -PassThru
    if (-not $process.WaitForExit(240000)) {
        try { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue } catch { }
        throw 'VC_redist.x86.exe did not finish within 240 seconds.'
    }
    $code = $process.ExitCode
    Write-Host "VC_redist.x86.exe exit code: $code"
    if (@(0, 3010, 1638, 1641) -notcontains $code) {
        throw "VC_redist.x86.exe failed with exit code $code. See $installerLog"
    }
    $required = @('vcruntime140.dll','msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','concrt140.dll','vcruntime140_threads.dll')
    $syswow = Join-Path $env:WINDIR 'SysWOW64'
    $installed = New-Object System.Collections.Generic.List[string]
    foreach ($name in $required) {
        $path = Join-Path $syswow $name
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw "VC++ x86 runtime verification failed after installer exit ${code}: $path is missing. See $installerLog"
        }
        $item = Get-Item -LiteralPath $path
        $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        $installed.Add("  $name version=$($item.VersionInfo.FileVersion) sha256=$hash")
    }
    return [pscustomobject]@{
        Version = $version
        ExitCode = $code
        Log = $installerLog
        Runtime = @($installed)
    }
}

try {
    try { Set-ExecutionPolicy -Scope LocalMachine -ExecutionPolicy Bypass -Force -ErrorAction Stop } catch { }

    if (-not (Test-Path -LiteralPath $release -PathType Leaf)) {
        throw "Mapped official release EXE is missing: $release"
    }
    $actual = (Get-FileHash -LiteralPath $release -Algorithm SHA256).Hash.ToLowerInvariant()

    $toolsDesktop = Join-Path $desktop 'ExamTest-Tools'
    $scriptsDesktop = Join-Path $desktop 'ExamTest-Scripts'
    $runtimeDesktop = Join-Path $toolsDesktop 'runtime'
    $internalMapped = Join-Path $hotfix 'internal'
    New-Item -ItemType Directory -Path $toolsDesktop,$scriptsDesktop,$runtimeDesktop -Force | Out-Null
    foreach ($directory in @($root, $toolsDesktop)) {
        $targetExe = Join-Path $directory 'chaoxing_plus.exe'
        Copy-Item -LiteralPath $release -Destination $targetExe -Force
        $copiedHash = (Get-FileHash -LiteralPath $targetExe -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($copiedHash -ne $actual) {
            throw "Copied candidate hash mismatch: $targetExe"
        }
    }

    # Clean launchers from older bundle layouts so the desktop only exposes
    # the Chinese user-facing BAT files and one runtime subdirectory.
    foreach ($oldName in @('test-injection.bat','test-injection-auto.bat','diagnose-start.bat','open-latest-logs.bat','local-inject-launch.ps1','diagnose-launch.ps1','key-capture.ps1','runtime-monitor.ps1')) {
        $oldPath = Join-Path $toolsDesktop $oldName
        if (Test-Path -LiteralPath $oldPath -PathType Leaf) { Remove-Item -LiteralPath $oldPath -Force }
    }
    foreach ($oldName in @('re-run-setup.cmd','open-powershell.cmd','sandbox-setup.ps1')) {
        $oldPath = Join-Path $scriptsDesktop $oldName
        if (Test-Path -LiteralPath $oldPath -PathType Leaf) { Remove-Item -LiteralPath $oldPath -Force }
    }
    $launchers = @(Get-ChildItem -LiteralPath $hotfix -Filter '*.bat' -File)
    if ($launchers.Count -lt 4) {
        throw "Expected Chinese desktop launchers in hotfix mapping; found $($launchers.Count)"
    }
    foreach ($launcher in $launchers) {
        Copy-Item -LiteralPath $launcher.FullName -Destination (Join-Path $toolsDesktop $launcher.Name) -Force
    }
    foreach ($name in @('local-inject-launch.ps1','diagnose-launch.ps1','key-capture.ps1','runtime-monitor.ps1')) {
        $source = Join-Path $internalMapped $name
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            throw "Internal runtime script is missing from hotfix mapping: $source"
        }
        Copy-Item -LiteralPath $source -Destination (Join-Path $runtimeDesktop $name) -Force
    }
    $extras = Join-Path $hotfix 'desktop-extras'
    $extraFiles = @(Get-ChildItem -LiteralPath $extras -Filter '*.cmd' -File)
    if ($extraFiles.Count -lt 2) {
        throw "Desktop helper command templates are missing from hotfix mapping: $extras"
    }
    foreach ($extraFile in $extraFiles) {
        Copy-Item -LiteralPath $extraFile.FullName -Destination (Join-Path $scriptsDesktop $extraFile.Name) -Force
    }

    $vc = Install-VCRedist

    $mapPath = 'C:\TestFiles\state\client-map.json'
    $parsedClients = Get-Content -LiteralPath $mapPath -Raw -Encoding UTF8 | ConvertFrom-Json
    # Windows PowerShell 5.1 writes a JSON array as one pipeline object.
    # Enumerate it explicitly before wrapping it in the local array.
    $clients = @($parsedClients | ForEach-Object { $_ })
    if ($clients.Count -ne 3) {
        throw "Expected three client mappings in $mapPath; found $($clients.Count)"
    }
    $report = New-Object System.Collections.Generic.List[string]
    $report.Add('EXAM TEST ENVIRONMENT READY')
    $report.Add("Prepared: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
    $report.Add("Candidate: $toolsDesktop\chaoxing_plus.exe")
    $report.Add("Candidate mirror: $root\chaoxing_plus.exe")
    $report.Add("Candidate SHA256: $actual")
    $report.Add('Candidate source: host windows\native-build\release\single-file\chaoxing_plus.exe mapped read-only as C:\TestFiles\release\chaoxing_plus.exe')
    $report.Add('')
    $report.Add('Writable client copies on the sandbox desktop (original folder names):')
    foreach ($client in $clients) {
        $destination = Join-Path $desktop $client.name
        Copy-ClientTree $client.mapped $destination
        $exe = Join-Path $destination 'CXExam.exe'
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
            throw "Client copy verification failed: $exe"
        }
        $report.Add("  $exe")
        Write-Host "Prepared $($client.alias)"
    }
    $report.Add('')
    $report.Add("Microsoft Visual C++ Redistributable (x86) installed system-wide: $($vc.Version), exit code $($vc.ExitCode)")
    $report.Add("Installer log: $($vc.Log)")
    $report.Add('Verified runtime files in SysWOW64 (installed by VC_redist.x86.exe, not copied beside clients):')
    foreach ($line in $vc.Runtime) { $report.Add($line) }
    $report.Add('')
    $report.Add('Test tools on the sandbox desktop:')
    foreach ($launcher in $launchers) {
        $report.Add("  $(Join-Path $toolsDesktop $launcher.Name)")
    }
    $report.Add("Internal scripts: $runtimeDesktop (not user-facing launchers)")
    $report.Add('')
    $report.Add('Original mapped desktop folders and official release EXE were read-only and were not modified.')
    $report.Add('Note: Ctrl+Shift+Q can exit the original exam client itself; it is not the assistant self-destruct shortcut.')
    $reportText = $report -join [Environment]::NewLine
    [System.IO.File]::WriteAllText((Join-Path $root 'READY.txt'), $reportText, (New-Object System.Text.UTF8Encoding($true)))
    $desktopReady = Join-Path $desktop 'EXAM-READY.txt'
    [System.IO.File]::WriteAllText($desktopReady, $reportText, (New-Object System.Text.UTF8Encoding($true)))
    Set-Content -LiteralPath (Join-Path $root 'setup.status') -Value 'READY' -Encoding ascii
    Write-Host $reportText
    try { Start-Process -FilePath notepad.exe -ArgumentList $desktopReady } catch { }
}
catch {
    $message = "SETUP FAILED: $($_.Exception.Message)"
    Write-Host $message
    try {
        Set-Content -LiteralPath (Join-Path $root 'setup.status') -Value $message -Encoding utf8
        $desktopError = Join-Path $desktop 'EXAM-SETUP-FAILED.txt'
        Set-Content -LiteralPath $desktopError -Value $message -Encoding utf8
        try { Start-Process -FilePath notepad.exe -ArgumentList $desktopError } catch { }
    } catch { }
    throw
}
finally {
    try { Stop-Transcript | Out-Null } catch { }
}
