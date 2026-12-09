#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- imports the real cu_actions, which needs Mavericks' system PyObjC
"""record-logic.py SOURCE_DIR -- record the pure helpers of the real cu_actions.py
into logic-expected.json.

SOURCE_DIR holds cu_actions.py as it was at the reference commit in
tests/protocol/REFERENCE, never from src/, which no longer has it:

  mkdir -p "$dir" && git show "$(cat tests/protocol/REFERENCE):src/cu_actions.py" > "$dir/cu_actions.py"
  (ulimit -v 2000000; /usr/bin/python2.7 tests/backend/record-logic.py "$dir") > tests/backend/logic-expected.json

Run it under a memory limit (ulimit -v 2000000). key()'s range(max(1,
int(repeat))) is only recorded for repeats that fail before allocating a list,
or are tiny.

Importing cu_actions registers with the window server but posts no events.
scroll_directional is called with mouse_move replaced by a no-op, so its
direction check runs without moving the pointer. Inputs are JSON values, as
the server would pass them: strings arrive as unicode.
"""
from __future__ import print_function

import json
import os
import sys

if len(sys.argv) != 2:
    sys.exit("usage: record-logic.py SOURCE_DIR")
sys.path.insert(0, os.path.abspath(sys.argv[1]))
import cu_actions as cu  # noqa: E402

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

REPEAT = [-5, 0, 1, 3, 2 ** 60, 2 ** 61, 2 ** 63 - 1, 2 ** 63, 2 ** 64, 10 ** 30]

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


def main():
    out = {
        "parse_modifiers": [[t, outcome(cu.parse_modifiers, t)] for t in TEXTS],
        "parse_combo": [[t, outcome(combo, t)] for t in TEXTS],
        "char_to_key": sorted([ch.decode("ascii") if isinstance(ch, bytes) else ch,
                               [kc, mods]] for ch, (kc, mods) in cu._CHAR_TO_KEY.items()),
        "scroll_directional": [[d, outcome(scroll, d)] for d in SCROLL],
        "scroll_amount": [[d, outcome(lambda da: scroll(*da), d)] for d in SCROLL_AMOUNTS],
        "repeat": [[r, outcome(repeat_count, r)] for r in REPEAT],
    }
    json.dump(out, sys.stdout, indent=1, sort_keys=True)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
