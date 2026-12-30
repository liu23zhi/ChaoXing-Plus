param(
    [Parameter(Position = 0)][string]$FirstArgument = '',
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$ForwardArgs = @()
)

$ErrorActionPreference = 'Stop'
$runtimeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$tools = Split-Path -Parent $runtimeDir
$exe = Join-Path $tools 'chaoxing_plus.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Candidate EXE is missing: $exe" }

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

$rawArguments = New-Object System.Collections.Generic.List[string]
if (-not [String]::IsNullOrWhiteSpace($FirstArgument)) { $rawArguments.Add($FirstArgument) }
foreach ($item in @($ForwardArgs)) { if (-not [String]::IsNullOrWhiteSpace($item)) { $rawArguments.Add($item) } }
# Accept only a script URL (or explicit host activation flags). Never execute
# the TiKuHelper-generated PowerShell launcher: that command can download a
# server-configured EXE. This wrapper always starts the local desktop candidate.
foreach ($item in $rawArguments) {
    if ($item -match '(?i)^\s*powershell') {
        throw 'Refusing a PowerShell launch command. Copy only the https:// script URL. This launcher always runs the desktop candidate EXE and never downloads a replacement.'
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
        Write-Host 'Using the script URL currently on the clipboard (content hidden).'
    } else {
        Write-Host 'No script URL was supplied.' -ForegroundColor Yellow
        Write-Host 'Copy ONLY the TiKuHelper script URL beginning with https:// (not the PowerShell command) and rerun, or paste it below.'
        $pasted = Read-Host 'Script URL'
    }
    if ([String]::IsNullOrWhiteSpace($pasted)) {
        Write-Host 'Cancelled before launching the candidate: no script URL was provided.' -ForegroundColor Yellow
        exit 2
    }
    $pasted = $pasted.Trim()
    if ($pasted -notmatch '^https?://') {
        throw 'Only a plain https:// script URL is accepted. Do not paste the PowerShell download command.'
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
$expectedHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()

try {
    Write-Host '=============================================='
    Write-Host ' Exam mode diagnostic launcher (sandbox only)'
    Write-Host " Session : $session"
    Write-Host ' Keyboard: global key down/up + foreground window (plain text, local only)'
    Write-Host ' Desktop : periodic screenshots + process/socket snapshots'
    Write-Host '=============================================='

    $environment = New-Object System.Collections.Generic.List[string]
    $environment.Add("Started: $($startedAt.ToString('o'))")
    $environment.Add("User: $([Security.Principal.WindowsIdentity]::GetCurrent().Name)")
    $environment.Add("Candidate: $exe")
    $environment.Add("CandidateSHA256: $expectedHash")
    $environment.Add("ExecutionPolicy: $(Get-ExecutionPolicy -List | Out-String)")
    $environment.Add("OS: $([Environment]::OSVersion.VersionString)")
    $environment.Add('Activation input: [redacted from saved logs]')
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

    # Keep the highest-signal diagnostics while preventing caller arguments
    # from silently disabling logs or diagnostics.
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
            $redactedArgs.Add('<script-url:redacted>')
            $redactNext = $false
            continue
        }
        if ($item -eq '--script-url') { $redactedArgs.Add($item); $redactNext = $true; continue }
        if ($item -match '^(https?://|powershell)') { $redactedArgs.Add('<script-input:redacted>'); continue }
        $redactedArgs.Add($item)
    }
    $displayArgs = @($redactedArgs)
    Write-Host "Host args: $($displayArgs -join ' ')"
    Set-Content -LiteralPath (Join-Path $session 'host-arguments.txt') -Value ($displayArgs -join [Environment]::NewLine) -Encoding UTF8

    $argumentString = (($hostArgs | ForEach-Object { Quote-WindowsArgument $_ }) -join ' ')
    Write-Host 'Execution policy: only this desktop candidate is started; no iex/irm/download command is invoked.'
    $hostProcess = Start-Process -FilePath $exe -ArgumentList $argumentString -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    Start-Sleep -Milliseconds 300
    $running = Get-Process -Id $hostProcess.Id -ErrorAction Stop
    $runningPath = $running.Path
    $normalizedExpected = [System.IO.Path]::GetFullPath($exe)
    $normalizedRunning = [System.IO.Path]::GetFullPath($runningPath)
    $samePath = [String]::Equals($normalizedExpected, $normalizedRunning, [StringComparison]::OrdinalIgnoreCase)
    $runningHash = if (Test-Path -LiteralPath $runningPath -PathType Leaf) { (Get-FileHash -LiteralPath $runningPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { 'MISSING' }
    $integrity = @(
        'EXECUTABLE INTEGRITY EVIDENCE',
        "ExpectedPath: $normalizedExpected",
        "RunningProcessId: $($hostProcess.Id)",
        "RunningProcessPath: $normalizedRunning",
        "PathMatches: $samePath",
        "SHA256BeforeLaunch: $expectedHash",
        "SHA256OfRunningFile: $runningHash",
        "HashMatches: $($expectedHash -eq $runningHash)"
    )
    Set-Content -LiteralPath (Join-Path $session 'executable-integrity.txt') -Value ($integrity -join [Environment]::NewLine) -Encoding UTF8
    if (-not $samePath -or $expectedHash -ne $runningHash) {
        try { Stop-Process -Id $hostProcess.Id -Force } catch { }
        throw "Executable integrity check failed: the running process is not the unchanged desktop candidate. See executable-integrity.txt"
    }
    Write-Host "Candidate PID: $($hostProcess.Id)"
    Write-Host "Verified running path: $normalizedRunning"
    Write-Host "Verified running SHA256: $runningHash"
    $hostProcess.WaitForExit()
    $exitCode = $hostProcess.ExitCode
    $finalHash = if (Test-Path -LiteralPath $exe -PathType Leaf) { (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant() } else { 'MISSING' }
    Add-Content -LiteralPath (Join-Path $session 'executable-integrity.txt') -Value @('', "SHA256AfterExit: $finalHash", "AfterExitMatchesOriginal: $($finalHash -eq $expectedHash)") -Encoding UTF8
    Write-Host "Candidate exit code: $exitCode"

    $summary = @(
        'EXAM DIAGNOSTIC SUMMARY',
        "Session: $session",
        "Started: $($startedAt.ToString('o'))",
        "Ended: $((Get-Date).ToString('o'))",
        "HostExitCode: $exitCode",
        "HostArguments: $($displayArgs -join ' ')",
        '',
        'Files:',
        '  host-stdout.log / host-stderr.log',
        '  launcher-transcript.txt',
        '  executable-integrity.txt (running path/hash proof before and after)',
        '  host-report.json',
        '  host-data/ (native audit logs, if produced)',
        '  page-diagnostics/ (page layout and screenshots, if produced)',
        '  keyboard-events.tsv (global key transitions and foreground windows)',
        '  desktop-screenshots/ (periodic desktop captures, exam protected window may be black)',
        '  process-network-snapshots.txt',
        '  application-system-events.txt',
        '  environment.txt / host-arguments.txt'
    ) -join [Environment]::NewLine
    Set-Content -LiteralPath (Join-Path $session 'SUMMARY.txt') -Value $summary -Encoding UTF8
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
        $events = New-Object System.Collections.Generic.List[string]
        foreach ($logName in @('Application','System')) {
            try {
                $entries = Get-WinEvent -FilterHashtable @{ LogName = $logName; StartTime = $startedAt.AddMinutes(-1); Level = 1,2,3 } -ErrorAction SilentlyContinue
                foreach ($entry in @($entries)) {
                    $events.Add(("[{0}] {1} {2} id={3} {4}" -f $logName, $entry.TimeCreated.ToString('o'), $entry.ProviderName, $entry.Id, ($entry.Message -replace '\s+', ' ')))
                }
            } catch { }
        }
        Set-Content -LiteralPath (Join-Path $session 'application-system-events.txt') -Value ($events -join [Environment]::NewLine) -Encoding UTF8
        Get-ChildItem -LiteralPath $session -Recurse -File | ForEach-Object {
            '{0}`t{1}`t{2}' -f $_.Length, $_.FullName.Substring($session.Length + 1), (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
        } | Set-Content -LiteralPath (Join-Path $session 'file-manifest.tsv') -Encoding UTF8
    } catch { }
    try { Stop-Transcript | Out-Null } catch { }
    Write-Host "Diagnostic logs saved to: $session"
}
