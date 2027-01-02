#!/usr/bin/env bash
# 托管 Ubuntu + KVM + dockurr/windows + QEMU usb-redir：
# 在真实 Windows Server 2022 客机中挂接虚拟 CH552 复合 USB HID 设备（VID=1209 PID=C55D），
# 端到端验证：
#   1. CH552 芯片唯一 ID（8 位十六进制 SN）在 Windows PnP Stage 0 与生产 C 代码 aux-device-sn.c 均可准确采集；
#   2. CH552 Vendor WebHID (UsagePage 0xFF52 / Usage 0x02) 双向 Protocol v3 读写配置与名称正常；
#   3. CH552 Boot Keyboard (MI_00) 经 Windows 原生 hidusb/kbdhid 驱动真实键入并校验设备来源与 CapsLock LED 往返；
#   4. 首步采集后立即热拔出 CH552，内存与跨 UAC/子进程参数透传仍不丢失 SN，且新进程能感知设备已移除。

set -euo pipefail

PHASE=""
while [ $# -gt 0 ]; do
  case "$1" in
    --phase) PHASE="${2:-}"; shift 2 ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "未知参数: $1" >&2; exit 2 ;;
  esac
done
[ -n "$PHASE" ] || { echo '缺少 --phase' >&2; exit 2; }

case "$PHASE" in
  check-cache|kvm-qemu|check-wiring|boot|deploy|verify-sn|verify-vendor-hid|verify-keyboard-hid|verify-unplug-persist|teardown) ;;
  *) echo "未知 phase: $PHASE" >&2; exit 2 ;;
esac

[ -n "${RUNNER_TEMP:-}" ] || { echo 'RUNNER_TEMP 未设置' >&2; exit 2; }
[ -n "${GITHUB_WORKSPACE:-}" ] || { echo 'GITHUB_WORKSPACE 未设置' >&2; exit 2; }

CACHE_DIR="$GITHUB_WORKSPACE/guest-cache"
SNAP="$RUNNER_TEMP/ch552-guest-snapshot"
KEY="$RUNNER_TEMP/ch552-guest-ssh-key"
RUN_STORAGE="$RUNNER_TEMP/ch552-guest/run-storage"
EMU_SOCK="$RUN_STORAGE/ch552-usbredir.sock"
EMU_PID_FILE="$SNAP/ch552-emu.pid"
EMU_LOG="$SNAP/ch552-emu.log"
EMU_CTRL_PORT="${CX_CH552_CTRL_PORT:-18552}"
CONTAINER_NAME="${CX_CH552_CONTAINER:-cxch552}"
SSH_PORT="${CX_CH552_HOSTFWD_SSH:-2224}"
GUEST_USER="${CX_QEMU_GUEST_SSH_USER:-runner}"
GUEST_PASSWORD="${CX_QEMU_GUEST_PASSWORD:-Cx-Guest-2026!}"
EXPECTED_SN="${CX_CH552_TEST_SN:-1A2B3C4D}"
EXPECTED_KBD_TEXT="${CX_CH552_TEST_KBD_TEXT:-Ch552_Hid-OK!1A2B3C4D}"
GUEST_PROBE_EXE="${CX_CH552_GUEST_PROBE_EXE:-C:/cx/native/ch552-hid-probe.exe}"
LOCAL_PROBE_EXE="${CX_LOCAL_CH552_PROBE_EXE:-$GITHUB_WORKSPACE/windows/native-build/bin/ch552-hid-probe.exe}"
BOOT_TIMEOUT="${CX_QEMU_BOOT_TIMEOUT_SEC:-900}"
USER_HOST="${GUEST_USER}@127.0.0.1"

say() { echo "[win-guest-ch552] $*"; }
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
  timeout 60 ssh -n "${opts[@]}" "$USER_HOST" "$@"
}

run_ssh_retry() {
  local attempt rc=0
  for attempt in 1 2 3 4; do
    set +e
    run_ssh "$@"
    rc=$?
    set -e
    if [ "$rc" -ne 255 ] && [ "$rc" -ne 124 ]; then
      return "$rc"
    fi
    sleep 3
  done
  return "$rc"
}

emu_http() {
  local method="$1" path="$2" body="${3:-}"
  if [ -n "$body" ]; then
    curl -fsS -X "$method" -H 'Content-Type: application/json' -d "$body" "http://127.0.0.1:${EMU_CTRL_PORT}${path}"
  else
    curl -fsS -X "$method" "http://127.0.0.1:${EMU_CTRL_PORT}${path}"
  fi
}

upload_base64_file() {
  local local_file="$1" remote_path="$2" add_bom="$3" log_file="$4"
  local src_file="$local_file" tmp_nobom=""
  local b64 local_size local_sha tmp_b64 idx total blocks part chunk_size=5120
  local ps_script ps_enc out_line remote_size remote_sha bom_status expect_size attempt
  if [ "$add_bom" = "yes" ] && [ "$(head -c 3 "$local_file" | od -An -tx1 | tr -d ' \n')" = "efbbbf" ]; then
    tmp_nobom=$(mktemp)
    tail -c +4 "$local_file" > "$tmp_nobom"
    src_file="$tmp_nobom"
  fi
  b64=$(base64 -w0 "$src_file")
  local_size=$(stat -c %s "$src_file")
  local_sha=$(sha256sum "$src_file" | awk '{print toupper($1)}')
  [ -z "$tmp_nobom" ] || rm -f "$tmp_nobom"
  tmp_b64="${remote_path}.b64"
  echo "  传输 $(basename "$local_file") -> $remote_path (本地=${local_size}B base64=${#b64}B bom=${add_bom})" | tee -a "$log_file"

  run_ssh_retry "powershell -NoProfile -NonInteractive -InputFormat None -Command Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue" >> "$log_file" 2>&1 || true

  idx=0
  total=${#b64}
  blocks=0
  while [ "$idx" -lt "$total" ]; do
    part="${b64:$idx:$chunk_size}"
    [ -n "$part" ] || break
    if ! run_ssh_retry "powershell -NoProfile -NonInteractive -InputFormat None -Command [IO.File]::AppendAllText('${tmp_b64}','${part}')" >> "$log_file" 2>&1; then
      echo "::error title=分块传输失败::$remote_path offset=$idx" | tee -a "$log_file"
      return 1
    fi
    idx=$(( idx + chunk_size ))
    blocks=$(( blocks + 1 ))
    sleep 0.5
  done

  if [ "$add_bom" = "yes" ]; then
    ps_script="\$b=[IO.File]::ReadAllText('${tmp_b64}'); \$raw=[Convert]::FromBase64String(\$b); \$bom=[byte[]](0xEF,0xBB,0xBF); [IO.File]::WriteAllBytes('${remote_path}',\$bom+\$raw); Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue; \$disk=[IO.File]::ReadAllBytes('${remote_path}'); \$bomOk=(\$disk.Length -ge 3 -and \$disk[0] -eq 239 -and \$disk[1] -eq 187 -and \$disk[2] -eq 191); \$sha=[BitConverter]::ToString(([Security.Cryptography.SHA256]::Create()).ComputeHash(\$disk,3,\$disk.Length-3)).Replace('-',''); Write-Output ('UPLOAD_OK size=' + \$disk.Length + ' bom=' + \$bomOk + ' sha256=' + \$sha)"
  else
    ps_script="\$b=[IO.File]::ReadAllText('${tmp_b64}'); \$raw=[Convert]::FromBase64String(\$b); [IO.File]::WriteAllBytes('${remote_path}',\$raw); Remove-Item -LiteralPath '${tmp_b64}' -ErrorAction SilentlyContinue; \$disk=[IO.File]::ReadAllBytes('${remote_path}'); \$sha=[BitConverter]::ToString(([Security.Cryptography.SHA256]::Create()).ComputeHash(\$disk)).Replace('-',''); Write-Output ('UPLOAD_OK size=' + \$disk.Length + ' bom=na sha256=' + \$sha)"
  fi
  ps_enc=$(printf '%s' "$ps_script" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)

  out_line=""
  for attempt in 1 2 3 4; do
    set +e
    out_line=$(run_ssh "powershell -NoProfile -NonInteractive -InputFormat None -EncodedCommand $ps_enc" 2>>"$log_file" | tr -d '\r' | grep '^UPLOAD_OK ' | tail -n 1)
    set -e
    if [ -n "$out_line" ]; then
      break
    fi
    echo "  解码校验重试 attempt=$attempt ($remote_path)" | tee -a "$log_file"
    sleep 3
  done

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

run_guest_phase() {
  local gphase="$1" log_file="$2"
  local rc=0 problems=0 attempt ps_cmd ps_enc safe_text opts=()
  mapfile -t opts < <(ssh_opts)
  safe_text=${EXPECTED_KBD_TEXT//\'/\'\'}
  ps_cmd="\$ErrorActionPreference='Stop'; & 'C:/cx/scripts/vm/qemu-guest-ch552.ps1' -Phase '${gphase}' -ExpectedSn '${EXPECTED_SN}' -ExpectedText '${safe_text}' -ProbeExe '${GUEST_PROBE_EXE}'; if (-not \$?) { exit 1 }; exit \$LASTEXITCODE"
  ps_enc=$(printf '%s' "$ps_cmd" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  for attempt in 1 2 3; do
    set +e
    timeout 180 ssh -n "${opts[@]}" "$USER_HOST" "powershell -NoProfile -NonInteractive -InputFormat None -ExecutionPolicy Bypass -EncodedCommand ${ps_enc}" 2>&1 | tee -a "$log_file"
    rc=${PIPESTATUS[0]}
    set -e
    if [ "$rc" -ne 255 ] && [ "$rc" -ne 124 ]; then
      break
    fi
    echo "  SSH 连接断开 (rc=255)，重试 guest phase=${gphase} attempt=${attempt}" | tee -a "$log_file"
    sleep 3
  done
  problems=$(grep -c '^problem: ' "$log_file" 2>/dev/null || true)
  problems=${problems:-0}
  echo "guest phase=${gphase} exit=${rc} problems=${problems}" | tee -a "$log_file"
  [ "$rc" -eq 0 ] || { echo "::error title=CH552 客机阶段 ${gphase} 失败::exit=$rc"; return 1; }
  [ "$problems" -eq 0 ] || { echo "::error title=CH552 客机阶段 ${gphase} 报告 problem::$problems 项"; return 1; }
  tr -d '\r' < "$log_file" | grep -qx "GUEST_PHASE_OK=${gphase}" || { echo "::error title=CH552 客机阶段 ${gphase} 缺少完成标记::未见到 GUEST_PHASE_OK=${gphase}"; return 1; }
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
  [ -f "$LOCAL_PROBE_EXE" ] || { echo "::error title=缺少最新 ch552-hid-probe.exe::$LOCAL_PROBE_EXE 不存在"; exit 1; }
  say "缓存与本地 ch552-hid-probe.exe 均就绪（镜像=${SIZE}B，状态文件=${NSTATE}，probe=$(stat -c %s "$LOCAL_PROBE_EXE")B）"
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
  say 'KVM 设备可读写，准备启动 dockurr/windows + QEMU usb-redir'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
check-wiring)
  FAIL=0
  for f in scripts/ci/ch552-usbredir-emu.py scripts/ci/ch552-usbredir-emu.test.py \
           scripts/vm/qemu-guest-ch552.ps1 \
           windows/native-source/aux-device-sn.c \
           windows/native-source/tests/ch552-hid-probe.c; do
    if [ -f "$f" ]; then say "OK   $f"; else say "MISS $f"; FAIL=1; fi
  done
  python3 -B scripts/ci/ch552-usbredir-emu.test.py || FAIL=1
  if command -v pwsh >/dev/null 2>&1; then
    pwsh -NoProfile -Command '
      $tokens = $null; $errors = $null
      [void][System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path "scripts/vm/qemu-guest-ch552.ps1").Path, [ref]$tokens, [ref]$errors)
      if ($errors.Count -gt 0) { Write-Output ("PARSE_FAIL " + $errors[0].Message); exit 1 }
      Write-Output "PARSE_OK scripts/vm/qemu-guest-ch552.ps1"
    ' || FAIL=1
  else
    say 'PWSH_MISSING=yes'
    FAIL=1
  fi
  [ "$FAIL" -eq 0 ] || { echo '::error title=CH552 接线检查失败::见上方输出'; exit 1; }
  ;;

# ─────────────────────────────────────────────────────────────────────────────
boot)
  mkdir -p "$SNAP" "$RUN_STORAGE"
  DIAG="$SNAP/boot-diag.txt"
  : > "$DIAG"
  rm -rf "${RUN_STORAGE:?}"/*
  AVAIL_GB=$(df -BG --output=avail "$RUNNER_TEMP" | tail -n 1 | tr -dc '0-9')
  if [ "${AVAIL_GB:-0}" -lt 15 ]; then
    sudo rm -rf /usr/share/dotnet /usr/local/lib/android /opt/ghc /opt/hostedtoolcache/CodeQL || true
  fi
  mv "$CACHE_DIR/guest.qcow2" "$RUN_STORAGE/data.qcow2"
  for f in "$CACHE_DIR"/windows.*; do
    [ -e "$f" ] || continue
    cp -a "$f" "$RUN_STORAGE/"
  done

  # 启动虚拟 CH552 usbredir USB 设备服务端（套接字位于挂载的 /storage 内，供容器内 QEMU 直连）
  nohup python3 -B scripts/ci/ch552-usbredir-emu.py \
    --socket "$EMU_SOCK" \
    --control-port "$EMU_CTRL_PORT" \
    --serial "$EXPECTED_SN" \
    --log "$EMU_LOG" >/dev/null 2>&1 &
  EMU_PID=$!
  echo "$EMU_PID" > "$EMU_PID_FILE"

  for _ in $(seq 1 50); do
    if [ -S "$EMU_SOCK" ] && curl -fsS "http://127.0.0.1:${EMU_CTRL_PORT}/status" >/dev/null 2>&1; then
      break
    fi
    sleep 0.2
  done
  [ -S "$EMU_SOCK" ] || { echo "::error title=虚拟 CH552 套接字未就绪::$EMU_SOCK"; cat "$EMU_LOG" || true; exit 1; }
  say "虚拟 CH552 usbredir 服务端已就绪 (pid=$EMU_PID sn=$EXPECTED_SN ctrl=$EMU_CTRL_PORT)"

  docker rm -f "$CONTAINER_NAME" >/dev/null 2>&1 || true
  docker run -d --name "$CONTAINER_NAME" \
    --device=/dev/kvm \
    --cap-add=NET_ADMIN \
    --cap-add=NET_RAW \
    -e VERSION=2022 \
    -e DISK_FMT=qcow2 \
    -e DISK_SIZE=32G \
    -e USERNAME="$GUEST_USER" \
    -e PASSWORD="$GUEST_PASSWORD" \
    -e ARGUMENTS="-chardev socket,id=ch552redir,path=/storage/ch552-usbredir.sock,server=off,reconnect-ms=1000 -device usb-redir,chardev=ch552redir,bus=xhci.0,id=usb-ch552,msos-desc=off" \
    -p "127.0.0.1:${SSH_PORT}:22" \
    -v "$RUN_STORAGE:/storage" \
    docker.io/dockurr/windows:latest >> "$DIAG" 2>&1

  START=$(date +%s)
  READY=no
  ATTEMPT=0
  set +e
  while [ $(( $(date +%s) - START )) -lt "$BOOT_TIMEOUT" ]; do
    ATTEMPT=$(( ATTEMPT + 1 ))
    if ! docker ps --filter "name=^/${CONTAINER_NAME}$" --format '{{.Names}}' | grep -qx "$CONTAINER_NAME"; then
      echo "attempt=$ATTEMPT container-EXITED" | tee -a "$DIAG"
      docker logs "$CONTAINER_NAME" 2>&1 | tail -50 | tee -a "$DIAG" || true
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
  docker logs "$CONTAINER_NAME" > "$SNAP/docker-ch552.log" 2>&1 || true
  EMU_STATUS=$(emu_http GET /status 2>/dev/null || echo '{"error":"unreachable"}')
  echo "EMU_STATUS_AFTER_BOOT=$EMU_STATUS" | tee -a "$DIAG"
  [ "$READY" = yes ] || { echo "::error title=Windows 客机 SSH 启动超时::attempts=$ATTEMPT"; exit 1; }
  ;;

# ─────────────────────────────────────────────────────────────────────────────
deploy)
  mkdir -p "$SNAP"
  DEPLOY_LOG="$SNAP/deploy.txt"
  : > "$DEPLOY_LOG"

  run_ssh_retry 'powershell -NoProfile -Command "New-Item -ItemType Directory -Force -Path C:\cx\scripts\vm, C:\cx\evidence, C:\cx\work, C:\cx\native | Out-Null; Test-Path C:\cx\scripts\vm"' >> "$DEPLOY_LOG" 2>&1
  upload_base64_file "scripts/vm/qemu-guest-ch552.ps1" "C:/cx/scripts/vm/qemu-guest-ch552.ps1" "yes" "$DEPLOY_LOG"
  SYNTAX_PS='$errs=@(); $null=[System.Management.Automation.PSParser]::Tokenize([IO.File]::ReadAllText("C:/cx/scripts/vm/qemu-guest-ch552.ps1"), [ref]$errs); if ($errs.Count -gt 0) { Write-Output ("SYNTAX-ERR count=" + $errs.Count); exit 3 } else { Write-Output "SYNTAX-OK" }'
  SYNTAX_ENC=$(printf '%s' "$SYNTAX_PS" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)
  SYNTAX_OUT=$(run_ssh_retry "powershell -NoProfile -NonInteractive -InputFormat None -EncodedCommand $SYNTAX_ENC" 2>&1 | tr -d '\r')
  echo "$SYNTAX_OUT" | tee -a "$DEPLOY_LOG"
  case "$SYNTAX_OUT" in
    *SYNTAX-OK*) ;;
    *) echo "::error title=CH552 客机脚本语法错误::$SYNTAX_OUT"; exit 1 ;;
  esac
  upload_base64_file "$LOCAL_PROBE_EXE" "$GUEST_PROBE_EXE" "no" "$DEPLOY_LOG"
  say '已部署 qemu-guest-ch552.ps1 与最新 ch552-hid-probe.exe'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
verify-sn)
  mkdir -p "$SNAP"
  LOG="$SNAP/verify-sn.txt"
  : > "$LOG"
  run_guest_phase "wait-device" "$LOG"

  EMU_STATUS=$(emu_http GET /status)
  echo "EMU_STATUS=$EMU_STATUS" | tee -a "$LOG"
  python3 - "$EMU_STATUS" "$EXPECTED_SN" <<'PY'
import json, sys
st = json.loads(sys.argv[1])
expect = sys.argv[2].upper()
assert st["connected"] and st["attached"], f"emulator not attached: {st}"
assert st["configured"] == 1, f"device not configured by Windows: {st}"
assert st["serial"] == expect, f"serial mismatch: {st}"
assert st["serial_desc_reads"] >= 1, f"Windows never read USB serial descriptor: {st}"
assert st["kbd_report_desc_reads"] >= 1, f"Windows never read HID keyboard report descriptor: {st}"
assert st["vendor_report_desc_reads"] >= 1, f"Windows never read HID vendor report descriptor: {st}"
print("EMU_ENUM_ASSERT=PASS")
PY
  say "CH552 唯一 ID ($EXPECTED_SN) 采集与 Windows 复合 USB HID 枚举验证通过"
  ;;

# ─────────────────────────────────────────────────────────────────────────────
verify-vendor-hid)
  mkdir -p "$SNAP"
  LOG="$SNAP/verify-vendor-hid.txt"
  : > "$LOG"
  run_guest_phase "verify-vendor-hid" "$LOG"

  EMU_STATUS=$(emu_http GET /status)
  echo "EMU_STATUS=$EMU_STATUS" | tee -a "$LOG"
  python3 - "$EMU_STATUS" <<'PY'
import json, sys
st = json.loads(sys.argv[1])
assert st["vendor_rx_count"] >= 8, f"expected >=8 vendor HID v3 packets, got {st['vendor_rx_count']}"
assert st["vendor_tx_count"] >= 8, f"expected >=8 vendor HID v3 replies, got {st['vendor_tx_count']}"
assert st["cfg_valid"] is True and st["cfg_max_uses"] == 3 and st["cfg_rem_uses"] == 3, f"config state mismatch: {st}"
assert st["product"] == "CX-CH552-VM-OK", f"updated product name mismatch: {st}"
print("EMU_VENDOR_HID_ASSERT=PASS")
PY
  say 'CH552 Vendor WebHID (UsagePage 0xFF52) Protocol v3 双向通信验证通过'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
verify-keyboard-hid)
  mkdir -p "$SNAP"
  LOG="$SNAP/verify-keyboard-hid.txt"
  : > "$LOG"

  run_guest_phase "start-kbd-listener" "$LOG"

  # 从宿主触发虚拟 CH552 通过 USB EP 0x81 IN 键入真实 HID 键盘报文（含 CapsLock 切换 + Shift + 大小写数字标点）
  TYPE_BODY=$(python3 - "$EXPECTED_KBD_TEXT" <<'PY'
import json, sys
print(json.dumps({"text": sys.argv[1], "toggle_capslock": True, "key_delay_ms": 25}))
PY
)
  TYPE_RES=$(emu_http POST /type "$TYPE_BODY")
  echo "EMU_TYPE_RES=$TYPE_RES" | tee -a "$LOG"

  run_guest_phase "finish-kbd-listener" "$LOG"

  python3 - "$TYPE_RES" "$EXPECTED_KBD_TEXT" <<'PY'
import json, sys
res = json.loads(sys.argv[1])
text = sys.argv[2]
assert res.get("ok") is True, f"type call failed: {res}"
assert res.get("typed_chars") == len(text), f"typed_chars mismatch: {res}"
assert res.get("led_saw_on") is True, f"Windows kbdhid.sys did not send CapsLock ON LED SET_REPORT: {res}"
assert res.get("led_saw_restore") is True, f"Windows kbdhid.sys did not restore CapsLock OFF LED SET_REPORT: {res}"
print("EMU_KBD_LED_ASSERT=PASS")
PY
  say 'CH552 Boot Keyboard (MI_00) HID 按键输入与 CapsLock LED 双向交互验证通过'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
verify-unplug-persist)
  mkdir -p "$SNAP"
  LOG="$SNAP/verify-unplug-persist.txt"
  : > "$LOG"

  # 1. 在客机启动首步采集进程（此时 CH552 仍在线），等待其确认已采集到 SN
  run_guest_phase "start-unplug-capture" "$LOG"

  # 2. 宿主立刻模拟物理热拔出 CH552
  DISC_RES=$(emu_http POST /disconnect)
  echo "EMU_DISCONNECT_RES=$DISC_RES" | tee -a "$LOG"

  # 3. 客机确认 PnP 已移除 CH552，放行进程并校验拔出后内存/子进程透传仍保留 SN、新进程感知已拔出
  run_guest_phase "finish-unplug-capture" "$LOG"
  say 'CH552 首步采集后立即拔出持久化与跨 UAC 透传验证通过'
  ;;

# ─────────────────────────────────────────────────────────────────────────────
teardown)
  set +e
  if docker ps -a --filter "name=^/${CONTAINER_NAME}$" --format '{{.Names}}' 2>/dev/null | grep -qx "$CONTAINER_NAME"; then
    docker logs "$CONTAINER_NAME" > "$SNAP/docker-ch552-final.log" 2>&1 || true
    docker stop -t 10 "$CONTAINER_NAME" >/dev/null 2>&1 || true
    docker rm -f "$CONTAINER_NAME" >/dev/null 2>&1 || true
  fi
  emu_http POST /shutdown >/dev/null 2>&1 || true
  if [ -f "$EMU_PID_FILE" ]; then
    EMU_PID=$(cat "$EMU_PID_FILE" 2>/dev/null || true)
    if [ -n "${EMU_PID:-}" ]; then
      kill "$EMU_PID" >/dev/null 2>&1 || true
    fi
  fi
  rm -f "$KEY" "$EMU_SOCK"
  say 'CH552 客机容器、虚拟 USB 服务端与临时私钥已清理'
  exit 0
  ;;
esac
