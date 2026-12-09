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
| JPEG bytes | `tools-basic`, `host-guard`, `displays`, `batch`, `coords`, `batch-edges`, `framing` | The fake returns placeholder base64 (`SU1H`, `Wk9PTQ==`). On a real desktop, images are compared by dimensions and similarity, not bytes. |
| Process name and Dock identity | `handshake` | Not observable through the protocol. Python runs as `Python` with a prohibited activation policy; the native engine has its own name. |
| Timing jitter | `idle`, `idle-env`, `eof-unhide`, `host-guard`, `batch`, `simple-host`, `fatal-idle-unhide`, `batch-edges`, `framing` | Recordings use a virtual clock, so sleeps (0.15 s recomposite, 0.2 s batch pacing) and idle unhides land exactly. Real runs may drift by scheduling and by up to a second of select() timeout. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | `tools-basic` | The fake returns `/tmp/cu-mavericks-FAKE.jpg`. Real names have random characters from mkstemps' alphabet, which differs from Python's `tempfile`. |
| Log file free-form lines (`started`, `parse error`, `tool error`, `fatal`, tracebacks) | `handshake`, `malformed`, `unicode`, `simple-tools`, `simple-host`, `batch-edges`, all `fatal-*` | The log file is not recorded. The protocol effects of logging are recorded, though: Python's `log()` calls `str()` on its arguments, so a non-ASCII unknown tool name kills the process (`unicode`), and the native engine must match that. |
| Unicode lowercasing | `displays`, `unicode`, `coords` | `switch_display` lowercases ASCII, Latin-1 and U+0130 (which Python 2.7 lowers to `i`) and leaves other characters alone, where Python 2.7 uses its Unicode 5.2 tables. Only names on which both agree are recorded. |
| `apps` given as a JSON object | `tools-basic`, `unicode` | Not recorded. Python lists the keys in its dict iteration order. |
| A JSON object with more than one key, shown in text or iterated: a `method` in `method not found: {...}`, an `app` in `Opened "{...}"`, or an object iterated as `apps` or as `list_running_applications`' result | none | Not recorded. Python shows and iterates a dict in hash order; the native engine uses the order the keys arrived in. One-key objects are recorded (`simple-tools`). |
| String or other non-number elements inside `coordinate` and `region` | `malformed`, `displays`, `coords` | Where they convert, they are recorded: before any screenshot, `["12", "13"]` clicks at 12, 13 (`coords`). Once a screenshot scales coordinates, `coordinate` gives an isError `TypeError` result whose text may differ, and is not recorded. `region` only ever gives its fixed validation messages; booleans in `region` count as numbers and are recorded. |
| Unicode lowercasing in the Mac backend | none (`tests/backend/logic-expected.json` records only cases where both agree) | `key`, `hold_key`, the click `text` modifiers and `open_application`'s frontmost check lowercase with NSString's `lowercaseString`, where Python 2.7 uses its Unicode 5.2 tables. They differ for a few characters, such as U+0130, which NSString lowers to two units. Stripping is exact: `src/mac/cu_actions.m` uses Python 2.7's whitespace set. |
| A huge `key` repeat | none (`tests/backend/logic-expected.json` records the repeats that fail before allocating) | Python's `range(max(1, int(repeat)))` builds a list first. Past 2**63 it raises `OverflowError: range() result has too many items`, and the server passes every such long as 2**63-1, so that value raises it too, although Python gives 2**63-1 itself a `MemoryError`. Past 2**60 items `PyList_New` raises `MemoryError` before allocating. Below that Python tries to build the list, at about 32 bytes an item (an 8-byte pointer and a 24-byte int object). The native engine raises the same `MemoryError` as soon as that would exceed physical memory (`hw.memsize` / 32 items), because Python could not finish building it. Smaller repeats loop, as Python does, and SIGTERM still ends the loop. |
| A `scroll_amount` beyond int64 | none (`tests/backend/logic-expected.json` records the int64 cases) | `scroll_directional` passes its deltas through PyObjC's int32 conversion, whose `ValueError` names the Python type: `got 'int' of wrong magnitude` for an int, `got 'long'` for a long, and so for `down` or `right` with -2**63, whose negation is a long. The native engine reproduces every int64 amount exactly. A long beyond int64 reaches the backend clamped to 2**63-1 or -2**63, so its message says `'int'` (or, negated, `'long'`) where Python's says `'long'`. |
| JSON nested more than 512 levels deep | none | The native parser (`JSON_MAX_DEPTH` in `src/json.c`) drops a request nested more than 512 levels as a parse error, where Python 2.7's `json.loads` answers requests up to about 990 levels, depending on its stack depth. Matching that limit exactly is not worth it. |
| Start-up errors | none | When the log cannot be opened, or `CU_MAVERICKS_UNHIDE_IDLE` is not a float, Python's import dies with a traceback on stderr. The native engine writes one line instead, such as `computer-use-macosx: IOError: [Errno 2] No such file or directory: cannot open the log`. Both exit 1 before reading stdin. |
| `open_application` with a list or object `app` | none | PyObjC raises `ValueError: NSInvalidArgumentException - -[OC_PythonArray isEqualToString:]: unrecognized selector sent to instance 0x...` (or `OC_PythonDictionary`). The native engine raises the same text, except that the address is the engine's own. |
| Non-string `write_clipboard` text, and non-integer display ids | none | The native engine passes the JSON value as the Objective-C object PyObjC would make, and a display id through PyObjC's `unsigned int` rules, but neither was recorded against PyObjC on a desktop. |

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
  encoding are part of the format. The same encoding spells `listdir` names
  that are not UTF-8 (`listdir-rawbytes`, `fatal-tools-list-rawbyte-app`),
  and the engine's `sys_listdir` decodes real names that way.

## Live runs

`tests/protocol-test.sh` also runs the engine's real stdin loop, clock and
signal handling (`runner-live --live`) over the fake backend, on a pipe:

- `framing` is sent in several write patterns: two messages in one write, a
  CRLF message split across two writes 50 ms apart, whitespace-only and
  bare-CR lines, a 200 KB message, and a final line with no newline. Its
  replies and backend calls must match the recording, leaving out the
  recording's virtual sleeps.
- `eof-unhide`'s screenshot, then SIGTERM, SIGHUP or SIGINT: exit 0, and the
  last backend call is `unhide_host`.
- `eof-unhide`'s screenshot with `CU_MAVERICKS_UNHIDE_IDLE=1` and stdin held
  open for 3 s: `unhide_host` is called once, before EOF.

## Desktop fixtures

`tests/desktop-parity.sh` runs `tests/desktop/scenario.json` through
`tests/desktop/drive.py` against a real 10.9 desktop, with TextEdit as the
hosting terminal and Stickies as the target app, and diffs the normalized
transcript against `tests/desktop/expected.json`, recorded from 20261202.1.
Recording twice gives identical transcripts. What varies on a real desktop is
normalized or left out:

| What varies | How it is handled |
|---|---|
| JPEG bytes | Each image becomes `{"jpeg": true, "size": "ok"}`. The size is read with `sips`, and the image is checked against the size computed from the live main display. Any mismatch is recorded as `"WxH, expected WxH"`. The first screenshot is also compared with a `screencapture -x` taken right after it. Once the capture is downscaled, the two must be the same size, with a mean absolute difference below 6/255 on a 64x40 grid. |
| Display geometry | The fixture holds no value that depends on the display. A screenshot is expected at the size the 1600-pixel rule gives. A zoom is expected at its region mapped through `_to_screen` and clamped as in `zoom_region`, with Python's true division and rounding. In the scenario, `@cx` and `@cy` stand for the screenshot's centre, offset by `+N` or `-N`. `cursor_position` must return the `mouse_move` target mapped to the screen and back, and is then recorded as such. |
| Display ids | Replaced by `display <display-N>`, numbered in order of appearance. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | Replaced by `<tmpjpeg>`; the files are deleted. |
| The installed-apps suffix in `tools/list` | Removed. |
| TextEdit's window positions | Not recorded; only the `visible` of the process, through System Events. |
| Timing | The idle unhide (`CU_MAVERICKS_UNHIDE_IDLE=3`) and the unhide on exit are checked by polling for up to 10 and 5 seconds. Stickies copies asynchronously, so the batch ends with a 1-second `wait` before `read_clipboard`. |

`open_application` always says `launched, but not confirmed frontmost within
3.0s`: `NSWorkspace activeApplication` returns nil in a process that is not an
application, as both engines are, so neither ever confirms. The guard still
sees TextEdit in front, through `frontmostApplication`.

The test needs an Aqua session (`launchctl managername`), and skips when
TextEdit or Stickies is already running. It is the only test that touches the
desktop, so it needs no lock while `run-repo-tests.sh` runs the other tests
in parallel. The other tests use the fake backend, and the backend logic test
uses only pure helpers.

At the end, `drive.py` quits TextEdit and Stickies without saving. It puts
back `~/Library/StickiesDatabase` as it was, deleting it if there was none,
and restores the clipboard's text. It does this even when the run fails, and
even when it is stopped by SIGTERM, SIGINT or SIGHUP, or by its 300-second
deadline. Every command it runs, with any processes it starts, is killed after
20 seconds. `desktop-parity.sh` passes SIGTERM, SIGINT and SIGHUP on to
`drive.py`, waits for its teardown, and then exits 143, 130 or 129.

The pointer guard is checked in two cases:
- **TextEdit visible but not frontmost.** The scenario places TextEdit's window over a Stickies note, with Stickies in front, and clicks inside the TextEdit window. Both engines hide the host before they check the point, so the click is not refused ("Clicked."). It lands on the Stickies note beneath, and Stickies stays frontmost.
- **TextEdit frontmost.** The click is refused by the frontmost-app guard.

The "would land on" refusal cannot be recorded deterministically. It fires only when the window server still shows the host at the point after the hide and the 0.15-second recomposite. That is a race.

The scenario pauses 0.5 seconds between `mouse_move` and `cursor_position`. Twice, `cursor_position` read the cursor's previous position without the pause.

On a display of 1600 pixels or less in both dimensions, the screenshot is
the display's own size, so the coordinate mapping is the identity. There the
desktop test does not exercise scaling. The protocol fixtures cover scaling:
the `displays` and `coords` scenarios.

## Kept defects

`fatal-tools-list-nonascii-app` and `fatal-tools-list-rawbyte-app` (a non-ASCII `.app` name kills `tools/list`, whether or not it is UTF-8)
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
- `computer_batch` quotes such a message in its summary, which is then a byte
  string too (`batch-edges`). Its reply also kills the server when it carries
  an image from a mid-batch screenshot, because the image's base64 data is
  unicode.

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
