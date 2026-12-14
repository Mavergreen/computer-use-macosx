#!/bin/sh
# platform: macOS-only -- walks this shell's real process tree to its host app (process state only; no events, no screen)
# spec: .superpowers/specs/2026-12-09-host-detection-design.md "Tests" -- the real walk from a child of this shell finds the terminal, through tmux when inside it
set -eu
if [ "$(uname -s)" != Darwin ]; then
  echo 'host-live: not macOS -- skipping' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
cc=/usr/bin/cc
# platform: on macOS, /usr/bin/cc is an xcode-select shim that pops an install dialog
if ! xcode-select -p >/dev/null 2>&1; then
  echo "SKIP: no Command Line Tools ($cc is an xcode-select shim)" >&2
  exit 77
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-host-live.XXXXXX")"
stub=
cleanup() {
  if [ -n "$stub" ]; then
    kill -KILL "$stub" 2>/dev/null || :
    wait "$stub" 2>/dev/null || :
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
if ! $cc -fno-objc-arc -Wall -Werror -o "$tmp/host_probe" "$repo/tests/host/host_probe.m" \
    "$repo/src/mac/host_mac.m" "$repo/src/host_walk.c" -framework AppKit 2> "$tmp/cc.err"; then
  cat "$tmp/cc.err" >&2
  echo "FAIL: cannot build tests/host/host_probe.m" >&2
  exit 1
fi

field() {
  sed -n "s/^$1: //p" "$2"
}

# platform: a tmux server forks from the first client and leaves its parent, so any ancestor named tmux is a pane's server
under_tmux=no
if [ -n "${TMUX:-}" ]; then
  under_tmux=yes
else
  p=$$
  while [ "$p" -gt 1 ]; do
    case "$(ps -o comm= -p "$p" 2>/dev/null)" in
    tmux|*/tmux) under_tmux=yes; break ;;
    esac
    p="$(ps -o ppid= -p "$p" 2>/dev/null | tr -d ' ')"
    [ -n "$p" ] || break
  done
fi

status=0
"$tmp/host_probe" > "$tmp/plain" 2> "$tmp/plain.err" || status=$?
if [ "$status" -eq 77 ]; then
  cat "$tmp/plain.err" >&2
  echo 'host-live: no window server session to ask -- skipping' >&2
  exit 77
fi
if [ "$status" -ne 0 ]; then
  cat "$tmp/plain" "$tmp/plain.err" >&2
  echo "FAIL: the probe failed (exit $status)" >&2
  exit 1
fi
echo "host-live: as run (under tmux: $under_tmux):"
sed 's/^/  /' "$tmp/plain"
hosts="$(field hosts "$tmp/plain")"
if [ "$(field complete "$tmp/plain")" != yes ]; then
  echo "FAIL: the walk was not complete" >&2
  exit 1
fi
if [ "$under_tmux" = yes ] && [ -z "$hosts" ]; then
  echo "FAIL: under tmux, but no host found" >&2
  exit 1
fi

# spec: .superpowers/specs/2026-12-14-masked-screenshots-design.md item 4 -- a tmux answer is reused for 2 s, so a second walk runs no tmux
tmux_ms=
if [ "$under_tmux" = yes ] && [ -n "${TMUX:-}" ]; then
  server="$(printf '%s\n' "$TMUX" | cut -d, -f2)"
  "$tmp/host_probe" --tmux-twice "$server" > "$tmp/twice" 2>&1 || :
  echo "host-live: asking this tmux server twice:"
  sed 's/^/  /' "$tmp/twice"
  tmux_ms="$(field second_ms "$tmp/twice")"
  if [ "$(field same "$tmp/twice")" != yes ] || [ "${tmux_ms:-999}" -gt 5 ]; then
    echo "FAIL: the second tmux answer was not reused" >&2
    exit 1
  fi
fi

# spec: .superpowers/specs/2026-12-09-host-detection-design.md "Intent" -- Codex starts MCP servers with an allowlisted environment, so neither $TMUX nor TERM_PROGRAM arrives
status=0
env -i HOME="$HOME" PATH=/usr/bin:/bin TERM="${TERM:-dumb}" "$tmp/host_probe" > "$tmp/stripped" 2>&1 || status=$?
echo "host-live: with a stripped environment:"
sed 's/^/  /' "$tmp/stripped"
if [ "$status" -ne 0 ] || [ "$(field hosts "$tmp/stripped")" != "$hosts" ] ||
    [ "$(field complete "$tmp/stripped")" != yes ]; then
  echo "FAIL: a stripped environment found other hosts than '$hosts' (exit $status)" >&2
  exit 1
fi

# spec: .superpowers/specs/2026-12-09-host-detection-design.md "tmux" -- the tmux binary is the server's own executable, not whatever PATH finds
status=0
PATH=/nonexistent "$tmp/host_probe" > "$tmp/nopath" 2>&1 || status=$?
echo "host-live: with PATH=/nonexistent:"
sed 's/^/  /' "$tmp/nopath"
if [ "$status" -ne 0 ] || [ "$(field hosts "$tmp/nopath")" != "$hosts" ] ||
    [ "$(field complete "$tmp/nopath")" != yes ]; then
  echo "FAIL: PATH=/nonexistent found other hosts than '$hosts' (exit $status)" >&2
  exit 1
fi

# spec: .superpowers/specs/2026-12-09-host-detection-design.md "Constraints" -- a tmux query is bounded at about 1 s; a stub "tmux" that never answers must be killed and reaped
printf '%s\n' '#include <unistd.h>' 'int main(void) { sleep(10); return 0; }' > "$tmp/stub.c"
if ! $cc -o "$tmp/tmux" "$tmp/stub.c" 2> "$tmp/cc.err"; then
  cat "$tmp/cc.err" >&2
  echo "FAIL: cannot build the stub tmux" >&2
  exit 1
fi
"$tmp/tmux" &
stub=$!
# platform: the stub listens on no socket, so the reader falls back to $TMUX's first field
status=0
TMUX="$tmp/no-socket,1,0" "$tmp/host_probe" --tmux "$stub" > "$tmp/timeout" 2>&1 || status=$?
echo "host-live: asking a stub tmux that never answers:"
sed 's/^/  /' "$tmp/timeout"
why="$(field why "$tmp/timeout")"
ms="$(field elapsed_ms "$tmp/timeout")"
if [ "$status" -ne 0 ] || [ "$why" != "timed out" ] || [ -z "$ms" ] || [ "$ms" -gt 2000 ] ||
    [ "$(field unreaped "$tmp/timeout")" != no ]; then
  echo "FAIL: expected 'timed out' within about 2 s, its child reaped (exit $status)" >&2
  exit 1
fi
# platform: the reader's own stub child ran with "-S", so one still alive means it was not killed
if ps -axo command= | grep -F "$tmp/tmux -S" | grep -v grep >/dev/null; then
  echo "FAIL: the timed-out tmux child is still running" >&2
  exit 1
fi
kill -KILL "$stub" 2>/dev/null || :
wait "$stub" 2>/dev/null || :
stub=

# spec: .superpowers/specs/2026-12-09-host-detection-design.md "tmux" -- a server whose binary is gone fails at once with a reason, not a timeout
"$tmp/tmux" &
stub=$!
rm -f "$tmp/tmux"
status=0
TMUX="$tmp/no-socket,1,0" "$tmp/host_probe" --tmux "$stub" > "$tmp/gone" 2>&1 || status=$?
echo "host-live: asking a server whose binary is gone:"
sed 's/^/  /' "$tmp/gone"
gone="$(field why "$tmp/gone")"
gone_ms="$(field elapsed_ms "$tmp/gone")"
if [ "$status" -ne 0 ] || [ -z "$gone" ] || [ "$gone" = "timed out" ] || [ -z "$gone_ms" ] ||
    [ "$gone_ms" -gt 500 ] || [ "$(field unreaped "$tmp/gone")" != no ]; then
  echo "FAIL: expected a reason other than 'timed out' well under 1 s (exit $status)" >&2
  exit 1
fi
kill -KILL "$stub" 2>/dev/null || :
wait "$stub" 2>/dev/null || :
stub=
echo "PASS: the walk found '${hosts}' as run, stripped and without PATH;${tmux_ms:+ a repeated tmux answer came in ${tmux_ms} ms;} a silent tmux timed out in ${ms} ms; a gone binary failed in ${gone_ms} ms: $gone"
