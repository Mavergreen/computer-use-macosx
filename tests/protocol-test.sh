#!/bin/sh
# platform: host-agnostic
set -eu
repo="$(cd "$(dirname "$0")/.." && pwd)"
cc="${CC:-cc}"
set -- $cc
if ! command -v "$1" >/dev/null 2>&1; then
  echo "SKIP: no C compiler ($cc)" >&2
  exit 77
fi
# platform: on macOS, /usr/bin/cc is an xcode-select shim that pops an install dialog
if [ "$(uname -s)" = Darwin ]; then
  case "$(command -v "$1")" in
  /usr/bin/*)
    if ! xcode-select -p >/dev/null 2>&1; then
      echo "SKIP: no Command Line Tools ($cc is an xcode-select shim)" >&2
      exit 77
    fi
    ;;
  esac
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-protocol-test.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
printf 'int main(void) { return 0; }\n' > "$tmp/probe.c"
if ! $cc -o "$tmp/probe" "$tmp/probe.c" >/dev/null 2>&1; then
  echo "SKIP: $cc cannot build a host binary" >&2
  exit 77
fi

cflags="-std=c99 -Wall -Wextra -Werror -O1"

# platform: 10.9 has no git, so the pinned yyjson comes as GitHub's tarball of its commit, cached
. "$repo/build/msc.sh"
yy_field() { sed -n "s/^$1=//p" "$repo/components/yyjson/version"; }
YYJSON_SRC="${MAVERICKS_SOURCE_CACHE:-${TMPDIR:-/tmp}/cu-source-cache}/yyjson-$(yy_field DIGEST)"
if ! sh "$SHIPYARD_SCRIPTS/fetch_pinned_source.sh" "$(yy_field REPO)" "$(yy_field DIGEST)" \
    "$(yy_field SHA256)" "$YYJSON_SRC" >/dev/null 2>"$tmp/fetch.err"; then
  echo "FAIL: cannot fetch the yyjson pinned in components/yyjson/version" >&2
  cat "$tmp/fetch.err" >&2
  exit 1
fi
export YYJSON_SRC
# spec: 2026-12-09-idiomatic-engine final review item 2: yyjson is third-party code, built without -Werror as CMake builds it, so a Renovate bump cannot break this on an upstream warning
if ! $cc -std=c99 -O1 -I"$YYJSON_SRC/src" -c -o "$tmp/yyjson.o" "$YYJSON_SRC/src/yyjson.c"; then
  echo "FAIL: yyjson does not compile with $cc" >&2
  exit 1
fi
if ! $cc $cflags -I"$YYJSON_SRC/src" -o "$tmp/yyjson_unit" \
    "$repo/tests/protocol/yyjson_unit.c" "$tmp/yyjson.o"; then
  echo "FAIL: yyjson unit test does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/yyjson_unit"; then
  echo "FAIL: yyjson unit test ($cc)" >&2
  exit 1
fi
echo "PASS: yyjson unit test ($cc)"
if ! $cc $cflags -I"$YYJSON_SRC/src" -o "$tmp/text_unit" \
    "$repo/tests/protocol/text_unit.c" "$repo/src/core/text.c" "$tmp/yyjson.o" -lm; then
  echo "FAIL: UTF-8 cleaning unit test does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/text_unit"; then
  echo "FAIL: UTF-8 cleaning unit test ($cc)" >&2
  exit 1
fi

proto="$repo/tests/protocol"
src="$repo/src"
# spec: .superpowers/specs/2026-12-14-masked-screenshots-design.md item 2 -- the recordings hold upstream's serverInfo.version; CMake passes the package's own
yyflags="-I$YYJSON_SRC/src -DCU_VERSION=\"0.5.0\""
mkdir "$tmp/obj"
for f in main sys_posix sys_files loop_shared loop_posix host_walk; do
  if ! $cc $cflags -c -o "$tmp/obj/$f.o" "$src/$f.c"; then
    echo "FAIL: src/$f.c does not compile with $cc" >&2
    exit 1
  fi
done
for f in "$src"/core/*.c; do
  if ! $cc $cflags $yyflags -c -o "$tmp/obj/core-$(basename "$f" .c).o" "$f"; then
    echo "FAIL: src/core/$(basename "$f") does not compile with $cc" >&2
    exit 1
  fi
done
echo "PASS: every engine source compiles as shipped ($cc)"
if ! $cc $cflags -o "$tmp/sys_files_unit" \
    "$src/sys_files.c" "$proto/sys_files_unit.c"; then
  echo "FAIL: sys_files unit checks do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/sys_files_unit"; then
  echo "FAIL: sys_files unit checks" >&2
  exit 1
fi
if ! $cc $cflags -o "$tmp/host_unit" \
    "$src/host_walk.c" "$proto/host_unit.c"; then
  echo "FAIL: host walk unit checks do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/host_unit"; then
  echo "FAIL: host walk unit checks" >&2
  exit 1
fi
# spec: 2026-12-12-app-approvals Task 2: the grant table as the environment seeds it, over the fake backend's scripted names and tiers
if ! $cc $cflags $yyflags -o "$tmp/grants_unit" \
    "$src"/core/*.c "$tmp/yyjson.o" "$proto/fake_backend.c" "$proto/grants_unit.c" -lm; then
  echo "FAIL: grants unit checks do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/grants_unit" "$proto/defaults.json"; then
  echo "FAIL: grants unit checks ($cc)" >&2
  exit 1
fi
if ! $cc $cflags $yyflags -o "$tmp/runner" \
    "$src"/core/*.c "$tmp/yyjson.o" \
    "$proto/fake_backend.c" "$proto/fake_clock.c" "$proto/runner.c" -lm; then
  echo "FAIL: protocol runner does not compile with $cc" >&2
  exit 1
fi
if ! $cc $cflags $yyflags -DCU_RUNNER_LIVE -o "$tmp/runner-live" \
    "$src"/core/*.c "$src/loop_posix.c" "$src/loop_shared.c" "$tmp/yyjson.o" \
    "$proto/fake_backend.c" "$proto/runner.c" -lm; then
  echo "FAIL: live protocol runner does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/runner" --self-test-mentions; then
  echo "FAIL: the mentions comparator self-test ($cc)" >&2
  exit 1
fi
pass=0
fail=0
for s in "$proto"/scenarios/*.json; do
  [ -f "$s" ] || continue
  if "$tmp/runner" "$s" "$proto/expected/$(basename "$s")"; then
    pass=$((pass + 1))
  else
    fail=$((fail + 1))
  fi
done
"$tmp/runner" --tools-list "$proto/scenarios/handshake.json" "$proto/expected/handshake.json" ||
  fail=$((fail + 1))
if [ "$fail" -ne 0 ] || [ "$pass" -eq 0 ]; then
  echo "FAIL: $fail protocol scenario check(s) failed, $pass passed ($cc)" >&2
  exit 1
fi
echo "PASS: $pass protocol scenarios match the recordings ($cc)"

# spec: 2026-12-12-app-approvals Task 1: --emit writes what the engine does now, so replaying each scenario against its own emission must match
emitted=0
for s in "$proto"/scenarios/*.json; do
  [ -f "$s" ] || continue
  if ! "$tmp/runner" --emit "$s" > "$tmp/emitted.json"; then
    echo "FAIL: runner --emit $(basename "$s") ($cc)" >&2
    exit 1
  fi
  if ! "$tmp/runner" "$s" "$tmp/emitted.json" > "$tmp/emit.out" 2>&1; then
    echo "FAIL: the emission of $(basename "$s") does not match the engine ($cc)" >&2
    sed 's/^/  /' "$tmp/emit.out" | cut -c1-300 >&2
    exit 1
  fi
  emitted=$((emitted + 1))
done
echo "PASS: runner --emit reproduces $emitted scenarios ($cc)"

# spec: 2026-12-09-idiomatic-engine Task 4 (live mode): loop_posix_run on a pipe, with the real clock and signals, over the fake backend
unset CU_MAVERICKS_UNHIDE_IDLE
live() {
  "$tmp/runner-live" --live "$@"
}
live_fail() {
  echo "FAIL: live $1 ($cc)" >&2
  sed 's/^/  stderr: /' "$tmp/err" | cut -c1-300 >&2
  exit 1
}
wait_lines() {
  tries=0
  while [ $(wc -l < "$1") -lt "$2" ]; do
    tries=$((tries + 1))
    [ "$tries" -le 100 ] || return 1
    sleep 0.05
  done
}
start_live() {
  rm -f "$tmp/in"
  mkfifo "$tmp/in"
  "$tmp/runner-live" --live "$1" < "$tmp/in" > "$tmp/out" 2> "$tmp/err" &
  pid=$!
  exec 3> "$tmp/in"
  "$tmp/runner" --input-lines "$1" >&3
}

live_count=0
for s in "$proto"/scenarios/*.json; do
  [ -f "$s" ] || continue
  # spec: 2026-12-09-host-detection: a live run cannot change the fake's hosts mid-scenario, so input entries that do are replayed only
  # spec: 2026-12-12-app-approvals Task 3: a live run has no person to answer the fake panel, so scenarios with panel answers (on time or late) are replayed only
  if grep -q '{"idle"' "$s" || grep -q '{"host_bundles"' "$s" || grep -q '{"panel' "$s"; then
    continue
  fi
  e="$proto/expected/$(basename "$s")"
  rc=0
  "$tmp/runner" --input-lines "$s" | live "$s" > "$tmp/out" 2> "$tmp/err" || rc=$?
  "$tmp/runner" --check-stdout "$e" "$tmp/out" "$rc" > /dev/null || live_fail "$(basename "$s"): replies or exit differ"
  "$tmp/runner" --check-calls "$e" "$tmp/err" > /dev/null || live_fail "$(basename "$s"): backend calls differ"
  live_count=$((live_count + 1))
done

# spec: 2026-12-12-app-approvals Task 2 Step 3: initialize logs the client's name, version and capabilities
s="$proto/scenarios/client-capabilities.json"
rm -f "$tmp/log"
"$tmp/runner" --input-lines "$s" | CU_RUNNER_LOG="$tmp/log" live "$s" > "$tmp/out" 2> "$tmp/err" ||
  live_fail "client-capabilities: exit status $?"
grep -Fqx 'client Codex 1.2 capabilities {"elicitation":{}}' "$tmp/log" ||
  { sed 's/^/  log: /' "$tmp/log" >&2 || :; live_fail "client-capabilities: no client line in the log"; }

s="$proto/scenarios/framing.json"
e="$proto/expected/framing.json"
"$tmp/runner" --input-lines "$s" > "$tmp/lines"
n=$(($(wc -l < "$tmp/lines")))
# spec: 2026-12-08-native-engine Task 4 Step 1(a): two messages in one write; a CRLF message split across two writes 50 ms apart; whitespace-only, bare-CR and 200 KB lines; a final line with no newline
{
  sed -n '1,2p' "$tmp/lines"
  sed -n '3p' "$tmp/lines" | cut -c1-40 | tr -d '\n'
  sleep 0.05
  sed -n '3p' "$tmp/lines" | cut -c41-
  sed -n "4,$((n - 1))p" "$tmp/lines"
  sed -n "${n}p" "$tmp/lines" | tr -d '\n'
} | live "$s" > "$tmp/out" 2> "$tmp/err" || live_fail "framing: exit status $?"
"$tmp/runner" --check-stdout "$e" "$tmp/out" || live_fail "framing: replies differ"
"$tmp/runner" --check-calls "$e" "$tmp/err" || live_fail "framing: backend calls differ"

s="$proto/scenarios/eof-unhide.json"
e="$proto/expected/eof-unhide.json"
for sig in TERM HUP INT; do
  start_live "$s"
  wait_lines "$tmp/out" 2 || live_fail "SIG$sig: no screenshot reply"
  kill -"$sig" "$pid"
  rc=0
  wait "$pid" || rc=$?
  exec 3>&-
  [ "$rc" -eq 0 ] || live_fail "SIG$sig: exit status $rc"
  tail -n 1 "$tmp/err" | grep -q '^\["unhide_apps",' || live_fail "SIG$sig: the last call is not unhide_apps"
  "$tmp/runner" --check-stdout "$e" "$tmp/out" || live_fail "SIG$sig: replies differ"
done

# spec: 2026-12-09-idiomatic-engine Task 4 ruling R9: SIGTERM during a batch's pacing abandons the batch without a reply; after its last step the only backend call is unhide_apps, and the exit is 0
s="$proto/scenarios/batch-signal.json"
start_live "$s"
tries=0
while [ $(grep -c '^\["cursor_position",' "$tmp/err") -lt 2 ]; do
  tries=$((tries + 1))
  [ "$tries" -le 100 ] || live_fail "batch SIGTERM: the batch did not start"
  sleep 0.05
done
kill -TERM "$pid"
rc=0
wait "$pid" || rc=$?
exec 3>&-
[ "$rc" -eq 0 ] || live_fail "batch SIGTERM: exit status $rc"
steps=$(grep -c '^\["cursor_position",' "$tmp/err")
[ "$steps" -lt 20 ] || live_fail "batch SIGTERM: the batch ran all its steps"
[ $(wc -l < "$tmp/out") -eq 2 ] || live_fail "batch SIGTERM: the abandoned batch was answered"
last=$(grep -n '^\["cursor_position",' "$tmp/err" | tail -n 1 | cut -d: -f1)
after=$(sed -n "$((last + 1)),\$p" "$tmp/err")
case "$after" in
  '["unhide_apps",'*) [ $(printf '%s\n' "$after" | wc -l) -eq 1 ] || live_fail "batch SIGTERM: calls other than unhide_apps after the signal" ;;
  *) live_fail "batch SIGTERM: calls other than unhide_apps after the signal" ;;
esac

# spec: 2026-12-12-app-approvals Task 3 Step 2: SIGTERM while an approval is pending closes the panel, unhides the host, writes nothing more (not even the cancellation end of input writes) and exits 0
s="$proto/scenarios/approval-eof.json"
start_live "$s"
wait_lines "$tmp/out" 3 || live_fail "approval SIGTERM: no elicitation request"
kill -TERM "$pid"
rc=0
wait "$pid" || rc=$?
exec 3>&-
[ "$rc" -eq 0 ] || live_fail "approval SIGTERM: exit status $rc"
[ "$(tail -n 2 "$tmp/err" | head -n 1 | cut -c1-15)" = '["panel_close",' ] || live_fail "approval SIGTERM: the panel was not closed"
tail -n 1 "$tmp/err" | grep -q '^\["unhide_apps",' || live_fail "approval SIGTERM: the last call is not unhide_apps"
[ $(wc -l < "$tmp/out") -eq 3 ] || live_fail "approval SIGTERM: something was written after the signal"
tail -n 1 "$tmp/out" | grep -q '"method":"elicitation/create"' || live_fail "approval SIGTERM: the last line is not the elicitation"

# spec: 2026-12-12-app-approvals final review F1: a client gone mid-approval (its end of stdout closed, then end of input) still gets the panel closed and every hidden app shown again before the cancellation's write fails, and the exit is 0
rm -f "$tmp/in" "$tmp/outp"
mkfifo "$tmp/in" "$tmp/outp"
head -n 3 < "$tmp/outp" > "$tmp/out" &
hpid=$!
"$tmp/runner-live" --live "$s" < "$tmp/in" > "$tmp/outp" 2> "$tmp/err" &
pid=$!
exec 3> "$tmp/in"
"$tmp/runner" --input-lines "$s" >&3
wait "$hpid" || live_fail "client gone: the reader failed"
exec 3>&-
rc=0
wait "$pid" || rc=$?
[ "$rc" -eq 0 ] || live_fail "client gone: exit status $rc"
[ "$(tail -n 2 "$tmp/err" | head -n 1 | cut -c1-15)" = '["panel_close",' ] || live_fail "client gone: the panel was not closed"
tail -n 1 "$tmp/err" | grep -q '^\["unhide_apps",' || live_fail "client gone: the last call is not unhide_apps"
s="$proto/scenarios/eof-unhide.json"
e="$proto/expected/eof-unhide.json"

# spec: 2026-12-08-native-engine Task 4 Step 1(c): with a 1 s idle threshold the host is unhidden while stdin stays open, and not again at EOF
CU_MAVERICKS_UNHIDE_IDLE=1
export CU_MAVERICKS_UNHIDE_IDLE
start_live "$s"
wait_lines "$tmp/out" 2 || live_fail "idle: no screenshot reply"
sleep 3
kill -0 "$pid" 2>/dev/null || live_fail "idle: the engine exited before EOF"
[ $(grep -c '^\["unhide_apps",' "$tmp/err") -eq 1 ] || live_fail "idle: no unhide_apps before EOF"
exec 3>&-
rc=0
wait "$pid" || rc=$?
unset CU_MAVERICKS_UNHIDE_IDLE
[ "$rc" -eq 0 ] || live_fail "idle: exit status $rc"
[ $(grep -c '^\["unhide_apps",' "$tmp/err") -eq 1 ] || live_fail "idle: unhide_apps called again at EOF"
"$tmp/runner" --check-calls "$e" "$tmp/err" || live_fail "idle: backend calls differ"
echo "PASS: live stdin loop: $live_count scenarios without idle, host or panel entries, the client log line, framing, SIGTERM, SIGHUP, SIGINT, SIGTERM during a batch, SIGTERM during an approval, a client gone mid-approval and idle unhide ($cc)"
