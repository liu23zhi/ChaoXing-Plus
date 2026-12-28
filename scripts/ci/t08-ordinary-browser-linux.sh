#!/usr/bin/env bash
set -euo pipefail
umask 077

# Each case gets a new Linux network namespace. Only the disposable Chrome
# profile trusts its own loopback provider. Do not run tests as root.
cx=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd -P)
cd "$cx"
if (( EUID == 0 )); then echo 'Use an unprivileged account for browser tests.' >&2; exit 2; fi
cases=(normal fresh-install cross-tab-admission retry double-conflict withdrawal deny-401 deny-403 alarm)
case "${1-}:$#" in
  :0) cases=(normal) ;;
  --all:1) ;;
  --normal:1|--fresh-install:1|--cross-tab-admission:1|--retry:1|--double-conflict:1|--withdrawal:1|--deny-401:1|--deny-403:1|--alarm:1)
    cases=("${1#--}") ;;
  *) echo "Usage: $0 [--all|--normal|--fresh-install|--cross-tab-admission|--retry|--double-conflict|--withdrawal|--deny-401|--deny-403|--alarm]" >&2; exit 2 ;;
esac

specified=${CX_BROWSER_EXECUTABLE-}
if [[ -z $specified ]]; then
  CX_BROWSER_EXECUTABLE=$(node --input-type=module -e "import puppeteer from 'puppeteer'; console.log(await puppeteer.executablePath())")
fi
[[ $CX_BROWSER_EXECUTABLE = /* && -f $CX_BROWSER_EXECUTABLE && -x $CX_BROWSER_EXECUTABLE &&
   $(od -An -tx1 -N4 "$CX_BROWSER_EXECUTABLE" | tr -d '[:space:]') == 7f454c46 ]] || {
  echo 'CX_BROWSER_EXECUTABLE must point to a local Linux Chrome for Testing ELF executable' >&2
  exit 2
}

# A hosted Ubuntu runner may prohibit unprivileged user namespaces. In that
# case only create/configure the network namespace with elevated privileges,
# then drop UID, GID, groups and inherited capabilities before starting tests.
if unshare --user --map-current-user --keep-caps --net /usr/bin/true 2>/dev/null; then
  isolate=(unshare --user --map-current-user --keep-caps --net)
elif [[ ${GITHUB_ACTIONS-} = true && ${RUNNER_OS-} = Linux && ${RUNNER_ENVIRONMENT-} = github-hosted ]]; then
  isolate=(sudo -n /usr/bin/unshare --net)
else
  echo 'A private user and network namespace is required.' >&2
  exit 1
fi
run_isolated() {
  "${isolate[@]}" /usr/bin/bash --noprofile --norc -euc '
    # sudo can reset the outer umask to 022. Go creates the leaf of each
    # t.TempDir with mode 0777 & ~umask, including the private CA directory.
    umask 077
    export PATH=/usr/sbin:/usr/bin:/sbin:/bin
    uid=$1 gid=$2
    shift 2
    test "$uid" -gt 0
    ip link set lo up
    # With loopback alone Chrome reports offline. The /32 and both veth
    # ends are private to this namespace; neither end can reach the host.
    ip link add cx0 type veth peer name cx1
    ip addr add 192.0.2.253/32 dev cx0
    ip link set cx0 up
    ip link set cx1 up
    test "$(ip -o link show | wc -l)" -eq 3
    test -z "$(ip -4 route show)"
    test -z "$(ip -6 route show default)"
    if (( EUID == 0 )); then
      exec /usr/bin/setpriv --reuid "$uid" --regid "$gid" --clear-groups -- "$@"
    fi
    test "$EUID" = "$uid"
    exec /usr/bin/setpriv --ambient-caps=-all --inh-caps=-all -- "$@"
  ' _ "$UID" "$(id -g)" /usr/bin/env -i "${test_env[@]}" "$@"
}

scratch=$(mktemp -d "${T08_TMP_BASE:-${TMPDIR:-/tmp}}/t08-browser.XXXXXXXX")
trap 'rm -r --one-file-system -- "$scratch"' EXIT
scratch=$(realpath "$scratch")
# Keep executable builds on disk. Use a separate private area for the SQLite
# database, CA and browser profiles; a killed driver cannot leave a profile
# behind. Fast local storage avoids spending the HTTP deadline syncing the
# disposable database on a busy host. Small container /dev/shm is unsuitable.
base=/tmp
if [[ -w /dev/shm && $(stat -fc %T /dev/shm) = tmpfs ]] &&
   (( $(stat -fc '%a * %S' /dev/shm) >= 256 * 1024 * 1024 )); then
  base=/dev/shm
fi
data=$(mktemp -d "$base/t08-browser.XXXXXXXX")
trap 'rm -r --one-file-system -- "$data" "$scratch"' EXIT
test_env=(PATH="$PATH" HOME="$data" TMPDIR="$data" LANG=C.UTF-8 CX_CI_REPORT_DIR="${CX_CI_REPORT_DIR-}")
# Ubuntu can restrict unprivileged user namespaces for Chrome for Testing.
# Only reuse Chrome's own installed sandbox, never a helper from the checkout.
# Do not change system policy, file permissions or the browser's TLS checks.
if [[ ${isolate[0]} == sudo ]]; then
  helper=/opt/google/chrome/chrome-sandbox
  if [[ -f $helper && -x $helper && ! -L $helper && $(stat -c %u:%a "$helper") == 0:4755 ]]; then
    test_env+=(CHROME_DEVEL_SANDBOX="$helper")
    echo 'Isolated Chrome sandbox: installed Google Chrome helper available'
  else
    echo 'Isolated Chrome sandbox: no installed helper, checking native support'
  fi
fi

# Probe only sandboxed browsers, before any case starts. Chromium snapshots
# support the startup flag. For branded Chrome use Puppeteer's extension API
# and the distro's existing Chrome sandbox policy. Never retry failed cases.
probe_browser() {
  local label=$1 browser=$2 mode=$3 reason
  [[ -f $browser && -x $browser && $(od -An -tx1 -N4 "$browser" | tr -d '[:space:]') == 7f454c46 ]] || return 1
  if run_isolated timeout 35 node --input-type=module - "$browser" "$mode" \
      >"$scratch/startup.log" 2>&1 <<'JS'
import {mkdtemp,writeFile} from 'node:fs/promises';
import {join} from 'node:path';
import puppeteer from 'puppeteer';
const [, , executablePath, mode] = process.argv;
const root = await mkdtemp(join(process.env.TMPDIR, 'probe-'));
await writeFile(join(root, 'manifest.json'), JSON.stringify({
  manifest_version:3, name:'Local extension probe', version:'1', background:{service_worker:'probe.js'}
}));
await writeFile(join(root, 'probe.js'), 'chrome.runtime.onInstalled.addListener(() => {});');
const browser = await puppeteer.launch({
  executablePath, enableExtensions:true, pipe:true, headless:true, dumpio:true,
  timeout:15000, protocolTimeout:10000, acceptInsecureCerts:false,
  args:['--disable-background-networking', '--no-first-run', '--host-resolver-rules=MAP * ~NOTFOUND',
    ...(mode === 'api' ? [] : ['--load-extension=' + root])]
});
try {
  if (mode === 'api') await browser.installExtension(root);
  await browser.waitForTarget(t => t.type() === 'service_worker' && t.url().endsWith('/probe.js'), {timeout:8000});
} finally {
  await browser.close();
}
JS
  then
    echo "Isolated Chrome preflight: $label ready ($mode)"
    test_env+=(CX_BROWSER_EXECUTABLE="$browser" CX_T08_EXTENSION_MODE="$mode")
    return 0
  fi
  case "$(cat "$scratch/startup.log")" in
    *'No usable sandbox'*|*'SUID sandbox'*|*'Failed to move to new namespace'*) reason=sandbox ;;
    *'error while loading shared libraries'*) reason=shared-library ;;
    *'Extensions.loadUnpacked'*|*'TimeoutError'*) reason=extension ;;
    *'Permission denied'*) reason=permission ;;
    *) reason=startup ;;
  esac
  echo "Isolated Chrome preflight failed: $label $reason" >&2
  return 1
}

if [[ ${isolate[0]} == sudo && -z $specified ]]; then
  probe_browser chromium /usr/local/share/chromium/chrome-linux/chrome startup ||
    probe_browser chrome /opt/google/chrome/chrome api ||
    probe_browser testing "$CX_BROWSER_EXECUTABLE" startup || exit 1
else
  probe_browser testing "$CX_BROWSER_EXECUTABLE" startup || exit 1
fi
if [[ ${cases[0]} != alarm ]]; then
  provider=${TIKUHELPER_ROOT:-"$cx/../TiKuHelper"}
  bundle=${CX_T07_ORDINARY_BUNDLE:-"$cx/dist"}
  [[ $bundle = /* && -f $bundle/manifest.json ]] || { echo 'Build the extension first' >&2; exit 2; }
  test_env+=(CX_T07_ORDINARY_BUNDLE="$bundle" T07_ORDINARY_BROWSER_DRIVER="$cx/scripts/ci/t07-ordinary-browser.mjs"
    CX_T07_NSS_IMPORTER="$cx/scripts/ci/t07-private-browser-ca.py")
  # Dependencies are downloaded by the workflow before the offline build.
  ( cd "$provider"
    GOTOOLCHAIN=local GOPROXY=off GOWORK=off GOTMPDIR="$scratch" "${T08_GO:-go}" test \
      -mod=readonly -p=2 -c -o "$scratch/api.test" ./internal/api
  )
fi

run_case() {
  local mode=$1 name=Loopback proof
  local -a settings=()
  case "$mode" in
    normal) proof='actual Gin 409 then 200;' ;;
    fresh-install)
      name=FreshInstall proof='unseeded Chromium:'
      settings=(T07_ORDINARY_BROWSER_FRESH_INSTALL=1) ;;
    cross-tab-admission)
      name=CrossTabAdmission proof='actual Gin 409 and matching 200;'
      settings=(T07_ORDINARY_BROWSER_CROSS_TAB_ADMISSION=1) ;;
    retry)
      proof='private 429 then 503;'
      settings=(T08_ORDINARY_BROWSER_RETRY=1) ;;
    double-conflict)
      name=DoubleConflict proof='actual Gin 409 then 409;'
      settings=(T07_ORDINARY_BROWSER_DOUBLE_CONFLICT=1) ;;
    withdrawal)
      name=Withdrawal proof='explicit Gin withdrawal persisted;'
      settings=(T07_ORDINARY_BROWSER_WITHDRAWAL=1) ;;
    deny-401|deny-403)
      proof="actual enabled policy then one Gin POST ${mode#deny-};"
      settings=("T08_ORDINARY_BROWSER_DENIAL=${mode#deny-}") ;;
    alarm) run_isolated node "$cx/scripts/ci/run-suite.mjs" linux-alarm; return ;;
    *) return 2 ;;
  esac
  local test_name="TestOrdinaryBrowserGin${name}Fixture" out="$scratch/$mode.log"
  # A missing -test.run match and a Go t.Skip both exit zero. Require the
  # exact case and its server-side marker, including the intended fault.
  if run_isolated "${settings[@]}" "$scratch/api.test" -test.v -test.count=1 -test.timeout=2m \
      -test.run="^$test_name$" >"$out" 2>&1 &&
      grep -q "^--- PASS: $test_name (" "$out" &&
      grep -Fq "T07_ORDINARY_CHROME_STAGE $proof" "$out" &&
      ! grep -q -- '--- SKIP:' "$out"; then
    sed -n 's/.*T07_ORDINARY_CHROME_STAGE /  /p' "$out"
    return 0
  fi
  # Never forward database dumps, browser exceptions or request bodies.
  echo "Chrome/Gin $mode failed or did not produce its expected proof" >&2
  grep -Eo 'T07_CHROME_FAILED [a-z0-9-]+ [a-z0-9-]+|--- (FAIL|SKIP): TestOrdinaryBrowserGin[A-Za-z]+Fixture' "$out" >&2 || :
  return 1
}

cd "$scratch"
failed=()
for mode in "${cases[@]}"; do
  echo "Isolated Chrome: $mode"
  run_case "$mode" || failed+=("$mode")
done
if (( ${#failed[@]} )); then printf 'Failed Chrome cases: %s\n' "${failed[*]}" >&2; exit 1; fi
printf 'Verified %d isolated Chrome cases, no skips.\n' "${#cases[@]}"
