#!/usr/bin/env bash
# Windows x86 打包入口（WSL2 / Git Bash / MSYS2 / Cygwin）；普通 Linux 仅构建资源。
#
# 设计决策（2026-12-06）：
#   - Windows 发布包默认使用单份 x86 无 CRT、无第三方/外部 DLL 依赖（仅链接 Windows 系统 DLL）的原生 EXE；
#   - 注入通过客户端官方 remote debugging + CDP 页面注入完成，x86 宿主可以
#     正常启动/连接 x64 CXExam，因此不需要内置 x64 可执行注入器；
#   - 不从 x86 进程内存执行 x64 PE，也不引入进程空洞/远程线程注入；
#   - 单文件内嵌资源；多文件 GUI 使用外置资源、Console .com 辅助入口。
#
# 输出：
#   windows/native-build/release/single-file/chaoxing_plus.exe （GUI 单文件变体）
#   windows/native-build/release/multi-file/chaoxing_plus.exe （GUI + 外置资源）
#   windows/native-build/release/multi-file/chaoxing_plus.com （Console 辅助入口）
#   windows/native-build/release/multi-file/package-to-single/chaoxing_plus.exe （临时释放包）
#   windows/native-build/bin/                    （保留宿主与调试/测试 EXE）
#   windows/native-build/release/multi-file/start-windows*.cmd（原生启动器）
#   windows/native-build/release/SHA256SUMS.txt / verify-release.mjs
#   原生发布仅保留运行目录与校验清单，不复制文档、不生成 ZIP。
#
# 用法：
#   bash windows/native-source/build-windows.sh  # WSL2（Windows 盘上的仓库）/ Windows 原生打包
#   bash windows/native-source/build-windows.sh --skip-tests
#   bash windows/native-source/build-windows.sh --assets-only  # WSL/Linux：只生成 dist-windows/
set -euo pipefail

SCRIPT_PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
ROOT="$(cd "$(dirname "$SCRIPT_PATH")/../.." && pwd)"
cd "$ROOT"

SKIP_TESTS=0
ASSETS_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --skip-tests) SKIP_TESTS=1 ;;
    --assets-only) ASSETS_ONLY=1 ;;
    -h|--help)
      sed -n '1,40p' "$SCRIPT_PATH"
      exit 0
      ;;
    *)
      echo "[build-windows] 未知参数：$arg" >&2
      exit 2
      ;;
  esac
done

build_through_windows() {
  local windows_root windows_cmd cmd_args='' rc
  if ! windows_root="$(wslpath -w "$ROOT" 2>/dev/null)" || [[ ! "$windows_root" =~ ^[A-Za-z]:\\ ]]; then
    echo "[build-windows] WSL 原生打包需要 Windows 盘上的仓库（例如 /mnt/c/...）；如只需资源，请用 --assets-only。" >&2
    return 2
  fi
  windows_cmd="$(command -v cmd.exe || true)"
  if [[ -z "$windows_cmd" ]]; then
    windows_cmd="$(wslpath -u 'C:\Windows\System32\cmd.exe' 2>/dev/null || true)"
  fi
  if [[ ! -x "$windows_cmd" ]]; then
    echo "[build-windows] 找不到 Windows cmd.exe；请检查 WSL Windows 互操作，或使用 --assets-only。" >&2
    return 2
  fi
  if [[ "$SKIP_TESTS" -eq 1 ]]; then cmd_args=' --skip-tests'; fi
  echo "[build-windows] WSL：使用 Windows 工具链生成原生 EXE 和 .com。"
  # CMD inherits the drive-backed cwd; never interpolate a repository path into CMD.
  if CX_CI_SKIP_BUILD_PAUSE=1 WSLENV="CX_CI_SKIP_BUILD_PAUSE/w${WSLENV:+:$WSLENV}" \
      "$windows_cmd" /d /c "call windows\native-source\build-windows.cmd${cmd_args} < NUL"; then
    return 0
  else
    rc=$?
    if [[ "$rc" -eq 126 || "$rc" -eq 127 ]]; then
      echo "[build-windows] 无法调用 Windows cmd.exe；请确认 WSL Windows 互操作已启用。" >&2
    fi
    return "$rc"
  fi
}

HOST_OS="$(uname -s 2>/dev/null || echo unknown)"
case "$HOST_OS" in
  Linux)
    if [[ "$ASSETS_ONLY" -eq 0 ]]; then
      kernel_release="$(uname -r 2>/dev/null || true)"
      # Some non-interactive WSL sessions do not export either WSL variable.
      if [[ -n "${WSL_DISTRO_NAME:-}" || -n "${WSL_INTEROP:-}" ]] ||
        { [[ "${kernel_release,,}" == *microsoft-standard* || "${kernel_release,,}" == *wsl2* ]] &&
          command -v wslpath >/dev/null 2>&1; }; then
        build_through_windows
        exit 0
      fi
    fi
    # Ordinary Linux and explicit --assets-only use only the Linux toolchain.
    if ! command -v node >/dev/null 2>&1 || [ "$(node -p 'process.platform')" != linux ]; then
      echo "[build-windows] 请使用 WSL/Linux 内安装的 Node.js（不要使用 Windows 的 node.exe）。" >&2
      exit 2
    fi
    if ! node -e 'const [major, minor] = process.versions.node.split(".").map(Number); process.exit(major > 22 || (major === 22 && minor >= 12) ? 0 : 1)'; then
      echo "[build-windows] WSL/Linux 需要 Node.js 22.12 或更高版本，当前：$(node --version)" >&2
      exit 2
    fi
    if ! node --input-type=module -e "await import('rolldown/parseAst')"; then
      echo "[build-windows] 无法加载当前 Linux 平台的 Rolldown；请在仓库根目录用 Linux npm 执行 npm ci --include=dev --include=optional。" >&2
      exit 1
    fi
    # 不走 npm script-shell，避免 Windows npm 或 cmd.exe 混入 WSL 构建。
    node windows/share-file/build.windows.mjs --release
    echo "[build-windows] 已生成 dist-windows/ 中的 Chrome 75 资源；不会生成原生 EXE 或 .com。"
    exit 0
    ;;
  MINGW*|MSYS*|CYGWIN*)
    if [ "$ASSETS_ONLY" -eq 1 ]; then
      echo "[build-windows] --assets-only 仅用于 WSL/Linux。" >&2
      exit 2
    fi
    ;;
  *)
    echo "[build-windows] 不支持当前系统：$HOST_OS。" >&2
    exit 2
    ;;
esac

for command in node npm powershell.exe; do
  if ! command -v "$command" >/dev/null 2>&1; then
    echo "[build-windows] 缺少命令：$command" >&2
    exit 2
  fi
done

NODE_MAJOR="$(node -p "Number(process.versions.node.split('.')[0])")"
if [ "$NODE_MAJOR" -lt 22 ]; then
  echo "[build-windows] 需要 Node.js 22 或更高版本，当前：$(node --version)" >&2
  exit 2
fi

PACKAGE_DIR="windows/native-build/release"
SINGLE_EXE="windows/native-build/release/single-file/chaoxing_plus.exe"
MULTI_EXE="windows/native-build/release/multi-file/chaoxing_plus.exe"
MULTI_CLI="windows/native-build/release/multi-file/chaoxing_plus.com"
PACKED_EXE="windows/native-build/release/multi-file/package-to-single/chaoxing_plus.exe"

echo "[build-windows] 1/5 构建 Chrome75 注入资源（release）"
npm run build:windows -- --release

echo "[build-windows] 2/5 构建单文件 GUI、多文件 GUI、Console 辅助入口与临时释放包"
# PS1 的交互提示在这种 -NonInteractive 调用下会抛 Read-Host 错误并以 1 退出，
# 让一次成功编译看起来失败、还挡掉后面的 3/5～5/5。显式声明非交互。
CX_CI_SKIP_BUILD_PAUSE=1 powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass \
  -File "windows/native-source/build-windows.ps1" -OutputDirectory "windows/native-build" -BuildConsole

if [ ! -f "windows/native-build/bin/chaoxing_plus.exe" ]; then
  echo "[build-windows] 原生 x86 EXE 没有生成。" >&2
  exit 1
fi
if [ ! -f "windows/native-build/bin/multi-file/chaoxing_plus.com" ]; then
  echo "[build-windows] Console 辅助入口没有生成。" >&2
  exit 1
fi
if [ ! -f "$SINGLE_EXE" ]; then
  echo "[build-windows] 独立发布的原生 EXE 没有生成：${SINGLE_EXE}" >&2
  exit 1
fi
if [ ! -f "$MULTI_EXE" ]; then
  echo "[build-windows] multi-file 原生 EXE 没有生成：${MULTI_EXE}" >&2
  exit 1
fi

echo "[build-windows] 3/5 生成发布包（原生 x86 EXE + 原生启动器 + 校验清单）"
npm run release:windows

if [ ! -f "${PACKAGE_DIR}/single-file/chaoxing_plus.exe" ]; then
  echo "[build-windows] 发布包缺少 single-file/chaoxing_plus.exe：${PACKAGE_DIR}" >&2
  exit 1
fi
if [ ! -f "$MULTI_CLI" ] || [ ! -f "$PACKED_EXE" ]; then
  echo "[build-windows] 发布包缺少 Console 辅助入口或临时释放包：${PACKAGE_DIR}" >&2
  exit 1
fi

echo "[build-windows] 4/5 校验发布包完整性及独立 EXE/包内入口"
node "${PACKAGE_DIR}/verify-release.mjs"

# 直接调用而不是 Start-Process -Wait：后者会连启动器留下的进程树一起等，
# 实测会挂死（>5 分钟）。bash 本身就会等待子进程，退出码直接可判。
# 自检使用显式可写的临时根：打包器的私有临时目录建在 %TEMP% 下，
# 而部分机器的 AppData\Local\Temp 对该进程返回 ACCESS_DENIED（实测），
# 那样失败的是环境策略而非产物。这里给它一个确定的目录。
SMOKE_TEMP="windows/native-build/smoke-temp"
rm -rf "${SMOKE_TEMP}"
mkdir -p "${SMOKE_TEMP}"

TEMP="${SMOKE_TEMP}" TMP="${SMOKE_TEMP}" "${SINGLE_EXE}" --self-check --quiet --no-disk-write
if [ $? -ne 0 ]; then
  echo "[build-windows] 独立 EXE 自检失败。" >&2
  rm -rf "${SMOKE_TEMP}"
  exit 1
fi

TEMP="${SMOKE_TEMP}" TMP="${SMOKE_TEMP}" "${MULTI_CLI}" --self-check --quiet --no-disk-write
if [ $? -ne 0 ]; then
  echo "[build-windows] Console 辅助入口自检失败。" >&2
  rm -rf "${SMOKE_TEMP}"
  exit 1
fi

TEMP="${SMOKE_TEMP}" TMP="${SMOKE_TEMP}" "${PACKED_EXE}" --self-check --quiet --no-disk-write
if [ $? -ne 0 ]; then
  echo "[build-windows] 解压包入口自检失败。" >&2
  rm -rf "${SMOKE_TEMP}"
  exit 1
fi
rm -rf "${SMOKE_TEMP}"

node "${PACKAGE_DIR}/multi-file/verify-release.mjs"

if [ "$SKIP_TESTS" -eq 0 ]; then
  echo "[build-windows] 5/5 运行发布相关回归"
  node --test --test-concurrency=4 --test-timeout=300000 scripts/windows-release-package.test.mjs
else
  echo "[build-windows] 5/5 已按 --skip-tests 跳过发布相关回归"
fi

echo "[build-windows] 完成："
echo "  single-file GUI EXE：${SINGLE_EXE}（无外部 DLL/运行库依赖）"
echo "  multi-file GUI EXE：${MULTI_EXE}（含外置资源，无额外运行库）"
echo "  命令入口：${MULTI_CLI}"
echo "  临时释放包：${PACKED_EXE}"
echo "  调试/测试 EXE： windows/native-build/bin/（全部保留）"
echo "  完整发布包：    ${PACKAGE_DIR}"
echo "  多文件启动入口： ${PACKAGE_DIR}/multi-file/start-windows.cmd"
echo "  完整性校验：      node ${PACKAGE_DIR}/verify-release.mjs"

