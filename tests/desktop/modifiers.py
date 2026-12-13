#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- drives a real 10.9 desktop
"""Hold and press modifier keys through a computer-use-macosx server, and
read back whether the system thinks they are down.

    modifiers.py [--report] SERVER [CASE...]

CASE is one of:

    hold      hold_key "shift" for 5 s: Shift must read down during the
              hold, and no modifier may read down after it
    sigterm   hold_key "shift" for 30 s, SIGTERM to the server at 2 s: it
              must exit 0 within 1 s, no modifier may read down after it,
              and the host must be visible again
    chords    key "cmd+a", then key "shift+a": no modifier may read down
              after either

All three run by default. Each prints the flags of the combined session
state and of the HID system state, before, during and after. With --report
nothing is asserted: it only prints, as for a server that is expected to
get it wrong.

An empty TextEdit document is the target, and Calculator plays the hosting
terminal (CU_MAVERICKS_HOST, or __CFBundleIdentifier for Python's engine),
so the server hides it while acting. Both must not be running at the start,
so nobody's documents are touched; both are quit without saving at the end.
Before each call that posts input, TextEdit must be frontmost with no
modifier down (drive.py's desktop_ready).

Exits 0 when every case holds, 1 when one does not, and 77 when the desktop
cannot be used (TextEdit or Calculator already running).
"""
from __future__ import print_function

import os
import signal
import sys
import tempfile
import shutil
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drive  # noqa: E402

TARGET = "com.apple.TextEdit"
HOST = "com.apple.calculator"
SHIFT = 0x20000
# The flag bits a keyboard owns (IOHIDFamily's KEYBOARD_FLAGSMASK): the
# device-independent modifiers and the device bit of each modifier key. The
# others are not a key's: CoreGraphics puts 0x20000000 on every keyboard
# event, and 0x100 is the mouse's non-coalescing state.
# Caps Lock (0x10000) is a lock, not a held key, so it is left out.
KEYBOARD_FLAGS = 0x01fe20ff
# The modifier keys' keycodes, right Command 54 to Fn 63, less Caps Lock (57).
MODIFIER_KEYS = [k for k in range(54, 64) if k != 57]
CASES = ("hold", "sigterm", "chords")


def flags():
    import Quartz
    return (int(Quartz.CGEventSourceFlagsState(Quartz.kCGEventSourceStateCombinedSessionState)),
            int(Quartz.CGEventSourceFlagsState(Quartz.kCGEventSourceStateHIDSystemState)))


def keys_down():
    """The modifier keycodes either state reads down."""
    import Quartz
    states = (Quartz.kCGEventSourceStateCombinedSessionState, Quartz.kCGEventSourceStateHIDSystemState)
    return [k for k in MODIFIER_KEYS if any(Quartz.CGEventSourceKeyState(s, k) for s in states)]


class Case(object):
    def __init__(self, name, report):
        self.name = name
        self.report = report
        self.failures = []

    def sample(self, when):
        combined, hid = flags()
        print("{0}: {1:8} combined {2:#010x}  hid {3:#010x}".format(self.name, when, combined, hid))
        return combined, hid

    def check(self, what, ok):
        print("{0}: {1}: {2}".format(self.name, "ok" if ok else "NOT OK", what))
        if not ok:
            self.failures.append(what)

    def clear(self, when):
        """No keyboard flag set in either state, and no modifier key down:
        not an exact value, since the other bits come and go."""
        combined, hid = self.sample(when)
        down = keys_down()
        if down:
            print("{0}: {1:8} keys down {2}".format(self.name, when, down))
        self.check("no modifier down " + when,
                   not combined & KEYBOARD_FLAGS and not hid & KEYBOARD_FLAGS and not down)


def start(executable, work, n):
    # spec: .superpowers/specs/2026-12-12-app-approvals-design.md "Tests" --
    # approvals are on by default, so the target this test types into is
    # granted through the environment; Calculator, the host, never is
    env = dict(os.environ, __CFBundleIdentifier=HOST, CU_MAVERICKS_HOST=HOST,
               CU_MAVERICKS_APPS=TARGET,
               CU_MAVERICKS_LOG=os.path.join(work, "server.log"))
    env.pop("TERM_PROGRAM", None)
    server = drive.Server(executable, work, env, os.path.join(work, "server-{0}.stderr".format(n)))
    server.handshake()
    return server


def finish(server):
    """End the server as a client does, by closing its stdin."""
    if server.child.poll() is None:
        server.child.stdin.close()
        server.wait_exit(5)


def ready(server):
    """Bring TextEdit forward through the server, then require it in front
    with no modifier down."""
    got = server.request("tools/call", {"name": "open_application", "arguments": {"app": "TextEdit"}})
    assert not got.get("result", {}).get("isError"), got
    drive.desktop_ready(TARGET)


def call_async(server, name, args):
    server.next_id += 1
    server.send({"jsonrpc": "2.0", "id": server.next_id, "method": "tools/call",
                 "params": {"name": name, "arguments": args}})


def hold(executable, work, report):
    case = Case("hold", report)
    server = start(executable, work, 1)
    try:
        ready(server)
        case.clear("before")
        call_async(server, "hold_key", {"text": "shift", "duration": 5})
        down = []
        for wait in (1.5, 2.0):
            drive.pause(wait)
            down.append(case.sample("during")[0] & SHIFT)
        got = server.reply()
        case.check("hold_key answered without error",
                   "result" in got and not got["result"].get("isError"))
        case.check("Shift down during the hold", all(down))
        drive.pause(0.3)
        case.clear("after")
    finally:
        finish(server)
    return case


def sigterm(executable, work, report):
    case = Case("sigterm", report)
    server = start(executable, work, 2)
    try:
        ready(server)
        case.clear("before")
        call_async(server, "hold_key", {"text": "shift", "duration": 30})
        drive.pause(1.5)
        case.check("Shift down during the hold", case.sample("during")[0] & SHIFT)
        drive.pause(0.5)
        os.kill(server.child.pid, signal.SIGTERM)
        sent = time.time()
        status = server.wait_exit(5)
        took = time.time() - sent
        print("sigterm: exit {0} after {1:.2f}s".format(status, took))
        case.check("exit 0 within 1 s of SIGTERM", status == 0 and took <= 1.0)
        drive.pause(0.3)
        case.clear("after")
        case.check("the host is visible again",
                   drive.wait_visible("Calculator", "true", 3) == "true")
    finally:
        finish(server)
    return case


def chords(executable, work, report):
    case = Case("chords", report)
    server = start(executable, work, 3)
    try:
        for chord in ("cmd+a", "shift+a"):
            ready(server)
            case.clear("before " + chord)
            got = server.request("tools/call", {"name": "key", "arguments": {"text": chord}})
            case.check(chord + " answered without error",
                       "result" in got and not got["result"].get("isError"))
            drive.pause(0.3)
            case.clear("after " + chord)
    finally:
        finish(server)
    return case


def main(argv):
    args = argv[1:]
    report = bool(args) and args[0] == "--report"
    if report:
        args = args[1:]
    if not args or any(c not in CASES for c in args[1:]):
        print(__doc__, file=sys.stderr)
        return 2
    executable, cases = args[0], args[1:] or list(CASES)
    for app in ("TextEdit", "Calculator"):
        if drive.running(app):
            print("modifiers: {0} is already running; quit it first -- skipping".format(app),
                  file=sys.stderr)
            return 77
    drive.guard(drive.RUN_DEADLINE)
    work = tempfile.mkdtemp(prefix="cu-modifiers.")
    failed = []
    try:
        drive.call(["open", "-g", "-a", "Calculator"])
        drive.call(["open", "-a", "TextEdit", "--args",
                    "-NSShowAppCentricOpenPanelInsteadOfUntitledFile", "NO",
                    "-ApplePersistenceIgnoreState", "YES"])
        deadline = time.time() + 15
        while not (drive.running("TextEdit") and drive.running("Calculator")) and time.time() < deadline:
            drive.pause(0.2)
        drive.pause(1)   # System Events knows a process a moment after it starts
        if drive.wait_visible("TextEdit", "true", 15) != "true":
            raise drive.NotReady("desktop not ready: TextEdit did not appear")
        for name in cases:
            case = {"hold": hold, "sigterm": sigterm, "chords": chords}[name](executable, work, report)
            if case.failures:
                failed.append(name)
    except drive.NotReady as e:
        print("modifiers: {0}".format(e), file=sys.stderr)
        failed.append("ready")
    finally:
        drive.quit_app("TextEdit")
        drive.quit_app("Calculator")
        for f in sorted(os.listdir(work)):
            if f.endswith(".stderr") and os.path.getsize(os.path.join(work, f)):
                print("--- " + f, file=sys.stderr)
                with open(os.path.join(work, f)) as err:
                    sys.stderr.write(err.read())
        shutil.rmtree(work, ignore_errors=True)
        combined, hid = flags()
        print("end: combined {0:#010x}  hid {1:#010x}".format(combined, hid))
    if "ready" in failed or failed and not report:
        print("modifiers: FAIL: " + ", ".join(failed), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
