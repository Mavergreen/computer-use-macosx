#!/bin/sh
# platform: host-agnostic
set -eu
pkg=${1:?usage: check.sh PKG VERSION}
version=${2:?usage: check.sh PKG VERSION}
[ -f "$pkg" ] || { echo "Package missing: $pkg" >&2; exit 1; }
repo="$(cd "$(dirname "$0")/../.." && pwd)"
. "$repo/build/msc.sh"
read_pkg="$SHIPYARD_SCRIPTS/pkg_read.sh"
product=computer-use-macosx
registry="$SHIPYARD_SCRIPTS/product-name.sh"
id="$(sh "$registry" identifier "$product")"
updater="$(sh "$registry" updater-app "$product")"
[ "$(sh "$read_pkg" plist "$pkg" version)" = "$version" ]
sh "$read_pkg" facts "$pkg" | grep -Fx 'distribution os-version-min 10.9.5'
work="$(mktemp -d "${TMPDIR:-/tmp}/computer-use-payload.XXXXXX")"
trap 'rm -rf "$work"' EXIT
sh "$read_pkg" payload "$pkg" "$id" "$work"
root="$work/usr/local/mavergreen/$product"
test -x "$root/bin/$product"
for file in mcp_server.py cu_actions.py; do
  cmp "$root/libexec/$product/$file" "$repo/src/$file"
done
test -f "$work/${updater#/}/Contents/Info.plist"
