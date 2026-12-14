#!/bin/sh
# platform: host-agnostic
set -eu
[ "$#" -eq 3 ] || { echo 'usage: build-pkg.sh BUILD_DIR VERSION PKG_OUT' >&2; exit 2; }
build=$1
version=$2
out=$3
repo="$(cd "$(dirname "$0")/.." && pwd)"
. "$repo/build/msc.sh"
product=computer-use-macosx
id="$(sh "$SHIPYARD_SCRIPTS/product-name.sh" identifier "$product")"
work="$(mktemp -d "${TMPDIR:-/tmp}/computer-use-pkg.XXXXXX")"
trap 'rm -rf "$work"' EXIT
root="$work/root"
archive="$(dirname "$out")/$product-$version-macos-x86_64.tar.gz"
prefix="$work/archive/usr/local/mavergreen/$product"
install -d "$prefix/bin" "$prefix/share/doc/$product" "$prefix/share/man/man1"
install -m 755 "$build/$product" "$prefix/bin/$product"
install -m 644 "$repo/LICENSE" "$repo/PROVENANCE.md" "$prefix/share/doc/$product/"
install -m 644 "$repo/man/$product.1" "$prefix/share/man/man1/$product.1"
yyjson_digest="$(sed -n 's/^DIGEST=//p' "$repo/components/yyjson/version")"
install -m 644 "$build/yyjson-$yyjson_digest/LICENSE" "$prefix/share/doc/$product/LICENSE-yyjson"
mkdir -p "$(dirname "$out")"
sh "$SHIPYARD_SCRIPTS/stage_standalone.sh" "$work/archive" "$product" "$version" x86_64 "$archive"
sh "$SHIPYARD_SCRIPTS/stage_pkg_from_archive.sh" --repo "$repo" \
  "$archive" "$repo/packaging/$product.standalone-bundled" "$root"
sh "$SHIPYARD_SCRIPTS/stage_product.sh" --stage "$root" --product "$product" \
  --name "Mavericks Computer Use" --version "$version" --scripts-out "$work/scripts" \
  --updater-app "$build/$product-updater.app"
sh "$SHIPYARD_SCRIPTS/build_component_pkg.sh" --root "$root" --identifier "$id" \
  --version "$version" --install-location / --scripts "$work/scripts" --out "$work/component.pkg"
sh "$SHIPYARD_SCRIPTS/set_install_floor.sh" --identifier "$id" --title "Computer Use for Mavericks" \
  --component "$work/component.pkg" --out "$out" --require-scripts --host-arch x86_64
