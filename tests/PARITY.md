# Parity with the Python engine

The native engine must behave as the released Python engine does
(`tests/protocol/REFERENCE`, tag 20261202.1). The recordings in
`tests/protocol/expected/` are the oracle: `tests/protocol/record.py` replays
each `tests/protocol/scenarios/*.json` through Python's `mcp_server.py` with
the fake backend `tests/protocol/fake_cu.py`, whose defaults live in
`tests/protocol/defaults.json`. `tests/protocol-record-test.sh` re-records
them and checks that nothing has drifted.

Anything not listed below must match the recordings.

## Known exemptions

| Exemption | Scenarios it touches | How it is handled |
|---|---|---|
| JPEG bytes | `tools-basic`, `host-guard`, `displays`, `batch` | The fake returns placeholder base64 (`SU1H`, `Wk9PTQ==`). On a real desktop, images are compared by dimensions and similarity, not bytes. |
| Process name and Dock identity | `handshake` | Not observable through the protocol. Python runs as `Python` with a prohibited activation policy; the native engine has its own name. |
| Timing jitter | `idle`, `idle-env`, `eof-unhide`, `host-guard`, `batch`, `simple-host`, `fatal-idle-unhide` | Recordings use a virtual clock, so sleeps (0.15 s recomposite, 0.2 s batch pacing) and idle unhides land exactly. Real runs may drift by scheduling and by up to a second of select() timeout. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | `tools-basic` | The fake returns `/tmp/cu-mavericks-FAKE.jpg`. Real names have random characters from mkstemps' alphabet, which differs from Python's `tempfile`. |
| Log file free-form lines (`started`, `parse error`, `tool error`, `fatal`, tracebacks) | `handshake`, `malformed`, `unicode`, `simple-tools`, `simple-host`, all `fatal-*` | The log file is not recorded. The protocol effects of logging are recorded, though: Python's `log()` calls `str()` on its arguments, so a non-ASCII unknown tool name kills the process (`unicode`), and the native engine must match that. |
| Unicode lowercasing | `displays`, `unicode` | `switch_display` lowercases through `NSString` rather than Python 2.7's Unicode 5.2 tables. Only names on which both agree are recorded. |
| `apps` given as a JSON object | `tools-basic`, `unicode` | Not recorded. Python lists the keys in its dict iteration order. |
| A JSON object with more than one key, shown in text or iterated: a `method` in `method not found: {...}`, an `app` in `Opened "{...}"`, or an object iterated as `apps` or as `list_running_applications`' result | none | Not recorded. Python shows and iterates a dict in hash order; the native engine uses the order the keys arrived in. One-key objects are recorded (`simple-tools`). |
| String or other non-number elements inside `coordinate` and `region` | `malformed`, `displays` | Not recorded. `coordinate` gives an isError `TypeError` or `ValueError` result whose text may differ. `region` only ever gives its fixed validation messages; booleans in `region` count as numbers and are recorded. |

Each scenario's `exemptions` field repeats the rows that touch it.

## How fixtures compare

- Stdout lines are compared as parsed JSON. Number kinds (int versus float)
  are compared exactly. Object key order is ignored, because the order in the
  recordings is CPython 2.7's dict order, which no client can observe.
  Strings, including JSON text embedded inside them, are compared byte for
  byte.
- Calls are compared by name, parameter names and numeric value; int versus
  float kind is ignored.
- Exit codes are compared exactly.
- The `["idle", {"seconds": N}]` markers and the U+DC80–U+DCFF raw-byte input
  encoding are part of the format.

## Kept defects

`fatal-tools-list-nonascii-app` (a non-ASCII `.app` name kills `tools/list`)
and the exit 1 on a non-ASCII unknown tool name (`unicode`) are reproduced
deliberately, as exact parity. Their fixes are queued in
`.superpowers/QUEUE.md` as improvements after parity ships.

`fatal-float-bytes` is also reproduced deliberately, but its fix is not
queued yet:
- `float()` of text with characters in U+0080..U+00FF, such as a `hold_key`
  duration of `"é"`, raises a `ValueError`. Its message holds those characters
  as raw bytes.
- If the request id contains a string, `send()` then raises
  `UnicodeDecodeError`, and the server exits 1 (`fatal-float-bytes`).
- Otherwise the reply carries the raw bytes, which may not be valid UTF-8.
  `simple-tools` records a case where they are (`"Ã©"` gives `é`). The invalid
  case cannot be recorded, because recordings are UTF-8, so the native engine
  reproduces it by construction.

## Recording format

See the docstrings of `record.py` and `fake_cu.py`. In short:

- Calls are `[name, {param: value}]`, with `cu_actions`' parameter names and
  defaults filled in. Tuples are arrays. `["sleep", {"seconds": s}]` records
  `time.sleep`. `["idle", {"seconds": N}]` marks where the runner spent N idle
  seconds; it is not a backend call.
- Stdout lines are the bytes written, without the newline, decoded as UTF-8.
  A lone surrogate is written by Python 2 as its 3-byte UTF-8 form (`unicode`).
- A fake function with an empty canned queue returns its `defaults.json`
  entry. Exceptions: `read_clipboard` returns the last `write_clipboard` text,
  and `wait` and `hold_key` advance the virtual clock by their durations.
