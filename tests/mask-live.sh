#!/bin/sh
# platform: macOS-only -- captures the real display, with a window of an app that has no bundle id
# spec: .superpowers/specs/2026-12-14-masked-screenshots-design.md "Test" -- a window that survives the hide and belongs to no kept app is covered in gray; unmasked, it shows
set -eu
if [ "$(uname -s)" != Darwin ]; then
  echo 'mask-live: not macOS -- skipping' >&2
  exit 77
fi
repo="$(cd "$(dirname "$0")/.." && pwd)"
cc=/usr/bin/cc
# platform: on macOS, /usr/bin/cc is an xcode-select shim that pops an install dialog
if ! xcode-select -p >/dev/null 2>&1; then
  echo "SKIP: no Command Line Tools ($cc is an xcode-select shim)" >&2
  exit 77
fi
tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-mask-live.XXXXXX")"
red=
cleanup() {
  if [ -n "$red" ]; then
    kill "$red" 2>/dev/null || :
    wait "$red" 2>/dev/null || :
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
trap 'exit 129' HUP

# platform: 10.9 has no git, so the pinned yyjson comes as GitHub's tarball of its commit, cached
. "$repo/build/msc.sh"
yy_field() { sed -n "s/^$1=//p" "$repo/components/yyjson/version"; }
yyjson="${MAVERICKS_SOURCE_CACHE:-${TMPDIR:-/tmp}/cu-source-cache}/yyjson-$(yy_field DIGEST)"
if ! sh "$SHIPYARD_SCRIPTS/fetch_pinned_source.sh" "$(yy_field REPO)" "$(yy_field DIGEST)" \
    "$(yy_field SHA256)" "$yyjson" >/dev/null 2>"$tmp/fetch.err"; then
  cat "$tmp/fetch.err" >&2
  echo "FAIL: cannot fetch the yyjson pinned in components/yyjson/version" >&2
  exit 1
fi
frameworks="-framework AppKit -framework ApplicationServices -framework Foundation"
# spec: 2026-12-09-idiomatic-engine final review item 2 -- yyjson is third-party code, built without -Werror
if ! $cc -std=c99 -O1 -I"$yyjson/src" -c -o "$tmp/yyjson.o" "$yyjson/src/yyjson.c" 2> "$tmp/cc.err" ||
    ! $cc -fno-objc-arc -Wall -Werror -o "$tmp/red_window" "$repo/tests/mask/red_window.m" $frameworks 2> "$tmp/cc.err" ||
    ! $cc -fno-objc-arc -Wall -Werror -o "$tmp/mask_probe" "$repo/tests/mask/mask_probe.m" "$repo/src/mac/backend.m" \
      "$repo/src/mac/host_mac.m" "$repo/src/host_walk.c" "$repo/src/core/text.c" "$repo/src/sys_posix.c" \
      "$repo/src/sys_files.c" "$tmp/yyjson.o" -I"$yyjson/src" $frameworks -lm 2>> "$tmp/cc.err"; then
  cat "$tmp/cc.err" >&2
  echo "FAIL: cannot build tests/mask" >&2
  exit 1
fi

"$tmp/red_window" &
red=$!
sleep 1   # let the window server show it
status=0
perl -e 'alarm 30; exec @ARGV' "$tmp/mask_probe" "$red" > "$tmp/out" 2>&1 || status=$?
sed 's/^/  /' "$tmp/out"
if [ "$status" -eq 77 ]; then
  echo 'mask-live: the screen is locked -- skipping' >&2
  exit 77
fi
if [ "$status" -ne 0 ]; then
  echo "FAIL: the probe failed (exit $status; 142 is a capture that never returned)" >&2
  exit 1
fi
# spec: the JPEG moves a flat colour by a few levels; the display's profile moves pure red further (239 68 22, 2026-12-14)
awk '
  $1 == "unmasked:" { r = $2; g = $3; b = $4 + 0 }
  $1 == "masked:" { mr = $2; mg = $3; mb = $4 + 0; n = $7 }
  END {
    if (!(r > 200 && g < 110 && b < 110)) { print "FAIL: unmasked, the window is not red"; exit 1 }
    if (!(mr > 112 && mr < 144 && mg > 112 && mg < 144 && mb > 112 && mb < 144)) { print "FAIL: masked, the window is not gray"; exit 1 }
    if (n < 1) { print "FAIL: masked, no window was counted"; exit 1 }
  }' "$tmp/out" >&2
echo "PASS: an unbundled window shows red unmasked and gray masked, and is counted"
