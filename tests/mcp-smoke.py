#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- loads Mavericks’ system PyObjC
from __future__ import print_function

import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time


SUFFIX = re.compile(u" Available applications on this machine: (.*)\\.$", re.S)


def strip_suffix(value, found):
    if isinstance(value, dict):
        return dict((k, strip_suffix(v, found)) for k, v in value.items())
    if isinstance(value, list):
        return [strip_suffix(v, found) for v in value]
    if isinstance(value, basestring):
        match = SUFFIX.search(value)
        if match:
            found.append(match.group(0))
            return value[:match.start()]
    return value


def schemas(tools, found):
    return [(tool["name"], strip_suffix(tool["inputSchema"], found)) for tool in tools]


def recorded_tools(handshake):
    with open(handshake) as f:
        recording = json.load(f)
    for line in recording["stdout"]:
        result = json.loads(line).get("result") or {}
        if "tools" in result:
            return result["tools"]
    raise AssertionError("no tools/list reply in " + handshake)


def installed_apps():
    seen = []
    for d in ("/Applications", "/Applications/Utilities",
              os.path.expanduser("~/Applications")):
        try:
            entries = sorted(os.listdir(d))
        except OSError:
            continue
        for e in entries:
            if e.endswith(".app") and e[:-4] not in seen:
                seen.append(e[:-4])
    return seen[:80]


def host_suffix():
    apps = installed_apps()
    if not apps:
        return []
    return [u" Available applications on this machine: {0}.".format(
        ", ".join(apps).decode("utf-8"))]


HELLO = [
    {"jsonrpc": "2.0", "id": 1, "method": "initialize",
     "params": {"protocolVersion": "2024-11-05", "capabilities": {},
                "clientInfo": {"name": "computer-use smoke", "version": "1"}}},
    {"jsonrpc": "2.0", "method": "notifications/initialized"},
]


def lines(*msgs):
    return "".join(json.dumps(msg) + "\n" for msg in msgs)


class Server(object):
    """The engine on pipes, with no host app it could hide: CU_MAVERICKS_HOST
    turns the guard off, so the walk never finds the terminal running this."""

    def __init__(self, executable, work, name, extra_env=None, stdin=subprocess.PIPE, limit=30):
        env = dict(os.environ, CU_MAVERICKS_LOG=os.path.join(work, name + ".log"),
                   CU_MAVERICKS_HOST="none")
        env.update(extra_env or {})
        self.log = env["CU_MAVERICKS_LOG"]
        self.child = subprocess.Popen(
            [executable], cwd=work, env=env, stdin=stdin,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.timed_out = threading.Event()
        self.killer = threading.Timer(limit, self.kill)
        self.killer.start()

    def kill(self):
        self.timed_out.set()
        try:
            self.child.kill()
        except OSError:
            pass

    def send(self, *msgs):
        self.child.stdin.write(lines(*msgs))
        self.child.stdin.flush()

    def reply(self):
        line = self.child.stdout.readline()
        assert line, "the server closed stdout before replying"
        return json.loads(line)

    def finish(self):
        """Waits for the exit: (status, the rest of stdout, stderr)."""
        out = self.child.stdout.read()
        err = self.child.stderr.read()
        self.child.wait()
        self.killer.cancel()
        return self.child.returncode, out, err

    def log_text(self):
        with open(self.log) as f:
            return f.read()


def check_eof(executable, work):
    server = Server(executable, work, "eof")
    server.send(*HELLO)
    assert server.reply()["id"] == 1
    server.child.stdin.close()
    rc, out, err = server.finish()
    assert rc == 0, "EOF after the handshake: exit {0}: {1}".format(rc, err)
    assert out == "", "EOF after the handshake: unexpected output {0!r}".format(out)
    print("EOF after the handshake exits 0")


def check_file(executable, work, name, content, expected_ids):
    path = os.path.join(work, name + ".in")
    with open(path, "wb") as f:
        f.write(content)
    with open(path, "rb") as f:
        server = Server(executable, work, name, stdin=f, limit=5)
        rc, out, err = server.finish()
    assert not server.timed_out.is_set(), "{0}: the server did not see the end of the file".format(name)
    assert rc == 0, "{0}: exit {1}: {2}".format(name, rc, err)
    ids = [json.loads(line)["id"] for line in out.splitlines()]
    assert ids == expected_ids, "{0}: replies {1!r}".format(name, ids)


def check_files(executable, work):
    check_file(executable, work, "empty-file", "", [])
    check_file(executable, work, "partial-line-file",
               json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"}), [1])
    print("stdin from a file: an empty file exits 0; a final line with no newline is answered, then exit 0")


def check_stop(executable, work, signum, name):
    server = Server(executable, work, name)
    server.send(*HELLO)
    assert server.reply()["id"] == 1
    server.send({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                 "params": {"name": "wait", "arguments": {"duration": 5}}})
    time.sleep(0.5)
    sent = time.time()
    server.child.send_signal(signum)
    rc, out, err = server.finish()
    took = time.time() - sent
    assert rc == 0, "{0} during a wait: exit {1}: {2}".format(name, rc, err)
    assert took < 1.5, "{0} during a wait: exited {1:.2f}s after the signal".format(name, took)
    assert out == "", "{0} during a wait: the abandoned wait was answered: {1!r}".format(name, out)
    print("{0} during a 5 s wait exits 0 in {1:.2f}s, without answering it".format(name, took))


def check_idle(executable, work):
    server = Server(executable, work, "idle", {"CU_MAVERICKS_UNHIDE_IDLE": "1"})
    server.send(*HELLO)
    assert server.reply()["id"] == 1
    server.send({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                 "params": {"name": "wait", "arguments": {"duration": 0}}})
    assert server.reply()["id"] == 2
    time.sleep(3)
    log = server.log_text().splitlines()
    idle = [l for l in log if " idle for 1s: " in l]
    off = [l for l in log if "CU_MAVERICKS_HOST" in l]
    server.child.stdin.close()
    rc, out, err = server.finish()
    assert rc == 0, "idle: exit {0}: {1}".format(rc, err)
    assert len(idle) == 1, "idle: the log shows {0} idle checks, not 1".format(len(idle))
    print("after 3 s idle the log shows the idle check: idle for " + idle[0].split(" idle for ", 1)[1])
    assert len(off) == 1 and "turned off by CU_MAVERICKS_HOST=none" in off[0], \
        "CU_MAVERICKS_HOST=none: the log shows {0!r}".format(off)
    print("with CU_MAVERICKS_HOST=none the log says once: " + off[0].split(" ", 2)[2])


def check_loop(executable):
    work = tempfile.mkdtemp(prefix="computer-use-mcp.")
    try:
        check_eof(executable, work)
        check_files(executable, work)
        for signum, name in ((signal.SIGTERM, "SIGTERM"), (signal.SIGHUP, "SIGHUP"),
                             (signal.SIGINT, "SIGINT")):
            check_stop(executable, work, signum, name)
        check_idle(executable, work)
    finally:
        shutil.rmtree(work)


def check(executable, handshake):
    version = "2024-11-05"
    messages = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize",
         "params": {"protocolVersion": version, "capabilities": {},
                    "clientInfo": {"name": "computer-use smoke", "version": "1"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
    ]
    work = tempfile.mkdtemp(prefix="computer-use-mcp.")
    try:
        expected_tools = schemas(recorded_tools(handshake), [])
        env = dict(os.environ, CU_MAVERICKS_LOG=os.path.join(work, "server.log"))
        child = subprocess.Popen(
            [executable], cwd=work, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        timed_out = threading.Event()

        def stop():
            timed_out.set()
            try:
                child.kill()
            except OSError:
                pass

        timer = threading.Timer(15, stop)
        timer.start()
        try:
            stdout, stderr = child.communicate(
                "".join(json.dumps(msg) + "\n" for msg in messages))
        finally:
            timer.cancel()
        assert not timed_out.is_set(), "server timed out"
        assert child.returncode == 0, "server exited {0}: {1}".format(child.returncode, stderr)
        replies = [json.loads(line) for line in stdout.splitlines()]
        assert [msg["id"] for msg in replies] == [1, 2], replies
        hello = replies[0]["result"]
        assert hello["serverInfo"]["name"] == "computer-use-macosx", hello
        assert hello["protocolVersion"] == version, hello
        assert hello["capabilities"] == {"tools": {}}, hello
        live_suffix = []
        assert schemas(replies[1]["result"]["tools"], live_suffix) == expected_tools, "tool schemas differ"
        assert live_suffix == host_suffix(), "installed-apps suffix differs: {0!r}".format(live_suffix)
        print("MCP initialize, tools/list and clean shutdown passed")
    finally:
        shutil.rmtree(work)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: mcp-smoke.py EXECUTABLE")
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    check(os.path.abspath(sys.argv[1]), os.path.join(root, "tests", "protocol", "expected", "handshake.json"))
    check_loop(os.path.abspath(sys.argv[1]))
