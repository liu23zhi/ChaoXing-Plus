param(
    [ValidateSet('choose','auto','common')][string]$Mode = 'choose'
)

$ErrorActionPreference = 'Stop'
$runtimeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$tools = Split-Path -Parent $runtimeDir
$exe = Join-Path $tools 'chaoxing_plus.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "未找到桌面候选 EXE：$exe" }

$desktop = [Environment]::GetFolderPath('Desktop')
$logsRoot = Join-Path $desktop 'ExamTest-Logs'
$session = Join-Path $logsRoot ('local-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$stdout = Join-Path $session 'host-stdout.log'
$stderr = Join-Path $session 'host-stderr.log'
$keyLog = Join-Path $session 'keyboard-events.tsv'
$stopKey = Join-Path $session 'STOP_KEYLOG'
$stopMonitor = Join-Path $session 'STOP_MONITOR'
New-Item -ItemType Directory -Path $session -Force | Out-Null

Start-Transcript -Path (Join-Path $session 'launcher-transcript.txt') -Force | Out-Null
$startedAt = Get-Date
$keyProcess = $null
$monitorProcess = $null
$exitCode = $null
$argumentString = ''

function Quote-Arg([string]$value) {
    if ($value.Length -gt 0 -and $value -notmatch '[\s"]') { return $value }
    return '"' + $value.Replace('\', '\\').Replace('"', '\"') + '"'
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

try {
    # 免 URL 本地注入测试路径：验证拉起、CDP/DLL代理注入、业务包落地与悬浮面板，不消耗正式脚本授权。
    $hostArgs = @('--open-local-client', $Mode, '--console')
    $argumentString = (($hostArgs | ForEach-Object { Quote-Arg $_ }) -join ' ')
    Write-Host '======================================================'
    Write-Host ' 本地注入测试（无需脚本地址 / 沙盒专用）'
    Write-Host '======================================================'
    Write-Host " 本次日志目录：$session"
    Write-Host " 测试模式    ：$Mode（原生选择器与注入冒烟测试）"
    Write-Host ' 重要说明    ：本模式不提供正式答题授权，仅用于验证启动、注入、面板与崩溃观测。'
    Write-Host ' 建议通道    ：4.1.4.25512 / 4.1.4.25389 选 cdp-port；4.3.0.4 选 dll-proxy。'
    Write-Host '======================================================'

    $envLines = @(
        "启动时间：$($startedAt.ToString('yyyy-MM-dd HH:mm:ss.fff K'))",
        "当前用户：$([Security.Principal.WindowsIdentity]::GetCurrent().Name)",
        "候选程序：$exe",
        "候选SHA256：$((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant())",
        "宿主参数：$argumentString",
        "选择模式：$Mode",
        '授权范围：仅本地注入测试，不使用脚本地址与正式租约'
    )
    Set-Content -LiteralPath (Join-Path $session 'environment.txt') -Value ($envLines -join [Environment]::NewLine) -Encoding UTF8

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

    $hostProcess = Start-Process -FilePath $exe -ArgumentList $argumentString -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    Write-Host "原生宿主 PID：$($hostProcess.Id)"
    Write-Host '等待原生选择器与注入会话结束...'
    $hostProcess.WaitForExit()
    $exitCode = $hostProcess.ExitCode
    Write-Host "原生宿主退出码：$(Format-ExitCodeZh $exitCode)"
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
        $summaryLines.Add('本地注入测试汇总（LOCAL INJECTION TEST SUMMARY）')
        $summaryLines.Add("会话目录：$session")
        $summaryLines.Add("开始时间：$($startedAt.ToString('yyyy-MM-dd HH:mm:ss'))")
        $summaryLines.Add("结束时间：$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss'))")
        $summaryLines.Add("宿主退出码：$exitSummary")
        $summaryLines.Add("宿主参数：$argumentString")
        $summaryLines.Add('授权范围：仅本地注入测试，不含正式答题授权')
        $summaryLines.Add('')
        $summaryLines.Add('崩溃与附加证据采集统计：')
        $summaryLines.Add("  代理 DLL 日志(cxhook-*.log)：$($evidence.ProxyLogCount) 个")
        $summaryLines.Add("  客户端 debug.log           ：$($evidence.ClientDebugLogCount) 个")
        $summaryLines.Add("  Windows WER 崩溃报告(.wer) ：$($evidence.WerReportCount) 个")
        $summaryLines.Add("  本机 CrashDump(.dmp)       ：$($evidence.CrashDumpCount) 个")
        $summaryLines.Add("  系统应用崩溃事件(1000/1001)：$($evidence.CrashEventCount) 条")
        if ($evidence.AuditHighlights.Count -gt 0) {
            $summaryLines.Add('')
            $summaryLines.Add('原生宿主输出关键警告/错误/崩溃摘录（最多显示 40 条）：')
            foreach ($h in $evidence.AuditHighlights) { $summaryLines.Add($h) }
        }
        $summaryLines.Add('')
        $summaryLines.Add('说明：本地注入模式默认不落盘原生 report/log 文件，详细运行记录见 host-stdout.log 与上述崩溃证据。')
        Set-Content -LiteralPath (Join-Path $session 'SUMMARY.txt') -Value ($summaryLines -join [Environment]::NewLine) -Encoding UTF8

        Get-ChildItem -LiteralPath $session -Recurse -File | ForEach-Object {
            "{0}`t{1}`t{2}" -f $_.Length, $_.FullName.Substring($session.Length + 1), (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
        } | Set-Content -LiteralPath (Join-Path $session 'file-manifest.tsv') -Encoding UTF8
    } catch { }
    try { Stop-Transcript | Out-Null } catch { }
    Write-Host "本次本地注入日志已保存至：$session"
}
