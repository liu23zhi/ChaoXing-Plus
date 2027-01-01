param(
    [Parameter(Position = 0)][string]$FirstArgument = '',
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$ForwardArgs = @()
)

$ErrorActionPreference = 'Stop'
$runtimeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$tools = Split-Path -Parent $runtimeDir
$exe = Join-Path $tools 'chaoxing_plus.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "未找到桌面候选 EXE：$exe" }

$desktop = [Environment]::GetFolderPath('Desktop')
$logsRoot = Join-Path $desktop 'ExamTest-Logs'
$session = Join-Path $logsRoot (Get-Date -Format 'yyyyMMdd-HHmmss')
$diagnostics = Join-Path $session 'page-diagnostics'
$dataDir = Join-Path $session 'host-data'
$report = Join-Path $session 'host-report.json'
$stdout = Join-Path $session 'host-stdout.log'
$stderr = Join-Path $session 'host-stderr.log'
$keyLog = Join-Path $session 'keyboard-events.tsv'
$stopKey = Join-Path $session 'STOP_KEYLOG'
$stopMonitor = Join-Path $session 'STOP_MONITOR'
New-Item -ItemType Directory -Path $session,$diagnostics,$dataDir -Force | Out-Null

function Quote-WindowsArgument([string]$value) {
    if ($value.Length -gt 0 -and $value -notmatch '[\s"]') { return $value }
    $builder = New-Object System.Text.StringBuilder
    [void]$builder.Append('"')
    $backslashes = 0
    foreach ($character in $value.ToCharArray()) {
        if ($character -eq '\') { $backslashes++; continue }
        if ($character -eq '"') {
            [void]$builder.Append(('\' * ($backslashes * 2 + 1)))
            [void]$builder.Append('"')
            $backslashes = 0
            continue
        }
        if ($backslashes -gt 0) { [void]$builder.Append(('\' * $backslashes)); $backslashes = 0 }
        [void]$builder.Append($character)
    }
    if ($backslashes -gt 0) { [void]$builder.Append(('\' * ($backslashes * 2))) }
    [void]$builder.Append('"')
    return $builder.ToString()
}

function Format-ExitCodeZh([int]$code) {
    $u = [uint32]([BitConverter]::ToUInt32([BitConverter]::GetBytes($code), 0))
    $hex = '0x{0:X8}' -f $u
    $desc = switch ($u) {
        0x00000000 { '正常退出' }
        0x00000001 { '一般异常退出(退出码1)' }
        0x00000002 { '参数或环境初始化失败(退出码2)' }
        0x00000003 { '用户取消操作(退出码3)' }
        0x00000004 { '注入方式或代理安装失败(退出码4)' }
        0x40000015 { '进程致命中止(STATUS_FATAL_APP_EXIT)' }
        0x80000003 { '断点异常(STATUS_BREAKPOINT，常见于CEF/Chromium断言失败)' }
        0xC0000005 { '访问违例崩溃(STATUS_ACCESS_VIOLATION/非法内存读写)' }
        0xC000001D { '非法指令崩溃(STATUS_ILLEGAL_INSTRUCTION)' }
        0xC0000094 { '整数除零崩溃(STATUS_INTEGER_DIVIDE_BY_ZERO)' }
        0xC00000FD { '栈溢出崩溃(STATUS_STACK_OVERFLOW)' }
        0xC0000135 { '缺少依赖DLL(STATUS_DLL_NOT_FOUND)' }
        0xC000013A { '被控制台关闭或Ctrl+C终止' }
        0xC0000142 { 'DLL初始化失败(STATUS_DLL_INIT_FAILED，常见于代理DLL或安全拦截)' }
        0xC0000374 { '堆内存损坏崩溃(STATUS_HEAP_CORRUPTION)' }
        0xC0000409 { '栈缓冲溢出或快速失败崩溃(STATUS_STACK_BUFFER_OVERRUN)' }
        0xE0000008 { 'Chromium内存不足崩溃(OOM)' }
        0xE0434352 { '.NET未捕获异常崩溃' }
        0xE06D7363 { 'C++未捕获异常崩溃' }
        default {
            if ($u -ge 0xC0000000) { 'Windows严重异常崩溃(NTSTATUS)' }
            elseif ($u -ge 0x80000000) { '系统异常终止' }
            else { '非零退出码' }
        }
    }
    return "$code ($hex / $desc)"
}

function Collect-SandboxCrashEvidence([string]$SessionDir, [DateTime]$StartedAt, [string]$DesktopDir) {
    $result = [ordered]@{
        ProxyLogCount = 0
        ClientDebugLogCount = 0
        WerReportCount = 0
        CrashDumpCount = 0
        CrashEventCount = 0
        AuditHighlights = @()
    }

    # 1. 收集代理 DLL 日志 (%TEMP%\cxhook-*.log) 与客户端目录 debug.log
    $extraLogDir = Join-Path $SessionDir 'proxy-and-client-logs'
    New-Item -ItemType Directory -Path $extraLogDir -Force | Out-Null
    foreach ($file in @(Get-ChildItem -LiteralPath $env:TEMP -Filter 'cxhook-*.log' -File -ErrorAction SilentlyContinue)) {
        if ($file.LastWriteTime -ge $StartedAt.AddMinutes(-2)) {
            try {
                Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $extraLogDir $file.Name) -Force
                $result.ProxyLogCount++
            } catch { }
        }
    }
    foreach ($dir in @(Get-ChildItem -LiteralPath $DesktopDir -Directory -ErrorAction SilentlyContinue)) {
        $dbg = Join-Path $dir.FullName 'debug.log'
        if (Test-Path -LiteralPath $dbg -PathType Leaf) {
            $item = Get-Item -LiteralPath $dbg -ErrorAction SilentlyContinue
            if ($item -and $item.LastWriteTime -ge $StartedAt.AddMinutes(-2)) {
                try {
                    $safeName = ($dir.Name -replace '[^A-Za-z0-9._\-\u4e00-\u9fa5]', '_') + '-debug.log'
                    Copy-Item -LiteralPath $dbg -Destination (Join-Path $extraLogDir $safeName) -Force
                    $result.ClientDebugLogCount++
                } catch { }
            }
        }
    }

    # 2. 收集 Windows Error Reporting (WER) 文本报告与 CrashDumps 清单
    $werOut = Join-Path $SessionDir 'wer-crash-reports'
    $werSources = @(
        (Join-Path $env:ProgramData 'Microsoft\Windows\WER\ReportArchive'),
        (Join-Path $env:ProgramData 'Microsoft\Windows\WER\ReportQueue'),
        (Join-Path $env:LOCALAPPDATA 'Microsoft\Windows\WER\ReportArchive'),
        (Join-Path $env:LOCALAPPDATA 'Microsoft\Windows\WER\ReportQueue')
    )
    foreach ($src in $werSources) {
        if (-not (Test-Path -LiteralPath $src -PathType Container)) { continue }
        foreach ($folder in @(Get-ChildItem -LiteralPath $src -Directory -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $StartedAt.AddMinutes(-2) })) {
            if ($folder.Name -notmatch 'CXExam|chaoxing|AppCrash|Critical') { continue }
            New-Item -ItemType Directory -Path $werOut -Force | Out-Null
            foreach ($werFile in @(Get-ChildItem -LiteralPath $folder.FullName -Filter '*.wer' -File -ErrorAction SilentlyContinue)) {
                try {
                    $destName = ($folder.Name -replace '[^A-Za-z0-9._\-]', '_') + '.wer'
                    Copy-Item -LiteralPath $werFile.FullName -Destination (Join-Path $werOut $destName) -Force
                    $result.WerReportCount++
                } catch { }
            }
        }
    }
    $dumpLines = New-Object System.Collections.Generic.List[string]
    $dumpDir = Join-Path $env:LOCALAPPDATA 'CrashDumps'
    if (Test-Path -LiteralPath $dumpDir -PathType Container) {
        foreach ($dmp in @(Get-ChildItem -LiteralPath $dumpDir -Filter '*.dmp' -File -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $StartedAt.AddMinutes(-2) })) {
            $dumpLines.Add(("{0}`t{1}字节`t{2}" -f $dmp.LastWriteTime.ToString('o'), $dmp.Length, $dmp.FullName))
            $result.CrashDumpCount++
        }
    }
    if ($dumpLines.Count -gt 0) {
        Set-Content -LiteralPath (Join-Path $SessionDir 'crash-dumps-manifest.txt') -Value ($dumpLines -join [Environment]::NewLine) -Encoding UTF8
    }

    # 3. 收集系统与应用日志，并单独高亮 1000/1001/1026 应用程序崩溃事件
    $events = New-Object System.Collections.Generic.List[string]
    $crashHighlights = New-Object System.Collections.Generic.List[string]
    foreach ($logName in @('Application','System')) {
        try {
            $entries = Get-WinEvent -FilterHashtable @{ LogName = $logName; StartTime = $StartedAt.AddMinutes(-1); Level = 1,2,3 } -ErrorAction SilentlyContinue
            foreach ($entry in @($entries)) {
                $cleanMsg = ($entry.Message -replace '\s+', ' ')
                $formatted = "[{0}] {1} 来源={2} 事件ID={3} 内容={4}" -f $logName, $entry.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'), $entry.ProviderName, $entry.Id, $cleanMsg
                $events.Add($formatted)
                if ($logName -eq 'Application' -and @(1000, 1001, 1026) -contains $entry.Id) {
                    $crashHighlights.Add($formatted)
                    $result.CrashEventCount++
                }
            }
        } catch { }
    }
    Set-Content -LiteralPath (Join-Path $SessionDir 'application-system-events.txt') -Value ($events -join [Environment]::NewLine) -Encoding UTF8
    if ($crashHighlights.Count -gt 0) {
        Set-Content -LiteralPath (Join-Path $SessionDir 'crash-events-highlight.txt') -Value ($crashHighlights -join [Environment]::NewLine) -Encoding UTF8
    }

    # 4. 提取宿主原生日志中的关键告警/错误/崩溃行，便于 SUMMARY.txt 一眼定位
    $highlights = New-Object System.Collections.Generic.List[string]
    $candidateLogs = @()
    $candidateLogs += @(Get-ChildItem -LiteralPath $SessionDir -Recurse -Filter 'windows-host-*.log' -File -ErrorAction SilentlyContinue)
    foreach ($stdName in @('host-stdout.log','host-stderr.log')) {
        $p = Join-Path $SessionDir $stdName
        if (Test-Path -LiteralPath $p -PathType Leaf) { $candidateLogs += (Get-Item -LiteralPath $p) }
    }
    foreach ($lf in $candidateLogs) {
        try {
            foreach ($line in @(Get-Content -LiteralPath $lf.FullName -Encoding UTF8 -ErrorAction SilentlyContinue)) {
                if ($line -match '\[(错误|警告|进程崩溃|error|warn)\]') {
                    $highlights.Add("  $line")
                    if ($highlights.Count -ge 40) { break }
                }
            }
        } catch { }
        if ($highlights.Count -ge 40) { break }
    }
    $result.AuditHighlights = @($highlights)
    return $result
}

$rawArguments = New-Object System.Collections.Generic.List[string]
if (-not [String]::IsNullOrWhiteSpace($FirstArgument)) { $rawArguments.Add($FirstArgument) }
foreach ($item in @($ForwardArgs)) { if (-not [String]::IsNullOrWhiteSpace($item)) { $rawArguments.Add($item) } }
# 仅接受 https:// 脚本地址或显式宿主参数；拒绝执行 PowerShell 下载命令，防止被远端旧版 EXE 替换。
foreach ($item in $rawArguments) {
    if ($item -match '(?i)^\s*powershell') {
        throw '拒绝执行 PowerShell 下载命令。请仅复制 https:// 开头的脚本地址，本启动器始终运行桌面候选 EXE。'
    }
}
$activationFlags = @('--exam-test','--script-url','--script-bootstrap-pipe','--silent-scenario','--stage-boot','--staged-boot')
$hasActivation = $false
foreach ($item in $rawArguments) {
    $lower = $item.ToLowerInvariant()
    if ($activationFlags -contains $lower -or $lower -match '^https?://') { $hasActivation = $true }
}
if (-not $hasActivation) {
    $pasted = ''
    try { $clipboardText = Get-Clipboard -Raw -ErrorAction Stop } catch { $clipboardText = '' }
    if (-not [String]::IsNullOrWhiteSpace($clipboardText) -and $clipboardText.Trim() -match '^https?://') {
        $pasted = $clipboardText.Trim()
        Write-Host '已自动采用剪贴板中的脚本地址（为保护隐私已隐藏原文）。'
    } else {
        Write-Host '未检测到脚本地址。' -ForegroundColor Yellow
        Write-Host '请仅复制题库后台生成的 https:// 脚本地址（不要复制 PowerShell 命令）后重新运行，或在下方直接粘贴：'
        $pasted = Read-Host '脚本地址 (Script URL)'
    }
    if ([String]::IsNullOrWhiteSpace($pasted)) {
        Write-Host '未输入脚本地址，已取消启动。' -ForegroundColor Yellow
        exit 2
    }
    $pasted = $pasted.Trim()
    if ($pasted -notmatch '^https?://') {
        throw '仅接受以 https:// 或 http:// 开头的脚本地址，请勿粘贴 PowerShell 下载命令。'
    }
    $existingExtra = @($rawArguments)
    $rawArguments.Clear()
    $rawArguments.Add('--exam-test')
    $rawArguments.Add('--script-url')
    $rawArguments.Add($pasted)
    foreach ($item in $existingExtra) { $rawArguments.Add($item) }
} elseif ($rawArguments.Count -eq 1 -and $rawArguments[0] -match '^https?://') {
    $only = $rawArguments[0]
    $rawArguments.Clear()
    $rawArguments.Add('--exam-test')
    $rawArguments.Add('--script-url')
    $rawArguments.Add($only)
} elseif (($rawArguments -contains '--script-url') -and ($rawArguments -notcontains '--exam-test')) {
    $rawArguments.Insert(0, '--exam-test')
}

$transcript = Join-Path $session 'launcher-transcript.txt'
Start-Transcript -Path $transcript -Force | Out-Null
$startedAt = Get-Date
$keyProcess = $null
$monitorProcess = $null
$hostProcess = $null
$exitCode = $null
$displayArgs = @()
$expectedHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()

try {
    Write-Host '================================================'
    Write-Host ' 考试模式全量诊断启动器（仅限隔离测试沙盒使用）'
    Write-Host " 本次日志目录：$session"
    Write-Host ' 按键观测    ：记录全局按键按下/松开与前台窗口（仅本地）'
    Write-Host ' 运行与崩溃  ：周期进程/端口快照 + 桌面截图 + 代理/WER崩溃归集'
    Write-Host '================================================'

    $environment = New-Object System.Collections.Generic.List[string]
    $environment.Add("启动时间：$($startedAt.ToString('yyyy-MM-dd HH:mm:ss.fff K'))")
    $environment.Add("当前用户：$([Security.Principal.WindowsIdentity]::GetCurrent().Name)")
    $environment.Add("候选程序：$exe")
    $environment.Add("候选SHA256：$expectedHash")
    $environment.Add("系统版本：$([Environment]::OSVersion.VersionString)")
    $environment.Add("PowerShell执行策略：$(Get-ExecutionPolicy -List | Out-String)")
    $environment.Add('激活输入：[已从本地保存日志中脱敏隐藏]')
    Set-Content -LiteralPath (Join-Path $session 'environment.txt') -Value ($environment -join [Environment]::NewLine) -Encoding UTF8

    $keyScript = Join-Path $runtimeDir 'key-capture.ps1'
    $monitorScript = Join-Path $runtimeDir 'runtime-monitor.ps1'
    if (Test-Path -LiteralPath $keyScript -PathType Leaf) {
        $keyProcess = Start-Process -FilePath powershell.exe -PassThru -WindowStyle Hidden -ArgumentList @(
            '-NoProfile','-ExecutionPolicy','Bypass','-File',('"' + $keyScript + '"'),
            '-LogPath',('"' + $keyLog + '"'),'-StopFile',('"' + $stopKey + '"'),'-ParentPid',$PID
        )
    }
    if (Test-Path -LiteralPath $monitorScript -PathType Leaf) {
        $monitorProcess = Start-Process -FilePath powershell.exe -PassThru -WindowStyle Hidden -ArgumentList @(
            '-NoProfile','-ExecutionPolicy','Bypass','-File',('"' + $monitorScript + '"'),
            '-SessionDir',('"' + $session + '"'),'-StopFile',('"' + $stopMonitor + '"'),'-ParentPid',$PID
        )
    }

    $blocked = @('--quiet','--no-log','--no-diagnose','--no-disk-write','--no-capture-console')
    $safeForward = @($rawArguments | Where-Object { $blocked -notcontains $_.ToLowerInvariant() })
    $hostArgs = @(
        '--console','--log','--report',$report,
        '--diagnostics-dir',$diagnostics,'--diagnose',
        '--data-dir',$dataDir,'--capture-console','--panel-all-pages',
        '--debug-timeout','120000','--bundle-timeout','300000','--retain-data'
    ) + $safeForward
    $redactedArgs = New-Object System.Collections.Generic.List[string]
    $redactNext = $false
    foreach ($item in $hostArgs) {
        if ($redactNext) {
            $redactedArgs.Add('<脚本地址已脱敏>')
            $redactNext = $false
            continue
        }
        if ($item -eq '--script-url') { $redactedArgs.Add($item); $redactNext = $true; continue }
        if ($item -match '^(https?://|powershell)') { $redactedArgs.Add('<脚本输入已脱敏>'); continue }
        $redactedArgs.Add($item)
    }
    $displayArgs = @($redactedArgs)
    Write-Host "宿主启动参数：$($displayArgs -join ' ')"
    Set-Content -LiteralPath (Join-Path $session 'host-arguments.txt') -Value ($displayArgs -join [Environment]::NewLine) -Encoding UTF8

    $argumentString = (($hostArgs | ForEach-Object { Quote-WindowsArgument $_ }) -join ' ')
    Write-Host '执行策略校验：仅运行桌面候选 EXE，绝不触发任何远端下载覆盖。'
    $hostProcess = Start-Process -FilePath $exe -ArgumentList $argumentString -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    Start-Sleep -Milliseconds 300
    $running = Get-Process -Id $hostProcess.Id -ErrorAction Stop
    $runningPath = $running.Path
    $normalizedExpected = [System.IO.Path]::GetFullPath($exe)
    $normalizedRunning = [System.IO.Path]::GetFullPath($runningPath)
    $samePath = [String]::Equals($normalizedExpected, $normalizedRunning, [StringComparison]::OrdinalIgnoreCase)
    $runningHash = if (Test-Path -LiteralPath $runningPath -PathType Leaf) { (Get-FileHash -LiteralPath $runningPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { '缺失' }
    $integrity = @(
        '可执行文件完整性校验记录',
        "预期路径：$normalizedExpected",
        "运行进程PID：$($hostProcess.Id)",
        "运行进程路径：$normalizedRunning",
        "路径一致：$samePath",
        "启动前SHA256：$expectedHash",
        "运行文件SHA256：$runningHash",
        "哈希一致：$($expectedHash -eq $runningHash)"
    )
    Set-Content -LiteralPath (Join-Path $session 'executable-integrity.txt') -Value ($integrity -join [Environment]::NewLine) -Encoding UTF8
    if (-not $samePath -or $expectedHash -ne $runningHash) {
        try { Stop-Process -Id $hostProcess.Id -Force } catch { }
        throw '可执行文件完整性校验未通过：当前运行进程与桌面候选文件不一致，详见 executable-integrity.txt。'
    }
    Write-Host "候选宿主 PID ：$($hostProcess.Id)"
    Write-Host "已核验路径   ：$normalizedRunning"
    Write-Host "已核验 SHA256：$runningHash"
    $hostProcess.WaitForExit()
    $exitCode = $hostProcess.ExitCode
    $finalHash = if (Test-Path -LiteralPath $exe -PathType Leaf) { (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant() } else { '缺失' }
    Add-Content -LiteralPath (Join-Path $session 'executable-integrity.txt') -Value @('', "退出后SHA256：$finalHash", "退出后与原文件一致：$($finalHash -eq $expectedHash)") -Encoding UTF8
    Write-Host "候选宿主退出码：$(Format-ExitCodeZh $exitCode)"
}
finally {
    try { Set-Content -LiteralPath $stopKey -Value 'stop' -Encoding ascii } catch { }
    try { Set-Content -LiteralPath $stopMonitor -Value 'stop' -Encoding ascii } catch { }
    foreach ($child in @($keyProcess, $monitorProcess)) {
        if ($child -and -not $child.HasExited) {
            try { Wait-Process -Id $child.Id -Timeout 3 -ErrorAction SilentlyContinue } catch { }
            try { if (-not $child.HasExited) { Stop-Process -Id $child.Id -Force } } catch { }
        }
    }
    try {
        $evidence = Collect-SandboxCrashEvidence -SessionDir $session -StartedAt $startedAt -DesktopDir $desktop
        $exitSummary = if ($null -ne $exitCode) { Format-ExitCodeZh $exitCode } else { '未完成运行（提前中止或抛出异常）' }
        $summaryLines = New-Object System.Collections.Generic.List[string]
        $summaryLines.Add('考试模式诊断运行汇总（EXAM DIAGNOSTIC SUMMARY）')
        $summaryLines.Add("会话目录：$session")
        $summaryLines.Add("开始时间：$($startedAt.ToString('yyyy-MM-dd HH:mm:ss'))")
        $summaryLines.Add("结束时间：$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss'))")
        $summaryLines.Add("宿主退出码：$exitSummary")
        $summaryLines.Add("宿主参数：$($displayArgs -join ' ')")
        $summaryLines.Add('')
        $summaryLines.Add('崩溃与附加证据采集统计：')
        $summaryLines.Add("  代理 DLL 日志(cxhook-*.log)：$($evidence.ProxyLogCount) 个")
        $summaryLines.Add("  客户端 debug.log           ：$($evidence.ClientDebugLogCount) 个")
        $summaryLines.Add("  Windows WER 崩溃报告(.wer) ：$($evidence.WerReportCount) 个")
        $summaryLines.Add("  本机 CrashDump(.dmp)       ：$($evidence.CrashDumpCount) 个")
        $summaryLines.Add("  系统应用崩溃事件(1000/1001)：$($evidence.CrashEventCount) 条")
        if ($evidence.AuditHighlights.Count -gt 0) {
            $summaryLines.Add('')
            $summaryLines.Add('原生宿主日志关键警告/错误/崩溃摘录（最多显示 40 条）：')
            foreach ($h in $evidence.AuditHighlights) { $summaryLines.Add($h) }
        }
        $summaryLines.Add('')
        $summaryLines.Add('已归档文件说明：')
        $summaryLines.Add('  host-stdout.log / host-stderr.log         宿主控制台输出')
        $summaryLines.Add('  host-data/chaoxing/logs/windows-host-*.log 原生中文审计日志（含崩溃与退出码）')
        $summaryLines.Add('  host-report.json                          结构化运行报告')
        $summaryLines.Add('  page-diagnostics/                         页面布局与窗口诊断截图')
        $summaryLines.Add('  proxy-and-client-logs/                    代理 DLL 与客户端 debug.log 副本')
        $summaryLines.Add('  wer-crash-reports/                        Windows 错误报告(.wer)')
        $summaryLines.Add('  crash-events-highlight.txt                应用崩溃事件(1000/1001/1026)高亮')
        $summaryLines.Add('  process-lifecycle.log                     目标进程出现与消失(疑似闪退)时间线')
        $summaryLines.Add('  keyboard-events.tsv                       沙盒内全局按键按下/松开与前台窗口')
        $summaryLines.Add('  desktop-screenshots/                      周期桌面截图（受保护窗口可能黑屏）')
        $summaryLines.Add('  process-network-snapshots.txt             进程与端口监听/连接快照')
        $summaryLines.Add('  application-system-events.txt             系统与应用日志错误/警告')
        $summaryLines.Add('  executable-integrity.txt / environment.txt / host-arguments.txt / file-manifest.tsv')
        Set-Content -LiteralPath (Join-Path $session 'SUMMARY.txt') -Value ($summaryLines -join [Environment]::NewLine) -Encoding UTF8

        Get-ChildItem -LiteralPath $session -Recurse -File | ForEach-Object {
            "{0}`t{1}`t{2}" -f $_.Length, $_.FullName.Substring($session.Length + 1), (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
        } | Set-Content -LiteralPath (Join-Path $session 'file-manifest.tsv') -Encoding UTF8
    } catch { }
    try { Stop-Transcript | Out-Null } catch { }
    Write-Host "本次完整诊断日志已保存至：$session"
}
