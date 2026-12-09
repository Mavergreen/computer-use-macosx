# -*- coding: utf-8 -*-
# platform: macOS-only -- run by protocol-record-test.sh with Mavericks' system python2.7
"""flatten.py EXPECTED OUT

Writes EXPECTED as record.py would have recorded it: each annotated stdout
entry (an object with "line" and "mentions" or "item_mentions") becomes its
line. Where the engine now differs from Python on purpose, EXPECTED holds
Python's recording under "recorded", and that is written instead.
tests/protocol-record-test.sh compares the result with a fresh recording, so
the annotations are free to change without a re-recording.
"""
import json
import sys


def _dump(x):
    return json.dumps(x, sort_keys=True, ensure_ascii=True)


def _array(items):
    if not items:
        return "[]"
    return "[\n" + ",\n".join(_dump(x) for x in items) + "\n]"


def main(argv):
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    with open(argv[1], "rb") as f:
        want = json.load(f)
    want = want.get("recorded", want)
    stdout = [x["line"] if isinstance(x, dict) else x for x in want["stdout"]]
    text = '{{\n"stdout": {0},\n"calls": {1},\n"exit": {2}\n}}\n'.format(
        _array(stdout), _array(want["calls"]), _dump(want["exit"]))
    with open(argv[2], "wb") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
