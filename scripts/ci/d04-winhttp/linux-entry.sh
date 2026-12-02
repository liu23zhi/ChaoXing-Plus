#!/usr/bin/env bash
# Only for a fresh disposable MariaDB WSL rootfs. No Docker entrypoint,
# inherited provider environment, TCP SQL, private databases or dump input.
set -euo pipefail
umask 077
run=/d04/runtime
sql=/tmp/d04-ci-mariadb
state="$run/state"
stage=preflight
sql_pid=
owned_sql=
owned_state=
cleanup() {
  rc=$?
  trap - EXIT INT TERM HUP
  if [[ -n "$sql_pid" ]]; then kill "$sql_pid" 2>/dev/null || :; wait "$sql_pid" 2>/dev/null || :; fi
  [[ -z "$owned_sql" ]] || rm -rf -- "$sql"
  if [[ -n "$owned_state" ]]; then
    rm -rf -- "$state"
    rm -f -- "$run/ready" "$run/key.pem"
  fi
  if ((rc)); then printf 'D04_PROVIDER_FAILURE=%s\n' "$stage" >&2; fi
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM
[[ $(id -u) == 0 && ! -L "$run" && $(stat -c '%a:%u' "$run") == 700:0 ]]
for f in "$run/cert.pem" "$run/key.pem" /d04/review.txt /d04/provider.test; do [[ -f "$f" && ! -L "$f" && -s "$f" ]]; done
[[ -x /d04/provider.test && ! -e "$run/ready" && ! -e "$run/done" ]]
mkdir -m 700 "$state"; owned_state=1
mkdir -m 700 "$sql"; owned_sql=1
chown mysql:mysql "$sql"
stage=db_init
mariadb-install-db --no-defaults --basedir=/usr --datadir="$sql/db" --user=mysql \
  --auth-root-authentication-method=socket --skip-test-db >"$state/db-init.log" 2>&1
stage=db_start
mariadbd --no-defaults --user=mysql --datadir="$sql/db" --tmpdir="$sql" --socket="$sql/sql.sock" \
  --pid-file="$sql/server.pid" --skip-networking --skip-log-bin --innodb-buffer-pool-size=64M \
  --innodb-use-native-aio=0 --innodb-flush-method=fsync >"$state/db.log" 2>&1 &
sql_pid=$!
query() { mariadb --no-defaults --protocol=SOCKET --socket="$sql/sql.sock" --user=root --batch --skip-column-names "$@"; }
for ((i=0;i<300;i++)); do
  if query -e 'SELECT 1' >/dev/null 2>&1; then break; fi
  kill -0 "$sql_pid" 2>/dev/null || exit 1
  sleep .2
done
[[ $(query -e 'SELECT @@skip_networking') == 1 ]]
query -e 'CREATE DATABASE d04_ci CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci'
cd "$state"; mkdir -m 700 logs
stage=provider
if ! env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME="$state" GOMAXPROCS=2 \
   D04_HOSTED_TEST=socket-only-synthetic SQL_DSN="root@unix($sql/sql.sock)/d04_ci" \
   JWT_SECRET=IsolatedHostD04FixtureOnly246 TIKU_ADMIN_PASSWORD=IsolatedHostD04FixtureOnly246 \
   TIKU_APP_MODE=production EXTENSION_UPDATE_ENABLED=false \
   /d04/provider.test -test.run='^TestHostedD04Provider$' -test.v -test.timeout=7m >provider.log 2>&1; then
  # Only the fixture's fixed assertion code, never application logs or headers.
  grep -oE 'D04_CHECK=[a-z_]+' provider.log | sort -u >&2 || :
  exit 1
fi
stage=evidence
grep -oE 'D04_EVIDENCE enroll=1 accept=1 binding=1 status_zero=[01] status_queued=1 batch_posts=2 durable_receipts=1 withdraw=1 after_withdraw_diagnostics=0$' provider.log
echo D04_PROVIDER_ASSERTIONS=PASS
