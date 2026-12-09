#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- drives a real 10.9 desktop
"""Run tests/desktop/scenario.json against a computer-use-macosx server on
the real desktop, and write a normalized transcript.

    drive.py SERVER OUT       run the scenario, write the transcript to OUT
    drive.py --compare JPEG PNG
                              mean absolute difference of a JPEG and a full
                              screen capture, on a 64x40 grid
    drive.py --match EXPECTED GOT
                              compare a transcript with the expected one,
                              by the rule below
    drive.py --self-test-match
                              check that rule on built-in cases
    drive.py --self-test-ready
                              check the readiness guard below on built-in
                              cases, with faked readers

A failure is compared by kind and the fault it names, not by its wording. In
expected.json a step's reply may be an object instead of the reply:
{"line": REPLY, "mentions": ["TextEdit"]}. The transcript's reply must then
equal REPLY except for the text of the failure, which must hold every mention
(case-sensitive). "mentions" applies to a JSON-RPC error's error.message and
to every text item of a result with isError true. For a result that is not an
error, {"line": REPLY, "item_mentions": {"1": ["key"]}} judges only the listed
content items. Ids, error codes, isError, the number and type of the content
items and every other field still compare exactly. An annotated reply that
equals REPLY exactly fails too: the annotation is not needed, so drop it.

The transcript holds nothing that depends on the display's size. Image
sizes are checked against the sizes computed from the live main display, as
mcp_server.py computes them, and recorded as "ok" or as the mismatch. In the
scenario, "@cx" and "@cy" (optionally with +N or -N) stand for the centre of
the screenshot, and cursor_position is checked against the point mcp_server.py
maps the mouse_move target to and back.

TextEdit plays the hosting terminal (__CFBundleIdentifier). Stickies is the
target app. Both must not be running at the start; both are quit without
saving at the end, Stickies' database is put back as it was, and the
clipboard's text is restored.

With CU_PARITY_SHOTS=DIR, the first screenshot is saved as DIR/first.jpg,
a `screencapture -x` taken right after it as DIR/screen.png, and each
server's stderr as DIR/server-N.stderr.

Before each step that posts keys or clicks, the app the scenario last
opened or activated must be frontmost, and no modifier (Command, Option,
Control, Shift) may be down. If not, within READY_WAIT seconds, the run stops
before that step, tears down, and fails with "desktop not ready: <frontmost
bundle>, flags 0x...". A failed window placement is recorded and stops the
run the same way. Either writes the transcript so far and exits 1.

Every command it runs, with any processes it starts, is killed after
CALL_TIMEOUT seconds, and the whole run fails after RUN_DEADLINE seconds.
SIGTERM, SIGINT and SIGHUP end the run too, and drive.py exits 128 plus the
signal. The signal handlers only set a flag. The run checks the flag where it
waits, and raises from there, never from inside a finally block, so a signal
can never skip the teardown.
"""
from __future__ import print_function

import base64
import errno
import json
import os
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time

HOST = "com.apple.TextEdit"
STICKIES_DB = os.path.expanduser("~/Library/StickiesDatabase")
SUFFIX = re.compile(u" Available applications on this machine: .*\\.$", re.S)
TMPJPEG = re.compile(u"/tmp/cu-mavericks-[^/ ]*\\.jpg")
DISPLAY = re.compile(u"display (\\d+)")
PLACEHOLDER = re.compile(r"^@(cx|cy|px|py)([+-]\d+)?$")
REPLY_TIMEOUT = 30
CALL_TIMEOUT = 20
RUN_DEADLINE = 300
READY_WAIT = 3
BUNDLES = {"TextEdit": "com.apple.TextEdit", "Stickies": "com.apple.Stickies"}
INPUT_TOOLS = frozenset([
    "key", "type", "hold_key", "computer_batch", "left_click", "right_click",
    "middle_click", "double_click", "triple_click", "left_click_drag",
    "left_mouse_down", "left_mouse_up", "scroll"])
# mouse_move only moves the pointer; it delivers no click or keystroke, so the
# host-focus refusal does not apply to it.
NON_INPUT_TOOLS = frozenset([
    "request_access", "screenshot", "zoom", "mouse_move", "open_application",
    "switch_display", "list_granted_applications", "read_clipboard",
    "write_clipboard", "wait", "cursor_position"])
TOOLS_C = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "core", "tools.c")
MODIFIER_MASK = 0x20000 | 0x40000 | 0x80000 | 0x100000


class NotReady(Exception):
    """The desktop is not in a state the scenario may post input to."""


class Interrupted(Exception):
    def __init__(self, signum):
        Exception.__init__(self, "signal {0}".format(signum))
        self.signum = signum


DEVNULL = open(os.devnull, "r+")
_signalled = []
_armed = [False]


def _on_signal(signum, _frame):
    if not _signalled:
        _signalled.append(signum)


def guard(deadline):
    """Flag SIGTERM, SIGINT, SIGHUP and, after deadline seconds, SIGALRM, and
    arm stop() to raise Interrupted for them."""
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGALRM):
        signal.signal(sig, _on_signal)
    _armed[0] = True
    signal.alarm(deadline)


def stopping():
    return bool(_signalled) and _armed[0]


def stop():
    """Raise Interrupted if a signal arrived and the run is not tearing down."""
    if stopping():
        raise Interrupted(_signalled[0])


def tearing_down():
    """Disarm stop() and the deadline; each command the teardown runs still
    has its own timeout."""
    _armed[0] = False
    signal.alarm(0)


def _killpg(child):
    try:
        os.killpg(child.pid, signal.SIGKILL)
    except OSError:
        pass


def call(argv, stdin=None, env=None, check=True, timeout=CALL_TIMEOUT):
    """Run argv in its own process group, and return (status, stdout). The
    group is killed after timeout seconds, or when a signal stops the run."""
    child = subprocess.Popen(argv, env=env, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=DEVNULL,
                             preexec_fn=os.setsid)
    done = threading.Event()
    expired = []

    def watch():
        deadline = time.time() + timeout
        while not done.wait(0.05):
            if time.time() > deadline:
                expired.append(True)
            if expired or stopping():
                if child.returncode is None:
                    _killpg(child)
                return

    watcher = threading.Thread(target=watch)
    watcher.daemon = True
    watcher.start()
    try:
        out, _ = child.communicate(stdin)
    finally:
        done.set()
        watcher.join()
        if child.returncode is None:
            _killpg(child)
            child.wait()
    stop()
    if check and child.returncode != 0:
        raise RuntimeError("{0} exited {1}{2}".format(
            argv[0], child.returncode,
            " (killed after {0}s)".format(timeout) if expired else ""))
    return child.returncode, out


def pause(seconds):
    time.sleep(seconds)
    stop()


def osa(script):
    return call(["osascript", "-e", script])[1].strip()


def running(name):
    return call(["pgrep", "-x", name], check=False)[0] == 0


def visible(name):
    return osa('tell application "System Events" to get visible of process "{0}"'.format(name))


def wait_visible(name, want, seconds):
    deadline = time.time() + seconds
    while True:
        got = visible(name)
        if got == want or time.time() > deadline:
            return got
        pause(0.25)


def quit_app(name):
    if running(name):
        call(["osascript", "-e",
              'tell application "/Applications/{0}.app" to quit saving no'.format(name)],
             check=False)
    deadline = time.time() + 15
    while running(name) and time.time() < deadline:
        pause(0.2)
    if running(name):
        call(["pkill", "-TERM", "-x", name], check=False)


def windows():
    """On-screen normal-layer windows, front to back: (owner, x, y, w, h)."""
    import Quartz
    opts = Quartz.kCGWindowListOptionOnScreenOnly | Quartz.kCGWindowListExcludeDesktopElements
    found = []
    for w in Quartz.CGWindowListCopyWindowInfo(opts, Quartz.kCGNullWindowID) or []:
        if int(w.get("kCGWindowLayer", 0)) != 0 or float(w.get("kCGWindowAlpha", 1.0)) <= 0.01:
            continue
        b = w.get("kCGWindowBounds") or {}
        found.append((w.get("kCGWindowOwnerName") or u"", int(b.get("X", 0)), int(b.get("Y", 0)),
                      int(b.get("Width", 0)), int(b.get("Height", 0))))
    return found


def owners_at(x, y):
    """Owners of the windows containing (x, y), front to back."""
    return [w[0] for w in windows() if w[1] <= x < w[1] + w[3] and w[2] <= y < w[2] + w[4]]


def frontmost_bundle():
    return osa('tell application "System Events" to get bundle identifier of '
               'first process whose frontmost is true')


def modifier_flags():
    import Quartz
    return int(Quartz.CGEventSourceFlagsState(Quartz.kCGEventSourceStateCombinedSessionState))


def desktop_ready(target, front=None, flags=None, wait=READY_WAIT, sleep=None):
    """Raise NotReady unless the bundle TARGET is frontmost and no modifier
    is down, polling for up to WAIT seconds. The readers default to the
    live desktop."""
    front = front or frontmost_bundle
    flags = flags or modifier_flags
    sleep = sleep or pause
    deadline = time.time() + wait
    while True:
        got_front, got_flags = front(), flags()
        if got_front == target and not got_flags & MODIFIER_MASK:
            return
        if time.time() >= deadline:
            raise NotReady("desktop not ready: {0}, flags {1:#x} (want {2} in front, "
                           "no modifier down)".format(got_front or "nothing", got_flags, target))
        sleep(0.2)


def unclassified_tools(scenario):
    """The tool names the scenario calls that are neither INPUT_TOOLS nor
    NON_INPUT_TOOLS, so the readiness guard would not know whether to check
    before them."""
    known = INPUT_TOOLS | NON_INPUT_TOOLS
    return sorted(set(step[1] for part in scenario["runs"] for step in part["steps"]
                      if step[0] == "call" and step[1] not in known))


def engine_tools(path=TOOLS_C):
    """The tool names the engine registers, read from src/core/tools.c."""
    with open(path) as f:
        return set(re.findall(r'^    \{"([a-z_]+)", t_', f.read(), re.M))


def frontmost():
    return osa('tell application "System Events" to get name of first process whose frontmost is true')


def activate(name):
    call(["osascript", "-e", 'tell application "/Applications/{0}.app" to activate'.format(name)])
    deadline = time.time() + 10
    while frontmost() != name and time.time() < deadline:
        pause(0.2)


def place_host_over_stickies(geo, found=None):
    """Put TextEdit's window over a Stickies note that is not Stickies' front
    window, and aim geo.point at the note's centre. Returns whether it found
    such a note. FOUND defaults to the live windows()."""
    notes = [w for w in (windows() if found is None else found) if w[0] == u"Stickies"]
    if len(notes) < 2:
        return False
    front = notes[0]

    def overlaps(a, b):
        return a[1] < b[1] + b[3] and b[1] < a[1] + a[3] and a[2] < b[2] + b[4] and b[2] < a[2] + a[4]
    others = [n for n in notes[1:] if not overlaps(n, front)]
    if not others:
        return False
    note = max(others, key=lambda n: n[3] * n[4])
    x, y = note[1] + note[3] // 2, note[2] + note[4] // 2
    geo.point = (x, y)
    activate("TextEdit")
    call(["osascript", "-e", 'tell application "/Applications/TextEdit.app" to set bounds of window 1 to '
          '{{{0}, {1}, {2}, {3}}}'.format(x - 60, y - 60, x + 340, y + 240)])
    return True


def jpeg_size(data, work):
    assert data[:2] == b"\xff\xd8", "image is not a JPEG"
    path = os.path.join(work, "image.jpg")
    with open(path, "wb") as f:
        f.write(data)
    out = call(["sips", "-g", "pixelWidth", "-g", "pixelHeight", path])[1]
    w = int(re.search(r"pixelWidth: (\d+)", out).group(1))
    h = int(re.search(r"pixelHeight: (\d+)", out).group(1))
    return w, h


def flat(v):
    return int(round(float(v)))


class Geometry(object):
    """The main display, and the screenshot size mcp_server.py gives it."""

    def __init__(self):
        import Quartz
        did = Quartz.CGMainDisplayID()
        self.W = int(Quartz.CGDisplayPixelsWide(did))
        self.H = int(Quartz.CGDisplayPixelsHigh(did))
        if max(self.W, self.H) > 1600:
            scale = 1600 / float(max(self.W, self.H))
            self.w, self.h = int(self.W * scale), int(self.H * scale)
        else:
            self.w, self.h = self.W, self.H

    def resolve(self, v):
        if isinstance(v, dict):
            return dict((k, self.resolve(x)) for k, x in v.items())
        if isinstance(v, list):
            return [self.resolve(x) for x in v]
        if isinstance(v, basestring):
            m = PLACEHOLDER.match(v)
            if m:
                base = {"cx": self.w // 2, "cy": self.h // 2}
                if self.point:
                    base["px"], base["py"] = self.from_screen(*self.point)
                return base[m.group(1)] + int(m.group(2) or 0)
        return v

    point = None

    def to_screen(self, x, y):
        if (self.w, self.h) == (self.W, self.H):
            return x, y
        return flat(x * self.W / float(self.w)), flat(y * self.H / float(self.h))

    def from_screen(self, x, y):
        if (self.w, self.h) == (self.W, self.H):
            return x, y
        return flat(x * self.w / float(self.W)), flat(y * self.h / float(self.H))

    def zoom_size(self, region):
        sx0, sy0 = self.to_screen(region[0], region[1])
        sx1, sy1 = self.to_screen(region[2], region[3])
        rx = max(0, min(sx0, self.W - 1))
        ry = max(0, min(sy0, self.H - 1))
        return (max(1, min(sx1 - sx0, self.W - rx)),
                max(1, min(sy1 - sy0, self.H - ry)))


class Normalizer(object):
    def __init__(self, work):
        self.work = work
        self.displays = []
        self.images = []
        self.expect = None

    def text(self, s):
        s = SUFFIX.sub(u"", s)
        s = TMPJPEG.sub(u"<tmpjpeg>", s)

        def display(m):
            if m.group(1) not in self.displays:
                self.displays.append(m.group(1))
            return u"display <display-{0}>".format(self.displays.index(m.group(1)) + 1)
        return DISPLAY.sub(display, s)

    def value(self, v):
        if isinstance(v, dict):
            if v.get("type") == "image" and "data" in v:
                raw = base64.b64decode(v["data"])
                self.images.append(raw)
                got = jpeg_size(raw, self.work)
                if got == self.expect:
                    size = u"ok"
                else:
                    size = u"{0}x{1}, expected {2}x{3}".format(
                        got[0], got[1], *(self.expect or (0, 0)))
                return dict(v, data={"jpeg": True, "size": size})
            return dict((k, self.value(x)) for k, x in v.items())
        if isinstance(v, list):
            return [self.value(x) for x in v]
        if isinstance(v, basestring):
            return self.text(v)
        return v


class Server(object):
    def __init__(self, executable, work, env, stderr):
        self.stderr = stderr
        with open(stderr, "w") as err:
            self.child = subprocess.Popen(
                [executable], cwd=work, env=env, stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=err)
        self.buf = b""
        self.next_id = 0

    def send(self, obj):
        self.child.stdin.write(json.dumps(obj) + "\n")
        self.child.stdin.flush()

    def reply(self):
        deadline = time.time() + REPLY_TIMEOUT
        fd = self.child.stdout.fileno()
        while b"\n" not in self.buf:
            left = deadline - time.time()
            assert left > 0, "server did not reply in time"
            try:
                ready, _, _ = select.select([fd], [], [], min(left, 0.2))
            except select.error as e:
                if e.args[0] != errno.EINTR:
                    raise
                ready = []
            stop()
            if ready:
                chunk = os.read(fd, 65536)
                assert chunk, "server closed stdout"
                self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def request(self, method, params=None):
        self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        if params is not None:
            msg["params"] = params
        self.send(msg)
        got = self.reply()
        assert got.get("id") == self.next_id, got
        return got

    def handshake(self):
        hello = self.request("initialize", {
            "protocolVersion": "2024-11-05", "capabilities": {},
            "clientInfo": {"name": "desktop parity", "version": "1"}})
        self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        return [hello, self.request("tools/list")]

    def wait_exit(self, seconds):
        deadline = time.time() + seconds
        while self.child.poll() is None and time.time() < deadline:
            pause(0.1)
        if self.child.poll() is None:
            self.child.kill()
            self.child.wait()
            return "killed after {0}s".format(seconds)
        return self.child.returncode

    def kill(self):
        if self.child.poll() is None:
            self.child.kill()
            self.child.wait()


def placed_step(geo, record, found=None):
    """Place TextEdit over a Stickies note and record whether it worked;
    raise NotReady if it did not, since the clicks that follow need the
    point."""
    placed = place_host_over_stickies(geo, found)
    record("TextEdit placed over a Stickies note", placed)
    if not placed:
        raise NotReady("desktop not ready: no Stickies note clear of Stickies' "
                       "front window to place TextEdit over")


def run(executable, scenario, work, shots, transcript):
    norm = Normalizer(work)
    tmpjpegs = []

    def record(label, value):
        transcript.append([label, norm.value(value)])

    env = dict(os.environ, __CFBundleIdentifier=HOST,
               CU_MAVERICKS_LOG=os.path.join(work, "server.log"),
               CU_MAVERICKS_UNHIDE_IDLE=str(scenario["unhide_idle"]))
    servers = []
    geo = Geometry()
    moved_to = None
    target = None
    engine_typed = False
    try:
        call(["open", "-g", "-a", "TextEdit", "--args",
              "-NSShowAppCentricOpenPanelInsteadOfUntitledFile", "NO",
              "-ApplePersistenceIgnoreState", "YES"])
        record("TextEdit visible before the server starts", wait_visible("TextEdit", "true", 15))
        for part in scenario["runs"]:
            server = Server(executable, work, env,
                            os.path.join(work, "server-{0}.stderr".format(len(servers) + 1)))
            servers.append(server)
            for line in server.handshake():
                record("handshake", line)
            for step in part["steps"]:
                stop()
                kind = step[0]
                print("drive.py:", json.dumps(step)[:80], file=sys.stderr)
                if kind == "call":
                    if step[1] == "open_application":
                        target = BUNDLES.get(step[2].get("app"), step[2].get("app"))
                    elif step[1] in INPUT_TOOLS:
                        # A chord the engine posts (cmd+c) leaves its modifier in the
                        # system's flag state, with nobody at the keyboard, so only the
                        # first input step can tell a person's held key from the engine's.
                        desktop_ready(target, flags=(lambda: 0) if engine_typed else None)
                        engine_typed = True
                    args = geo.resolve(step[2])
                    got = server.request("tools/call", {"name": step[1], "arguments": args})
                    images_before = len(norm.images)
                    text = json.dumps(got)
                    tmpjpegs.extend(TMPJPEG.findall(text))
                    if step[1] == "zoom":
                        norm.expect = geo.zoom_size(args["region"])
                    else:
                        norm.expect = (geo.w, geo.h)
                    if step[1] == "mouse_move":
                        moved_to = args["coordinate"]
                    if step[1] == "cursor_position" and moved_to:
                        point = geo.from_screen(*geo.to_screen(*moved_to))
                        want = {"x": point[0], "y": point[1], "coordinateSpace": "image_pixels"}
                        content = got.get("result", {}).get("content") or [{}]
                        try:
                            same = json.loads(content[0].get("text") or "null") == want
                        except ValueError:
                            same = False
                        if same:
                            content[0]["text"] = u"the mouse_move target, mapped to the screen and back"
                    record("call " + step[1], got)
                    if shots and images_before == 0 and norm.images:
                        with open(os.path.join(shots, "first.jpg"), "wb") as f:
                            f.write(norm.images[0])
                        call(["screencapture", "-x", "-t", "png",
                              os.path.join(shots, "screen.png")])
                elif kind == "place_host_over_stickies":
                    placed_step(geo, record)
                elif kind == "owners_at_point":
                    sx, sy = geo.to_screen(*geo.from_screen(*geo.point))
                    record("windows at the click point, front to back",
                           owners_at(sx, sy)[:2])
                elif kind == "activate":
                    activate(step[1])
                    target = BUNDLES.get(step[1], step[1])
                    record("frontmost after activating " + step[1], frontmost())
                elif kind == "pause":
                    pause(step[1])
                elif kind == "frontmost":
                    record("frontmost", frontmost())
                elif kind == "visible":
                    record("{0} visible".format(step[1]),
                           wait_visible(step[1], step[2], step[3]))
                elif kind == "close_stdin":
                    server.child.stdin.close()
                    record("exit status after closing stdin", server.wait_exit(15))
                elif kind == "sigterm":
                    server.child.send_signal(signal.SIGTERM)
                    record("exit status after SIGTERM", server.wait_exit(15))
                else:
                    raise AssertionError("unknown step " + kind)
    finally:
        tearing_down()
        for server in servers:
            server.kill()
            if shots:
                shutil.copy(server.stderr, shots)
        for path in tmpjpegs:
            if os.path.isfile(path):
                os.unlink(path)


def _is_str(v):
    return isinstance(v, (str, type(u"")))


def _text_item(item):
    return item["text"] if (isinstance(item, dict) and item.get("type") == "text"
                            and _is_str(item.get("text"))) else None


def _content(msg):
    result = msg.get("result") if isinstance(msg, dict) else None
    content = result.get("content") if isinstance(result, dict) else None
    return content if isinstance(content, list) else None


def match_reply(got, want, entry):
    """Does the reply GOT equal WANT, except that the texts ENTRY gives
    mentions for hold them? Raises ValueError for an entry that is misused."""
    unknown = set(entry) - set(["line", "mentions", "item_mentions"])
    if unknown:
        raise ValueError("unknown keys in an annotated reply: " + ", ".join(sorted(unknown)))
    mentions = entry.get("mentions")
    item_mentions = entry.get("item_mentions")
    got = json.loads(json.dumps(got))
    want = json.loads(json.dumps(want))
    if got == want:
        print("drive.py: annotation not needed: the reply matches the recorded line exactly",
              file=sys.stderr)
        return False
    judged = []

    def judge(holder, key, needed):
        text = holder.get(key) if isinstance(holder, dict) else None
        if not _is_str(text) or not all(m in text for m in needed):
            return False
        judged.append((holder, key))
        return True

    failure = False
    if isinstance(want, dict):
        result = want.get("result")
        failure = ("error" in want or
                   (isinstance(result, dict) and result.get("isError") is True))
    if mentions is not None:
        if not failure:
            raise ValueError("mentions on a reply that is not a failure; use item_mentions")
        if "error" in want:
            gerr = got.get("error") if isinstance(got, dict) else None
            if not isinstance(gerr, dict) or not judge(gerr, "message", mentions):
                return False
            judged_want = [(want["error"], "message")]
        else:
            wcontent, gcontent = _content(want) or [], _content(got)
            judged_want = []
            for i, item in enumerate(wcontent):
                if _text_item(item) is None:
                    continue
                if gcontent is None or i >= len(gcontent) or not judge(gcontent[i], "text", mentions):
                    return False
                judged_want.append((item, "text"))
    else:
        judged_want = []
    for index, needed in sorted((item_mentions or {}).items()):
        wcontent, gcontent = _content(want), _content(got)
        if not index.isdigit() or wcontent is None or int(index) >= len(wcontent) \
                or _text_item(wcontent[int(index)]) is None:
            raise ValueError("item_mentions names no recorded text item: " + index)
        if gcontent is None or int(index) >= len(gcontent) \
                or not judge(gcontent[int(index)], "text", needed):
            return False
        judged_want.append((wcontent[int(index)], "text"))
    for holder, key in judged:
        holder[key] = None
    for holder, key in judged_want:
        holder[key] = None
    return got == want


def match_transcripts(want, got):
    """Compare two transcripts; return the list of differences."""
    problems = []
    if len(want) != len(got):
        problems.append("{0} steps expected, {1} recorded".format(len(want), len(got)))
    for i, (w, g) in enumerate(zip(want, got)):
        if w[0] != g[0]:
            problems.append("step {0}: label {1!r}, expected {2!r}".format(i, g[0], w[0]))
            continue
        value = w[1]
        annotated = (isinstance(value, dict) and "line" in value and
                     ("mentions" in value or "item_mentions" in value))
        if annotated:
            same = match_reply(g[1], value["line"], value)
        else:
            same = g[1] == value
        if not same:
            problems.append("step {0} ({1}): expected {2}, recorded {3}".format(
                i, w[0], json.dumps(value, sort_keys=True), json.dumps(g[1], sort_keys=True)))
    return problems


def match(expected, got):
    with open(expected) as f:
        want = json.load(f)
    with open(got) as f:
        have = json.load(f)
    problems = match_transcripts(want, have)
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


def self_test_match():
    def res(text, err=True, id_=1, extra=None):
        content = [{"type": "text", "text": text}] + (extra or [])
        return {"jsonrpc": "2.0", "id": id_, "result": {"content": content, "isError": err}}

    def rpc(message, code=-32601, id_=1):
        return {"jsonrpc": "2.0", "id": id_, "error": {"code": code, "message": message}}

    image = [{"type": "image", "mimeType": "image/jpeg", "data": "x"}]
    failed = res("key: 'text' is missing", extra=image)
    entry = {"line": failed, "mentions": ["key", "text"]}
    batch = res("action 0 (key): ok\naction 1 (key): error - bad text", err=False)
    batch_entry = {"line": batch, "item_mentions": {"0": ["key", "text"]}}
    rpc_entry = {"line": rpc("method not found: x/y"), "mentions": ["x/y"]}
    cases = [
        ("an identical reply: the annotation is not needed", failed, entry, False),
        ("an identical batch: the annotation is not needed", batch, batch_entry, False),
        ("an identical error: the annotation is not needed", rpc("method not found: x/y"), rpc_entry, False),
        ("reworded text holding the mentions", res("key: text is missing", extra=image), entry, True),
        ("text lacking a mention", res("key is missing", extra=image), entry, False),
        ("mentions are case-sensitive", res("Key: Text is missing", extra=image), entry, False),
        ("a different id", res("key text", id_=2, extra=image), entry, False),
        ("isError false", res("key text", err=False, extra=image), entry, False),
        ("a different non-text item", res("key text", extra=[{"type": "image", "mimeType": "image/png", "data": "x"}]), entry, False),
        ("a different item count", res("key text"), entry, False),
        ("a reworded error message", rpc("no method x/y"), rpc_entry, True),
        ("an error message lacking the mention", rpc("no method"), rpc_entry, False),
        ("a different error code", rpc("no method x/y", code=-32602), rpc_entry, False),
        ("a different error id", rpc("no method x/y", id_=2), rpc_entry, False),
        ("a result for a recorded error", res("x/y"), rpc_entry, False),
        ("a reworded listed item", res("step 1 (key): needs text", err=False), batch_entry, True),
        ("a listed item lacking a mention", res("step 1 failed", err=False), batch_entry, False),
    ]
    bad = 0
    for name, got, ent, want in cases:
        if match_reply(got, ent["line"], ent) != want:
            print("FAIL: " + name, file=sys.stderr)
            bad += 1
    multi = {"line": {"id": 1, "result": {"content": [
        {"type": "text", "text": "a"}, {"type": "text", "text": "b"}], "isError": False}},
        "item_mentions": {"1": ["b"]}}
    same_other = json.loads(json.dumps(multi["line"]))
    same_other["result"]["content"][1]["text"] = "c b"
    if not match_reply(same_other, multi["line"], multi):
        print("FAIL: an unlisted item equal, a listed one reworded", file=sys.stderr)
        bad += 1
    same_other["result"]["content"][0]["text"] = "z"
    if match_reply(same_other, multi["line"], multi):
        print("FAIL: an unlisted item differing", file=sys.stderr)
        bad += 1
    if match_transcripts([["a", entry]], [["a", failed]]) == []:
        print("FAIL: an unneeded annotation in a transcript", file=sys.stderr)
        bad += 1
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "expected.json")) as f:
        recorded = json.load(f)
    own = [[label, value["line"] if (isinstance(value, dict) and "line" in value and
                                      ("mentions" in value or "item_mentions" in value))
            else value] for label, value in recorded]
    own_problems = match_transcripts(recorded, own)
    if own_problems:
        print("FAIL: expected.json does not match its own recorded lines: "
              + "; ".join(own_problems), file=sys.stderr)
        bad += 1
    exact = [["a", {"x": 1}]]
    if match_transcripts(exact, [["a", {"x": 2}]]) == []:
        print("FAIL: an unannotated value differing", file=sys.stderr)
        bad += 1
    print("{0}: drive.py match self-test ({1} cases)".format("FAIL" if bad else "PASS", len(cases) + 5))
    return 1 if bad else 0


def self_test_ready():
    """The readiness guard and the placement abort, with faked readers."""
    def fixed(v):
        return lambda: v

    def seq(*values):
        values = list(values)
        return lambda: values.pop(0) if len(values) > 1 else values[0]

    def ready(target, front, flags, wait=0):
        try:
            desktop_ready(target, front, flags, wait=wait, sleep=lambda _s: None)
            return None
        except NotReady as e:
            return str(e)

    te, iterm = "com.apple.TextEdit", "com.googlecode.iterm2"
    bad = 0
    cases = [
        ("the target in front, no modifier", ready(te, fixed(te), fixed(0x100)), None),
        ("a non-modifier flag only", ready(te, fixed(te), fixed(0x20000000)), None),
        ("another app in front", ready(te, fixed(iterm), fixed(0)),
         "desktop not ready: com.googlecode.iterm2, flags 0x0"),
        ("Command stuck", ready(te, fixed(te), fixed(0x20100000)),
         "desktop not ready: com.apple.TextEdit, flags 0x20100000"),
        ("Shift down", ready(te, fixed(te), fixed(0x20000)), "desktop not ready"),
        ("Option down", ready(te, fixed(te), fixed(0x80000)), "desktop not ready"),
        ("Control down", ready(te, fixed(te), fixed(0x40000)), "desktop not ready"),
        ("nothing in front", ready(te, fixed(""), fixed(0)), "desktop not ready: nothing"),
        ("the target comes to the front in time",
         ready(te, seq(iterm, iterm, te), fixed(0), wait=60), None),
    ]
    for name, got, want in cases:
        ok = got is None if want is None else (got is not None and got.startswith(want))
        if not ok:
            print("FAIL: {0}: {1!r}".format(name, got), file=sys.stderr)
            bad += 1
    geo = Geometry.__new__(Geometry)
    recorded = []
    overlapping = [(u"Stickies", 143, 524, 350, 259), (u"Stickies", 22, 462, 362, 258),
                   (u"TextEdit", 498, 92, 565, 483)]
    try:
        placed_step(geo, lambda label, v: recorded.append([label, v]), overlapping)
        print("FAIL: a failed placement did not stop the run", file=sys.stderr)
        bad += 1
    except NotReady as e:
        if recorded != [["TextEdit placed over a Stickies note", False]] or geo.point is not None \
                or not str(e).startswith("desktop not ready"):
            print("FAIL: a failed placement: {0!r}, {1}".format(recorded, e), file=sys.stderr)
            bad += 1
    if INPUT_TOOLS & NON_INPUT_TOOLS:
        print("FAIL: tools classified both ways: " + ", ".join(sorted(INPUT_TOOLS & NON_INPUT_TOOLS)),
              file=sys.stderr)
        bad += 1
    if unclassified_tools({"runs": [{"steps": [["call", "new_input_tool", {}], ["call", "wait", {}]]}]}) \
            != ["new_input_tool"]:
        print("FAIL: an unclassified tool in a scenario is not reported", file=sys.stderr)
        bad += 1
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "scenario.json")) as f:
        if unclassified_tools(json.load(f)):
            print("FAIL: scenario.json calls an unclassified tool", file=sys.stderr)
            bad += 1
    engine = engine_tools()
    if len(engine) < 20 or engine != INPUT_TOOLS | NON_INPUT_TOOLS:
        print("FAIL: drive.py's tool classes differ from src/core/tools.c: unclassified {0}, "
              "unknown {1}".format(sorted(engine - INPUT_TOOLS - NON_INPUT_TOOLS),
                                   sorted((INPUT_TOOLS | NON_INPUT_TOOLS) - engine)), file=sys.stderr)
        bad += 1
    print("{0}: drive.py readiness self-test ({1} cases)".format(
        "FAIL" if bad else "PASS", len(cases) + 5))
    return 1 if bad else 0


def compare(jpeg, png):
    work = tempfile.mkdtemp(prefix="cu-desktop-compare.")
    try:
        with open(jpeg, "rb") as f:
            w, h = jpeg_size(f.read(), work)
        small = os.path.join(work, "screen.png")
        call(["sips", "-Z", str(max(w, h)), png, "--out", small])
        with open(small, "rb") as f:
            sw, sh = struct.unpack(">II", f.read(24)[16:24])
        if (sw, sh) != (w, h):
            print("FAIL: screenshot is {0}x{1}, screencapture downscaled is {2}x{3}".format(w, h, sw, sh))
            return 1
        a = bmp_pixels(jpeg, work, "a.bmp")
        b = bmp_pixels(small, work, "b.bmp")
        total = 0
        count = 0
        for gy in range(40):
            for gx in range(64):
                x = (2 * gx + 1) * w // 128
                y = (2 * gy + 1) * h // 80
                pa = a(x, y)
                pb = b(x, y)
                total += sum(abs(pa[i] - pb[i]) for i in range(3))
                count += 3
        mean = total / float(count)
        verdict = "PASS" if mean < 6 else "FAIL"
        print("{0}: {1}x{2} screenshot against screencapture -x, mean absolute "
              "difference {3:.2f}/255 on a 64x40 grid".format(verdict, w, h, mean))
        return 0 if verdict == "PASS" else 1
    finally:
        shutil.rmtree(work)


def bmp_pixels(src, work, name):
    path = os.path.join(work, name)
    call(["sips", "-s", "format", "bmp", src, "--out", path])
    with open(path, "rb") as f:
        data = f.read()
    assert data[:2] == b"BM", "sips wrote no BMP"
    offset = struct.unpack("<I", data[10:14])[0]
    width, height = struct.unpack("<ii", data[18:26])
    bpp = struct.unpack("<H", data[28:30])[0]
    assert bpp in (24, 32), "BMP has {0} bits per pixel".format(bpp)
    step = bpp // 8
    stride = (width * step + 3) & ~3
    top_down = height < 0
    height = abs(height)

    def pixel(x, y):
        row = y if top_down else height - 1 - y
        i = offset + row * stride + x * step
        return [ord(data[i + 2]), ord(data[i + 1]), ord(data[i])]
    return pixel


def main(argv):
    guard(RUN_DEADLINE)
    try:
        status = drive(argv)
    except Interrupted:
        status = None
    if _signalled:
        signum = _signalled[0]
        if signum == signal.SIGALRM:
            print("drive.py: the run took longer than {0}s".format(RUN_DEADLINE), file=sys.stderr)
            return 1
        print("drive.py: stopped by signal {0}".format(signum), file=sys.stderr)
        return 128 + signum
    return status


def drive(argv):
    if len(argv) == 4 and argv[1] == "--compare":
        return compare(argv[2], argv[3])
    if len(argv) == 4 and argv[1] == "--match":
        return match(argv[2], argv[3])
    if len(argv) == 2 and argv[1] == "--self-test-match":
        return self_test_match()
    if len(argv) == 2 and argv[1] == "--self-test-ready":
        return self_test_ready()
    if len(argv) != 3:
        sys.exit("usage: drive.py SERVER OUT | drive.py --compare JPEG PNG"
                 " | drive.py --match EXPECTED GOT | drive.py --self-test-match"
                 " | drive.py --self-test-ready")
    executable = os.path.abspath(argv[1])
    out = os.path.abspath(argv[2])
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "scenario.json")) as f:
        scenario = json.load(f)
    unknown = unclassified_tools(scenario)
    if unknown:
        print("FAIL: the scenario calls tools drive.py has not classified as input or not: "
              + ", ".join(unknown), file=sys.stderr)
        return 1
    for app in ("TextEdit", "Stickies"):
        if running(app):
            print("drive.py: {0} is running; quit it first".format(app), file=sys.stderr)
            return 77
    shots = os.environ.get("CU_PARITY_SHOTS")
    utf8 = dict(os.environ, LC_ALL="en_US.UTF-8")
    clipboard = call(["pbpaste"], env=utf8)[1]
    stickies_backup = None
    work = tempfile.mkdtemp(prefix="cu-desktop-parity.")
    transcript = []
    not_ready = None
    try:
        if os.path.exists(STICKIES_DB):
            stickies_backup = os.path.join(work, "StickiesDatabase")
            shutil.copy2(STICKIES_DB, stickies_backup)
        try:
            run(executable, scenario, work, shots, transcript)
        except NotReady as e:
            not_ready = e
    finally:
        tearing_down()
        quit_app("Stickies")
        quit_app("TextEdit")
        if stickies_backup:
            shutil.copy2(stickies_backup, STICKIES_DB)
        elif os.path.exists(STICKIES_DB):
            os.unlink(STICKIES_DB)
        call(["pbcopy"], stdin=clipboard, env=utf8, check=False)
        shutil.rmtree(work)
    text = json.dumps(transcript, indent=1, sort_keys=True, ensure_ascii=False,
                      separators=(",", ": "))
    if isinstance(text, unicode):
        text = text.encode("utf-8")
    with open(out, "wb") as f:
        f.write(text + b"\n")
    if not_ready:
        print("FAIL: " + str(not_ready), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
