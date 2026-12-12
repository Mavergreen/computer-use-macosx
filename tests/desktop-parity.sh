#!/bin/sh
# platform: macOS-only -- drives a real 10.9 desktop
set -eu
if [ "$(launchctl managername 2>/dev/null)" != Aqua ]; then
  echo 'desktop-parity: no Aqua session -- skipping' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
server="${CU_NATIVE_BIN:-/usr/local/mavergreen/computer-use-macosx/bin/computer-use-macosx}"
work="$(mktemp -d "${TMPDIR:-/tmp}/cu-desktop-parity.XXXXXX")"
pid=
interrupted() {
  if [ -n "$pid" ]; then
    kill -TERM "$pid" 2>/dev/null || :
    wait "$pid" 2>/dev/null || :
  fi
  rm -rf "$work"
  exit "$1"
}
trap 'rm -rf "$work"' EXIT
trap 'interrupted 129' HUP
trap 'interrupted 130' INT
trap 'interrupted 143' TERM
servers() {
  for f in "$work"/server-*.stderr; do
    [ -f "$f" ] || continue
    echo "--- $(basename "$f")" >&2
    cat "$f" >&2
  done
}
# spec: .superpowers/specs/2026-12-12-app-approvals-design.md "Tests" -- the first two runs drive Stickies, the clipboard and the desktop at the screen's centre, so Stickies and Finder (approved to click the desktop) are granted through the environment and never wait on the approval panel; TextEdit, their host, is never granted; the third run in tests/desktop/scenario.json sets its own, and answers the panel on purpose
echo 'desktop-parity: while it runs, every app except Stickies, Finder and the ones the third run grants is hidden; they reappear when the server idles or exits' >&2
CU_MAVERICKS_APPS=com.apple.Stickies,com.apple.finder CU_MAVERICKS_GRANTS=clipboardRead,clipboardWrite CU_PARITY_SHOTS="$work" /usr/bin/python2.7 "$repo/tests/desktop/drive.py" "$server" "$work/got.json" 2> "$work/drive.err" &
pid=$!
status=0
wait "$pid" || status=$?
pid=
if [ "$status" -eq 77 ]; then
  cat "$work/drive.err" >&2
  exit 77
elif [ "$status" -ne 0 ]; then
  cat "$work/drive.err" >&2
  servers
  echo "FAIL: drive.py against $server" >&2
  exit 1
fi
if ! /usr/bin/python2.7 "$repo/tests/desktop/drive.py" --match "$repo/tests/desktop/expected.json" "$work/got.json"; then
  servers
  echo "FAIL: $server differs from tests/desktop/expected.json" >&2
  exit 1
fi
if ! /usr/bin/python2.7 "$repo/tests/desktop/drive.py" --compare "$work/first.jpg" "$work/screen.png"; then
  servers
  echo "FAIL: the first screenshot differs from screencapture" >&2
  exit 1
fi
echo "PASS: $server matches tests/desktop/expected.json"
