param(
    [ValidateSet('choose','auto','common')][string]$Mode = 'choose'
)

$ErrorActionPreference = 'Stop'
$runtimeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$tools = Split-Path -Parent $runtimeDir
$exe = Join-Path $tools 'chaoxing_plus.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Candidate EXE is missing: $exe" }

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

function Quote-Arg([string]$value) {
    if ($value.Length -gt 0 -and $value -notmatch '[\s"]') { return $value }
    return '"' + $value.Replace('\', '\\').Replace('"', '\"') + '"'
}

try {
    # This is the native no-URL local injection test path. It deliberately
    # does not use script activation, does not pretend to be a signed exam
    # session, and does not write native host logs to disk (local mode uses
    # noDiskWrite). The wrapper still captures console output and external
    # process/input observations in this sandbox-only directory.
    $hostArgs = @('--open-local-client', $Mode, '--console')
    $argumentString = (($hostArgs | ForEach-Object { Quote-Arg $_ }) -join ' ')
    Write-Host '======================================================'
    Write-Host ' LOCAL INJECTION TEST - NO SCRIPT URL REQUIRED'
    Write-Host '======================================================'
    Write-Host " Session: $session"
    Write-Host ' Mode   : native local client selector / injection smoke test'
    Write-Host ' Notice : local test mode does not grant exam answering credentials.'
    Write-Host '          It verifies process launch, CDP/proxy injection, bundle and panel.'
    Write-Host ' Select the target client in the native selector:'
    Write-Host '   4.1.4.25512 / 4.1.4.25389 -> cdp-port'
    Write-Host '   4.3.0.4                  -> dll-proxy (keep its winmm proxy)'
    Write-Host '======================================================'

    $envLines = @(
        "Started: $($startedAt.ToString('o'))",
        "User: $([Security.Principal.WindowsIdentity]::GetCurrent().Name)",
        "Candidate: $exe",
        "CandidateSHA256: $((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash)",
        "HostArguments: $argumentString",
        "Mode: $Mode",
        'Authorization: local injection test only; no script URL or signed lease used'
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
    Write-Host "Native host PID: $($hostProcess.Id)"
    Write-Host 'Waiting for the native selector and injection session to finish...'
    $hostProcess.WaitForExit()
    $exitCode = $hostProcess.ExitCode
    Write-Host "Native host exit code: $exitCode"

    $summary = @(
        'LOCAL INJECTION TEST SUMMARY',
        "Session: $session",
        "Started: $($startedAt.ToString('o'))",
        "Ended: $((Get-Date).ToString('o'))",
        "HostExitCode: $exitCode",
        "HostArguments: $argumentString",
        'Authorization: local native injection test only; no URL, no signed lease, no exam answer authorization',
        '',
        'Captured files:',
        '  host-stdout.log / host-stderr.log (native --console debug output)',
        '  launcher-transcript.txt',
        '  keyboard-events.tsv (global sandbox key down/up and foreground window)',
        '  desktop-screenshots/ (periodic sandbox desktop captures)',
        '  process-network-snapshots.txt',
        '  application-system-events.txt',
        '  environment.txt / file-manifest.tsv',
        '',
        'Note: native local mode forces noDiskWrite, so normal report/log files are intentionally not produced by the host.'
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
    Write-Host "Local injection logs saved to: $session"
}
