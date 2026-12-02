#!/usr/bin/python2.7
# -*- coding: utf-8 -*-
# platform: macOS-only -- loads Mavericks’ system PyObjC
from __future__ import print_function

import json
import os
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading


def schemas(tools):
    return [(tool["name"], tool["inputSchema"]) for tool in tools]


def check(executable, source):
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
        os.environ["CU_MAVERICKS_LOG"] = os.path.join(work, "source.log")
        expected_tools = schemas(runpy.run_path(source)["TOOLS"])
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
        assert schemas(replies[1]["result"]["tools"]) == expected_tools, "tool schemas differ"
        print("MCP initialize, tools/list and clean shutdown passed")
    finally:
        shutil.rmtree(work)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: mcp-smoke.py EXECUTABLE")
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    check(os.path.abspath(sys.argv[1]), os.path.join(root, "src", "mcp_server.py"))
