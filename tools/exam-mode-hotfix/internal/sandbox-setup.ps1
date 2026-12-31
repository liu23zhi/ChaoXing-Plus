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
        throw "映射的客户端源目录不完整，缺少 CXExam.exe：$source"
    }
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    & robocopy.exe $source $destination /E /COPY:DAT /DCOPY:T /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "复制客户端目录失败（robocopy 退出码 $LASTEXITCODE）：$source -> $destination"
    }
}

function Install-VCRedist {
    if (-not (Test-Path -LiteralPath $vcRedist -PathType Leaf)) {
        throw "缺少内置 VC++ x86 官方安装包：$vcRedist"
    }
    $localInstaller = Join-Path $root 'VC_redist.x86.exe'
    Copy-Item -LiteralPath $vcRedist -Destination $localInstaller -Force
    if ((Get-FileHash -LiteralPath $localInstaller -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $vcRedist -Algorithm SHA256).Hash) {
        throw 'VC_redist.x86.exe 复制后 SHA-256 校验不一致。'
    }
    $version = (Get-Item -LiteralPath $vcRedist).VersionInfo.FileVersion
    $installerLog = Join-Path $root 'vc-redist-install.log'
    Write-Host "正在系统级静默安装 Microsoft Visual C++ Redistributable (x86) $version ..."
    $process = Start-Process -FilePath $localInstaller -ArgumentList @('/install','/quiet','/norestart','/log',$installerLog) -PassThru
    if (-not $process.WaitForExit(240000)) {
        try { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue } catch { }
        throw 'VC_redist.x86.exe 安装超过 240 秒未完成。'
    }
    $code = $process.ExitCode
    Write-Host "VC_redist.x86.exe 安装退出码：$code"
    if (@(0, 3010, 1638, 1641) -notcontains $code) {
        throw "VC_redist.x86.exe 安装失败（退出码 $code），请查看日志：$installerLog"
    }
    $required = @('vcruntime140.dll','msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','concrt140.dll','vcruntime140_threads.dll')
    $syswow = Join-Path $env:WINDIR 'SysWOW64'
    $installed = New-Object System.Collections.Generic.List[string]
    foreach ($name in $required) {
        $path = Join-Path $syswow $name
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw "VC++ x86 运行库校验失败（安装退出码 ${code}）：缺少 $path。请查看 $installerLog"
        }
        $item = Get-Item -LiteralPath $path
        $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        $installed.Add("  $name 版本=$($item.VersionInfo.FileVersion) sha256=$hash")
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
        throw "未找到映射的正式发布 EXE：$release"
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
            throw "候选 EXE 复制后哈希校验不一致：$targetExe"
        }
    }

    # 清理旧版本遗留英文启动器，保证桌面目录只保留中文入口与 runtime 内部脚本目录。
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
        throw "工具映射目录缺少中文桌面启动器，实际仅找到 $($launchers.Count) 个。"
    }
    foreach ($launcher in $launchers) {
        Copy-Item -LiteralPath $launcher.FullName -Destination (Join-Path $toolsDesktop $launcher.Name) -Force
    }
    foreach ($name in @('local-inject-launch.ps1','diagnose-launch.ps1','key-capture.ps1','runtime-monitor.ps1')) {
        $source = Join-Path $internalMapped $name
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            throw "工具映射目录缺少内部脚本：$source"
        }
        Copy-Item -LiteralPath $source -Destination (Join-Path $runtimeDesktop $name) -Force
    }
    $extras = Join-Path $hotfix 'desktop-extras'
    $extraFiles = @(Get-ChildItem -LiteralPath $extras -Filter '*.cmd' -File)
    if ($extraFiles.Count -lt 2) {
        throw "工具映射目录缺少桌面辅助脚本模板：$extras"
    }
    foreach ($extraFile in $extraFiles) {
        Copy-Item -LiteralPath $extraFile.FullName -Destination (Join-Path $scriptsDesktop $extraFile.Name) -Force
    }

    $vc = Install-VCRedist

    $mapPath = 'C:\TestFiles\state\client-map.json'
    $parsedClients = Get-Content -LiteralPath $mapPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $clients = @($parsedClients | ForEach-Object { $_ })
    if ($clients.Count -ne 3) {
        throw "期望 $mapPath 中包含 3 份客户端映射，实际找到 $($clients.Count) 份。"
    }
    $report = New-Object System.Collections.Generic.List[string]
    $report.Add('考试测试沙盒环境已就绪（EXAM TEST ENVIRONMENT READY）')
    $report.Add("配置完成时间：$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
    $report.Add("工具来源目录：宿主机 tools\exam-mode-hotfix\（映射为 C:\TestFiles\hotfix）")
    $report.Add("桌面候选 EXE：$toolsDesktop\chaoxing_plus.exe")
    $report.Add("副本校验路径：$root\chaoxing_plus.exe")
    $report.Add("候选 SHA256 ：$actual")
    $report.Add('候选来源说明：宿主机 windows\native-build\release\single-file\chaoxing_plus.exe（只读映射）')
    $report.Add('')
    $report.Add('沙盒桌面可写客户端副本（保留原始目录名）：')
    foreach ($client in $clients) {
        $destination = Join-Path $desktop $client.name
        Copy-ClientTree $client.mapped $destination
        $exe = Join-Path $destination 'CXExam.exe'
        if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
            throw "客户端副本校验失败，缺少 CXExam.exe：$exe"
        }
        $report.Add("  $exe")
        Write-Host "已准备客户端样本：$($client.alias)"
    }
    $report.Add('')
    $report.Add("已系统级安装 Microsoft Visual C++ Redistributable (x86)：版本 $($vc.Version)，退出码 $($vc.ExitCode)")
    $report.Add("安装器日志：$($vc.Log)")
    $report.Add('SysWOW64 关键运行库校验结果（由官方安装包写入，不覆盖客户端目录）：')
    foreach ($line in $vc.Runtime) { $report.Add($line) }
    $report.Add('')
    $report.Add('沙盒桌面测试入口：')
    foreach ($launcher in $launchers) {
        $report.Add("  $(Join-Path $toolsDesktop $launcher.Name)")
    }
    $report.Add("内部脚本目录：$runtimeDesktop（无需手动双击）")
    $report.Add('')
    $report.Add('说明：宿主机映射目录与正式发布 EXE 均为只读，不会被修改。')
    $report.Add('提醒：Ctrl+Shift+Q 可能触发原始考试客户端自身退出，并非助手自毁热键；测试助手快捷键请避开该组合。')
    $reportText = $report -join [Environment]::NewLine
    [System.IO.File]::WriteAllText((Join-Path $root 'READY.txt'), $reportText, (New-Object System.Text.UTF8Encoding($true)))
    $desktopReady = Join-Path $desktop 'EXAM-READY.txt'
    [System.IO.File]::WriteAllText($desktopReady, $reportText, (New-Object System.Text.UTF8Encoding($true)))
    Set-Content -LiteralPath (Join-Path $root 'setup.status') -Value 'READY' -Encoding ascii
    Write-Host $reportText
    try { Start-Process -FilePath notepad.exe -ArgumentList $desktopReady } catch { }
}
catch {
    $message = "沙盒配置失败（SETUP FAILED）：$($_.Exception.Message)"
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
