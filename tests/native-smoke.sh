#!/bin/sh
# platform: macOS-only -- runs the native engine in a logged-in 10.9 session
set -eu
if [ -z "${CU_NATIVE_BIN:-}" ]; then
  echo 'Set CU_NATIVE_BIN to the native computer-use-macosx executable.' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
exec /usr/bin/python2.7 "$repo/tests/mcp-smoke.py" "$CU_NATIVE_BIN"
