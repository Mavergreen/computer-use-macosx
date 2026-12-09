#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- drives a real 10.9 desktop
"""Run tests/desktop/scenario.json against a computer-use-macosx server on
the real desktop, and write a normalized transcript.

    drive.py SERVER OUT       run the scenario, write the transcript to OUT
    drive.py --compare JPEG PNG
                              mean absolute difference of a JPEG and a full
                              screen capture, on a 64x40 grid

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


def frontmost():
    return osa('tell application "System Events" to get name of first process whose frontmost is true')


def activate(name):
    call(["osascript", "-e", 'tell application "/Applications/{0}.app" to activate'.format(name)])
    deadline = time.time() + 10
    while frontmost() != name and time.time() < deadline:
        pause(0.2)


def place_host_over_stickies(geo):
    """Put TextEdit's window over a Stickies note that is not Stickies' front
    window, and aim geo.point at the note's centre. Returns whether it found
    such a note."""
    notes = [w for w in windows() if w[0] == u"Stickies"]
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


def run(executable, scenario, work, shots):
    norm = Normalizer(work)
    transcript = []
    tmpjpegs = []

    def record(label, value):
        transcript.append([label, norm.value(value)])

    env = dict(os.environ, __CFBundleIdentifier=HOST,
               CU_MAVERICKS_LOG=os.path.join(work, "server.log"),
               CU_MAVERICKS_UNHIDE_IDLE=str(scenario["unhide_idle"]))
    servers = []
    geo = Geometry()
    moved_to = None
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
                    record("TextEdit placed over a Stickies note", place_host_over_stickies(geo))
                elif kind == "owners_at_point":
                    sx, sy = geo.to_screen(*geo.from_screen(*geo.point))
                    record("windows at the click point, front to back",
                           owners_at(sx, sy)[:2])
                elif kind == "activate":
                    activate(step[1])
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
    return transcript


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
    if len(argv) != 3:
        sys.exit("usage: drive.py SERVER OUT | drive.py --compare JPEG PNG")
    executable = os.path.abspath(argv[1])
    out = os.path.abspath(argv[2])
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "scenario.json")) as f:
        scenario = json.load(f)
    for app in ("TextEdit", "Stickies"):
        if running(app):
            print("drive.py: {0} is running; quit it first".format(app), file=sys.stderr)
            return 77
    shots = os.environ.get("CU_PARITY_SHOTS")
    utf8 = dict(os.environ, LC_ALL="en_US.UTF-8")
    clipboard = call(["pbpaste"], env=utf8)[1]
    stickies_backup = None
    work = tempfile.mkdtemp(prefix="cu-desktop-parity.")
    try:
        if os.path.exists(STICKIES_DB):
            stickies_backup = os.path.join(work, "StickiesDatabase")
            shutil.copy2(STICKIES_DB, stickies_backup)
        transcript = run(executable, scenario, work, shots)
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
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
