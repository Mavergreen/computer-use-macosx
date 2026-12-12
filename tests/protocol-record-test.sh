#!/bin/sh
# platform: macOS-only -- runs the Python reference engine with Mavericks' system python2.7
set -eu
repo="$(cd "$(dirname "$0")/.." && pwd)"
py=/usr/bin/python2.7
[ -x "$py" ] || { echo "SKIP: $py is not available" >&2; exit 77; }
"$py" "$repo/tests/desktop/drive.py" --self-test-match || { echo "FAIL: drive.py's mentions comparator self-test" >&2; exit 1; }
"$py" "$repo/tests/desktop/drive.py" --self-test-ready || { echo "FAIL: drive.py's readiness guard self-test" >&2; exit 1; }
sha="$(cat "$repo/tests/protocol/REFERENCE")"
if ! command -v git >/dev/null 2>&1; then
  echo "SKIP: no git" >&2
  exit 77
fi
# platform: on macOS, /usr/bin/git is an xcode-select shim that pops an install dialog
if [ "$(uname -s)" = Darwin ]; then
  case "$(command -v git)" in
  /usr/bin/*)
    if ! xcode-select -p >/dev/null 2>&1; then
      echo "SKIP: no Command Line Tools (git is an xcode-select shim)" >&2
      exit 77
    fi
    ;;
  esac
fi
if ! git -C "$repo" cat-file -e "$sha:src/mcp_server.py" 2>/dev/null; then
  echo "SKIP: reference commit $sha is unreachable (shallow checkout?)" >&2
  exit 77
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-protocol-record.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/src" "$tmp/out" "$tmp/flat"
git -C "$repo" show "$sha:src/mcp_server.py" > "$tmp/src/mcp_server.py"

status=0
count=0
skipped=0
for s in "$repo"/tests/protocol/scenarios/*.json; do
  [ -f "$s" ] || continue
  name="$(basename "$s")"
  # spec: tests/PARITY.md "Engine-only scenarios": asking the person is new, so Python has nothing to compare
  if grep -q '^"engine_only": true,$' "$s"; then
    skipped=$((skipped + 1))
    continue
  fi
  count=$((count + 1))
  if ! PYTHONHASHSEED=0 "$py" "$repo/tests/protocol/record.py" "$tmp/src" "$s" "$tmp/out/$name"; then
    echo "FAIL $name: recording failed" >&2
    status=1
  elif ! "$py" "$repo/tests/protocol/flatten.py" "$repo/tests/protocol/expected/$name" "$tmp/flat/$name"; then
    echo "FAIL $name: cannot read tests/protocol/expected/$name" >&2
    status=1
  elif ! cmp -s "$tmp/out/$name" "$tmp/flat/$name"; then
    echo "FAIL $name: differs from tests/protocol/expected/$name" >&2
    diff "$tmp/flat/$name" "$tmp/out/$name" >&2 || :
    status=1
  fi
done
for e in "$repo"/tests/protocol/expected/*.json; do
  [ -f "$e" ] || continue
  name="$(basename "$e")"
  [ -f "$repo/tests/protocol/scenarios/$name" ] || {
    echo "FAIL $name: expected file has no scenario" >&2
    status=1
  }
done
[ "$count" -gt 0 ] || { echo "FAIL: no scenarios" >&2; status=1; }
[ "$status" -eq 0 ] && echo "PASS: $count scenarios match the Python engine at $sha ($skipped engine-only skipped)"
exit "$status"
