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
- `tools/list`: tool names and input schemas, and the descriptions of the
  tools approvals did not change. The descriptions of `request_access`,
  `screenshot`, the pointer and keyboard tools, `computer_batch`,
  `open_application` and `list_granted_applications` now say what approvals
  do (see "Re-expected recordings").
- Successful tool results: text, image content, and their order, including
  batch summaries and notes about the display and the hidden host. Not
  `request_access`'s, nor `list_granted_applications`', which now report the
  real grants.
- That a failed call is reported, and how: a tool error result
  (`isError: true`) or a JSON-RPC error.
- Desktop effects: what each tool does on screen, to the keyboard, the mouse,
  the clipboard and other apps, including the host hide and unhide, the idle
  unhide. The frontmost-app guard and the pointer guard still refuse the
  host with Python's wording; they now also refuse an app that is not
  granted, or granted below the action's tier.
- The environment overrides, the log file, the signal behavior (SIGTERM,
  SIGHUP and SIGINT unhide and exit 0; SIGPIPE, now ignored, is a
  departure below), and the exit status on stdin EOF.

## May change

- Error wording. A new message must name the tool and the argument or
  condition at fault, in plain English. Python's exception class names
  (`KeyError:`, `ValueError:`) need not appear.
- How malformed or out-of-range arguments are handled: one documented,
  consistent rule per argument type, rejecting with a clear error what that
  type can't represent.
- Text handling: UTF-8 throughout, with no UTF-16 counts or offsets.
- Replies carry raw UTF-8 where Python escaped non-ASCII as `\uXXXX`. The
  JSON is equivalent.
- The JSON nesting limit, key order inside objects, number formatting where
  JSON gives a choice, and the "(Not Responding)" state while idle.
- The host apps. Python took one host from the environment
  (`__CFBundleIdentifier`, or a table of `TERM_PROGRAM` values); the engine
  finds a set of them from the process tree, through tmux to each attached
  client's terminal, or from `CU_MAVERICKS_HOST` (`src/host_walk.h`). It
  hides, guards and names them all ("Terminal and iTerm2"), names the one in
  front when the focus guard refuses, and unhides every app it hid, a
  detached client's terminal included. With no host it says so: `request_access`'s
  `note` ends `No host app was found (REASON), so the app running this
  session is not hidden or guarded.` (with approvals off, `..., so nothing
  is hidden or guarded.`), and the first guarded tool call of the session adds that
  sentence as one more text item (`host-set`, `host-none`,
  `host-detached`).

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
- Where the recorded text has more than one line, as a batch summary does,
  the reply's text must have as many lines. Each line is the recorded line
  byte for byte, or else holds every mention. So a stopped batch's step
  lines and its `Batch stopped: N of M` line compare exactly, and only the
  failed step's line is judged by the mentions, which name its fault (the
  argument, or `action is required`), not only the echoed action.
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
tool and the argument (`request_access`, `apps`). Everything else in the
recording compares as before, and a bare string compares byte for byte.

The runner fails a run, whatever its replies:
- when an annotated entry's reply matches its recorded line exactly, so the
  annotation is not needed;
- when an annotated entry has an empty list of mentions, an empty mention,
  or a key besides `line`, `mentions` and `item_mentions`;
- when an expected file has a key besides `stdout`, `calls`, `exit` and
  `recorded`;
- or when a reply's error text (a JSON-RPC error's message, a text item of
  an `isError` result, or a stopped batch's summary) names a Python
  exception class: anything matching `[A-Z][A-Za-z]*(Error|Exception)\b`,
  such as `KeyError` or `ZeroDivisionError`.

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
- `tools/list` gives each tool MCP's `annotations` with `readOnlyHint`:
  true for `screenshot`, `zoom`, `cursor_position`,
  `list_granted_applications`, `read_clipboard` and `wait`, false for the
  rest, so a client can allow the looking tools on their own (`handshake`,
  `simple-tools`, `listdir-rawbytes`, `tools-list-nonascii-app`,
  `tools-list-rawbyte-app`).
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
- The same holds for the tools that take coordinates and for the captures:
  `screenshot` with `arguments` that are not an object is refused before it
  captures, where Python captured and then failed (`malformed`). `scroll`
  checks `scroll_direction` (`up`, `down`, `left` or `right`) itself, because
  the backend takes the direction as one of those four; Python left the check
  to its backend, which raised only after moving the pointer. `malformed`'s
  canned `scroll_directional` failure, which stood for that check, is gone.
- `switch_display` lists the displays once, where Python listed them again
  to name them when none matched (`coords`, `displays`, `client-text`).
  `coords`' canned display lists held a copy for Python's second call; it is
  gone.
- A batch that has started always answers with its summary. A step Python
  crashed on is a failed step there, the batch stops, and the session goes on
  (`batch`, `batch-edges`): an action that is not an object, an `action` that
  is not a string or is not ASCII, a step whose result held non-ASCII text
  (the host-guard message, with its em dash), and a step whose failure
  message quoted the client's non-ASCII text, which after a screenshot in
  the same batch ended the whole session. `actions` that
  is not a list is a tool error before any step runs; an empty string or
  object is an empty batch, as it was.
- The host set and the no-host notice (see "May change"): `host-set`,
  `host-none` and `host-detached` hold the engine's replies and calls, and
  Python's recording, with the first host as its one host, under
  `recorded`.
- A failed idle unhide no longer ends the session: the engine keeps
  answering, and tries again at shutdown, as Python's `finally` did
  (`idle-unhide-fails`, renamed from `fatal-idle-unhide`; exit 0, not 1).
- Text from the desktop that is not UTF-8 (a lone surrogate on the
  clipboard) is written with U+FFFD in place of each bad sequence: a lone
  surrogate's three bytes as one, and any other bad sequence as many as its
  maximal parts (`utf8_clean` in `src/core/text.c`). The request succeeds,
  as in Python, which wrote the lone surrogates themselves
  (`reply-not-utf8`). No client input reaches this: the core reads only
  valid UTF-8, and cuts text only at character boundaries. If a reply still
  cannot be written, which only running out of memory can cause, the
  request gets a JSON-RPC error -32603; no test reaches that.
- `request_access` asks the person about each app it has not decided
  (`src/core/approval.h`), so it answers with real grants: each name resolved
  to its bundle id, `granted` with every grant so far at its tier, `denied`
  with this call's denials and their reasons, and `"screenshotFiltering":
  "hide"`; a name that is not a string is denied, `apps` as one string is one
  name, and `apps` as an object is refused (`host-none`, `malformed`,
  `simple-tools`, `tools-basic`, `unicode`, which now set
  `CU_MAVERICKS_APPS`, and `tools-basic` `CU_MAVERICKS_GRANTS`, so that
  nothing is asked).
- `tools/list`'s descriptions no longer say that screenshots are not
  filtered or that every app is granted, and no longer promise an allowlist
  that is only the host terminal. `request_access` says the person is
  asked, in the client and on the desktop, that the first answer wins, and
  what the tiers are; the pointer tools say the frontmost app and the app
  under the point need a tier that allows clicking; `type`, `key` and
  `hold_key` say full; `screenshot` says that every app not granted is
  hidden; and each says what `CU_MAVERICKS_APPROVALS=off` changes where it
  does. The input schemas are unchanged. `handshake` (`--tools-list`),
  `simple-tools`, `tools-basic`, `tools-list-nonascii-app`,
  `tools-list-rawbyte-app` and `listdir-rawbytes` are re-expected, with
  Python's recording under `recorded`.
- `list_granted_applications` reports `grants_list` at each app's tier,
  with the flags granted and `"screenshotFiltering": "hide"`, and a note
  that says so; the host is left out. With approvals off it still lists
  every running app at full with all flags, but says `"none"` and gives the
  approvals-off notice. Python reported every running app, always with
  `"none"` (`simple-tools`, `tools-basic`, `host-set`, `lock-held`).
- A response from the client (a message with an `id`, a `result` or an
  `error`, and no `method`) gets no reply: it answers the engine's
  elicitation, or is ignored. Python answered it with -32601
  `method not found: None` (`stray-responses`).
- `notifications/cancelled` gets no reply, even when it carries an `id`; for
  a pending `request_access` it withdraws the approval. Python answered one
  with an `id` with -32601 `method not found: notifications/cancelled`
  (`stray-responses`).
- Input goes only to granted apps, as their tiers allow (the spec's
  "Enforcement at action time"). Every input tool, and each step of a
  batch, checks the host first, with its wording, then the frontmost app:
  it must be granted, at click for the pointer tools and at full for
  `type`, `key` and `hold_key`; `left_mouse_up` is never refused. The
  pointer tools then check the app owning what is at the point
  (`cu_owner_at_point`, which replaced `cu_host_window_at_point`); an owner
  the backend cannot tell is refused as "An unknown window is at these
  coordinates; it cannot be approved, ...", and an unknown frontmost app
  as "An app this server cannot identify is in front; it cannot be
  approved, ...": neither advises `request_access`, which can never grant
  what has no bundle id; each names the way forward (a granted app in
  front, or other coordinates) and `CU_MAVERICKS_APPROVALS=off`
  (`enforce-focus`, `enforce-point`). Python
  typed into an unknown frontmost app, as its host guard let it through:
  `host-guard` (id 22), `framing` (id 22) and `simple-host` (ids 6 and 7)
  now record that refusal, with Python's recording under `recorded`;
  `simple-host`'s `engine_canned` drops the window lists and hides those
  two calls no longer make, so its later replies stay as they were. `key` and `hold_key` need the
  `systemKeyCombos` flag for a system combo (`src/core/tools.c` lists them),
  `read_clipboard` and `write_clipboard` need `clipboardRead` and
  `clipboardWrite`, and `open_application` needs its app, resolved by
  `cu_resolve_app`, granted at any tier, and launches that app by its
  bundle id, so the backend cannot read the name as another app; its
  reply still names the app as the client did (`enforce-*`). With approvals off
  only the host check runs (`approvals-off`). The earlier scenarios now grant what their
  calls use, so their other replies are unchanged and only their calls differ:
  `resolve_app` and `app_tier` at start-up, `frontmost_bundle` where there
  is no host, `owner_at_point` where Python had `host_window_at_point`, and
  `resolve_app` before `open_application`, which is then called with the
  resolved bundle id. `CU_MAVERICKS_APPS` adds
  `com.apple.finder`, the fake's default frontmost app and point owner, and
  `CU_MAVERICKS_GRANTS` the three flags. Where a `request_access` reply
  lists every grant (`host-none`, `malformed`, `simple-tools`,
  `tools-basic`, `unicode`), Finder is not added; the scenario's
  `engine_canned` puts one of its granted apps in front and at the point
  instead. `engine_canned` also scripts `owner_at_point` beside the
  `host_window_at_point` Python takes, and the lookups `open_application`
  makes (`client-text`, `simple-tools`, `unicode`).
- Before a screenshot, a zoom or an input action the engine hides the
  hosts and, unless approvals are off, every app not granted for the
  session (the spec's "Screenshots"), and shows them again when idle or at
  exit: `hide_apps` and `unhide_apps` (`cu_hide_apps` and
  `cu_unhide_apps`) replace Python's `hide_host` and `unhide_host`. With
  others to hide, `list_window_locations` asks for every window, not only
  the hosts', and the hide and the window list run where there is no host
  too; with approvals off and no host, `hide_apps` still runs, with
  `"others": false` (`approvals-off`). A screenshot adds `N other apps not
  granted for this session are hidden.` (`1 other app ... is hidden.`)
  when the count exceeds the hosts (`hide-others`, `hide-rehide`). The
  earlier scenarios' replies are unchanged; only their calls differ, with
  Python's recording under `recorded`. Where Python's canned `hide_host`
  or `unhide_host` results matter, `engine_canned` gives the same results
  as `hide_apps` (`{"count": 1}` for one host hidden, `{"count": 0}` for
  none) or `unhide_apps` (`framing`, `host-guard`, `idle`,
  `idle-unhide-fails`, `simple-host`). `open_application` of a granted
  app hides first too, unguarded, so that an app the engine hid before it
  was granted is shown again (`hide-granted`; `client-text`,
  `enforce-open`, `simple-tools`, `tools-basic`,
  `tools-list-nonascii-app`, `unicode` gain the calls). With approvals off
  it hides nothing, as before approvals (ruling R22, `approvals-off-open`).
  On the desktop this changes `open_application`'s reply: it hides the
  ungranted apps and the host before it launches, so the target reaches
  the front within the wait, and `tests/desktop/expected.json` says
  `Opened "Stickies".` where Python said `Opened "Stickies". launched, but
  not confirmed frontmost within 3.0s; verify focus with a screenshot
  before typing` (the file has no field for Python's wording). Since the
  slower CI guest can still miss the wait, `drive.py` drops that note
  from every reply before comparing. The host
  is hidden by that same `open_application`, so after the scenario places
  TextEdit over a note, the windows at the click point read `Stickies`,
  `Stickies` where Python's read `TextEdit`, `Stickies`; the click that
  follows still lands on Stickies, and the refusal with TextEdit in front
  is still checked after `activate TextEdit`.
- With approvals on and no host, the no-host notice says `No host app was
  found (REASON), so the app running this session is not hidden or
  guarded.`, since other apps still are; Python said `..., so nothing is
  hidden or guarded.`, which the engine keeps with approvals off
  (`host-none`, `host-detached`, with Python's recording under
  `recorded`; `approvals-off`).
- SIGPIPE is ignored (`loop_catch_signals`, for both main loops), where
  Python died of it. A client that closes its end of stdout makes the next
  write fail with EPIPE, which ends the session through `core_shutdown`
  with exit 0. `core_shutdown` takes the approval panel down and shows the
  hidden apps again before it writes anything (the elicitation's
  `notifications/cancelled`, last), and runs once, so a write of its own
  that fails only exits. The live run checks it: `approval-eof` with the
  reader of stdout gone before end of input still calls `panel_close` and
  `unhide_apps`, and exits 0. Python, and the engine before, were killed
  by the signal with every hidden app still hidden.
- `mouse_move` checks the app at the point, as the clicks do (a move with
  the button held drags onto it): the host with Python's wording, naming
  the action "Moving the pointer", and an app not granted at click
  (`enforce-point`). The earlier scenarios' replies are unchanged; they
  gain the `owner_at_point` call (`batch`, `client-numbers`,
  `tools-basic`, whose `engine_canned` gains one `owner_at_point`).
- The approval prompt's hidden count (the elicitation's message and the
  panel's `hide_count`) counts what the hide takes off the screen: the apps
  with a hideable window on screen (`cu_window`'s `hideable`, the backend's
  one rule, `keys_window_hideable`: layers 0 to 23, visible, a bundle id,
  not this process or the system's furniture) that are neither granted,
  asked about nor a host, each once. It asks `list_window_locations`,
  where it counted every running app with a bundle id
  (`list_running_applications`), the Dock and agents included. The fake
  gives `hideable` from a window's layer and bundle id unless a scenario
  sets it. The `approval-*`, `enforce-point`, `hide-granted` and
  `lock-held` recordings now count 0 (the fake's default lists no
  windows); `approval-panel-wins` lists windows that count 2, beside a
  window of an app `CU_MAVERICKS_APPS` grants, which is not counted.
- The hide's 0.15 s wait for the window server follows the same rule: a
  hideable window of an app not kept, where it looked only at layer 0, so
  an ungranted floating or `LSUIElement` window now waits and a window the
  hide cannot take away does not (`hide-wait`).
- An elicitation answered with a JSON-RPC error is no answer: while the
  panel is up the approval goes on waiting for it, and for the timeout
  (`approval-elicit-malformed`, id 5, now denied with "no answer within
  55 s"; the default timeout is 55 s, inside Pi's 60 s). Without a panel the call is denied as before.
- An elicitation answered `cancel` within 1 s of the server sending it
  means the client could not ask (Antigravity CLI cancels within 1 ms
  without showing anything), not that the person refused. While the panel
  is up the call goes on waiting for the panel and the timeout, and logs
  "client cancelled at once; waiting for the desktop panel"; the panel's
  Allow then grants (`approval-elicit-cancel-at-once`). A cancel after 1 s
  ends the call as before (`approval-elicit-cancel-late`), and so does an
  instant one with no panel (`approval-elicit-cancel-at-once-no-panel`).
- The server logs a line when an approval is settled: answered in the
  client (its action and the seconds elapsed), answered on the panel
  (allow or deny, and seconds), or timed out. The log is never compared.
- With approvals off, `request_access` grants every app named at full: a
  name that means one app by its bundle id, and any other name as given,
  so nothing is denied as "no such app" or ambiguous; only a host is
  refused, the host guard being on. `CU_MAVERICKS_DENY` is neither applied
  nor reported (it is logged as ignored), and `CU_MAVERICKS_APPS` grants
  at full, as `list_granted_applications` reports (`approvals-off`, which
  now sets `CU_MAVERICKS_DENY` and names an app that does not resolve).
- The focus refusal of an app not granted also says that a screenshot
  hides it: `"X" is not granted for this session — call request_access,
  or take a screenshot to hide it.` A lasting denial no longer advises
  `request_access`, which will not ask again: `"X" was denied for this
  session.` (`... by CU_MAVERICKS_DENY.` when the deny list is why), with
  ` — take a screenshot to hide it` when it is in front (`enforce-batch`,
  `enforce-focus`, `approval-sticky`). The point refusal and
  `open_application` keep `call request_access.` for an app not granted.
- The approval prompt names each flag by a title for people, "Read the
  clipboard", "Write the clipboard" and "System key combinations such as
  ⌘Q and ⌘Tab": the elicitation's message line and its property's title,
  and the panel's checkbox (`approval-elicit-wins`; the panel in
  `tests/panel-live.sh`). The property keys stay the flag names.
- `open_application` with approvals on resolves whatever the client sent,
  spelled as text as "Text arguments" below says (a NUL, non-ASCII, a
  number, a list, an object, `null`), through `cu_resolve_app`, and
  launches only a granted app, by its bundle id (`enforce-open-raw`).
- The idle unhide runs while an approval is pending too (ruling R21): the
  person deciding sees their desktop, and every tool call gets the busy
  reply meanwhile, so nothing acts on it; the next guarded call hides
  again (`approval-idle-unhide`).
- A panel answer that arrives after the panel closed (the elicitation won,
  or a newer approval is pending) is ignored (`approval-panel-late`).
- The Mac backend hides every running instance of an app, not only the
  first, and records and later shows each instance it hid itself, so an
  instance the person had hidden stays theirs. The hidden count counts
  only apps still hidden: not one that has quit, nor one the person
  showed again that has no window to hide again
  (`tests/backend/logic_test.c`).
- A quit request (`kAEQuitApplication`, as a logout sends) and a direct
  `-[NSApp terminate:]`, from AppKit or code injected into the process,
  take the SIGTERM path: the engine's NSApplication is a subclass whose
  `-terminate:` signals the process, and an observer of AppKit's
  will-finish-launching and did-finish-launching notifications (not a
  delegate) puts the engine's quit handler in place before the event loop
  takes its first event. Python exited from inside AppKit, hidden apps
  still hidden. An exception AppKit catches in the event loop goes to the
  subclass's `-reportException:`, which logs it and prints it to stderr in
  place of AppKit's own report; an uncaught one is logged before the
  process aborts (`tests/panel-live.sh`).

The fake backend converts every canned result to the typed result of its
call when the scenario loads, and a value no backend can return is a load
error. Scenarios whose canned results did not convert were changed and
re-recorded, as their commit lists. Display geometry is integral: a display's
origin, size and pixel size are whole numbers, as the window server reports
them, so `coords`' display at origin 0.5 became 0.

## Engine-only scenarios

A scenario with `"engine_only": true` (the `approval-*`, `approvals-off*`, `enforce-*` and `hide-*` scenarios, and `lock-held`) covers what Python never did, asking the person about apps and holding input to their grants, so `tests/protocol-record-test.sh` skips it and its expected file has no `recorded`.

A scenario's `"lock_holder"` (a string, as `pid 4242, Codex`) makes the fake's `sys_desktop_lock` find the per-user desktop lock held by that holder; absent, it is free. `record.py` accepts and ignores it. Departure: screenshots, zooms, batches, `open_application` and every input tool take the lock, for the life of the process, and are refused while another server holds it (`lock-held`); Python had no lock. The lock is a `flock` on `computer-use-macosx-UID.lock` in the user's temporary directory: on the Mac the per-user one `confstr(_CS_DARWIN_USER_TEMP_DIR)` names (`/var/folders/.../T`), which no other user can write, and elsewhere `$TMPDIR`, or `/tmp` without it (`sys_desktop_lock_path` in `src/sys_files.c`, checked by `sys_files_unit.c`). It is opened with `O_NOFOLLOW` and used only when it is a regular file this user owns. A sandboxed client's server gets its container's temporary directory from `confstr`, so its lock file is its own and two such sessions could both drive the desktop; that is documented, not worked around (ruling R23), since a sandboxed server can neither post events nor read the screen.

An input entry `{"panel_late": ANSWER}` (an answer as `{"panel": ...}` takes) reaches the panel that closed last, after its close, as a click AppKit had queued could; the core must ignore it (`approval-panel-late`).

A scenario's `"log_mask": true` makes the fake log a screenshot's or zoom's `mask`: the apps kept (the granted apps less the hosts), or `null` with approvals off, when nothing is covered (`screenshot-masked`, `screenshot-unmasked-off`). Off, the captures log as Python's recordings do. A canned screenshot may carry `"masked"`, the windows covered in gray, which adds the note `N windows of apps not granted for this session are covered in gray.` after the note about hidden apps. Departure: Python never covered a window. `tests/mask-live.sh` checks the covering on a real display with a window of an app that has no bundle id.

A scenario's `"engine_canned"` holds canned results that only the engine's fake takes, in place of `"canned"`'s queue for the same call; `record.py` ignores it. It scripts calls the two engines make a different number of times, so that Python's recording, and its check that every canned result is used, stay as they were.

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
desktop transcript, and fails it, as the runner does, where an annotated
reply equals its recorded line exactly. A transcript written by `drive.py`
has no annotations, so a re-recorded `expected.json` needs them put back.

## Known exemptions

Where the engine still departs from the recordings, the departure is listed
here. Anything not listed must match the recordings, within the failure rule
above.

| Exemption | Scenarios it touches | How it is handled |
|---|---|---|
| JPEG bytes | `tools-basic`, `host-guard`, `displays`, `batch`, `coords`, `batch-edges`, `framing` | The fake returns placeholder base64 (`SU1H`, `Wk9PTQ==`). On a real desktop, images are compared by dimensions and similarity, not bytes. |
| Process name and Dock identity | `handshake` | Not observable through the protocol. Python runs as `Python` with a prohibited activation policy; the native engine has its own name. |
| Timing jitter | `idle`, `idle-env`, `eof-unhide`, `host-guard`, `batch`, `simple-host`, `idle-unhide-fails`, `batch-edges`, `framing`, `batch-signal` | Recordings use a virtual clock, so sleeps (0.15 s recomposite, 0.2 s batch pacing) and idle unhides land exactly. Python checked the idle threshold once a second without input, so its unhide came up to a second after it; the engine's loop wakes at the threshold itself. |
| A stop signal during a request | `batch-signal` (live only) | Python's handler unhid the host and exited at once, even inside a batch. The engine's handler only records the signal (`sys_stopping` in `src/sys.h`). A sleep it interrupts (the recomposite pause, the batch pacing) returns early, and the request in hand is abandoned without a reply: the core checks before each tool, each batch step and each backend call of the host guard and the hide, and after their sleeps. After the signal the only backend call is `unhide_apps`, from `core_shutdown`, and the exit is 0, as in Python. A backend call already under way when the signal arrives finishes first. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | `tools-basic` | The fake returns `/tmp/cu-mavericks-FAKE.jpg`. Real names have random characters from mkstemps' alphabet, which differs from Python's `tempfile`. |
| Log file free-form lines (`started`, `parse error`, `tool error`, `fatal`, tracebacks, and the engine's own `client NAME VERSION capabilities JSON`, which `protocol-test.sh` checks in a live run) | `client-capabilities`, `handshake`, `malformed`, `unicode`, `simple-tools`, `simple-host`, `batch-edges`, `idle-unhide-fails`, `float-bytes`, `method-nonascii`, `nonobject`, `params-null`, `tools-list-nonascii-app`, `tools-list-rawbyte-app` | The log file is not recorded. The protocol effects of logging are recorded, though: Python's `log()` calls `str()` on its arguments, so a non-ASCII unknown tool name killed the process (`unicode`). The engine fixes that (see the defects below). |
| The host set | `host-set`, `host-none`, `host-detached` | The fake backend answers `cu_hosts` with the scenario's `host_bundles` (or its `host_bundle` as a set of one) and `host_reason`, and logs no call for it. An empty set without a reason is one the core says nothing about: that is how the recordings with `"host_bundle": null` replay, since Python had no notice. A `{"host_bundles": [...], "host_reason": "..."}` input entry changes the set from there on, so such a scenario is replayed but not run live. |
| Unicode lowercasing | `displays`, `unicode`, `coords` | `switch_display` lowercases ASCII and U+0130 (which Python 2.7 lowers to `i`), the only characters whose lowering can make a match with a display name, and leaves other characters alone, where Python 2.7 uses its Unicode 5.2 tables. Only names on which both agree are recorded. |
| `apps` given as a JSON object | `tools-basic`, `unicode` | Not recorded. Python lists the keys in its dict iteration order. |
| A JSON object with more than one key, shown in text or iterated: a `method` in `method not found: {...}`, an `app` in `Opened "{...}"`, or an object iterated as `apps` or as `list_running_applications`' result | none | Not recorded. Python shows and iterates a dict in hash order; the native engine uses the order the keys arrived in. One-key objects are recorded (`simple-tools`). |
| String or other non-number elements inside `coordinate` and `region` | `malformed`, `displays`, `coords`, `client-numbers` | A `coordinate` element converts as a number does (`src/core/args.h`): before any screenshot, `["12", "13"]` clicks at 12, 13 (`coords`). Python failed with a `TypeError` once a screenshot scaled coordinates; the engine converts there too, and that is not recorded. Two numbers may also come as a two-character string (`"12"` is 1, 2) or a two-key object, as Python unpacked them (`client-numbers`). Python took an object's keys in its dict order, which agrees with the order they arrived in only for the keys recorded. `region` only ever gives its fixed validation messages; booleans in `region` count as numbers and are recorded. |
| Unicode lowercasing in the Mac backend | none (`tests/backend/logic-expected.json` records only cases where both agree) | `key`, `hold_key`, the click `text` modifiers and `open_application`'s frontmost check lowercase with NSString's `lowercaseString`, where Python 2.7 uses its Unicode 5.2 tables. They differ for a few characters, such as U+0130, which NSString lowers to two characters. Stripping is exact: `src/mac/backend.m` uses Python 2.7's whitespace set. |
| A `key` repeat above 1000 | none (`tests/backend/logic-expected.json` records the repeats up to 1000, and 1001 as the engine's rule) | The engine refuses a repeat above 1000 with a tool error that names `repeat`: the core checks it, and the Mac backend (`src/mac/keys.h`) checks it again. Python pressed the key as many times as it could build a `range()` list for, and raised `MemoryError` or `OverflowError` past that. |
| A `scroll_amount` beyond 32 bits | none (`tests/backend/logic-expected.json` records the int64 cases) | A scroll wheel event holds 32-bit line deltas, and the line delta of `down` and `right` is the amount negated. Python failed exactly when the delta did not fit, with PyObjC's `ValueError: depythonifying 'int', got 'int' of wrong magnitude`; the engine fails on the same amounts, with an error that names the scroll amount. In both, the pointer has already moved to the coordinate. A `scroll_amount` beyond int64 is refused by the core. |
| JSON nested more than 512 levels deep | none | The core (`src/core`, on yyjson) reads a request nested to any depth, and refuses an `apps` value of `request_access` nested more than 512 levels with a tool error. Python 2.7's `json.loads` answers requests up to about 990 levels, depending on its stack depth. Matching that limit exactly is not worth it. |
| Start-up errors | none | When the log cannot be opened, or `CU_MAVERICKS_UNHIDE_IDLE` is not a number, Python's import dies with a traceback on stderr. The native engine writes one line instead, such as `computer-use-macosx: cannot open the log: No such file or directory`. Both exit 1 before reading stdin. The engine also exits 1 when `CU_MAVERICKS_APPROVAL_TIMEOUT` is not a positive number of seconds, or `CU_MAVERICKS_APPROVALS` is set to anything but `off` or the empty string; Python reads neither. |
| Desktop effect of non-string text arguments | `simple-tools` | Recorded against the fake, Python succeeded; on a desktop its backend raised for most of them (`key` and `hold_key` call `.split` on the combo, `open_application` tests `"." in app`, `type_text` calls `ord()` on each item). The core sends the spelled text instead (see "Text arguments"): `key` with `5` presses 5, and `open_application` with `[1, "é"]` tries to open an app of that name. `type` with a list types the leading items that are each one character of the Basic Multilingual Plane, where Python typed the same items and then raised on the next one; with an object it types nothing, where Python raised `KeyError`. |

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
- The `["idle", {"seconds": N}]` markers, the `{"host_bundles": [...]}` input
  entries and the U+DC80–U+DCFF raw-byte input encoding are part of the
  format. The same encoding spells `listdir` names
  that are not UTF-8 (`listdir-rawbytes`, `tools-list-rawbyte-app`). The
  fake's `sys_listdir` turns them back into the raw bytes, as the real one
  returns a name.
- The runner reads each lone surrogate in a scenario or expected file as its
  3-byte form, and sends an input line as `record.py` does: U+DC80–U+DCFF as
  raw bytes, and each other UTF-16 unit as UTF-8 on its own.
- An `{"idle": N}` input advances the virtual clock one second at a time and
  calls `core_timer_fire` after each, as `record.py` calls Python's idle tick.

## Live runs

`tests/protocol-test.sh` runs the core under `loop_posix_run`
(`src/loop_posix.c`), with the real clock and signal handling, over the fake
backend, on a pipe (`runner-live --live`):

- Every scenario without `{"idle": N}` markers or host entries is sent whole. Its replies,
  exit status and backend calls must match the recording, leaving out the
  recording's virtual sleeps.

- `framing` is sent in several write patterns: two messages in one write, a
  CRLF message split across two writes 50 ms apart, whitespace-only and
  bare-CR lines, a 200 KB message, and a final line with no newline. Its
  replies and backend calls must match the recording, leaving out the
  recording's virtual sleeps.
- `eof-unhide`'s screenshot, then SIGTERM, SIGHUP or SIGINT: exit 0, and the
  last backend call is `unhide_apps`.
- `batch-signal`'s batch of 20 `cursor_position` steps, with SIGTERM once two
  have run, during the pacing: exit 0, fewer than 20 steps, no reply to the
  batch, and the only backend call after the last step is `unhide_apps`.
- `approval-eof` with SIGTERM while the approval waits: the panel is
  closed, the hidden apps shown again, nothing more is written, exit 0.
  And with the reader of stdout gone before end of input: `panel_close`
  then `unhide_apps` are the last calls, before the cancellation's write
  fails, and the exit is 0.
- `eof-unhide`'s screenshot with `CU_MAVERICKS_UNHIDE_IDLE=1` and stdin held
  open for 3 s: `unhide_apps` is called once, before EOF.

The Mac binary runs the same core and line splitter (`src/loop_shared.c`)
under `loop_gcd_run` (`src/mac/loop_gcd.m`): GCD sources on the main queue,
with AppKit's event loop (`cu_run_main_loop`, `[NSApp run]`) on the main
thread, which drains the main queue and serves the approval panel.
`tests/mcp-smoke.py` checks it
without touching the desktop (`CU_MAVERICKS_HOST=none`, so no host app, and
no input events), apart from its first run, which finds the host apps but
only lists the tools: EOF after the handshake exits 0; stdin from an empty file
exits 0, and from a file whose last line has no newline answers it and
exits 0 (kqueue reports no end of file for a regular file, so the loop
drains one with reads instead of a read source); SIGTERM, SIGHUP and SIGINT
0.5 s into a 5 s `wait` exit 0 within 1.5 s, without answering the wait;
and with `CU_MAVERICKS_UNHIDE_IDLE=1`, 3 s after a `tools/call` the log
holds one `idle for 1s:` line, and one line saying the guard is turned off
by `CU_MAVERICKS_HOST=none`. The core logs every idle check that way,
whether or not it had hidden the host, so the check sees the idle timer
fire where nothing can be hidden.

## Desktop fixtures

`tests/desktop-parity.sh` runs `tests/desktop/scenario.json` through
`tests/desktop/drive.py` against a real 10.9 desktop, with TextEdit as the
hosting terminal and Stickies as the target app, and diffs the normalized
transcript against `tests/desktop/expected.json` (recorded from 20261202.1,
by `drive.py --match`, which accepts `mentions` as above; none is needed now, because the engine reproduces the host-focus refusal byte for byte). `desktop-parity.sh` sets `CU_MAVERICKS_APPS` for the first two runs to Stickies and Finder (approved so that the click at the screen's centre may land on the desktop); TextEdit is the host and never granted, and `open_application` of it is recorded as a refusal. They never wait on the approval panel. A third run sets it to Safari (view-only), asks for TextEdit with a host-less engine and answers the panel as the person would, as described below. It needs Safari and Preview not running; when one is, the run is skipped with a message and the transcript is compared without it, and no app the test did not launch is ever quit.
Recording twice gives identical transcripts. What varies on a real desktop is
normalized or left out:

| What varies | How it is handled |
|---|---|
| JPEG bytes | Each image becomes `{"jpeg": true, "size": "ok"}`. The size is read with `sips`, and the image is checked against the size computed from the live main display. Any mismatch is recorded as `"WxH, expected WxH"`. The first screenshot is also compared with a `screencapture -x` taken right after it. Once the capture is downscaled, the two must be the same size, with a mean absolute difference below 6/255 on a 64x40 grid. The scenario's windows all belong to granted apps or are hidden, so nothing is covered in gray. |
| Display geometry | The fixture holds no value that depends on the display. A screenshot is expected at the size the 1600-pixel rule gives. A zoom is expected at its region mapped through `_to_screen` and clamped as in `zoom_region`, with Python's true division and rounding. In the scenario, `@cx` and `@cy` stand for the screenshot's centre, offset by `+N` or `-N`. `cursor_position` must return the `mouse_move` target mapped to the screen and back, and is then recorded as such. |
| Display ids | Replaced by `display <display-N>`, numbered in order of appearance. |
| `/tmp/cu-mavericks-XXXXXX.jpg` names | Replaced by `<tmpjpeg>`; the files are deleted. |
| The installed-apps suffix in `tools/list` | Removed. |
| TextEdit's window positions | Not recorded; only the `visible` of the process, through System Events. |
| Timing | The idle unhide (`CU_MAVERICKS_UNHIDE_IDLE=3`) and the unhide on exit are checked by polling for up to 10 and 5 seconds. Stickies copies asynchronously, so the batch ends with a 1-second `wait` before `read_clipboard`. |

`open_application`'s note `launched, but not confirmed frontmost within
3.0s; verify focus with a screenshot before typing` is dropped from every
reply: whether the app reaches the front within the wait depends on the
machine, and `drive.py` checks the front itself before each input step. The guard still
sees TextEdit in front, through `frontmostApplication`.

Before each step that posts keys or clicks, `drive.py` requires the app the
scenario last opened or activated to be frontmost, and no Command, Option,
Control or Shift to be down. Otherwise it stops before the step, tears down
and fails with `desktop not ready: <frontmost bundle>, flags 0x...`, so input
never lands in some other app. A failed window placement stops the run the
same way. `drive.py --self-test-ready` checks both with faked readers.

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

The "would land on" refusal cannot be recorded deterministically. It fires only when the window server still shows the host at the point after the hide and the 0.15-second recomposite. That is a race. It stays as a backstop for that race. With approvals on, what keeps a click off the host, or off any app not granted, is the check of the window's owner against the grants that follows it; a window no app owns is refused as unknown, and screenshots cover it in gray (`enforce-point`).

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

## Clients

The client survey of app approvals (spec: "Client survey"), run on 10.9 on
2026-12-13, asking for Chess. The first round, against the server built from
8e83fb8, ran with the screen locked: the desktop panel opened (a window of the
server's at layer 3, under the login shield) but could not be clicked. The
withdrawal that a panel answer causes was seen instead through the timeout,
which sends the client the same `notifications/cancelled` for the
elicitation. The second round, against 82b310d with the screen unlocked,
answered the panel with real clicks (CGEventPost from a process in the Aqua
session): the "Panel click" column.

| Client and version | Announced elicitation | Prompt in client | Panel | Panel click | Cancel closes | Client timeout before the 55 s default | Notes |
|---|---|---|---|---|---|---|---|
| Claude Code 2.1.346 (`claude-code`) | yes (form, url) | yes: a form with a checkbox per app, Accept and Decline | opened; closed when the client declined or cancelled, and at the timeout | Allow granted Chess (full); Deny, in a second session, denied it ("denied on the desktop"). Both times the server sent `notifications/cancelled` ("answered on the desktop") and the client closed its form | Decline sends `decline`, Esc sends `cancel`; either closes the panel. At the timeout the client closed its form on `notifications/cancelled` | no: the server's timeout answered (survey run with the then default of 120 s; the default is now 55 s) | Ctrl-C does nothing while the form is up, so the client never sent `notifications/cancelled` for the call |
| Codex 0.174.0 (`codex-mcp-client`) | yes (form, url) | yes: True or False per app; F6 declines, Esc cancels | opened; closed on decline, cancel and the timeout | Allow granted Chess (full); Deny, in a second session, denied it. Both times the client closed its form on `notifications/cancelled` | F6 sends `decline`; Esc and Ctrl-C send `cancel`; the panel closed each time. The form closed on `notifications/cancelled` at the timeout | no: the server's timeout answered (survey run with the then default of 120 s; the default is now 55 s) | It asked no tool permission of its own for `request_access` |
| Antigravity CLI 1.5.30 (`antigravity-client v1.0.0`) | yes (form, url) | no: it answers `cancel` within 1 ms, unshown | with 8e83fb8, opened, then closed at once by that `cancel`; with 82b310d it stays up | The server logged "client cancelled at once; waiting for the desktop panel", the panel stayed up, and Allow granted Chess (full) after 16.4 s | n/a: the client cancels before anyone sees anything | n/a: answered at once | Surveyed before the cancel-at-once rule below: every request was denied ("cancelled"). Now the server keeps the panel up and waits for it or the timeout. Configured by a workspace plugin (`.agents/plugins/cu/`) |
| Pi 1.9.0 (`pi`) | no (`roots` only) | no | opened (panel only) | Allow, within Pi's 60 s, granted Chess (full) | Esc sends `notifications/cancelled` for the call; the server logged "request_access was cancelled while waiting for the person" and closed the panel | yes: 60 s, then `notifications/cancelled` ("Request timed out") | Its default per-request timeout is 60 s; a server's `timeout` (seconds) in `mcp.json` raises it. The default approval timeout is now 55 s, so the server answers before Pi's 60 s |
| Junie (3419.22) | not surveyed | | | | | | It does not start on 10.9: its JVM needs `clock_gettime` |
| Mavericks Prospero 0.24.0 | not surveyed | | | | | | A GUI app, and the screen was locked. A project `.mcp.json` would configure it without a global edit; its binary has no elicitation strings, so expect the panel only |
| Claude.app | not surveyed | | | | | | Only its global `claude_desktop_config.json` configures MCP servers, and the screen was locked |
