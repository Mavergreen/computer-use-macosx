#!/bin/sh
# platform: host-agnostic
set -eu
repo="$(cd "$(dirname "$0")/.." && pwd)"
launcher="$repo/bin/computer-use-macosx"
[ -x "$launcher" ] || { echo "Missing executable launcher: $launcher" >&2; exit 1; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/computer-use-launcher.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT
tmp="$(CDPATH= cd -P "$tmp" && pwd)"
prefix="$tmp/product with spaces"
mkdir -p "$prefix/bin" "$prefix/libexec/computer-use-macosx" "$tmp/bin" "$tmp/unrelated"
grep -Fq 'exec /usr/bin/python2.7 ' "$launcher"
sed 's|exec /usr/bin/python2.7 |exec "$CU_TEST_INTERPRETER" |' "$launcher" > "$prefix/bin/computer-use-macosx"
chmod +x "$prefix/bin/computer-use-macosx"
: > "$prefix/libexec/computer-use-macosx/mcp_server.py"
ln -s '../product with spaces/bin/computer-use-macosx' "$tmp/bin/computer-use-macosx"
cat > "$tmp/interpreter" <<'STUB'
#!/bin/sh
set -eu
[ "$#" -eq 3 ]
[ "$1" = "$CU_TEST_SERVER" ]
[ -f "$1" ]
[ "$2" = 'two words' ]
[ "$3" = '' ]
IFS= read -r line
printf '%s\n' "$line"
exit 23
STUB
chmod +x "$tmp/interpreter"
CU_TEST_INTERPRETER="$tmp/interpreter"
CU_TEST_SERVER="$prefix/libexec/computer-use-macosx/mcp_server.py"
export CU_TEST_INTERPRETER CU_TEST_SERVER
cd "$tmp/unrelated"
for command in "$prefix/bin/computer-use-macosx" "$tmp/bin/computer-use-macosx"; do
  rc=0
  result="$(printf '%s\n' '{"id":1}' | "$command" 'two words' '')" || rc=$?
  [ "$rc" = 23 ] || { echo "$command: expected exit 23, got $rc" >&2; exit 1; }
  [ "$result" = '{"id":1}' ] || { echo "$command: stdio changed" >&2; exit 1; }
done
