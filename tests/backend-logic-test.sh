#!/bin/sh
# platform: macOS-only -- links the Objective-C backend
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

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-backend-logic.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
printf 'int main(void) { return 0; }\n' > "$tmp/probe.c"
if ! $cc -o "$tmp/probe" "$tmp/probe.c" >/dev/null 2>&1; then
  echo "SKIP: $cc cannot build a host binary" >&2
  exit 77
fi
src="$repo/src"
if ! $cc -Wall -Werror -fno-objc-arc -DCU_LEGACY_BACKEND -o "$tmp/logic" \
    "$src/json.c" "$src/py.c" "$src/b64.c" "$src/sys_posix.c" "$src/mac/cu_actions.m" \
    "$repo/tests/backend/logic_test.c" \
    -framework AppKit -framework ApplicationServices -framework Foundation -lm; then
  echo "FAIL: the backend logic test does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/logic" "$repo/tests/backend/logic-expected.json"; then
  echo "FAIL: the backend's pure helpers differ from cu_actions.py ($cc)" >&2
  exit 1
fi
echo "PASS: parse_modifiers, _parse_combo, _CHAR_TO_KEY, the scroll direction and amount, and key's repeat match cu_actions.py ($cc)"
