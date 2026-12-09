# The contract the tests enforce

The engine keeps what a client depends on and may change the rest. The
recordings in `tests/protocol/expected/` were made from the released Python
engine (`tests/protocol/REFERENCE`, tag 20261202.1): `tests/protocol/record.py`
replays each `tests/protocol/scenarios/*.json` through Python's
`mcp_server.py` with the fake backend `tests/protocol/fake_cu.py`, whose
defaults live in `tests/protocol/defaults.json`.
`tests/protocol-record-test.sh` re-records them, checks that nothing has
drifted, and ignores the annotations described below.

## Stays exact

- The JSON-RPC and MCP framing: the initialize reply, including serverInfo
  `0.5.0`; request ids echoed with their JSON type and value, a fraction
  spelled as Python spelled it (`1e+20`) and a number beyond a double as
  `Infinity` (`ids`); which requests
  get replies; and the error codes.
- `tools/list`: tool names, descriptions and input schemas.
- Successful tool results: text, image content, and their order, including
  batch summaries and notes about the display and the hidden host.
- That a failed call is reported, and how: a tool error result
  (`isError: true`) or a JSON-RPC error.
- Desktop effects: what each tool does on screen, to the keyboard, the mouse,
  the clipboard and other apps, including the host hide and unhide, the idle
  unhide, the frontmost-app guard and the pointer guard.
- The environment overrides, the log file, the signal behavior (SIGTERM,
  SIGHUP and SIGINT unhide and exit 0), and the exit status on stdin EOF.

## May change

- Error wording. A new message must name the tool and the argument or
  condition at fault, in plain English. Python's exception class names
  (`KeyError:`, `ValueError:`) need not appear.
- How malformed or out-of-range arguments are handled: one documented,
  consistent rule per argument type, rejecting with a clear error what that
  type can't represent.
- Text handling: UTF-8 throughout, with no UTF-16 counts or offsets.
- The JSON nesting limit, key order inside objects, number formatting where
  JSON gives a choice, and the "(Not Responding)" state while idle.

## How failures compare

A failure is compared by its kind and the fault it names, not by its wording.
A recorded stdout entry (or, in `tests/desktop/expected.json`, a step's
reply) is either a string, compared as described under "How fixtures
compare", or an object:

```json
{"line": "<the recorded line>", "mentions": ["scroll_amount"]}
```

For such an entry the reply must still match the recorded line in everything
but the wording: the JSON-RPC kind (`result` or `error`), `id`, `error.code`,
`isError`, the number and type of the content items, and every non-text
field. The wording is checked by the mentions, each of which must occur in
the text, case-sensitively:

- `mentions` applies to a JSON-RPC error's `error.message` and to every text
  item of a result with `isError: true`. That includes a batch that stopped
  on a failed step, whose summary is one such text.
- `{"line": ..., "item_mentions": {"1": ["key"]}}` is for a result that is
  not an error but holds error wording in some items, such as a batch summary
  with a failed step. Only the listed content items are matched by their
  mentions, and all other items compare exactly.

A mention names the tool or the argument at fault, or the application or
value the message is about. It is never a Python class name. The runner looks
for it in the engine's text. Where the recorded text names something besides
a Python exception, the mention is taken from it, so it occurs in both. Where
the recorded text names nothing but the exception (`TypeError: 'int' object
is not iterable`), the mention is what the engine's text names instead: the
tool and the argument (`request_access`, `apps`). A line still worded only by
Python has an empty `mentions` until the engine rewords it. Everything else in
the recording compares as before, and a bare string compares byte for byte.

## Re-expected recordings

Where the engine departs from the recording on purpose, the expected file
holds what the engine does, and Python's recording moves, unchanged, under
`"recorded": {"stdout": ..., "calls": ..., "exit": ...}`. The runner compares
the engine with the top level and ignores `recorded`;
`tests/protocol-record-test.sh` compares a fresh Python recording with
`recorded`. Each such file is listed, with its reasons, in the commit that
re-expected it. The departures are:

- The defects below, fixed.
- An argument the engine cannot read as its type is refused with a tool
  error that names the tool and the argument, before anything happens on the
  desktop, where Python failed only after the focus check and the hide
  (`type` with a number). What succeeded in Python still succeeds, with the
  same text: see "Text arguments" below.
- `read_clipboard` after `write_clipboard` with a number or null answers
  with the text `"5"` or `""`. Python answered with the JSON value itself
  (`5`, `null`), which is not a text item (`simple-tools`).
- Counts are of Unicode characters, not UTF-16 units: `type` with one emoji
  types 1 grapheme, not 2.
- A lone surrogate in a request, escaped or as raw bytes, is read as U+FFFD.
  A pair written as two 3-byte sequences (CESU-8) is read as the character it
  encodes. Any other invalid UTF-8 leaves the line unread, as in Python.
- Malformed input no longer stops the engine: a message that is not a JSON
  object is ignored, `params` that is not an object counts as `{}`, and a
  method or tool name that is not ASCII is answered like any other.

The fake backend converts every canned result to the typed result of its
call when the scenario loads, and a value no backend can return is a load
error. Scenarios whose canned results did not convert were changed and
re-recorded, as their commit lists. Display geometry is integral: a display's
origin, size and pixel size are whole numbers, as the window server reports
them, so `coords`' display at origin 0.5 became 0.

## Text arguments

`key` and `hold_key` take their `text`, `open_application` its `app`, and
`write_clipboard` its `text` as any JSON value, as Python did. A string is
used as it is, NUL characters included. Any other value is spelled out as
Python's `unicode()` spelled it, and both the reply and the backend get that
text: `5`, `1.5`, `1e+16`, `True`, `None`, `[1, u'\xe9']`, `{u'k': u'v'}`.
`write_clipboard` with `null` empties the clipboard, as Python's
`setString_forType_(None, ...)` did. `type` takes a string, or a list or
object, whose item count is the count in `Typed N grapheme(s).`; a list types
its leading one-character strings. The rule is in `src/core/args.h`
(`arg_text`) and `src/core/tools.c` (`t_type`); `simple-tools` and
`client-text` record it.

`runner --self-test-mentions` and `drive.py --self-test-match` check this
rule on built-in cases. `drive.py --match EXPECTED GOT` applies it to a
desktop transcript. A transcript written by `drive.py` has no annotations, so
a re-recorded `expected.json` needs them put back.

## Known exemptions

Where the engine still departs from the recordings, the departure is listed
here. Anything not listed must match the recordings, within the failure rule
above.

| Exemption | Scenarios it touches | How it is handled |
|---|---|---|
| JPEG bytes | `tools-basic`, `host-guard`, `displays`, `batch`, `coords`, `batch-edges`, `framing` | The fake returns placeholder base64 (`SU1H`, `Wk9PTQ==`). On a real desktop, images are compared by dimensions and similarity, not bytes. |
| Process name and Dock identity | `handshake` | Not observable through the protocol. Python runs as `Python` with a prohibited activation policy; the native engine has its own name. |
| Timing jitter | `idle`, `idle-env`, `eof-unhide`, `host-guard`, `batch`, `simple-host`, `fatal-idle-unhide`, `batch-edges`, `framing` | Recordings use a virtual clock, so sleeps (0.15 s recomposite, 0.2 s batch pacing) and idle unhides land exactly. Real runs may drift by scheduling and by up to a second of select() timeout. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | `tools-basic` | The fake returns `/tmp/cu-mavericks-FAKE.jpg`. Real names have random characters from mkstemps' alphabet, which differs from Python's `tempfile`. |
| Log file free-form lines (`started`, `parse error`, `tool error`, `fatal`, tracebacks) | `handshake`, `malformed`, `unicode`, `simple-tools`, `simple-host`, `batch-edges`, `fatal-idle-unhide`, `float-bytes`, `method-nonascii`, `nonobject`, `params-null`, `tools-list-nonascii-app`, `tools-list-rawbyte-app` | The log file is not recorded. The protocol effects of logging are recorded, though: Python's `log()` calls `str()` on its arguments, so a non-ASCII unknown tool name killed the process (`unicode`). The engine fixes that (see the defects below). |
| Unicode lowercasing | `displays`, `unicode`, `coords` | `switch_display` lowercases ASCII and U+0130 (which Python 2.7 lowers to `i`), the only characters whose lowering can make a match with a display name, and leaves other characters alone, where Python 2.7 uses its Unicode 5.2 tables. Only names on which both agree are recorded. |
| `apps` given as a JSON object | `tools-basic`, `unicode` | Not recorded. Python lists the keys in its dict iteration order. |
| A JSON object with more than one key, shown in text or iterated: a `method` in `method not found: {...}`, an `app` in `Opened "{...}"`, or an object iterated as `apps` or as `list_running_applications`' result | none | Not recorded. Python shows and iterates a dict in hash order; the native engine uses the order the keys arrived in. One-key objects are recorded (`simple-tools`). |
| String or other non-number elements inside `coordinate` and `region` | `malformed`, `displays`, `coords` | Where they convert, they are recorded: before any screenshot, `["12", "13"]` clicks at 12, 13 (`coords`). Once a screenshot scales coordinates, `coordinate` gives an isError `TypeError` result whose text may differ, and is not recorded. `region` only ever gives its fixed validation messages; booleans in `region` count as numbers and are recorded. |
| Unicode lowercasing in the Mac backend | none (`tests/backend/logic-expected.json` records only cases where both agree) | `key`, `hold_key`, the click `text` modifiers and `open_application`'s frontmost check lowercase with NSString's `lowercaseString`, where Python 2.7 uses its Unicode 5.2 tables. They differ for a few characters, such as U+0130, which NSString lowers to two units. Stripping is exact: `src/mac/cu_actions.m` uses Python 2.7's whitespace set. |
| A huge `key` repeat | none (`tests/backend/logic-expected.json` records the repeats that fail before allocating) | Python's `range(max(1, int(repeat)))` builds a list first. Past 2**63 it raises `OverflowError: range() result has too many items`, and the server passes every such long as 2**63-1, so that value raises it too, although Python gives 2**63-1 itself a `MemoryError`. Past 2**60 items `PyList_New` raises `MemoryError` before allocating. Below that Python tries to build the list, at about 32 bytes an item (an 8-byte pointer and a 24-byte int object). The native engine raises the same `MemoryError` as soon as that would exceed physical memory (`hw.memsize` / 32 items), because Python could not finish building it. Smaller repeats loop, as Python does, and SIGTERM still ends the loop. |
| A `scroll_amount` beyond int64 | none (`tests/backend/logic-expected.json` records the int64 cases) | `scroll_directional` passes its deltas through PyObjC's int32 conversion, whose `ValueError` names the Python type: `got 'int' of wrong magnitude` for an int, `got 'long'` for a long, and so for `down` or `right` with -2**63, whose negation is a long. The native engine reproduces every int64 amount exactly. A long beyond int64 reaches the backend clamped to 2**63-1 or -2**63, so its message says `'int'` (or, negated, `'long'`) where Python's says `'long'`. |
| JSON nested more than 512 levels deep | none | The core (`src/core`, on yyjson) reads a request nested to any depth, and refuses an `apps` value of `request_access` nested more than 512 levels with a tool error. The engine built until Task 5 (`JSON_MAX_DEPTH` in `src/json.c`) drops a request nested more than 512 levels as a parse error. Python 2.7's `json.loads` answers requests up to about 990 levels, depending on its stack depth. Matching that limit exactly is not worth it. |
| Start-up errors | none | When the log cannot be opened, or `CU_MAVERICKS_UNHIDE_IDLE` is not a float, Python's import dies with a traceback on stderr. The native engine writes one line instead, such as `computer-use-macosx: IOError: [Errno 2] No such file or directory: cannot open the log`. Both exit 1 before reading stdin. |
| Desktop effect of non-string text arguments | `simple-tools` | Recorded against the fake, Python succeeded; on a desktop its backend raised for most of them (`key` and `hold_key` call `.split` on the combo, `open_application` tests `"." in app`, `type_text` calls `ord()` on each item). The core sends the spelled text instead (see "Text arguments"): `key` with `5` presses 5, and `open_application` with `[1, "é"]` tries to open an app of that name. `type` with a list types the leading items that are each one character of the Basic Multilingual Plane, where Python typed the same items and then raised on the next one; with an object it types nothing, where Python raised `KeyError`. |
| `open_application` with a list or object `app`, in the engine built until Task 5 | none | PyObjC raises `ValueError: NSInvalidArgumentException - -[OC_PythonArray isEqualToString:]: unrecognized selector sent to instance 0x...` (or `OC_PythonDictionary`). The native engine raises the same text, except that the address is the engine's own. |
| Non-string `write_clipboard` text, and non-integer display ids, in the engine built until Task 5 | none | The native engine passes the JSON value as the Objective-C object PyObjC would make, and a display id through PyObjC's `unsigned int` rules, but neither was recorded against PyObjC on a desktop. |

Each scenario's `exemptions` field repeats the rows that touch it.

## How fixtures compare

- Stdout lines are compared as parsed JSON, a failure's wording by its
  mentions (above). Number kinds (int versus float)
  are compared exactly. Object key order is ignored, because the order in the
  recordings is CPython 2.7's dict order, which no client can observe.
  Strings, including JSON text embedded inside them, are compared byte for
  byte.
- Calls are compared by name, parameter names and numeric value; int versus
  float kind is ignored.
- Exit codes are compared exactly.
- The `["idle", {"seconds": N}]` markers and the U+DC80–U+DCFF raw-byte input
  encoding are part of the format. The same encoding spells `listdir` names
  that are not UTF-8 (`listdir-rawbytes`, `tools-list-rawbyte-app`). The
  fake's `sys_listdir` turns them back into the raw bytes, as the real one
  returns a name.
- The runner reads each lone surrogate in a scenario or expected file as its
  3-byte form, and sends an input line as `record.py` does: U+DC80–U+DCFF as
  raw bytes, and each other UTF-16 unit as UTF-8 on its own.
- Until Task 4, a scenario runs only up to its first `{"idle": N}` or its
  first call of `screenshot`, `zoom`, a click, `scroll`, `left_click_drag`,
  `mouse_move`, `cursor_position` or `computer_batch`. What it did up to there
  must match the start of the recording, and it reports `SKIP (task 4)`. The
  expected file's `"before_task4": {"stdout": N, "calls": M}` says how many
  replies and calls the inputs before the cut give, and the run must give
  exactly that many; the counts match a Python recording of those inputs.

## Live runs

Until Task 4 puts the stdin loop on the core, these checks are skipped
(`SKIP (task 4)`). `tests/protocol-test.sh` runs the engine's real stdin
loop, clock and signal handling over the fake backend, on a pipe:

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
transcript against `tests/desktop/expected.json` (recorded from 20261202.1,
with `mentions` on its two refusals, by `drive.py --match`).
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

## Defects fixed in this plan

Three defects of the Python engine are reproduced in the recordings. The
core fixes them, and their expected files hold the fix, with Python's
recording under `recorded`:

- A non-ASCII or raw-byte `.app` name kills `tools/list`
  (`tools-list-nonascii-app`, `tools-list-rawbyte-app`). The core lists the
  name as UTF-8, each byte that is not UTF-8 as U+FFFD, and `open_application`
  passes the UTF-8 name to the backend unchanged.
- A non-ASCII unknown tool name exits the server with status 1 (`unicode`,
  `client-text`). The core answers `unknown tool: tÿpe`, with the whole
  name however long.
- `float()` of text with characters in U+0080..U+00FF, such as a `hold_key`
  duration of `"é"`, gives a message holding those characters as raw bytes,
  which kills the server when the request id is a string (`float-bytes`), or
  reaches the client as invalid UTF-8 (`simple-tools`, `batch-edges`). The
  core's message quotes the value as JSON.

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
