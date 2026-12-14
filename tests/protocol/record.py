# -*- coding: utf-8 -*-
# platform: macOS-only -- run by protocol-record-test.sh with Mavericks' system python2.7
"""record.py SOURCE_DIR SCENARIO OUT -- record the Python engine (python2.7).

Imports SOURCE_DIR/mcp_server.py against fake_cu (never the real cu_actions),
feeds it the scenario's input, and writes OUT:

  {"stdout": [...], "calls": [...], "exit": N}

Scenario format (tests/protocol/scenarios/*.json):
  host_bundle  fake cu_actions.HOST_BUNDLE, or null.
  host_bundles the engine's host set, instead of host_bundle; Python has one
               host, so HOST_BUNDLE is the first, or None when it is empty.
  host_reason  why the engine found no host; Python has no such text, so
               it is ignored here.
  env          environment variables set before mcp_server is imported.
               Every other CU_MAVERICKS_* variable is removed.
  listdir      path -> entries. null, or a path that is absent, raises
               OSError. Entries are encoded as input lines are, so
               U+DC80..U+DCFF stand for raw bytes that are not UTF-8. os.path.expanduser returns its argument unchanged, so
               the home directory is spelled "~" ("~/Applications").
  canned       cu function -> queue of results, or {"raise": [Type, msg]}.
  engine_canned  as canned, for the native engine's fake alone, which takes
               it in place of canned's queue for the same call: for calls
               the engines make a different number of times (the grant
               checks ask for the frontmost app where Python, with no
               host, did not). Ignored here.
  input        each entry is one stdin line (no newline), {"idle": N}, or
               {"host_bundles": [...], "host_reason": "..."}, which changes
               the host from there on, as host_bundles does at the start,
               and records nothing.
               A line string is encoded as UTF-8, except that U+DC80..U+DCFF
               stand for the single raw bytes 0x80..0xFF (Python 3's
               surrogateescape), so invalid UTF-8 can be written.
               {"idle": N} records ["idle", {"seconds": N}] in the call log,
               then advances the virtual clock one second at a time, calling
               mcp_server._idle_tick() after each second, as the real
               select() loop's 1.0 s timeout does. The marker shows which
               idle stretch an unhide_host call happened in.
  exemptions   free text, mirrored in tests/PARITY.md.
  engine_only  true for a scenario of what Python never did (asking the
               person about apps): protocol-record-test.sh skips it, and
               this script refuses it.

Recording rules:
  - time.time is a virtual clock starting at 1000.0; time.sleep records
    ["sleep", {"seconds": s}] and advances it. fake_cu.wait and
    fake_cu.hold_key advance it by their durations.
  - stdout: each line as written, without its newline, decoded as UTF-8.
    Python 2 writes a lone surrogate as its 3-byte UTF-8 form, and decodes
    it back the same way; the recording asserts the round trip is exact.
  - exit: 0 when main() returns, 1 when an exception escapes it (as
    Python's own __main__ would), or the status passed to os._exit.
  - OUT is ASCII JSON, one stdout line and one call per line.
"""
from __future__ import print_function, division

import errno
import imp
import json
import os
import sys
import tempfile
import time

_HERE = os.path.dirname(os.path.abspath(__file__))


class _Exit(Exception):
    def __init__(self, status):
        Exception.__init__(self, status)
        self.status = status


class _Stdout(object):
    """Collects what mcp_server writes, as a real py2 file object would see
    it: byte strings pass through; unicode is ASCII-encoded (or raises)."""

    def __init__(self):
        self.chunks = []

    def write(self, s):
        if isinstance(s, unicode):
            s = s.encode("ascii")
        self.chunks.append(s)

    def flush(self):
        pass

    def fileno(self):
        raise IOError(errno.EBADF, "fake stdout has no fd")


def _line_bytes(s):
    out = []
    for ch in s:
        o = ord(ch)
        if 0xDC80 <= o <= 0xDCFF:
            out.append(chr(o - 0xDC00))
        else:
            out.append(ch.encode("utf-8"))
    b = b"".join(out)
    if b"\n" in b:
        raise ValueError("input lines must not contain a newline: %r" % (s,))
    return b


def _dump(x):
    return json.dumps(x, sort_keys=True, ensure_ascii=True)


def _array(items):
    if not items:
        return "[]"
    return "[\n" + ",\n".join(_dump(x) for x in items) + "\n]"


def _write_expected(path, stdout_lines, calls, status):
    text = '{{\n"stdout": {0},\n"calls": {1},\n"exit": {2}\n}}\n'.format(
        _array(stdout_lines), _array(calls), _dump(status))
    json.loads(text)  # sanity: the file must parse
    with open(path, "wb") as f:
        f.write(text)


def _first_host(d):
    """The one host Python can have: host_bundle, or host_bundles' first."""
    if "host_bundles" in d:
        hosts = d["host_bundles"]
        return hosts[0] if hosts else None
    return d.get("host_bundle")


def main(argv):
    if len(argv) != 4:
        sys.stderr.write("usage: record.py SOURCE_DIR SCENARIO OUT\n")
        return 2
    if sys.flags.hash_randomization and os.environ.get("PYTHONHASHSEED") != "0":
        sys.stderr.write("record.py: hash randomization changes dict order; run with PYTHONHASHSEED=0\n")
        return 2
    source_dir, scenario_path, out_path = argv[1:]
    with open(scenario_path) as f:
        scenario = json.load(f)
    unknown = set(scenario) - set(["host_bundle", "host_bundles", "host_reason", "env", "listdir", "canned",
                                 "input", "exemptions", "engine_only", "engine_canned", "lock_holder", "log_mask"])
    if unknown:
        sys.stderr.write("record.py: unknown scenario keys: %s\n" % sorted(unknown))
        return 2
    if scenario.get("engine_only"):
        sys.stderr.write("record.py: %s is engine_only: Python has nothing to record\n" % scenario_path)
        return 2

    sys.dont_write_bytecode = True
    sys.path.insert(0, _HERE)
    import fake_cu
    fake_cu.configure(_first_host(scenario), scenario.get("canned"))
    sys.modules["cu_actions"] = fake_cu

    for k in list(os.environ):
        if k.startswith("CU_MAVERICKS_"):
            del os.environ[k]
    for k, v in (scenario.get("env") or {}).items():
        os.environ[k.encode("utf-8")] = v.encode("utf-8")
    log_fd, log_path = tempfile.mkstemp(prefix="cu-record-", suffix=".log")
    os.close(log_fd)
    os.environ["CU_MAVERICKS_LOG"] = log_path

    listdir = scenario.get("listdir") or {}

    def fake_listdir(path):
        entries = listdir.get(path.decode("utf-8") if isinstance(path, bytes) else path)
        if entries is None:
            raise OSError(errno.ENOENT, "No such file or directory", path)
        # A byte-string path lists byte-string names, as the real one does,
        # with U+DC80..U+DCFF as raw bytes, as in input lines.
        return [_line_bytes(e) for e in entries]

    def fake_makedirs(path, mode=0o777):
        # mcp_server makes ~/.cache/claude-mavericks at import; with "~"
        # unexpanded that would land in the cwd. It ignores OSError.
        raise OSError(errno.EEXIST, "File exists", path)

    def fake_exit(status):
        raise _Exit(status)

    real = (os.listdir, os.makedirs, os.path.expanduser, os._exit, time.time, time.sleep, sys.stdout)
    os.listdir = fake_listdir
    os.makedirs = fake_makedirs
    os.path.expanduser = lambda p: p
    os._exit = fake_exit
    time.time = fake_cu.now
    time.sleep = fake_cu.sleep
    capture = _Stdout()
    status = 0
    try:
        mcp_server = imp.load_source("mcp_server", os.path.join(source_dir, "mcp_server.py"))
        os.makedirs = real[1]

        def lines():
            for item in scenario.get("input", []):
                if isinstance(item, dict) and "host_bundles" in item:
                    fake_cu.HOST_BUNDLE = _first_host(item)
                    if fake_cu.HOST_BUNDLE is not None:
                        fake_cu.HOST_BUNDLE = fake_cu.HOST_BUNDLE.encode("utf-8")
                elif isinstance(item, dict):
                    n = item["idle"]
                    if not isinstance(n, int) or isinstance(n, bool) or n < 0:
                        raise ValueError("idle must be a non-negative integer: %r" % (n,))
                    fake_cu.CALLS.append(["idle", {"seconds": n}])
                    for _ in range(n):
                        fake_cu.advance(1.0)
                        mcp_server._idle_tick()
                else:
                    yield _line_bytes(item)

        mcp_server._stdin_lines = lines
        sys.stdout = capture
        try:
            mcp_server.main()
        except _Exit as e:
            status = e.status
        except Exception:
            status = 1
    finally:
        (os.listdir, os.makedirs, os.path.expanduser, os._exit,
         time.time, time.sleep, sys.stdout) = real
        os.unlink(log_path)

    for mod in ("AppKit", "Quartz", "Foundation", "objc"):
        if mod in sys.modules:
            sys.stderr.write("record.py: %s was imported; refusing to record\n" % mod)
            return 2
    if sys.modules.get("cu_actions") is not fake_cu:
        sys.stderr.write("record.py: cu_actions is not the fake; refusing to record\n")
        return 2
    leftover = fake_cu.unused_canned()
    if leftover:
        sys.stderr.write("record.py: %s: canned results never used: %s\n"
                         % (scenario_path, sorted(leftover)))
        return 2

    out = b"".join(capture.chunks)
    raw_lines = out.split(b"\n")
    if raw_lines[-1] == b"":
        raw_lines.pop()
    stdout_lines = []
    for b in raw_lines:
        u = b.decode("utf-8")
        if u.encode("utf-8") != b:
            sys.stderr.write("record.py: stdout line does not round-trip: %r\n" % (b,))
            return 2
        stdout_lines.append(u)
    _write_expected(out_path, stdout_lines, fake_cu.CALLS, status)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
