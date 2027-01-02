<#
在 QEMU + KVM 的 Windows Server 2022 客机内验证 CH552 芯片唯一 ID 采集与双接口 HID 通信：
  -Phase wait-device          等待 Windows PnP 枚举虚拟 CH552 (VID_1209&PID_C55D)，校验 Stage 0 WMI/PnP
                              与生产 C 代码 (aux-device-sn.c) 均采集到完全一致的 8 位芯片 SN；
  -Phase verify-vendor-hid    打开真实 HID\VID_1209&PID_C55D&MI_01 (UsagePage 0xFF52 / Usage 0x02)，
                              验证 Protocol v3 OP_INFO / OBJ_CONFIG 写回读 / OBJ_NAME 写回读与 CRC-16；
  -Phase start-kbd-listener   在交互桌面会话启动 ch552-hid-probe.exe --listen-kbd (Raw Input RIDEV_INPUTSINK)，
                              等待就绪信号后返回，供宿主侧触发虚拟 CH552 键盘按键上报；
  -Phase finish-kbd-listener  等待键盘监听器退出并核验所有按键来自 VID_1209&PID_C55D 且文本完全匹配；
  -Phase start-unplug-capture 启动首步采集进程并等待其采集完成（尚未拔出）；
  -Phase finish-unplug-capture 等待 Windows PnP 移除 CH552 后放行进程，断言首步采集的 SN 在拔出后与
                              子进程/跨 UAC 参数透传中均不丢失，且新进程能准确识别已拔出状态。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('wait-device', 'verify-vendor-hid', 'start-kbd-listener', 'finish-kbd-listener', 'start-unplug-capture', 'finish-unplug-capture')]
    [string]$Phase,

    [string]$ExpectedSn = '1A2B3C4D',
    [string]$ExpectedText = 'Ch552_Hid-OK!1A2B3C4D',
    [string]$ProbeExe = 'C:\cx\native\ch552-hid-probe.exe'
)

$ErrorActionPreference = 'Stop'

$evidenceDir = 'C:\cx\evidence'
$workDir = 'C:\cx\work'
New-Item -ItemType Directory -Force -Path $evidenceDir, $workDir | Out-Null

$problems = [System.Collections.Generic.List[string]]::new()
function Fail([string]$msg) {
    Write-Output "problem: $msg"
    $problems.Add($msg)
}

function Invoke-ProbeSync {
    param(
        [string[]]$ArgList,
        [string]$OutLog,
        [int]$TimeoutSec = 45
    )
    if (Test-Path -LiteralPath $OutLog) { Remove-Item -LiteralPath $OutLog -Force -ErrorAction SilentlyContinue }
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $ProbeExe
    $psi.Arguments = ($ArgList | ForEach-Object {
        if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch { }
        throw "ch552-hid-probe.exe 超时 (${TimeoutSec}s): $($psi.Arguments)"
    }
    $code = $p.ExitCode
    $lines = @()
    if (Test-Path -LiteralPath $OutLog) {
        $lines = @(Get-Content -LiteralPath $OutLog -Encoding utf8)
    }
    return [pscustomobject]@{ ExitCode = $code; Lines = $lines }
}

function Get-Ch552UsbPnp {
    return @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
        Where-Object { $_.PNPDeviceID -like 'USB\VID_1209&PID_C55D\*' })
}

function Get-Ch552HidPnp {
    return @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
        Where-Object { $_.PNPDeviceID -like 'HID\VID_1209&PID_C55D*' })
}

Write-Output "phase=$Phase host=$env:COMPUTERNAME user=$env:USERNAME expectedSn=$ExpectedSn"
if (-not (Test-Path -LiteralPath $ProbeExe -PathType Leaf)) {
    Fail "缺少探针程序: $ProbeExe"
}

if ($problems.Count -eq 0) {
    switch ($Phase) {
        'wait-device' {
            $deadline = (Get-Date).AddSeconds(90)
            $usbDev = $null
            $hidDevs = @()
            while ((Get-Date) -lt $deadline) {
                $usbList = @(Get-Ch552UsbPnp)
                $hidDevs = @(Get-Ch552HidPnp)
                if ($usbList.Count -ge 1 -and $hidDevs.Count -ge 2) {
                    $okHid = @($hidDevs | Where-Object { $_.Status -eq 'OK' })
                    if ($okHid.Count -ge 2) {
                        $usbDev = $usbList[0]
                        break
                    }
                }
                Start-Sleep -Seconds 2
            }

            if ($null -eq $usbDev) {
                $allUsb = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
                    Where-Object { $_.PNPDeviceID -like '*1209*' } |
                    ForEach-Object { "$($_.PNPDeviceID) [$($_.Status)]" })
                Write-Output ("MATCHING_1209=" + ($allUsb -join '; '))
                Fail "90s 内未在 Windows 客机中枚举到完整的 CH552 复合 HID 设备 (USB + 2x HID)"
            } else {
                Write-Output "PNP_USB=$($usbDev.PNPDeviceID) status=$($usbDev.Status)"
                foreach ($h in $hidDevs) {
                    Write-Output "PNP_HID=$($h.PNPDeviceID) status=$($h.Status) name=$($h.Name)"
                }

                # 1. 验证 TiKuBootstrap Stage 0 同款 PowerShell PnP 采集逻辑
                $stage0Sn = ''
                $pnp = Get-WmiObject Win32_PnPEntity -ErrorAction SilentlyContinue |
                    Where-Object { $_.PNPDeviceID -like 'USB\VID_1209&PID_C55D\*' } |
                    Select-Object -First 1
                if ($pnp) {
                    $tail = ($pnp.PNPDeviceID -split '\\')[-1]
                    if ($tail -match '^[0-9A-Fa-f]{8}$') {
                        $stage0Sn = $tail.ToUpperInvariant()
                    }
                }
                Write-Output "STAGE0_PNP_SN=$stage0Sn"
                if ($stage0Sn -ne $ExpectedSn.ToUpperInvariant()) {
                    Fail "Stage 0 Win32_PnPEntity 采集到的 SN ($stage0Sn) 与期望 ($ExpectedSn) 不一致"
                }

                # 2. 验证 ChaoXing-Plus 生产 C 代码 (aux-device-sn.c) 采集唯一 ID + 双 HID 接口
                $snLog = Join-Path $evidenceDir 'ch552-check-sn.log'
                $res = Invoke-ProbeSync -ArgList @('--check-sn', $ExpectedSn, '--out', $snLog) -OutLog $snLog
                foreach ($line in $res.Lines) { Write-Output $line }
                $rc = [int]$res.ExitCode
                Write-Output "CHECK_SN_RC=$rc"
                if ($rc -ne 0) {
                    Fail "ch552-hid-probe.exe --check-sn 失败 (exit=$rc)"
                }
            }
        }

        'verify-vendor-hid' {
            $vLog = Join-Path $evidenceDir 'ch552-vendor-hid.log'
            $res = Invoke-ProbeSync -ArgList @('--check-vendor-hid', $ExpectedSn, '--out', $vLog) -OutLog $vLog
            foreach ($line in $res.Lines) { Write-Output $line }
            $rc = [int]$res.ExitCode
            Write-Output "CHECK_VENDOR_HID_RC=$rc"
            if ($rc -ne 0) {
                Fail "ch552-hid-probe.exe --check-vendor-hid 失败 (exit=$rc)"
            }
            $txt = if (Test-Path -LiteralPath $vLog) { Get-Content -LiteralPath $vLog -Raw } else { '' }
            foreach ($marker in @('V3_CFG_READBACK=PASS', 'V3_NAME_READBACK=PASS', 'CHECK_VENDOR_HID=PASS')) {
                if ($txt -notmatch [regex]::Escape($marker)) {
                    Fail "Vendor HID 日志缺少通过标记: $marker"
                }
            }
        }

        'start-kbd-listener' {
            $readyFile = Join-Path $workDir 'kbd-ready.txt'
            $kbdLog = Join-Path $evidenceDir 'ch552-kbd.log'
            Remove-Item -LiteralPath $readyFile, $kbdLog -Force -ErrorAction SilentlyContinue

            # 确认交互桌面会话已 AutoLogon 就绪，否则 WM_INPUT 硬件键盘输入无宿主桌面
            $sessDeadline = (Get-Date).AddSeconds(60)
            $activeSess = $false
            while ((Get-Date) -lt $sessDeadline) {
                $q = (& query session 2>&1 | Out-String)
                if ($q -match '(?im)\bconsole\b.*\bActive\b') {
                    Write-Output "INTERACTIVE_SESSION_ACTIVE=yes"
                    $activeSess = $true
                    break
                }
                Start-Sleep -Seconds 2
            }
            if (-not $activeSess) {
                Write-Output (& query session 2>&1 | Out-String)
                Fail "Windows 客机交互桌面会话 (console Active) 60s 内未就绪"
            } else {
                $taskName = 'CX-CH552-KBD-PROBE'
                Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
                $argStr = "--listen-kbd `"$ExpectedText`" 35000 `"$readyFile`" --out `"$kbdLog`""
                $action = New-ScheduledTaskAction -Execute $ProbeExe -Argument $argStr
                $principal = New-ScheduledTaskPrincipal -UserId "$env:COMPUTERNAME\$env:USERNAME" -LogonType Interactive -RunLevel Highest
                $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 2)
                Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
                Start-ScheduledTask -TaskName $taskName

                $rDeadline = (Get-Date).AddSeconds(30)
                while ((Get-Date) -lt $rDeadline -and -not (Test-Path -LiteralPath $readyFile)) {
                    Start-Sleep -Milliseconds 250
                }
                if (-not (Test-Path -LiteralPath $readyFile)) {
                    if (Test-Path -LiteralPath $kbdLog) {
                        Get-Content -LiteralPath $kbdLog -Encoding utf8 | ForEach-Object { Write-Output $_ }
                    }
                    Fail "交互桌面键盘监听器 30s 内未写出就绪信号 $readyFile"
                } else {
                    Write-Output "KBD_LISTENER_READY=yes"
                }
            }
        }

        'finish-kbd-listener' {
            $kbdLog = Join-Path $evidenceDir 'ch552-kbd.log'
            $taskName = 'CX-CH552-KBD-PROBE'
            $deadline = (Get-Date).AddSeconds(40)
            while ((Get-Date) -lt $deadline) {
                $running = @(Get-Process -Name 'ch552-hid-probe' -ErrorAction SilentlyContinue)
                if ($running.Count -eq 0 -and (Test-Path -LiteralPath $kbdLog)) {
                    $raw = Get-Content -LiteralPath $kbdLog -Raw -ErrorAction SilentlyContinue
                    if ($raw -match 'LISTEN_KBD=(PASS|FAIL)') { break }
                }
                Start-Sleep -Milliseconds 400
            }
            Get-Process -Name 'ch552-hid-probe' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
            Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue

            if (-not (Test-Path -LiteralPath $kbdLog)) {
                Fail "缺少键盘监听结果日志: $kbdLog"
            } else {
                $content = Get-Content -LiteralPath $kbdLog -Raw -Encoding utf8
                Write-Output $content
                if ($content -notmatch 'LISTEN_KBD=PASS') {
                    Fail "CH552 键盘 HID 输入验证未通过（详见上方 KBD_EXPECTED / KBD_RECEIVED）"
                }
            }
        }

        'start-unplug-capture' {
            $capFile = Join-Path $workDir 'unplug-captured.txt'
            $goFile = Join-Path $workDir 'unplug-go.txt'
            $uLog = Join-Path $evidenceDir 'ch552-unplug.log'
            $taskName = 'CX-CH552-UNPLUG-PROBE'
            Remove-Item -LiteralPath $capFile, $goFile, $uLog -Force -ErrorAction SilentlyContinue
            Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue

            # 通过计划任务脱离 sshd Job Object 启动，防止本 SSH 会话结束时杀掉等待热拔出的探针进程
            $argStr = "--capture-then-wait-unplug $ExpectedSn `"$capFile`" `"$goFile`" --out `"$uLog`""
            $action = New-ScheduledTaskAction -Execute $ProbeExe -Argument $argStr
            $principal = New-ScheduledTaskPrincipal -UserId "$env:COMPUTERNAME\$env:USERNAME" -LogonType Interactive -RunLevel Highest
            $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 2)
            Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
            Start-ScheduledTask -TaskName $taskName

            $deadline = (Get-Date).AddSeconds(25)
            while ((Get-Date) -lt $deadline -and -not (Test-Path -LiteralPath $capFile)) {
                Start-Sleep -Milliseconds 200
            }
            if (-not (Test-Path -LiteralPath $capFile)) {
                if (Test-Path -LiteralPath $uLog) { Get-Content -LiteralPath $uLog | ForEach-Object { Write-Output $_ } }
                Fail "拔出前首步采集进程 25s 内未写出 $capFile"
            } else {
                $capTxt = (Get-Content -LiteralPath $capFile -Raw).Trim()
                Write-Output "PRE_UNPLUG_CAPTURE=$capTxt"
                if ($capTxt -ne "CAPTURED=$($ExpectedSn.ToUpperInvariant())") {
                    Fail "拔出前采集结果不符: $capTxt"
                }
            }
        }

        'finish-unplug-capture' {
            $goFile = Join-Path $workDir 'unplug-go.txt'
            $uLog = Join-Path $evidenceDir 'ch552-unplug.log'
            $taskName = 'CX-CH552-UNPLUG-PROBE'

            # 等待 Windows PnP 真正检测到虚拟 CH552 已热拔出
            $pnpDeadline = (Get-Date).AddSeconds(30)
            $removed = $false
            while ((Get-Date) -lt $pnpDeadline) {
                $usbLeft = @(Get-Ch552UsbPnp)
                $hidLeft = @(Get-Ch552HidPnp)
                if ($usbLeft.Count -eq 0 -and $hidLeft.Count -eq 0) {
                    $removed = $true
                    break
                }
                Start-Sleep -Milliseconds 500
            }
            Write-Output "PNP_REMOVED_AFTER_UNPLUG=$removed"
            if (-not $removed) {
                Fail "热拔出 30s 后 Windows PnP 仍残余 VID_1209&PID_C55D 设备"
            }

            Set-Content -LiteralPath $goFile -Value 'GO' -Encoding ascii
            $doneDeadline = (Get-Date).AddSeconds(30)
            while ((Get-Date) -lt $doneDeadline) {
                $running = @(Get-Process -Name 'ch552-hid-probe' -ErrorAction SilentlyContinue)
                if ($running.Count -eq 0 -and (Test-Path -LiteralPath $uLog)) {
                    break
                }
                Start-Sleep -Milliseconds 300
            }
            Get-Process -Name 'ch552-hid-probe' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
            Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue

            if (-not (Test-Path -LiteralPath $uLog)) {
                Fail "缺少热拔出续传验证日志: $uLog"
            } else {
                $content = Get-Content -LiteralPath $uLog -Raw -Encoding utf8
                Write-Output $content
                foreach ($marker in @('STEP1_CAPTURED=PASS', 'SURVIVED_UNPLUG_IN_MEMORY=PASS', 'SURVIVED_UNPLUG_CHILD_HANDOFF=PASS', 'CAPTURE_THEN_WAIT_UNPLUG=PASS')) {
                    if ($content -notmatch [regex]::Escape($marker)) {
                        Fail "热拔出持久化日志缺少通过标记: $marker"
                    }
                }
            }
        }
    }
}

Write-Output "problems=$($problems.Count)"
if ($problems.Count -gt 0) {
    Write-Error "$Phase 阶段发现 $($problems.Count) 个问题"
    exit 1
}
Write-Output "GUEST_PHASE_OK=$Phase"
Write-Output "$Phase 阶段通过。"
exit 0
