#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- loads Mavericks’ system PyObjC
from __future__ import print_function

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading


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
