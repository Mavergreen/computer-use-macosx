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
# platform: 10.9 has no git, so the pinned yyjson comes as GitHub's tarball of its commit, cached
. "$repo/build/msc.sh"
yy_field() { sed -n "s/^$1=//p" "$repo/components/yyjson/version"; }
yyjson="${MAVERICKS_SOURCE_CACHE:-${TMPDIR:-/tmp}/cu-source-cache}/yyjson-$(yy_field DIGEST)"
if ! sh "$SHIPYARD_SCRIPTS/fetch_pinned_source.sh" "$(yy_field REPO)" "$(yy_field DIGEST)" \
    "$(yy_field SHA256)" "$yyjson" >/dev/null 2>"$tmp/fetch.err"; then
  echo "FAIL: cannot fetch the yyjson pinned in components/yyjson/version" >&2
  cat "$tmp/fetch.err" >&2
  exit 1
fi
src="$repo/src"
# spec: 2026-12-09-idiomatic-engine final review item 2: yyjson is third-party code, built without -Werror as CMake builds it
if ! $cc -I"$yyjson/src" -c -o "$tmp/yyjson.o" "$yyjson/src/yyjson.c"; then
  echo "FAIL: yyjson does not compile with $cc" >&2
  exit 1
fi
# spec: 2026-12-09-idiomatic-engine flags-research.md section 4 (testing, pure): with CU_BACKEND_RECORD_EVENTS the backend records the events key, type, hold_key and a click build, in place of posting them
if ! $cc -Wall -Werror -fno-objc-arc -DCU_BACKEND_RECORD_EVENTS -I"$yyjson/src" -o "$tmp/logic" \
    "$src/mac/backend.m" "$src/mac/host_mac.m" "$src/host_walk.c" "$src/core/text.c" "$repo/tests/backend/logic_test.c" "$tmp/yyjson.o" \
    -framework AppKit -framework ApplicationServices -framework Foundation -lm; then
  echo "FAIL: the backend logic test does not compile with $cc" >&2
  exit 1
fi
if ! "$tmp/logic" "$repo/tests/backend/logic-expected.json"; then
  echo "FAIL: the backend's keyboard and scroll rules differ from tests/backend/logic-expected.json, or its events or hiding from logic_test.c's ($cc)" >&2
  exit 1
fi
echo "PASS: parse_modifiers, the key combos, the character keys, the scroll amounts and key's repeat match tests/backend/logic-expected.json, and the events of key, type, hold_key and a click match logic_test.c's, hiding hides the hosts and every app not kept (each instance), hides again an app the user showed, leaves an app the user hid alone, counts only apps still hidden, and takes the apps from a window list it is given, cu_app_tier gives the tiers and warnings logic_test.c lists, cu_owner_at_point's window rule gives the owners it lists, the hide's window rule picks the windows it lists, and the mask's rule covers the windows it lists ($cc)"
