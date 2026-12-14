#!/bin/sh
# platform: host-agnostic -- needs a C compiler and python2.7 (or python3)
# spec: 2026-12-12-app-approvals Task 1 -- reexpect.sh NAME... rewrites tests/protocol/expected/NAME.json from `runner --emit`, keeping what Python recorded under "recorded"
set -eu
repo="$(cd "$(dirname "$0")/../.." && pwd)"
proto="$repo/tests/protocol"
if [ "$#" -eq 0 ]; then
  cat >&2 <<'USAGE'
usage: sh tests/protocol/reexpect.sh NAME...
Rewrites tests/protocol/expected/NAME.json from `runner --emit`: the new top
level is what the engine does now; where it differs from the old one, the old
one goes under "recorded" unless one is already there. An annotated stdout
entry stays while the engine's reply still satisfies it, and gives way to the
emitted line when not. A call that Python's "recorded" (or else the old file)
has, equal by value, keeps that spelling (1, not 1.0). A diff is printed for
review.
RUNNER=path uses a runner already built; otherwise one is built with $CC.
USAGE
  exit 2
fi

py=/usr/bin/python2.7
[ -x "$py" ] || py="$(command -v python3 || command -v python2.7 || command -v python)"
[ -n "$py" ] || { echo "reexpect: no python" >&2; exit 2; }

tmp="$(mktemp -d "${TMPDIR:-/tmp}/cu-reexpect.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT

runner="${RUNNER:-}"
if [ -z "$runner" ]; then
  cc="${CC:-cc}"
  # platform: the pinned yyjson is fetched the way protocol-test.sh fetches it
  . "$repo/build/msc.sh"
  yy_field() { sed -n "s/^$1=//p" "$repo/components/yyjson/version"; }
  YYJSON_SRC="${MAVERICKS_SOURCE_CACHE:-${TMPDIR:-/tmp}/cu-source-cache}/yyjson-$(yy_field DIGEST)"
  sh "$SHIPYARD_SCRIPTS/fetch_pinned_source.sh" "$(yy_field REPO)" "$(yy_field DIGEST)" \
    "$(yy_field SHA256)" "$YYJSON_SRC" >/dev/null
  $cc -std=c99 -O1 -I"$YYJSON_SRC/src" -c -o "$tmp/yyjson.o" "$YYJSON_SRC/src/yyjson.c"
  $cc -std=c99 -Wall -Wextra -O1 -I"$YYJSON_SRC/src" -DCU_VERSION='"0.5.0"' -o "$tmp/runner" \
    "$repo"/src/core/*.c "$tmp/yyjson.o" \
    "$proto/fake_backend.c" "$proto/fake_clock.c" "$proto/runner.c" -lm
  runner="$tmp/runner"
fi

merge='
import collections, difflib, json, re, subprocess, sys

old_path, emitted_path, runner, scenario, out_path = sys.argv[1:6]
OD = collections.OrderedDict


def load(path):
    with open(path) as f:
        text = f.read()
    return json.loads(text, object_pairs_hook=OD) if text.strip() else None


def tagged(text):
    return json.loads(text, parse_int=lambda s: ("i", s), parse_float=lambda s: ("f", s))


def plain(x):
    if isinstance(x, dict):
        return dict((k, plain(v)) for k, v in x.items())
    if isinstance(x, list):
        return [plain(v) for v in x]
    return x


def kindless(x):
    """A call as the runner compares calls: a number by its value, so 1 is 1.0."""
    if isinstance(x, dict):
        return dict((k, kindless(v)) for k, v in x.items())
    if isinstance(x, list):
        return [kindless(v) for v in x]
    if isinstance(x, float) and x == x and x not in (float("inf"), float("-inf")) and x == int(x):
        return int(x)
    return x


def keep_forms(new_calls, *olds):
    """Each emitted call an old one matches (difflib, in order) kept as written.

    The emitter spells a double the core passed as 1.0 where Python recorded 1;
    the runner compares calls by value, so keeping the old spelling only spares
    the diff.
    """
    calls = list(new_calls)
    done = [False] * len(calls)
    for old_calls in olds:
        if not old_calls:
            continue
        a = [dump(kindless(c)) for c in old_calls]
        b = [dump(kindless(c)) for c in calls]
        for i, j, n in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
            for k in range(n):
                if not done[j + k]:
                    calls[j + k] = old_calls[i + k]
                    done[j + k] = True
    return calls


def line_of(entry):
    return entry["line"] if isinstance(entry, dict) else entry


def same_line(a, b):
    try:
        return tagged(a) == tagged(b)
    except ValueError:
        return a == b


def dump(x, sort=True):
    return json.dumps(x, sort_keys=sort, ensure_ascii=True)


def array(items, sort=True):
    if not items:
        return "[]"
    return "[\n" + ",\n".join(dump(x, sort) for x in items) + "\n]"


def block(top):
    return ("\"stdout\": %s,\n\"calls\": %s,\n\"exit\": %s"
            % (array(top["stdout"], False), array(top["calls"]), dump(top["exit"])))


def flat(top):
    return {"stdout": [line_of(e) for e in top["stdout"]], "calls": top["calls"], "exit": top["exit"]}


def runner_failure_at(top):
    with open(out_path + ".try", "w") as f:
        f.write("{\n" + block(top) + "\n}\n")
    p = subprocess.Popen([runner, scenario, out_path + ".try"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    err = p.communicate()[1].decode("utf-8", "replace")
    m = re.search(r"differs: stdout\[(\d+)\]", err)
    return int(m.group(1)) if m else None


engine_only = len(sys.argv) > 6
old = load(old_path)
new = load(emitted_path)
old_top = None
recorded = None
if old is not None:
    recorded = old.get("recorded")
    if engine_only:
        recorded = None
    old_top = OD((k, old[k]) for k in ("stdout", "calls", "exit"))

if old_top is not None:
    new["calls"] = keep_forms(new["calls"], (recorded or {}).get("calls"), old_top["calls"])
    stdout = []
    for i, line in enumerate(new["stdout"]):
        e = old_top["stdout"][i] if i < len(old_top["stdout"]) else None
        if e is not None and not isinstance(e, dict) and same_line(e, line):
            line = e
        elif e is not None and isinstance(e, dict):
            line = e   # tried below; replaced by the emitted line if the runner refuses it
        stdout.append(line)
    new["stdout"] = stdout
    emitted = load(emitted_path)["stdout"]
    while True:
        i = runner_failure_at(new)
        if i is None or i >= len(new["stdout"]) or not isinstance(new["stdout"][i], dict):
            break
        new["stdout"][i] = emitted[i]

top = OD((k, new[k]) for k in ("stdout", "calls", "exit"))
text = "{\n" + block(top)
if not engine_only and recorded is None and old_top is not None and plain(flat(old_top)) != plain(flat(top)):
    recorded = old_top
if recorded is not None:
    text += ",\n\"recorded\": {\n" + block(recorded) + "\n}"
text += "\n}\n"
with open(out_path, "w") as f:
    f.write(text)
'

status=0
for name in "$@"; do
  name="$(basename "$name" .json)"
  scenario="$proto/scenarios/$name.json"
  expected="$proto/expected/$name.json"
  if [ ! -f "$scenario" ]; then
    echo "reexpect: no scenario $name" >&2
    status=1
    continue
  fi
  "$runner" --emit "$scenario" > "$tmp/emitted.json"
  if [ -f "$expected" ]; then old="$expected"; else old=/dev/null; fi
  only=
  if grep -q '^"engine_only": true,$' "$scenario"; then only=engine_only; fi
  "$py" -c "$merge" "$old" "$tmp/emitted.json" "$runner" "$scenario" "$tmp/new.json" $only
  if [ -f "$expected" ] && cmp -s "$expected" "$tmp/new.json"; then
    echo "unchanged: $name"
    continue
  fi
  diff -u "$old" "$tmp/new.json" | cut -c1-300 || :
  cp "$tmp/new.json" "$expected"
  echo "rewrote: $name"
done
exit "$status"
