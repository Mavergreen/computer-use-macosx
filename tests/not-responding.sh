#!/bin/sh
# platform: macOS-only -- asks a 10.9 window server whether an idle engine is not responding
# spec: tests/PARITY.md "May change" -- a FAIL means "(Not Responding)" is not fixed, not that anything regressed; the spec calls the fix welcome, not required
set -eu
if [ "$(launchctl managername 2>/dev/null)" != Aqua ]; then
  echo 'not-responding: no Aqua session -- skipping' >&2
  exit 77
fi
if [ -z "${CU_NATIVE_BIN:-}" ]; then
  echo 'not-responding: set CU_NATIVE_BIN to the engine to probe -- skipping' >&2
  exit 77
fi
# The trigger below launches and quits TextEdit; never touch someone's documents.
if pgrep -x TextEdit >/dev/null 2>&1; then
  echo 'not-responding: TextEdit is running; quit it first -- skipping' >&2
  exit 77
fi
expect="${CU_PROBE_EXPECT:-responsive}"
case "$expect" in
responsive|unresponsive) ;;
*) echo "not-responding: CU_PROBE_EXPECT must be responsive or unresponsive, not $expect" >&2; exit 2 ;;
esac
repo="$(cd "$(dirname "$0")/.." && pwd)"
cc="${CC:-cc}"
set -- $cc
if ! command -v "$1" >/dev/null 2>&1; then
  echo "SKIP: no C compiler ($cc)" >&2
  exit 77
fi
# platform: on macOS, /usr/bin/cc is an xcode-select shim that pops an install dialog
case "$(command -v "$1")" in
/usr/bin/*)
  if ! xcode-select -p >/dev/null 2>&1; then
    echo "SKIP: no Command Line Tools ($cc is an xcode-select shim)" >&2
    exit 77
  fi
  ;;
esac

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-not-responding.XXXXXX")"
pid=
textedit=
cleanup() {
  if [ -n "$textedit" ]; then
    osascript -e 'tell application "/Applications/TextEdit.app" to quit saving no' >/dev/null 2>&1 || :
  fi
  if [ -n "$pid" ]; then
    kill -TERM "$pid" 2>/dev/null || :
    wait "$pid" 2>/dev/null || :
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
if ! $cc -o "$tmp/probe" "$repo/tests/unresponsive-probe.c" -framework ApplicationServices 2> "$tmp/cc.err"; then
  cat "$tmp/cc.err" >&2
  echo "FAIL: cannot build tests/unresponsive-probe.c" >&2
  exit 1
fi

# An idle engine reads responsive however long it idles: the window server
# only calls an app unresponsive once something waits in its queue undrained.
# On a live desktop something always arrives -- another app launching, coming
# forward and quitting sends every registered app a notice -- so the test
# plays that part with a disposable TextEdit, then gives the engine `drain`
# seconds to take the notice before asking. The old engine reads unresponsive
# about 8 s after TextEdit quits.
settle=5
drain=12
{
  printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"not-responding","version":"1"}}}'
  printf '%s\n' '{"jsonrpc":"2.0","method":"notifications/initialized"}'
  printf '%s\n' '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"cursor_position","arguments":{}}}'
  sleep $((settle + drain + 15))
} 2>/dev/null | (
  unset TERM_PROGRAM __CFBundleIdentifier
  CU_MAVERICKS_LOG="$tmp/server.log" exec "$CU_NATIVE_BIN"
) > "$tmp/out" 2> "$tmp/err" &
pid=$!
sleep "$settle"
if ! kill -0 "$pid" 2>/dev/null; then
  cat "$tmp/err" >&2
  echo "FAIL: $CU_NATIVE_BIN exited before the probe" >&2
  exit 1
fi
if ! grep -E '"id"[[:space:]]*:[[:space:]]*2([^0-9]|$)' "$tmp/out" | grep -q '"result"'; then
  cat "$tmp/out" "$tmp/err" >&2
  echo "FAIL: $CU_NATIVE_BIN did not answer the cursor_position call" >&2
  exit 1
fi
# $pid is the subshell that exec'd the engine, so it is the engine's pid.
textedit=yes
open -a TextEdit --args -NSShowAppCentricOpenPanelInsteadOfUntitledFile NO -ApplePersistenceIgnoreState YES
sleep 3
osascript -e 'tell application "/Applications/TextEdit.app" to activate' >/dev/null
sleep 1
osascript -e 'tell application "/Applications/TextEdit.app" to quit saving no' >/dev/null
textedit=
sleep "$drain"
if ! kill -0 "$pid" 2>/dev/null; then
  cat "$tmp/err" >&2
  echo "FAIL: $CU_NATIVE_BIN exited before the probe" >&2
  exit 1
fi
status=0
got="$("$tmp/probe" "$pid")" || status=$?
if [ "$status" -eq 77 ]; then
  echo "SKIP: this macOS cannot say whether an app is unresponsive" >&2
  exit 77
fi
if [ "$status" -eq 3 ]; then
  echo "FAIL: $CU_NATIVE_BIN is not registered with the window server, so nothing was tested" >&2
  exit 1
fi
if [ "$status" -gt 1 ]; then
  echo "FAIL: the probe failed (exit $status)" >&2
  exit 1
fi
if [ "$got" != "$expect" ]; then
  echo "FAIL: $CU_NATIVE_BIN is $got ${drain}s after another app came and went; expected $expect" >&2
  exit 1
fi
echo "PASS: $CU_NATIVE_BIN is $got ${drain}s after another app came and went"
