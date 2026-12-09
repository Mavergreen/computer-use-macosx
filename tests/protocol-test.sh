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

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-protocol-test.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
printf 'int main(void) { return 0; }\n' > "$tmp/probe.c"
if ! $cc -o "$tmp/probe" "$tmp/probe.c" >/dev/null 2>&1; then
  echo "SKIP: $cc cannot build a host binary" >&2
  exit 77
fi

cflags="-std=c99 -Wall -Wextra -Werror -O1"
if ! $cc $cflags -o "$tmp/unit" \
    "$repo/src/json.c" "$repo/src/py.c" "$repo/tests/protocol/unit.c" -lm; then
  echo "FAIL: unit tests do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/unit"; then
  echo "FAIL: unit tests" >&2
  exit 1
fi
echo "PASS: JSON and Python-semantics unit tests ($cc)"

proto="$repo/tests/protocol"
if ! $cc $cflags -o "$tmp/runner" \
    "$repo/src/json.c" "$repo/src/py.c" "$repo/src/server.c" \
    "$proto/fake_backend.c" "$proto/runner.c" -lm; then
  echo "FAIL: protocol runner does not compile with $cc" >&2
  exit 1
fi
pass=0
skip=0
fail=0
for s in "$proto"/scenarios/*.json; do
  [ -f "$s" ] || continue
  rc=0
  "$tmp/runner" "$s" "$proto/expected/$(basename "$s")" || rc=$?
  case "$rc" in
    0) pass=$((pass + 1)) ;;
    77) skip=$((skip + 1)) ;;
    *) fail=$((fail + 1)) ;;
  esac
done
rc=0
"$tmp/runner" --tools-list "$proto/scenarios/handshake.json" "$proto/expected/handshake.json" || rc=$?
[ "$rc" -eq 0 ] || fail=$((fail + 1))
if [ "$fail" -ne 0 ] || [ "$pass" -eq 0 ]; then
  echo "FAIL: $fail protocol scenario check(s) failed, $pass passed, $skip skipped ($cc)" >&2
  exit 1
fi
echo "PASS: $pass protocol scenarios match the recordings, $skip SKIP (task 4) ($cc)"
