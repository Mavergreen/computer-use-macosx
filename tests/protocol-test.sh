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
