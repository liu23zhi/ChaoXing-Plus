param(
    [Parameter(Mandatory = $true)][string]$SessionDir,
    [Parameter(Mandatory = $true)][string]$StopFile,
    [Parameter(Mandatory = $true)][int]$ParentPid
)

$ErrorActionPreference = 'SilentlyContinue'
$snapshotLog = Join-Path $SessionDir 'process-network-snapshots.txt'
$lifecycleLog = Join-Path $SessionDir 'process-lifecycle.log'
$screenDir = Join-Path $SessionDir 'desktop-screenshots'
New-Item -ItemType Directory -Path $screenDir -Force | Out-Null
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

$trackedProcesses = @{}

function Write-LifecycleLine([string]$line) {
    Add-Content -LiteralPath $lifecycleLog -Value $line -Encoding UTF8
}

function Write-Snapshot([string]$label) {
    $timestamp = Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff'
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add("===== $timestamp [$label] =====")
    $lines.Add('-- 目标进程 --')
    $currentMap = @{}
    foreach ($process in @(Get-Process | Where-Object { $_.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome' })) {
        $memMb = [Math]::Round($process.WorkingSet64 / 1MB, 1)
        $currentMap[$process.Id] = [pscustomobject]@{
            Id = $process.Id
            Name = $process.ProcessName
            MemoryMb = $memMb
            Title = $process.MainWindowTitle
            Path = $process.Path
        }
        if (-not $trackedProcesses.ContainsKey($process.Id)) {
            Write-LifecycleLine ("{0} [进程出现] PID={1} 进程名={2} 内存={3}MB 窗口标题={4}" -f $timestamp, $process.Id, $process.ProcessName, $memMb, $process.MainWindowTitle)
        }
        $lines.Add(("PID={0} 进程名={1} 内存={2}MB CPU={3} 窗口标题={4} 路径={5}" -f $process.Id, $process.ProcessName,
            $memMb, $process.CPU, $process.MainWindowTitle, $process.Path))
    }
    foreach ($prevPid in @($trackedProcesses.Keys)) {
        if (-not $currentMap.ContainsKey($prevPid)) {
            $prev = $trackedProcesses[$prevPid]
            $goneLine = ("{0} [进程退出/疑似闪退] PID={1} 进程名={2} 退出前内存={3}MB 退出前窗口标题={4}" -f $timestamp, $prev.Id, $prev.Name, $prev.MemoryMb, $prev.Title)
            Write-LifecycleLine $goneLine
            $lines.Add($goneLine)
        }
    }
    $script:trackedProcesses = $currentMap

    $lines.Add('-- 监听端口 --')
    foreach ($connection in @(Get-NetTCPConnection -State Listen | Where-Object { $_.LocalPort -ge 1024 })) {
        $owner = Get-Process -Id $connection.OwningProcess
        if ($owner -and $owner.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome') {
            $lines.Add(("监听={0}:{1} PID={2} 进程={3}" -f $connection.LocalAddress, $connection.LocalPort,
                $connection.OwningProcess, $owner.ProcessName))
        }
    }
    $lines.Add('-- 已建立 TCP 连接 --')
    foreach ($connection in @(Get-NetTCPConnection -State Established)) {
        $owner = Get-Process -Id $connection.OwningProcess
        if ($owner -and $owner.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome') {
            $lines.Add(("连接={0}:{1}->{2}:{3} PID={4} 进程={5}" -f $connection.LocalAddress, $connection.LocalPort,
                $connection.RemoteAddress, $connection.RemotePort, $connection.OwningProcess, $owner.ProcessName))
        }
    }
    Add-Content -LiteralPath $snapshotLog -Value ($lines -join [Environment]::NewLine) -Encoding UTF8
}

$screenIndex = 0
$lastScreen = [DateTime]::MinValue
while (-not (Test-Path -LiteralPath $StopFile)) {
    $parentAlive = $true
    try { Get-Process -Id $ParentPid | Out-Null } catch { $parentAlive = $false }
    if (-not $parentAlive) { break }
    Write-Snapshot '周期快照'
    $now = Get-Date
    if ($screenIndex -lt 90 -and ($now - $lastScreen).TotalSeconds -ge 3) {
        try {
            $bounds = [System.Windows.Forms.SystemInformation]::VirtualScreen
            if ($bounds.Width -gt 0 -and $bounds.Height -gt 0) {
                $bitmap = New-Object System.Drawing.Bitmap $bounds.Width, $bounds.Height
                $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
                $graphics.CopyFromScreen($bounds.Left, $bounds.Top, 0, 0, $bitmap.Size)
                $target = Join-Path $screenDir ("desktop-{0:0000}.png" -f $screenIndex)
                $bitmap.Save($target, [System.Drawing.Imaging.ImageFormat]::Png)
                $graphics.Dispose()
                $bitmap.Dispose()
                $screenIndex++
                $lastScreen = $now
            }
        } catch { }
    }
    Start-Sleep -Milliseconds 1500
}
