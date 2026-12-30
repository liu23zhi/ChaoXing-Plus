#!/usr/bin/env bash
# Windows 客机镜像与真重启自毁驱动脚本的离线契约自测（秒级，不启动 QEMU/Docker）。
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
IMG_SCRIPT="$ROOT/scripts/ci/qemu-win-guest-image.sh"
DESTRUCT_SCRIPT="$ROOT/scripts/ci/qemu-win-guest-destruct.sh"
VERIFY_PS="$ROOT/scripts/ci/verify-windows-release.ps1"

PASS=0
FAIL=0

ok() { echo "  ✔ $*"; PASS=$((PASS + 1)); }
bad() { echo "  ✘ $*"; FAIL=$((FAIL + 1)); }

assert_exit() {
  local want="$1" label="$2"; shift 2
  set +e
  "$@" >/dev/null 2>&1
  local got=$?
  set -e
  if [ "$got" -eq "$want" ]; then ok "$label (exit=$got)"; else bad "$label (want=$want got=$got)"; fi
}

assert_grep() {
  local file="$1" pat="$2" label="$3"
  if grep -qE "$pat" "$file"; then ok "$label"; else bad "$label (pattern=$pat)"; fi
}

assert_no_grep() {
  local file="$1" pat="$2" label="$3"
  if ! grep -qiE "$pat" "$file"; then ok "$label"; else bad "$label (forbidden=$pat)"; fi
}

echo '=== 1) 语法与纯 ASCII 检查 ==='
assert_exit 0 'qemu-win-guest-image.sh bash -n' bash -n "$IMG_SCRIPT"
assert_exit 0 'qemu-win-guest-destruct.sh bash -n' bash -n "$DESTRUCT_SCRIPT"
assert_exit 0 'verify-windows-release.ps1 纯 ASCII 字节' python3 -c "from pathlib import Path; b=Path('$VERIFY_PS').read_bytes(); assert all(x<=127 for x in b)"

echo '=== 2) 参数校验（缺失/未知 phase 必须返回 2）==='
assert_exit 2 'image 缺 --phase 返回 2' bash "$IMG_SCRIPT"
assert_exit 2 'image 未知 --phase 返回 2' bash "$IMG_SCRIPT" --phase nope
assert_exit 2 'destruct 缺 --phase 返回 2' bash "$DESTRUCT_SCRIPT"
assert_exit 2 'destruct 未知 --phase 返回 2' bash "$DESTRUCT_SCRIPT" --phase nope

echo '=== 3) 输入法冻结与离线 OpenSSH 契约 ==='
assert_no_grep "$IMG_SCRIPT" 'Add-WindowsCapability' 'image 脚本不得含 Add-WindowsCapability'
assert_no_grep "$DESTRUCT_SCRIPT" 'Add-WindowsCapability' 'destruct 脚本不得含 Add-WindowsCapability'
assert_grep "$IMG_SCRIPT" 'OpenSSH-Win64\.zip' 'image 脚本使用离线 Win32-OpenSSH ZIP'
assert_grep "$IMG_SCRIPT" 'administrators_authorized_keys' 'image 脚本写入并收紧管理员公钥 ACL'
assert_grep "$IMG_SCRIPT" 'windows\.\*' 'image 脚本完整缓存 dockurr windows.* 状态文件'
assert_grep "$IMG_SCRIPT" 'find /var/lib/apt/lists -maxdepth 1' 'image 脚本扫描 apt lists 不进入 root-only partial 子目录'
assert_grep "$IMG_SCRIPT" '/usr/share/dotnet' 'image 脚本在空间不足时释放托管 runner 预装目录'
assert_grep "$IMG_SCRIPT" 'disk-full' 'image 脚本在磁盘耗尽时快速失败而非死等超时'

echo '=== 4) 防假绿与最新二进制同步契约 ==='
assert_grep "$DESTRUCT_SCRIPT" 'set -euo pipefail' 'destruct 脚本启用 pipefail'
assert_grep "$DESTRUCT_SCRIPT" 'PIPESTATUS\[0\]' 'destruct 脚本显式取管道首段 ssh 退出码'
assert_grep "$DESTRUCT_SCRIPT" '0xEF,0xBB,0xBF' 'destruct 脚本补 UTF-8 BOM 防止 PS5.1 乱码'
assert_grep "$DESTRUCT_SCRIPT" 'Get-FileHash' 'destruct 脚本核对同步入客机的 purge-tests.exe SHA-256'
assert_grep "$DESTRUCT_SCRIPT" 'LastBootUpTime' 'destruct 脚本以 LastBootUpTime 变化证明真重启'
assert_grep "$DESTRUCT_SCRIPT" 'registered-after\.txt' 'destruct 脚本落盘登记起点用于配对 teardown 判据'
assert_grep "$DESTRUCT_SCRIPT" 'problem: ' 'destruct 脚本交叉统计 problem 行防 powershell -File 吞错'

echo '=== 5) Windows 发行校验脚本 7.0.1 契约 ==='
for carrier in winmm-proxy.dll wininet-proxy.dll crypt32-proxy.dll iphlpapi-proxy.dll oleacc-proxy.dll; do
  assert_grep "$VERIFY_PS" "$carrier" "verify-windows-release.ps1 核对 $carrier"
done
assert_grep "$VERIFY_PS" 'inspect_package' 'verify-windows-release.ps1 调用 release_archive.py 核验归档'
assert_no_grep "$VERIFY_PS" 'Start-Process' 'verify-windows-release.ps1 不使用易挂死的 Start-Process -Wait'
assert_grep "$VERIFY_PS" 'WaitForExit' 'verify-windows-release.ps1 使用带超时的 Process.WaitForExit'

echo "结果：$PASS 通过 / $FAIL 失败"
[ "$FAIL" -eq 0 ]
