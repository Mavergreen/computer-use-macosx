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
if ! $cc $cflags -o "$tmp/unit" \
    "$repo/src/json.c" "$repo/src/py.c" "$repo/src/b64.c" "$repo/tests/protocol/unit.c" -lm; then
  echo "FAIL: unit tests do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/unit"; then
  echo "FAIL: unit tests" >&2
  exit 1
fi
echo "PASS: JSON and Python-semantics unit tests ($cc)"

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
if ! $cc $cflags -I"$YYJSON_SRC/src" -o "$tmp/yyjson_unit" \
    "$repo/tests/protocol/yyjson_unit.c" "$YYJSON_SRC/src/yyjson.c"; then
  echo "FAIL: yyjson unit test does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/yyjson_unit"; then
  echo "FAIL: yyjson unit test ($cc)" >&2
  exit 1
fi
echo "PASS: yyjson unit test ($cc)"

proto="$repo/tests/protocol"
src="$repo/src"
yyflags="-I$YYJSON_SRC/src"
mkdir "$tmp/obj"
for f in json py b64 server sys_posix sys_files stdin_loop; do
  if ! $cc $cflags -DCU_LEGACY_BACKEND -c -o "$tmp/obj/$f.o" "$src/$f.c"; then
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
    "$src/json.c" "$src/sys_files.c" "$proto/sys_files_unit.c" -lm; then
  echo "FAIL: sys_files unit checks do not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/sys_files_unit"; then
  echo "FAIL: sys_files unit checks" >&2
  exit 1
fi
if ! $cc $cflags $yyflags -o "$tmp/runner" \
    "$src"/core/*.c "$YYJSON_SRC/src/yyjson.c" \
    "$proto/fake_backend.c" "$proto/fake_clock.c" "$proto/runner.c" -lm; then
  echo "FAIL: protocol runner does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/runner" --self-test-mentions; then
  echo "FAIL: the mentions comparator self-test ($cc)" >&2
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
"$tmp/runner" --tools-list "$proto/scenarios/handshake.json" "$proto/expected/handshake.json" ||
  fail=$((fail + 1))
if [ "$fail" -ne 0 ] || [ "$pass" -eq 0 ]; then
  echo "FAIL: $fail protocol scenario check(s) failed, $pass passed, $skip skipped ($cc)" >&2
  exit 1
fi
echo "PASS: $pass protocol scenarios match the recordings, $skip wait for Task 4 ($cc)"

# spec: 2026-12-09-idiomatic-engine Task 4 (the stdin loop over the core)
echo "SKIP (task 4): the live stdin loop, framing, signals and idle unhide ($cc)"
