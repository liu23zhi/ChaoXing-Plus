#!/usr/bin/env bash
set -euo pipefail
umask 077

# Opt-in first-party Chrome/Gin test. No system trust, production provider,
# host interface, outside route, or installed browser profile is used.
cx=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
provider=$(CDPATH='' cd -- "$cx/../TiKuHelper" && pwd)
unset T08_ORDINARY_BROWSER_RETRY T07_ORDINARY_BROWSER_WITHDRAWAL T08_ORDINARY_BROWSER_DENIAL
case "${1-}:$#" in
  :0) test_name=TestOrdinaryBrowserGinLoopbackFixture ;;
  --retry:1) test_name=TestOrdinaryBrowserGinLoopbackFixture; export T08_ORDINARY_BROWSER_RETRY=1 ;;
  --withdrawal:1) test_name=TestOrdinaryBrowserGinWithdrawalFixture; export T07_ORDINARY_BROWSER_WITHDRAWAL=1 ;;
  --deny-401:1|--deny-403:1) test_name=TestOrdinaryBrowserGinLoopbackFixture; export T08_ORDINARY_BROWSER_DENIAL=${1#--deny-} ;;
  *) echo "Usage: $0 [--retry|--withdrawal|--deny-401|--deny-403]" >&2; exit 2 ;;
esac
case ${CX_BROWSER_EXECUTABLE-} in
  /*) ;;
  *) echo 'CX_BROWSER_EXECUTABLE must be an absolute local Linux Chrome for Testing path' >&2; exit 2 ;;
esac
test -f "$CX_BROWSER_EXECUTABLE" && test -x "$CX_BROWSER_EXECUTABLE"
[[ $(od -An -tx1 -N4 "$CX_BROWSER_EXECUTABLE" | tr -d '[:space:]') == 7f454c46 ]] || {
  echo 'The browser executable must be Linux ELF, not a Windows binary or wrapper' >&2
  exit 2
}
export CX_BROWSER_EXECUTABLE
export CX_T07_ORDINARY_BUNDLE=${CX_T07_ORDINARY_BUNDLE:-"$cx/dist"}
[[ $CX_T07_ORDINARY_BUNDLE = /* ]] && test -f "$CX_T07_ORDINARY_BUNDLE/manifest.json"
export T07_ORDINARY_BROWSER_DRIVER="$cx/scripts/ci/t07-ordinary-browser.mjs"
export CX_T07_NSS_IMPORTER="$cx/scripts/ci/t07-private-browser-ca.py"
unset T07_ORDINARY_BROWSER_WORKSPACE SQL_DSN
unset HTTP_PROXY HTTPS_PROXY ALL_PROXY http_proxy https_proxy all_proxy
export GOTOOLCHAIN=local GOPROXY=off
go_bin=${T08_GO:-go}

scratch=$(mktemp -d "${T08_TMP_BASE:-${TMPDIR:-/tmp}}/t08-browser.XXXXXXXX")
trap 'rmdir -- "$scratch" 2>/dev/null || :' EXIT
export TMPDIR="$scratch" GOTMPDIR="$scratch"
cd "$provider"
unshare --user --map-current-user --keep-caps --net bash -euc '
  ip link set lo up
  # Chrome marks a namespace with only loopback offline. Both veth ends stay
  # here; the /32 yields no route to another address, much less the Internet.
  ip link add t08-app type veth peer name t08-peer
  ip addr add 192.0.2.253/32 dev t08-app
  ip link set t08-app up
  ip link set t08-peer up
  test "$(ip -o link show | wc -l)" -eq 3
  test -z "$(ip -4 route show)"
  test -z "$(ip -6 route show default)"
  printf "%s\n" "T08 private namespace: loopback provider, internal link pair, no outside routes"
  exec "$@"
' _ "$go_bin" test -p=1 -count=1 -v ./internal/api -run "^$test_name$"
