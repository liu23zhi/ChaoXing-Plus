#!/usr/bin/env bash
# 托管 Ubuntu + KVM + dockurr/windows：在真实 Windows Server 2022 客机中执行
# 「登记真实 HKCU RunOnce → 同步最新 purge-tests.exe → 真实重启 → 重放断言 + 配对 teardown」。
#
# 防假绿硬契约：
#   1. 全程 set -o pipefail 并用 PIPESTATUS[0] 捕获 ssh 退出码（禁止 tee 吞错）；
#   2. 每次运行都把本次提交新编译的 purge-tests.exe 经 base64 分块同步入客机并核验 SHA-256；
#   3. 三个 scripts/vm/*.ps1 传进客机时自动补 3 字节 UTF-8 BOM 并跑 PSParser 语法预检；
#   4. 重启阶段以 LastBootUpTime 变化 + 真实 SSH 握手为回连判据（排除 docker-proxy 端口假通）；
#   5. 阶段一/二均交叉统计客机证据中的 `problem: ` 行，并执行配对 teardown 判据
#      （登记阶段 registeredAfter 非空 + 重启后 teardown 0 残留）。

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
  check-cache|kvm-qemu|check-wiring|boot|deploy|register|reboot|replay|teardown) ;;
  *) echo "未知 phase: $PHASE" >&2; exit 2 ;;
esac

[ -n "${RUNNER_TEMP:-}" ] || { echo 'RUNNER_TEMP 未设置' >&2; exit 2; }
[ -n "${GITHUB_WORKSPACE:-}" ] || { echo 'GITHUB_WORKSPACE 未设置' >&2; exit 2; }

CACHE_DIR="$GITHUB_WORKSPACE/guest-cache"
SNAP="$RUNNER_TEMP/guest-snapshot"
KEY="$RUNNER_TEMP/guest-ssh-key"
RUN_STORAGE="$RUNNER_TEMP/guest/run-storage"
SSH_PORT="${CX_QEMU_HOSTFWD_SSH:-2222}"
GUEST_USER="${CX_QEMU_GUEST_SSH_USER:-runner}"
GUEST_PASSWORD="${CX_QEMU_GUEST_PASSWORD:-Cx-Guest-2026!}"
GUEST_PURGE_EXE="${CX_QEMU_GUEST_PURGE_EXE:-C:/cx/native/purge-tests.exe}"
LOCAL_PURGE_EXE="${CX_LOCAL_PURGE_EXE:-$GITHUB_WORKSPACE/windows/native-build/bin/purge-tests.exe}"
BOOT_TIMEOUT="${CX_QEMU_BOOT_TIMEOUT_SEC:-900}"
USER_HOST="${GUEST_USER}@127.0.0.1"

say() { echo "[win-guest-destruct] $*"; }
ssh_opts() {
  printf '%s\n' \
    -i "$KEY" -p "$SSH_PORT" \
    -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o ConnectTimeout=25 -o ConnectionAttempts=2 -o BatchMode=yes \
    -o ServerAliveInterval=15 -o ServerAliveCountMax=6
}
run_ssh() {
  local opts=()
  mapfile -t opts < <(ssh_opts)
  ssh -n "${opts[@]}" "$USER_HOST" "$@"
}

upload_base64_file() {
  local local_file="$1" remote_path="$2" add_bom="$3" log_file="$4"
  local b64 local_size local_sha tmp_b64 idx total blocks part chunk_size=3072
  local ps_script ps_enc out_line remote_size remote_sha bom_status expect_size
  b64=$(base64 -w0 "$local_file")
  local_size=$(stat -c %s "$local_file")
  local_sha=$(sha256sum "$local_file" | awk '{print toupper($1)}')
  tmp_b64="${remote_path}.b64"
  echo "  传输 $(basename "$local_file") -> $remote_path (本地=${local_size}B base64=${#b64}B bom=${add_bom})" | tee -a "$log_file"

  run_ssh "powershell -NoProfile -Command Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue" >> "$log_file" 2>&1 || true

  idx=0
  total=${#b64}
  blocks=0
  while [ "$idx" -lt "$total" ]; do
    part="${b64:$idx:$chunk_size}"
    [ -n "$part" ] || break
    if ! run_ssh "powershell -NoProfile -Command [IO.File]::AppendAllText('${tmp_b64}','${part}')" >> "$log_file" 2>&1; then
      sleep 2
      if ! run_ssh "powershell -NoProfile -Command [IO.File]::AppendAllText('${tmp_b64}','${part}')" >> "$log_file" 2>&1; then
        echo "::error title=分块传输失败::$remote_path offset=$idx" | tee -a "$log_file"
        return 1
      fi
    fi
    idx=$(( idx + chunk_size ))
    blocks=$(( blocks + 1 ))
  done

  if [ "$add_bom" = "yes" ]; then
    ps_script="\$b=[IO.File]::ReadAllText('${tmp_b64}'); \$raw=[Convert]::FromBase64String(\$b); \$bom=[byte[]](0xEF,0xBB,0xBF); [IO.File]::WriteAllBytes('${remote_path}',\$bom+\$raw); Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue; \$disk=[IO.File]::ReadAllBytes('${remote_path}'); \$bomOk=(\$disk.Length -ge 3 -and \$disk[0] -eq 239 -and \$disk[1] -eq 187 -and \$disk[2] -eq 191); \$sha=[BitConverter]::ToString(([Security.Cryptography.SHA256]::Create()).ComputeHash(\$disk,3,\$disk.Length-3)).Replace('-',''); Write-Output ('UPLOAD_OK size=' + \$disk.Length + ' bom=' + \$bomOk + ' sha256=' + \$sha)"
  else
    ps_script="\$b=[IO.File]::ReadAllText('${tmp_b64}'); \$raw=[Convert]::FromBase64String(\$b); [IO.File]::WriteAllBytes('${remote_path}',\$raw); Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue; \$disk=[IO.File]::ReadAllBytes('${remote_path}'); \$sha=[BitConverter]::ToString(([Security.Cryptography.SHA256]::Create()).ComputeHash(\$disk)).Replace('-',''); Write-Output ('UPLOAD_OK size=' + \$disk.Length + ' bom=na sha256=' + \$sha)"
  fi
  ps_enc=$(printf '%s' "$ps_script" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)

  out_line=$(run_ssh "powershell -NoProfile -EncodedCommand $ps_enc" 2>>"$log_file" | tr -d '\r' | grep '^UPLOAD_OK ' | tail -n 1)
  echo "  $out_line" | tee -a "$log_file"
  [ -n "$out_line" ] || { echo "::error title=落盘校验失败::$remote_path 未返回 UPLOAD_OK" | tee -a "$log_file"; return 1; }

  remote_size=$(printf '%s\n' "$out_line" | sed -n 's/.*size=\([0-9]*\).*/\1/p')
  remote_sha=$(printf '%s\n' "$out_line" | sed -n 's/.*sha256=\([0-9A-Fa-f]*\).*/\1/p' | tr '[:lower:]' '[:upper:]')
  bom_status=$(printf '%s\n' "$out_line" | sed -n 's/.*bom=\([^ ]*\).*/\1/p')

  if [ "$add_bom" = "yes" ]; then
    [ "$bom_status" = "True" ] || { echo "::error title=UTF-8 BOM 校验失败::$remote_path (bom=$bom_status)" | tee -a "$log_file"; return 1; }
    expect_size=$(( local_size + 3 ))
    [ "${remote_size:-0}" = "$expect_size" ] || { echo "::error title=脚本大小不符::$remote_path 实际=${remote_size:-?} 期望=$expect_size" | tee -a "$log_file"; return 1; }
  else
    [ "${remote_size:-0}" = "$local_size" ] || { echo "::error title=二进制大小不符::$remote_path 实际=${remote_size:-?} 期望=$local_size" | tee -a "$log_file"; return 1; }
  fi
  echo "  SHA-256 本地=$local_sha 客机=${remote_sha:-?}" | tee -a "$log_file"
  [ "${remote_sha:-}" = "$local_sha" ] || { echo "::error title=SHA-256 校验失败::$remote_path" | tee -a "$log_file"; return 1; }
  echo "  完成 $(basename "$local_file")（$blocks 块）" | tee -a "$log_file"
}

case "$PHASE" in
# ─────────────────────────────────────────────────────────────────────────────
check-cache)
  IMG="$CACHE_DIR/guest.qcow2"
  [ -f "$IMG" ] || { echo '::error title=cache 缺少镜像::build-guest-image 应已写入 guest.qcow2'; exit 1; }
  SIZE=$(stat -c %s "$IMG")
  [ "$SIZE" -ge 1000000000 ] || { echo "::error title=镜像体积异常::只有 $SIZE 字节"; exit 1; }
  for f in "$CACHE_DIR/windows.rom" "$CACHE_DIR/windows.vars"; do
    [ -f "$f" ] || { echo "::error title=缺少 UEFI 状态文件::$f"; exit 1; }
  done
  NSTATE=$(find "$CACHE_DIR" -maxdepth 1 -name 'windows.*' | wc -l)
  [ "$NSTATE" -ge 3 ] || { echo "::error title=状态文件不足::只有 $NSTATE 个 windows.*"; exit 1; }
  [ -f "$CACHE_DIR/guest-key" ] || { echo '::error title=缺少客机 SSH 私钥::guest-cache/guest-key 不存在'; exit 1; }
  cp "$CACHE_DIR/guest-key" "$KEY"
  chmod 600 "$KEY"
  ssh-keygen -l -f "$KEY" >/dev/null
  [ -f "$LOCAL_PURGE_EXE" ] || { echo "::error title=缺少最新 purge-tests.exe::$LOCAL_PURGE_EXE 不存在"; exit 1; }
  say "缓存与本地 purge-tests.exe 均就绪（镜像=${SIZE}B，状态文件=${NSTATE}，purge-tests=$(stat -c %s "$LOCAL_PURGE_EXE")B）"
  ;;

# ─────────────────────────────────────────────────────────────────────────────
kvm-qemu)
  [ -e /dev/kvm ] || { echo '::error title=无 /dev/kvm::托管 runner 未提供 KVM'; exit 1; }
  if ! { [ -r /dev/kvm ] && [ -w /dev/kvm ]; }; then
    sudo chmod 666 /dev/kvm
  fi
  if ! { [ -r /dev/kvm ] && [ -w /dev/kvm ]; }; then
    echo '::error title=KVM 不可读写::提权失败'
    exit 1
  fi
  if ! command -v qemu-system-x86_64 >/dev/null 2>&1 || ! command -v qemu-img >/dev/null 2>&1; then
    sudo apt-get update -qq
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq qemu-system-x86 qemu-utils
  fi
  qemu-system-x86_64 -accel help 2>/dev/null | grep -qx 'kvm' || {
    echo '::error title=QEMU 无 kvm 加速器::拒绝退回 TCG'
    exit 1
  }
  say 'KVM 与 QEMU 加速均就绪'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
check-wiring)
  FAIL=0
  for f in scripts/vm/run-shutdown-destruct.ps1 scripts/vm/assert-clean.ps1 \
           scripts/vm/qemu-guest-destruct.ps1 \
           windows/native-source/tests/purge-tests.c \
           windows/native-source/build-windows.ps1; do
    if [ -f "$f" ]; then say "OK   $f"; else say "MISS $f"; FAIL=1; fi
  done
  for token in CX_PURGE_TEST_STAGE CX_PURGE_TEST_TARGET cxplus-purge-; do
    n=$(grep -rlF "$token" scripts/vm windows/native-source 2>/dev/null | wc -l)
    say "TOKEN=$token FILES=$n"
    [ "$n" -gt 0 ] || FAIL=1
  done
  if command -v pwsh >/dev/null 2>&1; then
    pwsh -NoProfile -Command '
      $bad = 0
      foreach ($f in @("scripts/vm/run-shutdown-destruct.ps1", "scripts/vm/assert-clean.ps1", "scripts/vm/qemu-guest-destruct.ps1")) {
        $tokens = $null; $errors = $null
        [void][System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path $f).Path, [ref]$tokens, [ref]$errors)
        if ($errors.Count -gt 0) { $bad++; Write-Output ("PARSE_FAIL " + $f + " : " + ($errors[0].Message)) }
        else { Write-Output ("PARSE_OK " + $f) }
      }
      if ($bad -gt 0) { exit 1 }
    ' || FAIL=1
  else
    say 'PWSH_MISSING=yes'
    FAIL=1
  fi
  [ "$FAIL" -eq 0 ] || { echo '::error title=接线检查失败::见上方 MISS/PARSE_FAIL'; exit 1; }
  ;;

# ─────────────────────────────────────────────────────────────────────────────
boot)
  mkdir -p "$SNAP" "$RUN_STORAGE"
  DIAG="$SNAP/boot-diag.txt"
  : > "$DIAG"
  rm -rf "${RUN_STORAGE:?}"/*
  # 释放未用大型预装目录并直接移动缓存镜像，避免托管 runner 13 GiB 默认余量在客机启动写盘时耗尽。
  AVAIL_GB=$(df -BG --output=avail "$RUNNER_TEMP" | tail -n 1 | tr -dc '0-9')
  if [ "${AVAIL_GB:-0}" -lt 15 ]; then
    sudo rm -rf /usr/share/dotnet /usr/local/lib/android /opt/ghc /opt/hostedtoolcache/CodeQL || true
  fi
  mv "$CACHE_DIR/guest.qcow2" "$RUN_STORAGE/data.qcow2"
  for f in "$CACHE_DIR"/windows.*; do
    [ -e "$f" ] || continue
    cp -a "$f" "$RUN_STORAGE/"
  done
  ls -la "$RUN_STORAGE" | tee -a "$DIAG"

  docker rm -f cxdestruct >/dev/null 2>&1 || true
  docker run -d --name cxdestruct \
    --device=/dev/kvm \
    --cap-add=NET_ADMIN \
    --cap-add=NET_RAW \
    -e VERSION=2022 \
    -e DISK_FMT=qcow2 \
    -e DISK_SIZE=32G \
    -e USERNAME="$GUEST_USER" \
    -e PASSWORD="$GUEST_PASSWORD" \
    -p "127.0.0.1:${SSH_PORT}:22" \
    -v "$RUN_STORAGE:/storage" \
    docker.io/dockurr/windows:latest >> "$DIAG" 2>&1

  START=$(date +%s)
  READY=no
  ATTEMPT=0
  set +e
  while [ $(( $(date +%s) - START )) -lt "$BOOT_TIMEOUT" ]; do
    ATTEMPT=$(( ATTEMPT + 1 ))
    if ! docker ps --filter name=cxdestruct --format '{{.Names}}' | grep -q cxdestruct; then
      echo "attempt=$ATTEMPT container-EXITED" | tee -a "$DIAG"
      docker logs cxdestruct 2>&1 | tail -40 | tee -a "$DIAG" || true
      break
    fi
    if timeout 25 bash -c 'exec ssh "$@"' _ $(ssh_opts) -vv "$USER_HOST" 'exit' >/dev/null 2>"$SNAP/ssh-boot-$ATTEMPT.log"; then
      READY=yes
      echo "attempt=$ATTEMPT t=$(( $(date +%s) - START ))s SSH-READY" | tee -a "$DIAG"
      break
    fi
    sleep 10
  done
  set -e
  docker logs cxdestruct > "$SNAP/docker-destruct.log" 2>&1 || true
  [ "$READY" = yes ] || { echo "::error title=Windows 客机 SSH 启动超时::attempts=$ATTEMPT"; exit 1; }
  ;;

# ─────────────────────────────────────────────────────────────────────────────
deploy)
  mkdir -p "$SNAP"
  DEPLOY_LOG="$SNAP/deploy.txt"
  : > "$DEPLOY_LOG"

  run_ssh 'powershell -NoProfile -Command "New-Item -ItemType Directory -Force -Path C:\cx\scripts\vm, C:\cx\evidence, C:\cx\work, C:\cx\native | Out-Null; Test-Path C:\cx\scripts\vm"' >> "$DEPLOY_LOG" 2>&1

  for f in scripts/vm/qemu-guest-destruct.ps1 scripts/vm/run-shutdown-destruct.ps1 scripts/vm/assert-clean.ps1; do
    upload_base64_file "$f" "C:/cx/scripts/vm/$(basename "$f")" "yes" "$DEPLOY_LOG"
  done

  # 每次运行都把本次提交新编译的 purge-tests.exe 覆盖进客机并校验 SHA-256，防止测到缓存旧版。
  upload_base64_file "$LOCAL_PURGE_EXE" "$GUEST_PURGE_EXE" "no" "$DEPLOY_LOG"

  COUNT=$(run_ssh 'powershell -NoProfile -Command "(Get-ChildItem C:\cx\scripts\vm -Filter *.ps1).Count"' 2>/dev/null | tr -d '\r\n ')
  [ "${COUNT:-0}" = "3" ] || { echo "::error title=客机脚本数量不对::期望 3 实际 ${COUNT:-?}"; exit 1; }
  say '已部署 3 个脚本与最新 purge-tests.exe'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
register)
  mkdir -p "$SNAP"
  REG_LOG="$SNAP/register-stage.txt"
  : > "$REG_LOG"

  PREEXE=$(run_ssh "powershell -NoProfile -Command (Test-Path -LiteralPath '${GUEST_PURGE_EXE}').ToString()" 2>/dev/null | tr -d '\r\n ')
  [ "${PREEXE:-False}" = "True" ] || { echo "::error title=客机缺少 purge-tests.exe::$GUEST_PURGE_EXE"; exit 1; }

  SYNTAX_PS='$errs=@(); $null=[System.Management.Automation.PSParser]::Tokenize([IO.File]::ReadAllText("C:/cx/scripts/vm/qemu-guest-destruct.ps1"), [ref]$errs); if ($errs.Count -gt 0) { Write-Output ("SYNTAX-ERR count=" + $errs.Count); exit 3 } else { Write-Output "SYNTAX-OK" }'
  SYNTAX_ENC=$(printf '%s' "$SYNTAX_PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  SYNTAX_OUT=$(run_ssh "powershell -NoProfile -EncodedCommand $SYNTAX_ENC" 2>&1 | tr -d '\r')
  echo "$SYNTAX_OUT" | tee -a "$REG_LOG"
  case "$SYNTAX_OUT" in
    *SYNTAX-OK*) ;;
    *) echo "::error title=登记脚本语法错误::$SYNTAX_OUT"; exit 1 ;;
  esac

  RC=0
  set +e
  run_ssh "powershell -NoProfile -ExecutionPolicy Bypass -File C:/cx/scripts/vm/qemu-guest-destruct.ps1 -Phase register -PurgeExe ${GUEST_PURGE_EXE}" 2>&1 | tee -a "$REG_LOG"
  RC=${PIPESTATUS[0]}
  set -e
  echo "register exit code = $RC" | tee -a "$REG_LOG"

  EVID_PS='if (Test-Path "C:/cx/evidence") { Get-ChildItem "C:/cx/evidence" | ForEach-Object { Write-Output ("--- " + $_.Name + " (" + $_.Length + " B) ---"); Get-Content $_.FullName } } else { Write-Output "MISSING C:/cx/evidence" }'
  EVID_ENC=$(printf '%s' "$EVID_PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  run_ssh "powershell -NoProfile -EncodedCommand $EVID_ENC" >> "$REG_LOG" 2>&1 || true

  REG_PROBLEMS=$(grep -c '^problem: ' "$REG_LOG" 2>/dev/null || true)
  REG_PROBLEMS=${REG_PROBLEMS:-0}
  REG_AFTER=$(grep -oE 'registeredAfter=[^ ]*' "$REG_LOG" 2>/dev/null | head -1 | cut -d= -f2- | tr -d '\r\n ')
  printf '%s\n' "${REG_AFTER:-}" > "$SNAP/registered-after.txt"
  echo "register problems=$REG_PROBLEMS registeredAfter=[${REG_AFTER:-}]" | tee -a "$REG_LOG"

  [ "$RC" -eq 0 ] || { echo "::error title=登记阶段失败::exit=$RC"; exit 1; }
  [ "$REG_PROBLEMS" -eq 0 ] || { echo "::error title=登记阶段报告 problem::$REG_PROBLEMS 项"; exit 1; }
  [ -n "${REG_AFTER:-}" ] || { echo '::error title=登记阶段未写出 registeredAfter::无法构成后续配对 teardown 判据'; exit 1; }
  ;;

# ─────────────────────────────────────────────────────────────────────────────
reboot)
  mkdir -p "$SNAP"
  REBOOT_LOG="$SNAP/reboot-stage.txt"
  : > "$REBOOT_LOG"

  BOOT_BEFORE=$(run_ssh 'powershell -NoProfile -Command "(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString(\"o\")"' 2>/dev/null | tr -d '\r\n ')
  [ -n "$BOOT_BEFORE" ] || { echo '::error title=无法读取重启前 LastBootUpTime::客机 SSH 异常'; exit 1; }
  echo "BOOT_BEFORE=$BOOT_BEFORE" | tee -a "$REBOOT_LOG"

  echo '在客机内发起真实重启（shutdown /r /f /t 5）' | tee -a "$REBOOT_LOG"
  run_ssh 'shutdown /r /f /t 5' >> "$REBOOT_LOG" 2>&1 || true
  sleep 20

  START=$(date +%s)
  READY=no
  BOOT_AFTER=''
  set +e
  while [ $(( $(date +%s) - START )) -lt "$BOOT_TIMEOUT" ]; do
    CAND=$(timeout 45 bash -c 'exec ssh "$@"' _ $(ssh_opts) "$USER_HOST" \
      'powershell -NoProfile -Command "(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString(\"o\")"' 2>/dev/null | tr -d '\r\n ')
    if [ -n "$CAND" ] && [ "$CAND" != "$BOOT_BEFORE" ]; then
      BOOT_AFTER="$CAND"
      READY=yes
      break
    fi
    sleep 10
  done
  set -e

  echo "BOOT_AFTER=${BOOT_AFTER:-missing} REBOOT_READY=$READY ELAPSED=$(( $(date +%s) - START ))s" | tee -a "$REBOOT_LOG"
  [ "$READY" = yes ] || { echo '::error title=Windows 客机重启后未回连或 LastBootUpTime 未变化::详见 reboot-stage.txt'; exit 1; }

  # 留出 30 秒让 Windows AutoLogon 与 HKCU RunOnce 完整跑完
  sleep 30
  ;;

# ─────────────────────────────────────────────────────────────────────────────
replay)
  mkdir -p "$SNAP"
  REPLAY_LOG="$SNAP/replay-stage.txt"
  : > "$REPLAY_LOG"

  SYNTAX_PS='$errs=@(); $null=[System.Management.Automation.PSParser]::Tokenize([IO.File]::ReadAllText("C:/cx/scripts/vm/qemu-guest-destruct.ps1"), [ref]$errs); if ($errs.Count -gt 0) { Write-Output ("SYNTAX-ERR count=" + $errs.Count); exit 3 } else { Write-Output "SYNTAX-OK" }'
  SYNTAX_ENC=$(printf '%s' "$SYNTAX_PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  SYNTAX_OUT=$(run_ssh "powershell -NoProfile -EncodedCommand $SYNTAX_ENC" 2>&1 | tr -d '\r')
  echo "$SYNTAX_OUT" | tee -a "$REPLAY_LOG"
  case "$SYNTAX_OUT" in
    *SYNTAX-OK*) ;;
    *) echo "::error title=重放脚本语法错误::$SYNTAX_OUT"; exit 1 ;;
  esac

  EVID_PS='if (Test-Path "C:/cx/evidence") { Get-ChildItem "C:/cx/evidence" | ForEach-Object { Write-Output ("--- " + $_.Name + " (" + $_.Length + " B) ---"); Get-Content $_.FullName } } else { Write-Output "MISSING C:/cx/evidence" }'
  EVID_ENC=$(printf '%s' "$EVID_PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  run_ssh "powershell -NoProfile -EncodedCommand $EVID_ENC" >> "$REPLAY_LOG" 2>&1 || true

  REPLAY_RC=0
  set +e
  run_ssh "powershell -NoProfile -ExecutionPolicy Bypass -File C:/cx/scripts/vm/qemu-guest-destruct.ps1 -Phase replay -PurgeExe ${GUEST_PURGE_EXE}" 2>&1 | tee -a "$REPLAY_LOG"
  REPLAY_RC=${PIPESTATUS[0]}

  CLEAN_RC=0
  run_ssh 'powershell -NoProfile -ExecutionPolicy Bypass -File C:/cx/scripts/vm/assert-clean.ps1 -Stage teardown' 2>&1 | tee -a "$REPLAY_LOG"
  CLEAN_RC=${PIPESTATUS[0]}
  set -e

  echo "REPLAY_EXIT_CODE=$REPLAY_RC TEARDOWN_ASSERT_EXIT_CODE=$CLEAN_RC" | tee -a "$REPLAY_LOG"

  REG_AFTER=$(tr -d '\r\n ' < "$SNAP/registered-after.txt" 2>/dev/null || true)
  if [ -z "$REG_AFTER" ]; then
    REG_AFTER=$(grep -oE 'registeredAfter=[^ ]*' "$REPLAY_LOG" 2>/dev/null | head -1 | cut -d= -f2- | tr -d '\r\n ')
  fi
  echo "teardown 配对判据：registeredAfter=[${REG_AFTER:-}]" | tee -a "$REPLAY_LOG"
  if [ -z "${REG_AFTER:-}" ]; then
    echo '::error title=teardown 无配对起点::登记阶段 registeredAfter 为空' | tee -a "$REPLAY_LOG"
    CLEAN_RC=1
  fi

  run_ssh "powershell -NoProfile -EncodedCommand $EVID_ENC" >> "$REPLAY_LOG" 2>&1 || true

  REPLAY_PROBLEMS=$(grep -c '^problem: ' "$REPLAY_LOG" 2>/dev/null || true)
  REPLAY_PROBLEMS=${REPLAY_PROBLEMS:-0}
  echo "replay problems=$REPLAY_PROBLEMS" | tee -a "$REPLAY_LOG"

  [ "$CLEAN_RC" -eq 0 ] || echo "::error title=自毁残留::teardown 断言失败 exit=$CLEAN_RC"
  [ "$REPLAY_RC" -eq 0 ] || echo "::error title=重放失败::replay 退出码 $REPLAY_RC"
  [ "$REPLAY_PROBLEMS" -eq 0 ] || echo "::error title=重放报告 problem::$REPLAY_PROBLEMS 项"

  if [ "$CLEAN_RC" -ne 0 ] || [ "$REPLAY_RC" -ne 0 ] || [ "$REPLAY_PROBLEMS" -ne 0 ]; then
    exit 1
  fi
  say 'Windows 客机真实重启自毁与配对 teardown 全部通过'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
teardown)
  set +e
  if docker ps -a --filter name=cxdestruct --format '{{.Names}}' 2>/dev/null | grep -q cxdestruct; then
    docker stop -t 10 cxdestruct >/dev/null 2>&1 || true
    docker rm -f cxdestruct >/dev/null 2>&1 || true
  fi
  rm -f "$KEY"
  say '客机容器与临时私钥已清理'
  exit 0
  ;;
esac
