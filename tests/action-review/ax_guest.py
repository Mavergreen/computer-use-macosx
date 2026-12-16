#!/usr/bin/python2.7
# platform: macOS-only -- run exclusively inside the disposable Mavericks guest
"""Measure off/on screenshot pairs without Accessibility permission."""
from __future__ import print_function

import base64
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

BUNDLE = "local.mavergreen.ButtonFixture"


def check_trace(trace, geometry, enabled):
    expected = dict(geometry, masked=False, locked=False, eligible=enabled,
                    buttons=enabled, trusted=False)
    if trace != expected or any(type(trace[k]) is not type(v) for k, v in expected.items()):
        raise ValueError("unexpected capture eligibility, permission or geometry")


def image_only(reply):
    result = reply.get("result", {})
    if reply.get("id") != 2 or result.get("isError") is not False or "error" in reply or set(result) != {"content", "isError"}:
        raise ValueError("screenshot failed")
    content = list(result["content"])
    if (content and set(content[0]) == {"type", "text"} and content[0]["type"] == "text"
            and re.match(r"^\d+ other apps? not granted for this session (is|are) hidden\.$",
                            content[0]["text"])):
        content.pop(0)
    if content and content[-1] == dict(
            type="text", text="No host app was found (no app among the ancestors), "
            "so the app running this session is not hidden or guarded."):
        content.pop()
    if (len(content) != 1 or content[0].get("type") != "image"
            or content[0].get("mimeType") != "image/jpeg" or set(content[0]) != {"type", "mimeType", "data"}):
        raise ValueError("unexpected screenshot content or leaked hints")
    return base64.b64decode(content[0]["data"])


def frontmost(fixture):
    from AppKit import NSWorkspace
    from Foundation import NSRunLoop, NSDate
    NSRunLoop.currentRunLoop().runUntilDate_(NSDate.dateWithTimeIntervalSinceNow_(0.05))
    app = NSWorkspace.sharedWorkspace().frontmostApplication()
    return (fixture.poll() is None and app is not None and
            app.processIdentifier() == fixture.pid and app.bundleIdentifier() == BUNDLE)


def capture(server, fixture, work, geometry, enabled, requests):
    import drive
    env = {k: v for k, v in os.environ.items() if not k.startswith("CU_MAVERICKS_")}
    env.update(CU_MAVERICKS_APPS=BUNDLE, CU_MAVERICKS_LOG=os.path.join(work, "server.log"))
    if enabled:
        env["CU_MAVERICKS_BUTTONS"] = "on"
    trace = os.path.join(work, "trace")
    with open(trace, "wb") as err:
        proc = subprocess.Popen([server], cwd=work, env=env, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=err)
    timer = threading.Timer(20, proc.kill)
    timer.start()
    try:
        proc.stdin.write(requests[0] + "\n")
        proc.stdin.flush()
        init = json.loads(proc.stdout.readline())
        if init.get("id") != 1 or "result" not in init:
            raise ValueError("initialization failed")
        proc.stdin.write(requests[1] + "\n")
        proc.stdin.flush()
        if not frontmost(fixture):
            raise ValueError("fixture lost focus before capture")
        start = time.time()
        proc.stdin.write(requests[2] + "\n")
        proc.stdin.flush()
        raw = proc.stdout.readline()
        elapsed = int((time.time() - start) * 1000000)
        if not frontmost(fixture):
            raise ValueError("fixture lost focus during capture")
        proc.stdin.close()
        if proc.wait() != 0 or proc.stdout.read():
            raise ValueError("unexpected server exit or extra response")
    finally:
        timer.cancel()
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdout.close()
    with open(trace) as log:
        records = [json.loads(line.split(" ", 1)[1]) for line in log if line.startswith("AX_CAPTURE ")]
    if len(records) != 1:
        raise ValueError("missing or ambiguous capture diagnostics")
    check_trace(records[0], geometry, enabled)
    image = image_only(json.loads(raw))
    if drive.jpeg_size(image, work) != (geometry["width"], geometry["height"]):
        raise ValueError("delivered JPEG size mismatch")
    return image, elapsed, len(raw)


def measure(server, fixture, work):
    import drive
    import Quartz
    geo = drive.Geometry()
    did = int(Quartz.CGMainDisplayID())
    bounds = Quartz.CGDisplayBounds(did)
    geometry = dict(width=geo.w, height=geo.h, display_id=did,
                    display_width=geo.W, display_height=geo.H,
                    origin_x=int(bounds.origin.x), origin_y=int(bounds.origin.y))
    with open("tests/protocol/scenarios/screenshot-buttons.json") as scenario:
        requests = json.load(scenario)["input"][:3]
    if json.loads(requests[2])["params"] != {"name": "screenshot", "arguments": {}}:
        raise ValueError("unexpected protocol fixture")
    for unused in range(100):
        if frontmost(fixture):
            break
    else:
        raise ValueError("fixture did not become frontmost")
    time.sleep(1)
    pairs = []
    for i in range(10):
        entry = {}
        images = []
        for enabled in ([False, True] if i % 2 == 0 else [True, False]):
            image, elapsed, size = capture(server, fixture, work, geometry, enabled, requests)
            images.append(image)
            arm = "on" if enabled else "off"
            entry[arm + "_us"] = elapsed
            entry[arm + "_bytes"] = size
        entry["identical"] = images[0] == images[1]
        pairs.append(entry)
    return dict(pairs=pairs, width=geo.w, height=geo.h, trusted=False)


if __name__ == "__main__":
    if sys.argv[1:] != ["--disposable-guest"]:
        sys.exit("requires a disposable Aqua guest")
    sys.path.insert(0, os.path.abspath("tests/desktop"))
    work = tempfile.mkdtemp()
    try:
        fixture = subprocess.Popen(["./ax-fixture.app/Contents/MacOS/ax-fixture"],
                                   stdout=sys.stderr)
        try:
            print(json.dumps(measure(os.path.abspath("computer-use-macosx"), fixture, work)))
        finally:
            if fixture.poll() is None:
                fixture.terminate()
            fixture.wait()
    finally:
        shutil.rmtree(work)
