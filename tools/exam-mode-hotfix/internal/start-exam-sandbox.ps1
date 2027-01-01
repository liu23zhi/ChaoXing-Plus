param(
    [switch]$NoLaunch
)

$ErrorActionPreference = 'Stop'
$internalDir = $PSScriptRoot
$root = Split-Path -Parent $internalDir
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $root '..\..'))

# 本工具目录不保存候选 EXE 副本，每次直接读取仓库最新构建的正式发布产物。
$releaseDir = Join-Path $repoRoot 'windows\native-build\release\single-file'
$releaseExe = Join-Path $releaseDir 'chaoxing_plus.exe'
$redist = Join-Path $root 'VC_redist.x86.exe'
$sandboxSetup = Join-Path $internalDir 'sandbox-setup.ps1'

if (-not (Test-Path -LiteralPath $releaseExe -PathType Leaf)) {
    throw "未找到正式构建产物：$releaseExe。请先构建 windows/native-build/release/single-file。"
}
if (-not (Test-Path -LiteralPath $redist -PathType Leaf)) {
    throw "缺少内置 VC++ x86 官方运行库安装包：$redist"
}
if (-not (Test-Path -LiteralPath $sandboxSetup -PathType Leaf)) {
    throw "缺少沙盒配置脚本：$sandboxSetup"
}

$releaseHash = (Get-FileHash -LiteralPath $releaseExe -Algorithm SHA256).Hash.ToLowerInvariant()
$redistHash = (Get-FileHash -LiteralPath $redist -Algorithm SHA256).Hash.ToLowerInvariant()
$redistVersion = (Get-Item -LiteralPath $redist).VersionInfo.FileVersion

# 运行期生成的映射与 WSB 放在临时目录，保持工具目录干净。
$stateDir = Join-Path $env:TEMP 'chaoxing-plus-exam-sandbox'
New-Item -ItemType Directory -Path $stateDir -Force | Out-Null
$wsbPath = Join-Path $stateDir 'exam-test-sandbox.wsb'

# 动态查找宿主机桌面上的三份考试客户端样本，不硬编码用户名。
$desktop = [Environment]::GetFolderPath('Desktop')
$directories = @(Get-ChildItem -LiteralPath $desktop -Directory -ErrorAction Stop)
function Find-ClientDirectory([string]$needle, [string]$label) {
    $hit = @($directories | Where-Object { $_.Name -like "*$needle*" -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'CXExam.exe') -PathType Leaf) })
    if ($hit.Count -ne 1) {
        throw "期望在桌面（$desktop）下恰好找到 1 个包含 $needle 且含 CXExam.exe 的 $label 客户端目录，实际找到 $($hit.Count) 个。"
    }
    return $hit[0].FullName
}

$henan = Find-ClientDirectory 'V4.1.4.25512' '河南(4.1.4.25512)'
$chongqing = Find-ClientDirectory 'V4.1.4.25389' '重庆(4.1.4.25389)'
$zhongshan = Find-ClientDirectory '4.3.0.4' '中山(4.3.0.4)'

$clientMap = @(
    [pscustomobject]@{ mapped = 'C:\TestFiles\client-henan'; name = [System.IO.Path]::GetFileName($henan); alias = 'henan-4.1.4.25512' },
    [pscustomobject]@{ mapped = 'C:\TestFiles\client-chongqing'; name = [System.IO.Path]::GetFileName($chongqing); alias = 'chongqing-4.1.4.25389' },
    [pscustomobject]@{ mapped = 'C:\TestFiles\client-zhongshan'; name = [System.IO.Path]::GetFileName($zhongshan); alias = 'zhongshan-4.3.0.4' }
)
$clientMapPath = Join-Path $stateDir 'client-map.json'
[System.IO.File]::WriteAllText($clientMapPath, ($clientMap | ConvertTo-Json -Depth 4), (New-Object System.Text.UTF8Encoding($true)))

$releaseInfo = [pscustomobject]@{
    releaseExe = $releaseExe
    releaseSha256 = $releaseHash
    releaseModified = (Get-Item -LiteralPath $releaseExe).LastWriteTime.ToString('o')
    redist = $redist
    redistSha256 = $redistHash
    redistVersion = $redistVersion
    toolRoot = $root
    generatedAt = (Get-Date).ToString('o')
}
[System.IO.File]::WriteAllText((Join-Path $stateDir 'release-info.json'), ($releaseInfo | ConvertTo-Json -Depth 4), (New-Object System.Text.UTF8Encoding($true)))

function Escape-Xml([string]$value) {
    return [System.Security.SecurityElement]::Escape($value)
}

$xml = @"
<Configuration>
  <Networking>Enable</Networking>
  <ClipboardRedirection>Enable</ClipboardRedirection>
  <MappedFolders>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $root)</HostFolder>
      <SandboxFolder>C:\TestFiles\hotfix</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $releaseDir)</HostFolder>
      <SandboxFolder>C:\TestFiles\release</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $stateDir)</HostFolder>
      <SandboxFolder>C:\TestFiles\state</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $henan)</HostFolder>
      <SandboxFolder>C:\TestFiles\client-henan</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $chongqing)</HostFolder>
      <SandboxFolder>C:\TestFiles\client-chongqing</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$(Escape-Xml $zhongshan)</HostFolder>
      <SandboxFolder>C:\TestFiles\client-zhongshan</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>reg add "HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy" /v VerifiedAndReputablePolicyState /t REG_DWORD /d 0 /f</Command>
    <Command>CiTool.exe -r</Command>
    <Command>powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\TestFiles\hotfix\internal\sandbox-setup.ps1</Command>
  </LogonCommand>
</Configuration>
"@

# Windows Sandbox 需要无 BOM 的 UTF-8 XML。
[System.IO.File]::WriteAllText($wsbPath, $xml, (New-Object System.Text.UTF8Encoding($false)))

Write-Host "工具目录         ：$root"
Write-Host "发布产物 EXE     ：$releaseExe"
Write-Host "发布产物 SHA256  ：$releaseHash"
Write-Host "发布产物修改时间 ：$($releaseInfo.releaseModified)"
Write-Host "VC++ 运行库(x86) ：$redist"
Write-Host "VC++ 版本        ：$redistVersion"
Write-Host "VC++ SHA256      ：$redistHash"
Write-Host "河南客户端样本   ：$henan"
Write-Host "重庆客户端样本   ：$chongqing"
Write-Host "中山客户端样本   ：$zhongshan"
Write-Host "已生成沙盒配置   ：$wsbPath"

if (-not $NoLaunch) {
    Write-Host '正在启动 Windows Sandbox：沙盒内将自动复制最新候选 EXE、系统级安装 VC_redist.x86.exe，并复制三份客户端样本到桌面（绝不向客户端目录覆盖运行库 DLL）。'
    Start-Process -FilePath $wsbPath
}
