#!/bin/sh
# platform: macOS-only -- opens the engine's own approval panel for a few seconds and answers it in-process (performClick:, no events posted, no other app touched)
# spec: .superpowers/specs/2026-12-12-app-approvals-design.md "Panel rules" -- the panel belongs to the server process and is shown without activating any other app
set -eu
if [ "$(uname -s)" != Darwin ]; then
  echo 'panel-live: not macOS -- skipping' >&2
  exit 77
fi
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

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-panel-live.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
src="$repo/src"
if ! $cc -fno-objc-arc -Wall -Werror -o "$tmp/panel_probe" "$repo/tests/host/panel_probe.m" \
    "$src/mac/backend.m" "$src/mac/host_mac.m" "$src/host_walk.c" \
    -framework AppKit -framework ApplicationServices -framework Foundation -lm 2> "$tmp/cc.err"; then
  cat "$tmp/cc.err" >&2
  echo "FAIL: cannot build tests/host/panel_probe.m ($cc)" >&2
  exit 1
fi
# platform: the probe exits by itself within 10 s; the backend's host walk is not what is tested, so it is skipped
probe() {
  status=0
  CU_MAVERICKS_HOST=none "$tmp/panel_probe" "$@" > "$tmp/out" 2> "$tmp/err" || status=$?
  if [ "$status" -eq 77 ]; then
    cat "$tmp/err" >&2
    echo 'panel-live: no window server session -- skipping' >&2
    exit 77
  fi
  sed 's/^/  /' "$tmp/out"
  if [ "$status" -ne 0 ]; then
    cat "$tmp/err" >&2
    echo "FAIL: the panel probe $* failed (exit $status, $cc)" >&2
    exit 1
  fi
  # platform: AppKit's -terminate: calls exit(0) itself, so a clean exit counts only with the probe's own PASS line last
  if [ "$(tail -n 1 "$tmp/out")" != PASS ]; then
    cat "$tmp/err" >&2
    echo "FAIL: the panel probe $* exited 0 without its PASS line: something else ended it ($cc)" >&2
    exit 1
  fi
}
probe
probe --terminate
probe --early-quit
echo "PASS: the approval panel showed on screen without changing the frontmost app; Deny, Allow with a cleared checkbox, the close box and cu_panel_close each answered as the contract says; a second panel was refused while one was up; sixty apps scrolled with the buttons on screen; an exception AppKit reported reached the log; a quit request, a direct -terminate: and a quit sent from another process as the event loop starts each took the stop path ($cc)"
