#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- imports the real cu_actions, which needs Mavericks' system PyObjC
"""record-logic.py SOURCE_DIR -- record the pure helpers of the real cu_actions.py
into logic-expected.json, restated under the native engine's rules.

SOURCE_DIR holds cu_actions.py as it was at the reference commit in
tests/protocol/REFERENCE, never from src/, which no longer has it:

  mkdir -p "$dir" && git show "$(cat tests/protocol/REFERENCE):src/cu_actions.py" > "$dir/cu_actions.py"
  (ulimit -v 2000000; /usr/bin/python2.7 tests/backend/record-logic.py "$dir") > tests/backend/logic-expected.json

Run it under a memory limit (ulimit -v 2000000). key()'s range(max(1,
int(repeat))) is only recorded for repeats that fail before allocating a list,
or are small.

Importing cu_actions registers with the window server but posts no events.
scroll_directional is called with mouse_move replaced by a no-op, so its
direction check runs without moving the pointer. Inputs are JSON values, as
the server would pass them: strings arrive as unicode.

engine_rules() then restates the recording for the native backend
(src/mac/keys.h), whose text is UTF-8 and whose numbers are C integers:
- only string combos and modifiers are kept: the core spells any other value
  as text before the backend sees it;
- a combo with a lone surrogate is left out: UTF-8 cannot hold one, and the
  core reads it as U+FFFD;
- scroll_directional's direction check is left out: the core checks the
  direction, and the backend takes an enum;
- a scroll amount beyond int64 is left out, and PyObjC's int32 failure
  becomes the engine's rule, {"error": ["scroll amount"]};
- a repeat that Python failed with MemoryError or OverflowError is left out,
  and the engine's limit is added: 1001 is {"error": ["repeat"]}.
The rest is recorded as Python gave it. A failure ({"raise": ...}) is
compared by failing, not by its words (tests/backend/logic_test.c).
"""
from __future__ import print_function

import json
import os
import sys

if len(sys.argv) != 2:
    sys.exit("usage: record-logic.py SOURCE_DIR")
cu = None

TEXTS = [
    u"", u" ", u"+", u"++", u" + ", u"shift", u"SHIFT", u" Shift ", u"ctrl+shift",
    u"cmd+alt+ctrl+shift+fn", u"command+option+control", u"meta", u"Cmd + Shift",
    u"shift+", u"+shift", u"shift++alt", u"a", u"shift+a", u"cmd+F5", u"cmd+Return",
    u"return", u"enter", u"esc", u"space", u"Space", u"pageup", u"f12", u"f13",
    u"é", u"cmd+é", u"É", u"€", u"shift+€", u"\U0001f600",
    u"cmd+\U0001f600", u"ab", u"cmd+ab", u"hyper+a", u"shift+hyper", u"a+b",
    u"\tshift\n", u"\x1cshift\x1f", u" shift　", u"​shift",
    u"᠎shift", u"\u0085alt", u"x+y+z", u"cmd+=", u"cmd+-", u"cmd+\\", u"'",
    u'"', u"cmd+'", u"ctrl+ ", u"A", u"Z", u"~", u"`", u"cmd++", u"fn+left",
    u"caps", u"\x00", u"cmd+\x00", u"\ud800", u"cmd+\udc00",
    None, 0, 1, 2.5, True, False, [], [u"shift"], {}, {u"a": 1},
    12345678901234567890,
]

REPEAT = [-5, 0, 1, 3, 1000, 2 ** 60, 2 ** 61, 2 ** 63 - 1, 2 ** 63, 2 ** 64, 10 ** 30]

SCROLL = [u"up", u"down", u"left", u"right", u"Up", u"", u"sideways", u"é",
          None, 3, [], [u"up"], {}, True]


def outcome(fn, value):
    try:
        r = fn(value)
    except Exception as e:  # noqa: BLE001
        return {"raise": [type(e).__name__, str(e)]}
    return {"ok": r}


def combo(value):
    mods, code, fallback = cu._parse_combo(value)
    return [mods, code, fallback]


SCROLL_AMOUNTS = [
    [u"up", 2 ** 31 - 1], [u"up", 2 ** 31], [u"up", -2 ** 31], [u"up", -2 ** 31 - 1],
    [u"down", 2 ** 31], [u"down", -2 ** 31], [u"down", -2 ** 31 + 1],
    [u"left", 2 ** 31], [u"right", -2 ** 31], [u"right", 2 ** 31 - 1],
    [u"up", 2 ** 63 - 1], [u"down", 2 ** 63 - 1], [u"up", -2 ** 63], [u"down", -2 ** 63],
    [u"up", 2 ** 63], [u"down", 2 ** 64],
]


def repeat_count(value):
    return len(range(max(1, int(value))))


def scroll(direction, amount=3):
    cu.mouse_move = lambda x, y: None
    real_post = cu.CGEventPost
    cu.CGEventPost = lambda tap, ev: None
    try:
        cu.scroll_directional(0, 0, direction, amount)
    finally:
        cu.CGEventPost = real_post
    return None


INT64 = (-2 ** 63, 2 ** 63 - 1)


def lone_surrogate(text):
    i = 0
    while i < len(text):
        c = ord(text[i])
        if 0xD800 <= c <= 0xDBFF and i + 1 < len(text) and 0xDC00 <= ord(text[i + 1]) <= 0xDFFF:
            i += 2
            continue
        if 0xD800 <= c <= 0xDFFF:
            return True
        i += 1
    return False


def engine_rules(raw):
    def text_case(case):
        return isinstance(case[0], unicode) and not lone_surrogate(case[0])

    def scroll_case(case):
        amount = case[0][1]
        if not INT64[0] <= amount <= INT64[1]:
            return None
        if "raise" in case[1]:
            return [case[0], {"error": ["scroll amount"]}]
        return case

    out = {
        "parse_modifiers": [c for c in raw["parse_modifiers"] if text_case(c)],
        "parse_combo": [c for c in raw["parse_combo"] if text_case(c)],
        "char_to_key": raw["char_to_key"],
        "scroll_amount": [c for c in map(scroll_case, raw["scroll_amount"]) if c],
        "repeat": [c for c in raw["repeat"]
                   if c[1].get("raise", [None])[0] not in ("MemoryError", "OverflowError")],
    }
    out["repeat"].append([1001, {"error": ["repeat"]}])
    return out


def main():
    global cu
    sys.path.insert(0, os.path.abspath(sys.argv[1]))
    import cu_actions
    cu = cu_actions
    raw = {
        "parse_modifiers": [[t, outcome(cu.parse_modifiers, t)] for t in TEXTS],
        "parse_combo": [[t, outcome(combo, t)] for t in TEXTS],
        "char_to_key": sorted([ch.decode("ascii") if isinstance(ch, bytes) else ch,
                               [kc, mods]] for ch, (kc, mods) in cu._CHAR_TO_KEY.items()),
        "scroll_directional": [[d, outcome(scroll, d)] for d in SCROLL],
        "scroll_amount": [[d, outcome(lambda da: scroll(*da), d)] for d in SCROLL_AMOUNTS],
        "repeat": [[r, outcome(repeat_count, r)] for r in REPEAT],
    }
    json.dump(engine_rules(raw), sys.stdout, indent=1, sort_keys=True)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
