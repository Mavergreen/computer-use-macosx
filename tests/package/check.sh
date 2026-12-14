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
slices="$(sh "$SHIPYARD_SCRIPTS/macho-slices.sh" "$root/bin/$product")" || {
  echo "bin/$product is not a Mach-O executable" >&2
  exit 1
}
[ "$(printf '%s\n' "$slices" | awk '{ print $1, $2 }')" = 'x86_64 EXECUTE' ] || {
  printf 'bin/%s must be one x86_64 executable slice, found:\n%s\n' "$product" "$slices" >&2
  exit 1
}
[ ! -e "$root/libexec/$product" ] || { echo "libexec/$product must not exist" >&2; exit 1; }
test -f "$root/share/doc/$product/LICENSE-yyjson"
grep -q 'MIT License' "$root/share/doc/$product/LICENSE-yyjson"
cmp "$repo/man/$product.1" "$root/share/man/man1/$product.1"
test -f "$work/${updater#/}/Contents/Info.plist"
archive="$(dirname "$pkg")/$product-$version-macos-x86_64.tar.gz"
sh "$SHIPYARD_SCRIPTS/check-standalone-archive.sh" --repo "$repo" "$archive"
tar -xzf "$archive" -C "$work"
cmp "$work/$product-$version/bin/$product" "$root/bin/$product"
cmp "$work/$product-$version/share/doc/$product/LICENSE-yyjson" "$root/share/doc/$product/LICENSE-yyjson"
cmp "$work/$product-$version/share/man/man1/$product.1" "$root/share/man/man1/$product.1"
