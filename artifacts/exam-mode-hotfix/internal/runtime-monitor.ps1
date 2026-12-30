param(
    [Parameter(Mandatory = $true)][string]$SessionDir,
    [Parameter(Mandatory = $true)][string]$StopFile,
    [Parameter(Mandatory = $true)][int]$ParentPid
)

$ErrorActionPreference = 'SilentlyContinue'
$snapshotLog = Join-Path $SessionDir 'process-network-snapshots.txt'
$screenDir = Join-Path $SessionDir 'desktop-screenshots'
New-Item -ItemType Directory -Path $screenDir -Force | Out-Null
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

function Write-Snapshot([string]$label) {
    $timestamp = Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff'
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add("===== $timestamp $label =====")
    $lines.Add('-- target processes --')
    foreach ($process in @(Get-Process | Where-Object { $_.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome' })) {
        $lines.Add(("pid={0} name={1} ws={2} cpu={3} title={4} path={5}" -f $process.Id, $process.ProcessName,
            $process.WorkingSet64, $process.CPU, $process.MainWindowTitle, $process.Path))
    }
    $lines.Add('-- listening sockets --')
    foreach ($connection in @(Get-NetTCPConnection -State Listen | Where-Object { $_.LocalPort -ge 1024 })) {
        $owner = Get-Process -Id $connection.OwningProcess
        if ($owner -and $owner.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome') {
            $lines.Add(("listen={0}:{1} pid={2} process={3}" -f $connection.LocalAddress, $connection.LocalPort,
                $connection.OwningProcess, $owner.ProcessName))
        }
    }
    $lines.Add('-- established sockets owned by target processes --')
    foreach ($connection in @(Get-NetTCPConnection -State Established)) {
        $owner = Get-Process -Id $connection.OwningProcess
        if ($owner -and $owner.ProcessName -match 'chaoxing|CXExam|chaoxingExam|msedge|chrome') {
            $lines.Add(("tcp={0}:{1}->{2}:{3} pid={4} process={5}" -f $connection.LocalAddress, $connection.LocalPort,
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
    Write-Snapshot 'periodic'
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
