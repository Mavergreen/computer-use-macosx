# -*- coding: utf-8 -*-
# platform: macOS-only -- run by protocol-record-test.sh with Mavericks' system python2.7
"""Fake cu_actions backend for recording the Python engine's protocol behavior.

Defines every cu_actions name that mcp_server.py touches, each with
cu_actions' exact signature. It never imports Quartz, AppKit or the real
cu_actions, so recording never touches the desktop.

Every call appends [name, {param: value}] to CALLS (parameter names from the
signature, defaults filled in), then pops that function's canned queue. A
canned entry {"raise": ["TypeName", "message"]} raises that builtin exception
type with that message; any other entry is returned as-is. When the queue is
empty, the call returns the function's default from defaults.json, which a
later C fake reads too.

Side effects beyond the call log, applied unless the call raises:
  - wait(ms) advances the virtual clock by max(0, ms) / 1000 seconds, and
    hold_key(combo, duration) by max(0, duration), as the real sleeps would.
    Neither is logged as a sleep: they are recorded as themselves.
  - write_clipboard(text) stores text; read_clipboard() returns the stored
    text (initially defaults.json's read_clipboard) when its queue is empty.
"""
from __future__ import print_function, division

import copy
import exceptions
import json
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(_HERE, "defaults.json")) as _f:
    DEFAULTS = json.load(_f)


def _check_screenshot_default():
    """The screenshot default is the main default display, put through the
    real cu_actions.screenshot 1600 rule. Fail loudly if the file drifts."""
    main = [d for d in DEFAULTS["list_displays"] if d["isMain"]][0]
    w, h = main["pixelsWide"], main["pixelsHigh"]
    out_w, out_h = w, h
    if max(w, h) > 1600:
        scale = 1600 / float(max(w, h))
        out_w, out_h = int(w * scale), int(h * scale)
    want = {"base64": "SU1H", "width": out_w, "height": out_h,
            "displayId": main["displayId"], "originX": main["originX"],
            "originY": main["originY"], "displayWidth": w, "displayHeight": h}
    if DEFAULTS["screenshot"] != want:
        raise AssertionError("defaults.json screenshot disagrees with the 1600 rule: %r" % (want,))


_check_screenshot_default()

HOST_BUNDLE = None
CALLS = []
_CANNED = {}
_CLIPBOARD = [DEFAULTS["read_clipboard"]]
_CLOCK = [1000.0]


def configure(host_bundle, canned):
    """Reset state for one scenario. host_bundle is unicode or None."""
    global HOST_BUNDLE
    # The real HOST_BUNDLE comes from os.environ, so it is a byte string.
    HOST_BUNDLE = host_bundle.encode("utf-8") if host_bundle is not None else None
    del CALLS[:]
    _CANNED.clear()
    for name, queue in (canned or {}).items():
        if name not in DEFAULTS:
            raise ValueError("canned results for unknown cu function: %s" % name)
        _CANNED[name] = list(queue)
    _CLIPBOARD[0] = DEFAULTS["read_clipboard"]
    _CLOCK[0] = 1000.0


def now():
    return _CLOCK[0]


def advance(seconds):
    _CLOCK[0] += seconds


def sleep(seconds):
    """Stands in for time.sleep: recorded, and advances the virtual clock."""
    CALLS.append(["sleep", {"seconds": seconds}])
    advance(seconds)


def unused_canned():
    return dict((k, v) for k, v in _CANNED.items() if v)


_NO_RESULT = object()


def _call(name, params):
    CALLS.append([name, dict(params)])
    queue = _CANNED.get(name)
    if queue:
        r = queue.pop(0)
        if isinstance(r, dict) and list(r.keys()) == ["raise"]:
            type_name, message = r["raise"]
            exc = getattr(exceptions, type_name)
            if not (isinstance(exc, type) and issubclass(exc, BaseException)):
                raise ValueError("not an exception type: %s" % type_name)
            raise exc(message)
        return r
    return _NO_RESULT


def _default(name, r):
    if r is _NO_RESULT:
        return copy.deepcopy(DEFAULTS[name])
    return r


# Each function's first statement captures locals(), which at that point holds
# exactly its parameters with defaults filled in.

def list_displays():
    return _default("list_displays", _call("list_displays", locals()))


def screenshot(display_id=None, jpeg_quality=0.65, max_dim=1600):
    return _default("screenshot", _call("screenshot", locals()))


def zoom_region(display_id, region_screen, jpeg_quality=0.85):
    return _default("zoom_region", _call("zoom_region", locals()))


def write_jpeg_to_disk(b64):
    return _default("write_jpeg_to_disk", _call("write_jpeg_to_disk", locals()))


def cursor_position():
    return _default("cursor_position", _call("cursor_position", locals()))


def mouse_move(x, y):
    return _default("mouse_move", _call("mouse_move", locals()))


def left_click(x, y, flags=0):
    return _default("left_click", _call("left_click", locals()))


def right_click(x, y, flags=0):
    return _default("right_click", _call("right_click", locals()))


def middle_click(x, y, flags=0):
    return _default("middle_click", _call("middle_click", locals()))


def double_click(x, y, flags=0):
    return _default("double_click", _call("double_click", locals()))


def triple_click(x, y, flags=0):
    return _default("triple_click", _call("triple_click", locals()))


def left_mouse_down(x=None, y=None):
    return _default("left_mouse_down", _call("left_mouse_down", locals()))


def left_mouse_up(x=None, y=None):
    return _default("left_mouse_up", _call("left_mouse_up", locals()))


def left_click_drag(end_x, end_y, start_x=None, start_y=None, steps=20, dwell=0.01):
    return _default("left_click_drag", _call("left_click_drag", locals()))


def scroll_directional(x, y, direction, amount):
    return _default("scroll_directional", _call("scroll_directional", locals()))


def key(combo, repeat=1):
    return _default("key", _call("key", locals()))


def hold_key(combo, duration=1.0):
    r = _call("hold_key", locals())
    advance(max(0.0, float(duration)))
    return _default("hold_key", r)


def type_text(text, per_char_delay=0.0):
    return _default("type_text", _call("type_text", locals()))


def open_application(app, wait_seconds=3.0):
    return _default("open_application", _call("open_application", locals()))


def parse_modifiers(text):
    return _default("parse_modifiers", _call("parse_modifiers", locals()))


def hide_host(bundle_id=None):
    return _default("hide_host", _call("hide_host", locals()))


def unhide_host(bundle_id=None):
    return _default("unhide_host", _call("unhide_host", locals()))


def host_display_name():
    return _default("host_display_name", _call("host_display_name", locals()))


def frontmost_bundle():
    return _default("frontmost_bundle", _call("frontmost_bundle", locals()))


def host_window_at_point(x, y):
    return _default("host_window_at_point", _call("host_window_at_point", locals()))


def list_window_locations(bundle_ids=None):
    return _default("list_window_locations", _call("list_window_locations", locals()))


def list_running_applications():
    return _default("list_running_applications", _call("list_running_applications", locals()))


def read_clipboard():
    r = _call("read_clipboard", locals())
    if r is _NO_RESULT:
        return _CLIPBOARD[0]
    return r


def write_clipboard(text):
    r = _call("write_clipboard", locals())
    _CLIPBOARD[0] = text
    return _default("write_clipboard", r)


def wait(ms):
    r = _call("wait", locals())
    advance(max(0, int(ms)) / 1000.0)
    return _default("wait", r)


# The app-approval calls of the native engine's backend (src/backend.h's
# cu_resolve_app, cu_app_tier, cu_owner_at_point, cu_panel_open, cu_panel_close, cu_hide_apps and cu_unhide_apps). The Python engine never calls them; they
# are here so that the names in defaults.json and the recordings' calls stay
# the same in both fakes.

def resolve_app(name):
    return _default("resolve_app", _call("resolve_app", locals()))


def app_tier(bundle_id):
    return _default("app_tier", _call("app_tier", locals()))


def owner_at_point(x, y):
    return _default("owner_at_point", _call("owner_at_point", locals()))


def panel_open(apps, flags, hide_count):
    return _default("panel_open", _call("panel_open", locals()))


def panel_close():
    return _default("panel_close", _call("panel_close", locals()))


def hide_apps(keep, others):
    return _default("hide_apps", _call("hide_apps", locals()))


def unhide_apps():
    return _default("unhide_apps", _call("unhide_apps", locals()))
