#!/bin/sh
# platform: macOS-only -- holds modifier keys on a real 10.9 desktop
# platform: a key-down on a modifier's keycode leaves 10.9 reading the modifier up, and a chord's flags stay set until a modifier goes up, so this checks Shift reads down during a hold and nothing stays down after a chord, a hold or a stop signal
set -eu
if [ "$(launchctl managername 2>/dev/null)" != Aqua ]; then
  echo 'modifier-state: no Aqua session -- skipping' >&2
  exit 77
fi
if [ -z "${CU_NATIVE_BIN:-}" ]; then
  echo 'modifier-state: set CU_NATIVE_BIN to the engine to test -- skipping' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
status=0
/usr/bin/python2.7 "$repo/tests/desktop/modifiers.py" "$CU_NATIVE_BIN" || status=$?
case "$status" in
0) echo "PASS: $CU_NATIVE_BIN holds and releases modifiers as a keyboard does" ;;
77) exit 77 ;;
*) echo "FAIL: $CU_NATIVE_BIN, modifier state (exit $status)" >&2; exit 1 ;;
esac
