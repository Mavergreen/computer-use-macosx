#!/bin/sh
# platform: macOS-only -- verifies the installed Mavericks package
set -eu
if [ -z "${CU_EXPECTED_VERSION:-}" ]; then
  echo 'Set CU_EXPECTED_VERSION to the version installed by this run.' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
prefix=/usr/local/mavergreen/computer-use-macosx
actual="$(/usr/libexec/PlistBuddy -c 'Print :version' "$prefix/mavergreen.plist")"
[ "$actual" = "$CU_EXPECTED_VERSION" ] || {
  printf 'Expected package version %s, installed %s\n' "$CU_EXPECTED_VERSION" "$actual" >&2
  exit 1
}
exec /usr/bin/python2.7 "$repo/tests/mcp-smoke.py" "$prefix/bin/computer-use-macosx"
