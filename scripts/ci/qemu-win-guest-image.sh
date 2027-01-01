#!/usr/bin/env bash
# 托管 Ubuntu + KVM：构建并验证 Windows Server 2022 客机镜像（供 qemu-shutdown-destruct 复现真实关机自毁）。
#
# 设计原则：
#   1. 优先复用 Actions Cache（含 guest.qcow2 + .sha256 + dockurr/windows 全套 windows.* 状态文件 + 配对 SSH 密钥）；
#   2. 缓存未命中时使用 dockurr/windows 在线安装并注入微软官方离线 OpenSSH-Win64.zip（绝不依赖 Windows Update）；
#   3. 通过 Samba 共享 \\host.lan\Data（宿主 /data）双向回传安装进度与完成信号；
#   4. 无论缓存命中或新建，均以同一套 docker bridge + NAT 网络实测 SSH 握手与服务就绪；
#   5. 仅运行在托管 Ubuntu runner，不依赖自托管 Windows runner 或仓库 secrets。

set -euo pipefail

PHASE=""
while [ $# -gt 0 ]; do
  case "$1" in
    --phase) PHASE="${2:-}"; shift 2 ;;
    -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
    *) echo "未知参数: $1" >&2; exit 2 ;;
  esac
done
[ -n "$PHASE" ] || { echo '缺少 --phase' >&2; exit 2; }

case "$PHASE" in
  check-cache|prepare-host|gen-keys|prepare-oem|install|wait|snapshot|extract-compress|place-and-verify|stage-cache) ;;
  *) echo "未知 phase: $PHASE" >&2; exit 2 ;;
esac

[ -n "${RUNNER_TEMP:-}" ] || { echo 'RUNNER_TEMP 未设置' >&2; exit 2; }
[ -n "${GITHUB_WORKSPACE:-}" ] || { echo 'GITHUB_WORKSPACE 未设置' >&2; exit 2; }

WORK="$RUNNER_TEMP/guest"
SNAP="$RUNNER_TEMP/guest-snapshot"
CACHE_DIR="$GITHUB_WORKSPACE/guest-cache"
GUEST_USER="${GUEST_USER:-runner}"
GUEST_PASSWORD="${GUEST_PASSWORD:-Cx-Guest-2026!}"
WIN_VERSION="${WIN_VERSION:-2022}"
DISK_SIZE="${DISK_SIZE:-32G}"
INSTALL_TIMEOUT="${INSTALL_TIMEOUT:-3600}"
OSSH_URL="${OSSH_URL:-https://github.com/PowerShell/Win32-OpenSSH/releases/download/v9.8.3.0p2-Preview/OpenSSH-Win64.zip}"
PURGE_TESTS_EXE="${PURGE_TESTS_EXE:-$GITHUB_WORKSPACE/windows/native-build/bin/purge-tests.exe}"

say() { echo "[win-guest-image] $*"; }
out() {
  if [ -n "${GITHUB_OUTPUT:-}" ]; then
    echo "$1=$2" >> "$GITHUB_OUTPUT"
  fi
}

case "$PHASE" in
# ─────────────────────────────────────────────────────────────────────────────
check-cache)
  set +e
  IMG="$CACHE_DIR/guest.qcow2"
  OK=no
  if [ "${GUEST_IMAGE_REBUILD:-false}" = "true" ]; then
    say '已显式要求重建镜像（guest_image_rebuild=true），跳过缓存命中'
  elif [ -f "$IMG" ]; then
    SIZE=$(stat -c %s "$IMG")
    say "cache 中存在 guest.qcow2 = $SIZE 字节"
    NSTATE=$(find "$CACHE_DIR" -maxdepth 1 -name 'windows.*' 2>/dev/null | wc -l)
    if [ "$SIZE" -gt 1000000000 ] && [ "$NSTATE" -ge 3 ] \
       && [ -f "$CACHE_DIR/guest-key" ] && [ -f "$CACHE_DIR/guest-key.pub" ]; then
      if [ -f "$IMG.sha256" ]; then
        EXPECT=$(awk '{print $1}' "$IMG.sha256")
        ACTUAL=$(sha256sum "$IMG" | awk '{print $1}')
        say "sha256 期望=$EXPECT 实际=$ACTUAL"
        if [ "$EXPECT" = "$ACTUAL" ]; then
          OK=yes
        else
          say 'sha256 不匹配，丢弃缓存'
        fi
      else
        OK=yes
      fi
    else
      say "缓存不完整：size=$SIZE state_files=$NSTATE key=$([ -f "$CACHE_DIR/guest-key" ] && echo yes || echo no)"
    fi
  else
    say 'cache 未命中（guest.qcow2 不存在）'
  fi
  echo "CACHE_HIT=$OK"
  out CACHE_HIT "$OK"
  if [ "$OK" = yes ]; then
    echo '::notice title=Windows 客机镜像 cache 命中::跳过重新安装，仅验证 SSH 可达性'
  else
    echo '::notice title=Windows 客机镜像 cache 未命中::将在线构建并缓存 Windows Server 2022 客机镜像'
  fi
  ;;

# ─────────────────────────────────────────────────────────────────────────────
prepare-host)
  say '=== 环境基线 ==='
  uname -a
  echo "NPROC=$(nproc)"
  free -h
  df -h /
  ls -l /dev/kvm || echo '（无 /dev/kvm）'
  docker --version || echo '（无 docker）'
  echo "RUNNER_GROUPS=$(id -Gn | tr ' ' ',')"

  # 托管 ubuntu-24.04 根分区默认仅余 ~13 GiB，不足以容纳 5 GiB ISO + 15 GiB qcow2 + 压缩产物。
  # 清理本作业完全不使用的预装 SDK（dotnet / Android / GHC / CodeQL / Swift / Boost）以释放 ~30 GiB。
  AVAIL_GB=$(df -BG --output=avail "$RUNNER_TEMP" | tail -n 1 | tr -dc '0-9')
  say "清理前可用空间=${AVAIL_GB:-0}GiB"
  if [ "${AVAIL_GB:-0}" -lt 28 ]; then
    say '可用空间不足 28 GiB，清理托管 runner 未用大型预装目录...'
    sudo rm -rf \
      /usr/share/dotnet \
      /usr/local/lib/android \
      /opt/ghc \
      /usr/local/.ghcup \
      /opt/hostedtoolcache/CodeQL \
      /usr/share/swift \
      /usr/local/share/boost \
      /usr/local/share/chromium \
      /usr/local/julia* || true
    df -h /
    AVAIL_GB=$(df -BG --output=avail "$RUNNER_TEMP" | tail -n 1 | tr -dc '0-9')
    say "清理后可用空间=${AVAIL_GB:-0}GiB"
    if [ "${AVAIL_GB:-0}" -lt 22 ]; then
      echo "::error title=宿主可用磁盘空间不足::清理后仍只有 ${AVAIL_GB:-0} GiB，无法完成 Windows 客机安装与压缩"
      exit 1
    fi
  fi

  if [ ! -e /dev/kvm ]; then
    echo '::error title=无 /dev/kvm::托管 runner 未提供 KVM，Windows 客机安装无法进行'
    exit 1
  fi
  if ! { [ -r /dev/kvm ] && [ -w /dev/kvm ]; }; then
    sudo chmod 666 /dev/kvm
    sleep 1
  fi
  if ! { [ -r /dev/kvm ] && [ -w /dev/kvm ]; }; then
    echo '::error title=KVM 不可读写::提权 /dev/kvm 失败'
    exit 1
  fi
  say 'KVM_ACCESSIBLE=yes'

  # 若 runner 默认 DNS 解析不到 Ubuntu 仓库，自动切公共 DNS 与 archive.ubuntu.com
  if ! getent hosts archive.ubuntu.com >/dev/null 2>&1; then
    say 'archive.ubuntu.com 解析失败，切换公共 DNS 并重写 apt 镜像源'
    sudo mkdir -p /etc/systemd/resolved.conf.d
    printf '[Resolve]\nDNS=8.8.8.8 1.1.1.1 8.8.4.4\nFallbackDNS=1.0.0.1\n' | \
      sudo tee /etc/systemd/resolved.conf.d/cx-dns.conf >/dev/null
    sudo rm -f /etc/resolv.conf
    printf 'nameserver 8.8.8.8\nnameserver 1.1.1.1\nnameserver 8.8.4.4\n' | \
      sudo tee /etc/resolv.conf >/dev/null
    sudo systemctl restart systemd-resolved 2>/dev/null || true
    sleep 2
    CODENAME=$(lsb_release -cs 2>/dev/null || echo noble)
    sudo tee /etc/apt/sources.list.d/ubuntu.sources >/dev/null <<MIRROREOF
Types: deb
URIs: http://archive.ubuntu.com/ubuntu/
Suites: $CODENAME $CODENAME-updates $CODENAME-backports $CODENAME-security
Components: main restricted universe multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
MIRROREOF
  fi

  if ! command -v qemu-img >/dev/null 2>&1 || ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    APT_OPTS="-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30"
    APT_OK=no
    for attempt in 1 2 3; do
      say "apt 安装 qemu-utils / qemu-system-x86（第 $attempt 轮）"
      LISTS_BEFORE=$((find /var/lib/apt/lists -maxdepth 1 -name '*_Packages*' 2>/dev/null || true) | wc -l)
      set +e
      sudo apt-get update -qq $APT_OPTS > /tmp/aptup.log 2>&1
      UP_RC=$?
      set -e
      tail -6 /tmp/aptup.log || true
      LISTS_AFTER=$((find /var/lib/apt/lists -maxdepth 1 -name '*_Packages*' 2>/dev/null || true) | wc -l)
      if [ "$UP_RC" -eq 0 ] || { [ "$LISTS_AFTER" -gt 0 ] && [ "$LISTS_AFTER" -ge "$LISTS_BEFORE" ]; }; then
        set +e
        sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq $APT_OPTS \
          qemu-utils qemu-system-x86 > /tmp/aptinst.log 2>&1
        INST_RC=$?
        set -e
        tail -6 /tmp/aptinst.log || true
        if [ "$INST_RC" -eq 0 ]; then
          APT_OK=yes
          break
        fi
      fi
      sleep 10
    done
    say "APT_OK=$APT_OK"
  fi

  command -v qemu-img >/dev/null 2>&1 && qemu-img --version | head -1
  command -v qemu-system-x86_64 >/dev/null 2>&1 && qemu-system-x86_64 --version | head -1
  ;;

# ─────────────────────────────────────────────────────────────────────────────
gen-keys)
  mkdir -p "$WORK/oem" "$WORK/storage" "$WORK/data" "$SNAP"
  if [ "${CACHE_HIT:-no}" = "yes" ] && [ -f "$CACHE_DIR/guest-key" ] && [ -f "$CACHE_DIR/guest-key.pub" ]; then
    cp "$CACHE_DIR/guest-key" "$WORK/id"
    cp "$CACHE_DIR/guest-key.pub" "$WORK/id.pub"
    chmod 600 "$WORK/id"
    say 'SSH_KEY_SOURCE=cache'
  else
    rm -f "$WORK/id" "$WORK/id.pub"
    ssh-keygen -t ed25519 -N "" -C "cx-ci-$(date +%s)" -f "$WORK/id" >/dev/null
    chmod 600 "$WORK/id"
    say 'SSH_KEY_SOURCE=fresh'
  fi
  ssh-keygen -l -f "$WORK/id.pub" >/dev/null
  say "KEY_FINGERPRINT=$(ssh-keygen -l -f "$WORK/id.pub" | awk '{print $2}')"
  ;;

# ─────────────────────────────────────────────────────────────────────────────
prepare-oem)
  mkdir -p "$WORK/oem" "$WORK/data"
  [ -f "$WORK/id.pub" ] || { echo '::error title=缺少公钥::先执行 --phase gen-keys'; exit 1; }
  if [ ! -f "$PURGE_TESTS_EXE" ]; then
    echo "::error title=缺少 purge-tests.exe::未找到 $PURGE_TESTS_EXE（应由 windows-build 产物提供）"
    exit 1
  fi
  EXE_SIZE=$(stat -c %s "$PURGE_TESTS_EXE")
  if [ "$EXE_SIZE" -lt 1000 ]; then
    echo "::error title=purge-tests.exe 体积异常::只有 $EXE_SIZE 字节"
    exit 1
  fi
  cp "$PURGE_TESTS_EXE" "$WORK/oem/purge-tests.exe"
  say "已拷贝 purge-tests.exe ($EXE_SIZE 字节)"

  case "$GUEST_PASSWORD" in
    *%*|*\'*|*\"*)
      echo '::error title=密码含非法字符::bat 展开不支持 % 与引号'
      exit 1
      ;;
  esac

  curl -fL --retry 3 --retry-delay 2 --max-time 180 \
    -o "$WORK/oem/OpenSSH-Win64.zip" "$OSSH_URL"
  OSSH_SIZE=$(stat -c %s "$WORK/oem/OpenSSH-Win64.zip")
  if [ "$OSSH_SIZE" -lt 1000000 ]; then
    echo "::error title=OpenSSH 离线包体积异常::只有 $OSSH_SIZE 字节"
    exit 1
  fi
  OSSH_MAGIC=$(head -c 4 "$WORK/oem/OpenSSH-Win64.zip" | od -An -tx1 | tr -d ' \n')
  case "$OSSH_MAGIC" in
    504b0304*) say "OpenSSH-Win64.zip 就绪（$OSSH_SIZE 字节，magic=$OSSH_MAGIC）" ;;
    *) echo "::error title=OpenSSH 离线包不是有效 ZIP::magic=$OSSH_MAGIC"; exit 1 ;;
  esac

  cp "$WORK/id.pub" "$WORK/oem/id.pub"

  # 仅使用微软官方离线 Win32-OpenSSH ZIP，彻底不依赖 Windows Update 可选功能。
  cat > "$WORK/oem/setup.ps1" <<'PSSETUP'
$ErrorActionPreference = 'Continue'
$log = 'C:\OEM\setup.log'
function Say($m) { "$([datetime]::UtcNow.ToString('o')) $m" | Tee-Object -FilePath $log -Append }

$stepsFile = '\\host.lan\Data\setup-steps.txt'
$stepsLocal = 'C:\OEM\setup-steps.txt'
function StepReport($name, $value) {
  $line = "{0} {1} = {2}" -f [datetime]::UtcNow.ToString('HH:mm:ss'), $name, $value
  try { Add-Content -LiteralPath $stepsLocal -Value $line -Encoding ascii -ErrorAction SilentlyContinue } catch { }
  try { Add-Content -LiteralPath $stepsFile -Value $line -Encoding ascii -ErrorAction SilentlyContinue } catch { }
  Say "STEP $line"
}
StepReport 'SetupStart' 'begin'

try {
  $osshZip = 'C:\OEM\OpenSSH-Win64.zip'
  $osshDir = 'C:\Program Files\OpenSSH-Win64'
  if (-not (Test-Path -LiteralPath $osshZip)) {
    throw "Offline OpenSSH archive is missing: $osshZip"
  }
  if (-not (Test-Path -LiteralPath $osshDir)) {
    Expand-Archive -LiteralPath $osshZip -DestinationPath 'C:\Program Files' -Force -ErrorAction Stop
  }
  $sshdExe = Join-Path $osshDir 'sshd.exe'
  if (-not (Test-Path -LiteralPath $sshdExe)) {
    throw "sshd.exe missing after archive expansion: $sshdExe"
  }
  & (Join-Path $osshDir 'ssh-keygen.exe') -A 2>&1 | ForEach-Object { Say "keygen: $_" }
  & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $osshDir 'install-sshd.ps1') 2>&1 | ForEach-Object { Say "install-sshd: $_" }
  $env:Path = "$osshDir;$env:Path"
  [Environment]::SetEnvironmentVariable('Path', "$osshDir;" + [Environment]::GetEnvironmentVariable('Path', 'Machine'), 'Machine')
  StepReport 'OpenSSHInstallMode' 'offline-zip-ok'

  Set-Service -Name sshd -StartupType Automatic
  Start-Service sshd
  $svc = Get-Service -Name sshd
  StepReport 'SshdStatus' "$($svc.Status)"
  StepReport 'SshdStartType' "$($svc.StartType)"

  if (-not (Get-NetFirewallRule -Name 'CX-SSHD-22' -ErrorAction SilentlyContinue)) {
    New-NetFirewallRule -Name 'CX-SSHD-22' -DisplayName 'CX SSHD 22' `
      -Protocol TCP -LocalPort 22 -Action Allow -Direction Inbound | Out-Null
  }

  $sshDir = 'C:\ProgramData\ssh'
  New-Item -ItemType Directory -Force -Path $sshDir | Out-Null
  $ak = Join-Path $sshDir 'administrators_authorized_keys'
  Set-Content -LiteralPath $ak -Value (Get-Content -LiteralPath 'C:\OEM\id.pub' -Raw).Trim() -Encoding ascii
  icacls $ak /inheritance:r | Out-Null
  icacls $ak /grant 'Administrators:F' | Out-Null
  icacls $ak /grant 'SYSTEM:F' | Out-Null

  $cfg = Join-Path $sshDir 'sshd_config'
  if (Test-Path -LiteralPath $cfg) {
    $c = Get-Content -LiteralPath $cfg -Raw
    if ($c -notmatch '(?m)^\s*PubkeyAuthentication\s+yes') {
      Add-Content -LiteralPath $cfg "`nPubkeyAuthentication yes"
    }
    Restart-Service sshd
  }

  New-Item -ItemType Directory -Force -Path 'C:\cx\native' | Out-Null
  if (Test-Path -LiteralPath 'C:\OEM\purge-tests.exe') {
    Copy-Item -LiteralPath 'C:\OEM\purge-tests.exe' -Destination 'C:\cx\native\purge-tests.exe' -Force
  } else {
    throw 'C:\OEM\purge-tests.exe missing'
  }

  $listen = @(Get-NetTCPConnection -LocalPort 22 -State Listen -ErrorAction SilentlyContinue).Count
  $svcNow = Get-Service -Name sshd -ErrorAction SilentlyContinue
  StepReport 'Port22Listen' "$listen"
  StepReport 'VerifyExe' "$(Test-Path -LiteralPath 'C:\cx\native\purge-tests.exe')"
  StepReport 'VerifyKeys' "$(Test-Path -LiteralPath $ak)"
  if ($svcNow -and $svcNow.Status -eq 'Running' -and $listen -gt 0) {
    StepReport 'SSH_VERDICT' 'READY'
  } else {
    StepReport 'SSH_VERDICT' 'NOT-READY'
  }
  Say 'setup done'
} catch {
  Say "FATAL $($_.Exception.Message)"
  StepReport 'FATAL' $_.Exception.Message
  StepReport 'SSH_VERDICT' 'SETUP-CRASHED'
}
PSSETUP

  cat > "$WORK/oem/install.bat" <<'BATEOF'
@echo off
setlocal
echo === CX OEM install begin ===
del /Q C:\OEM\install.done 2>nul

powershell -NoProfile -ExecutionPolicy Bypass -File C:\OEM\setup.ps1
set SETUP_RC=%ERRORLEVEL%
echo setup.ps1 exit=%SETUP_RC%

if exist C:\OEM\setup.log type C:\OEM\setup.log

echo === CX OEM install end ===
type nul > C:\OEM\install.done

if exist C:\OEM\setup.log (
  copy /Y C:\OEM\setup.log \\host.lan\Data\setup.tmp >nul 2>&1
  move /Y \\host.lan\Data\setup.tmp \\host.lan\Data\setup.log >nul 2>&1
)

copy /Y C:\OEM\install.done \\host.lan\Data\install.tmp >nul 2>&1
if errorlevel 1 (
  echo WARN could-not-copy-done-to-samba
) else (
  move /Y \\host.lan\Data\install.tmp \\host.lan\Data\install.done >nul 2>&1
  echo done-marker-synced
)

if exist C:\OEM\install.log (
  copy /Y C:\OEM\install.log \\host.lan\Data\install.tmp >nul 2>&1
  move /Y \\host.lan\Data\install.tmp \\host.lan\Data\install.log >nul 2>&1
)
BATEOF

  ls -l "$WORK/oem"
  ;;

# ─────────────────────────────────────────────────────────────────────────────
install)
  mkdir -p "$WORK/storage" "$WORK/data"
  docker rm -f cxwin >/dev/null 2>&1 || true
  docker run -d --name cxwin \
    --device=/dev/kvm \
    --cap-add=NET_ADMIN \
    --cap-add=NET_RAW \
    -e VERSION="$WIN_VERSION" \
    -e DISK_FMT=qcow2 \
    -e DISK_SIZE="$DISK_SIZE" \
    -e USERNAME="$GUEST_USER" \
    -e PASSWORD="$GUEST_PASSWORD" \
    -e LANGUAGE=English \
    -e REGION=en-US \
    -e KEYBOARD=en-US \
    -e LOG=Y \
    -p 127.0.0.1:8006:8006 \
    -v "$WORK/storage:/storage" \
    -v "$WORK/oem:/oem" \
    -v "$WORK/data:/data" \
    docker.io/dockurr/windows:latest
  say "CONTAINER_ID=$(docker ps -q --filter name=cxwin)"
  docker inspect --format '{{range .Mounts}}{{.Source}} -> {{.Destination}}{{"\n"}}{{end}}' cxwin || true
  ;;

# ─────────────────────────────────────────────────────────────────────────────
wait)
  set +e
  DATA="$WORK/data"
  START=$(date +%s)
  DEADLINE=$(( START + INSTALL_TIMEOUT ))
  DONE_MARKER="$DATA/install.done"
  LOG_MARKER_TEXT='CX OEM install end'
  RESULT=timeout
  last_fp=''
  last_change_ts=$START
  stall_reported=no
  stall_threshold=900
  tick=0

  fingerprint() {
    local log_size=0 log_mtime=0 qcow_size=0 qcow_mtime=0 dlog_lines=0 q
    if [ -f "$DATA/install.log" ]; then
      log_size=$(stat -c %s "$DATA/install.log" 2>/dev/null || echo 0)
      log_mtime=$(stat -c %Y "$DATA/install.log" 2>/dev/null || echo 0)
    fi
    for q in "$WORK/storage/data.qcow2" "$WORK/storage/windows.qcow2"; do
      if [ -f "$q" ]; then
        qcow_size=$(stat -c %s "$q" 2>/dev/null || echo 0)
        qcow_mtime=$(stat -c %Y "$q" 2>/dev/null || echo 0)
        break
      fi
    done
    dlog_lines=$(docker logs cxwin 2>&1 | wc -l || echo 0)
    echo "log:${log_size}@${log_mtime} qcow:${qcow_size}@${qcow_mtime} dlog:${dlog_lines}"
  }

  while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    tick=$(( tick + 1 ))
    if [ -f "$DONE_MARKER" ]; then RESULT=done; break; fi
    if [ -f "$DATA/install.log" ] && grep -q "$LOG_MARKER_TEXT" "$DATA/install.log" 2>/dev/null; then
      RESULT=done-by-log; break
    fi
    if ! docker ps -q --filter name=cxwin | grep -q .; then
      RESULT=container-exited; break
    fi
    FREE_MB=$(df -BM --output=avail "$WORK/storage" 2>/dev/null | tail -n 1 | tr -dc '0-9')
    if [ -n "${FREE_MB:-}" ] && [ "$FREE_MB" -lt 512 ]; then
      echo "::error title=宿主磁盘空间耗尽::/storage 仅余 ${FREE_MB} MiB，中止等待避免无意义超时"
      RESULT=disk-full; break
    fi
    CUR=$(fingerprint)
    if [ "$CUR" != "$last_fp" ]; then
      last_fp="$CUR"
      last_change_ts=$(date +%s)
      stall_reported=no
    fi
    if [ $(( tick % 6 )) -eq 1 ]; then
      idle=$(( $(date +%s) - last_change_ts ))
      echo "[$(date -u +%T)] tick=${tick} idle=${idle}s ${CUR}"
      if [ "$idle" -ge "$stall_threshold" ] && [ "$stall_reported" = no ]; then
        echo "::warning title=疑似卡死::已连续 ${idle}s 无进度信号变化"
        docker logs cxwin 2>&1 | tail -60 || true
        stall_reported=yes
      fi
    fi
    sleep 20
  done

  ELAPSED=$(( $(date +%s) - START ))
  say "INSTALL_RESULT=$RESULT INSTALL_ELAPSED_SEC=$ELAPSED"
  out INSTALL_RESULT "$RESULT"
  out INSTALL_ELAPSED_SEC "$ELAPSED"
  ls -la "$DATA" 2>/dev/null || true
  tail -60 "$DATA/install.log" 2>/dev/null || true
  case "$RESULT" in
    done|done-by-log) exit 0 ;;
    *)
      echo "::error title=Windows 客机安装未完成::result=$RESULT elapsed=${ELAPSED}s"
      docker logs cxwin 2>&1 | tail -100 || true
      exit 1
      ;;
  esac
  ;;

# ─────────────────────────────────────────────────────────────────────────────
snapshot)
  set +e
  mkdir -p "$SNAP"
  docker ps -a > "$SNAP/docker-ps-a.txt" 2>&1 || true
  docker inspect cxwin > "$SNAP/docker-inspect.json" 2>&1 || true
  docker logs cxwin > "$SNAP/docker-logs-full.txt" 2>&1 || true
  ls -laR "$WORK/data" > "$SNAP/data-listing.txt" 2>&1 || true
  ls -la "$WORK/storage" > "$SNAP/storage-listing.txt" 2>&1 || true
  for f in install.log setup.log setup-steps.txt; do
    [ -f "$WORK/data/$f" ] && cp "$WORK/data/$f" "$SNAP/data-$f" || true
  done
  curl -s --max-time 15 -o "$SNAP/vnc-snapshot.png" "http://127.0.0.1:8006/snapshot" 2>/dev/null || true
  ls -la "$SNAP" || true
  ;;

# ─────────────────────────────────────────────────────────────────────────────
extract-compress)
  cat "$WORK/data/setup.log" 2>/dev/null || true
  SRC=""
  for c in "$WORK/storage/data.qcow2" "$WORK/storage/windows.qcow2"; do
    if [ -f "$c" ]; then SRC="$c"; break; fi
  done
  [ -n "$SRC" ] || { echo '::error title=找不到 qcow2::storage 缺少 data.qcow2'; ls -la "$WORK/storage" || true; exit 1; }
  docker stop cxwin --time 30 2>/dev/null || true
  docker rm -f cxwin 2>/dev/null || true
  # 删除已不再需要的安装 ISO（~5 GiB），为 qemu-img 压缩与缓存暂存腾出空间。
  rm -f "$WORK/storage"/*.iso "$WORK/storage/setup.img" || true
  df -h "$WORK"

  START=$(date +%s)
  qemu-img convert -p -O qcow2 -c "$SRC" "$WORK/guest.qcow2"
  SIZE=$(stat -c %s "$WORK/guest.qcow2")
  GIB=$(awk -v b="$SIZE" 'BEGIN{printf "%.2f", b/1073741824}')
  say "压缩完成: $SIZE 字节 (${GIB} GiB), 耗时 $(( $(date +%s) - START ))s"
  out FINAL_BYTES "$SIZE"
  out FINAL_GIB "$GIB"
  sha256sum "$WORK/guest.qcow2" | tee "$WORK/guest.qcow2.sha256"
  # 压缩完成后删除原始未压缩磁盘（~12-15 GiB），避免后续 SSH 验证与缓存暂存磁盘紧张。
  rm -f "$SRC" || true
  df -h "$WORK"
  ;;

# ─────────────────────────────────────────────────────────────────────────────
place-and-verify)
  mkdir -p "$WORK/run-storage" "$SNAP"
  VERIFY_LOG="$SNAP/ssh-verify.txt"
  : > "$VERIFY_LOG"

  SRC=""
  if [ -f "$WORK/guest.qcow2" ]; then
    SRC="$WORK/guest.qcow2"; say '镜像来源: 本次构建'
  elif [ -f "$CACHE_DIR/guest.qcow2" ]; then
    SRC="$CACHE_DIR/guest.qcow2"; say '镜像来源: cache'
  else
    echo '::error title=没有可用镜像::既无构建产物也无 cache'
    exit 1
  fi
  cp "$SRC" "$WORK/run-storage/data.qcow2"

  if [ -d "$WORK/storage" ] && [ -f "$WORK/guest.qcow2" ]; then
    for f in "$WORK/storage"/windows.*; do
      [ -e "$f" ] || continue
      cp -a "$f" "$WORK/run-storage/"
    done
  elif [ -d "$CACHE_DIR" ]; then
    for f in "$CACHE_DIR"/windows.*; do
      [ -e "$f" ] || continue
      cp -a "$f" "$WORK/run-storage/"
    done
  fi
  ls -la "$WORK/run-storage" | tee -a "$VERIFY_LOG"

  if [ ! -e /dev/kvm ]; then
    echo '::error title=无 /dev/kvm::无法启动客机验证 SSH'
    exit 1
  fi
  if ! { [ -r /dev/kvm ] && [ -w /dev/kvm ]; }; then
    sudo chmod 666 /dev/kvm
  fi

  docker rm -f cxverify >/dev/null 2>&1 || true
  docker run -d --name cxverify \
    --device=/dev/kvm \
    --cap-add=NET_ADMIN \
    --cap-add=NET_RAW \
    -e VERSION="$WIN_VERSION" \
    -e DISK_FMT=qcow2 \
    -e DISK_SIZE="$DISK_SIZE" \
    -e USERNAME="$GUEST_USER" \
    -e PASSWORD="$GUEST_PASSWORD" \
    -p 127.0.0.1:2222:22 \
    -v "$WORK/run-storage:/storage" \
    docker.io/dockurr/windows:latest >> "$VERIFY_LOG" 2>&1

  SSH="ssh -i $WORK/id -p 2222 -o StrictHostKeyChecking=no \
       -o UserKnownHostsFile=/dev/null -o ConnectTimeout=10 \
       -o ConnectionAttempts=1 -o BatchMode=yes -o LogLevel=ERROR \
       -o ServerAliveInterval=5 -o ServerAliveCountMax=2"
  READY=no
  ATTEMPT=0
  DEADLINE=$(( $(date +%s) + 600 ))
  set +e
  while [ "$(date +%s)" -lt "$DEADLINE" ]; do
    ATTEMPT=$(( ATTEMPT + 1 ))
    if (exec 3<>/dev/tcp/127.0.0.1/2222) 2>/dev/null; then
      exec 3>&- 2>/dev/null || true
      if timeout 25 $SSH -vvv "${GUEST_USER}@127.0.0.1" 'whoami' > /tmp/whoami.txt 2>"$SNAP/ssh-vvv-$ATTEMPT.txt"; then
        READY=yes
        break
      fi
      echo "attempt=$ATTEMPT ssh-failed" >> "$VERIFY_LOG"
    else
      echo "attempt=$ATTEMPT tcp-connect-failed" >> "$VERIFY_LOG"
    fi
    sleep 15
  done
  set -e

  say "SSH_READY=$READY attempts=$ATTEMPT" | tee -a "$VERIFY_LOG"
  if [ "$READY" = yes ]; then
    cat /tmp/whoami.txt | tee -a "$VERIFY_LOG"
    $SSH "${GUEST_USER}@127.0.0.1" \
      'powershell -NoProfile -Command "(Get-Service sshd).Status; Test-Path C:/cx/native/purge-tests.exe"' \
      2>&1 | tee -a "$VERIFY_LOG" || true
  else
    echo '::error title=SSH 验证失败::客机镜像不可连' | tee -a "$VERIFY_LOG"
    tail -40 "$SNAP/ssh-vvv-$ATTEMPT.txt" 2>/dev/null | tee -a "$VERIFY_LOG" || true
    docker logs cxverify 2>&1 | tail -80 | tee -a "$VERIFY_LOG" || true
  fi
  out SSH_READY "$READY"
  docker stop cxverify >/dev/null 2>&1 || true
  docker rm -f cxverify >/dev/null 2>&1 || true
  rm -rf "$WORK/run-storage" || true
  [ "$READY" = yes ] || exit 1
  ;;

# ─────────────────────────────────────────────────────────────────────────────
stage-cache)
  mkdir -p "$CACHE_DIR"
  rm -rf "${CACHE_DIR:?}"/*
  # place-and-verify 已验证完毕，直接移动 guest.qcow2 避免同时保留两份 ~4-5 GiB 大文件。
  mv "$WORK/guest.qcow2" "$CACHE_DIR/"
  cp "$WORK/guest.qcow2.sha256" "$CACHE_DIR/"
  for f in "$WORK/storage"/windows.*; do
    [ -e "$f" ] || continue
    cp -a "$f" "$CACHE_DIR/"
  done
  cp "$WORK/id" "$CACHE_DIR/guest-key"
  cp "$WORK/id.pub" "$CACHE_DIR/guest-key.pub"
  chmod 600 "$CACHE_DIR/guest-key"
  NSTATE=$(find "$CACHE_DIR" -maxdepth 1 -name 'windows.*' | wc -l)
  say "已暂存缓存目录 $CACHE_DIR（windows.* 状态文件=$NSTATE）"
  ls -lh "$CACHE_DIR"
  if [ "$NSTATE" -lt 3 ]; then
    echo "::error title=缓存状态文件不足::只有 $NSTATE 个 windows.* 状态文件"
    exit 1
  fi
  ;;
esac
