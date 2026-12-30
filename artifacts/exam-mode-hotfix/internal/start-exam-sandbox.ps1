param(
    [switch]$NoLaunch
)

$ErrorActionPreference = 'Stop'
$internalDir = $PSScriptRoot
$root = Split-Path -Parent $internalDir
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $root '..\..'))

# This tool never stores its own copy of the candidate. Every launch reads the
# freshly built release artifact directly. Only Windows Sandbox needs a local
# writable copy inside the disposable guest.
$releaseDir = Join-Path $repoRoot 'windows\native-build\release\single-file'
$releaseExe = Join-Path $releaseDir 'chaoxing_plus.exe'
$redist = Join-Path $root 'VC_redist.x86.exe'
$sandboxSetup = Join-Path $internalDir 'sandbox-setup.ps1'

if (-not (Test-Path -LiteralPath $releaseExe -PathType Leaf)) {
    throw "Official release EXE is missing: $releaseExe. Build windows/native-build/release/single-file first."
}
if (-not (Test-Path -LiteralPath $redist -PathType Leaf)) {
    throw "Bundled VC++ x86 redistributable is missing: $redist"
}
if (-not (Test-Path -LiteralPath $sandboxSetup -PathType Leaf)) {
    throw "Sandbox setup script is missing: $sandboxSetup"
}

$releaseHash = (Get-FileHash -LiteralPath $releaseExe -Algorithm SHA256).Hash.ToLowerInvariant()
$redistHash = (Get-FileHash -LiteralPath $redist -Algorithm SHA256).Hash.ToLowerInvariant()
$redistVersion = (Get-Item -LiteralPath $redist).VersionInfo.FileVersion

# Runtime-generated mapping and WSB live outside the tool directory so the
# artifact stays a clean set of scripts + the official redistributable.
$stateDir = Join-Path $env:TEMP 'chaoxing-plus-exam-sandbox'
New-Item -ItemType Directory -Path $stateDir -Force | Out-Null
$wsbPath = Join-Path $stateDir 'exam-test-sandbox.wsb'

# Resolve the three installed samples without hard-coding a user name.
$desktop = [Environment]::GetFolderPath('Desktop')
$directories = @(Get-ChildItem -LiteralPath $desktop -Directory -ErrorAction Stop)
function Find-ClientDirectory([string]$needle, [string]$label) {
    $hit = @($directories | Where-Object { $_.Name -like "*$needle*" -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'CXExam.exe') -PathType Leaf) })
    if ($hit.Count -ne 1) {
        throw "Expected exactly one $label client directory containing $needle below $desktop; found $($hit.Count)"
    }
    return $hit[0].FullName
}

$henan = Find-ClientDirectory 'V4.1.4.25512' 'Henan'
$chongqing = Find-ClientDirectory 'V4.1.4.25389' 'Chongqing'
$zhongshan = Find-ClientDirectory '4.3.0.4' 'Zhongshan'

# Keep original Unicode directory names out of PowerShell source files. The
# guest script reads this UTF-8 map from the read-only state mapping.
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

# Windows Sandbox accepts UTF-8 XML. Write without a BOM for predictable parsing.
[System.IO.File]::WriteAllText($wsbPath, $xml, (New-Object System.Text.UTF8Encoding($false)))

Write-Host "Release EXE       : $releaseExe"
Write-Host "Release SHA256    : $releaseHash"
Write-Host "Release modified  : $($releaseInfo.releaseModified)"
Write-Host "VC redist (x86)   : $redist"
Write-Host "VC redist version : $redistVersion"
Write-Host "VC redist SHA256  : $redistHash"
Write-Host "Henan client      : $henan"
Write-Host "Chongqing client  : $chongqing"
Write-Host "Zhongshan client  : $zhongshan"
Write-Host "Generated         : $wsbPath"

if (-not $NoLaunch) {
    Write-Host 'Launching Windows Sandbox. The guest copies the current release EXE, installs VC_redist.x86.exe system-wide, and copies the three clients to its desktop. No per-client runtime DLLs are overlaid.'
    Start-Process -FilePath $wsbPath
}
