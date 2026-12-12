#!/bin/sh
# platform: macOS-only -- opens windows in the family's terminals on a real 10.9 desktop, and the engine there hides its terminal
# spec: .superpowers/specs/2026-12-09-host-detection-design.md "Tests" -- on the desktop, hiding and guarding in iTerm2, Terminal, WezTerm and Alacritty, inside and outside tmux, with the full environment and with Codex's allowlist
# spec: .superpowers/sdd/2026-12-12-host-detection/task-4-brief.md "Step 1" -- every installed terminal x {direct, tmux} x {full, codex}; typing nothing with the terminal in front is refused, the reply note says the terminal was hidden, and it is unhidden at exit
# spec: .superpowers/sdd/2026-12-12-host-detection/task-4-brief.md "Step 1" -- usage: HOST_MATRIX_DRY_RUN=1 prints the cells and the commands and touches no window; a real run needs Aqua, CU_NATIVE_BIN and HOST_MATRIX_RUN=1, and exits 77 without them
set -eu
if [ "$(uname -s)" != Darwin ]; then
  echo 'host-matrix: not macOS -- skipping' >&2
  exit 77
fi
dry="${HOST_MATRIX_DRY_RUN:-}"
if [ "$dry" != 1 ]; then
  if [ "$(launchctl managername 2>/dev/null)" != Aqua ]; then
    echo 'host-matrix: no Aqua session -- skipping (HOST_MATRIX_DRY_RUN=1 prints the cells)' >&2
    exit 77
  fi
  if [ -z "${CU_NATIVE_BIN:-}" ]; then
    echo 'host-matrix: set CU_NATIVE_BIN to the engine to test -- skipping' >&2
    exit 77
  fi
  # spec: .superpowers/sdd/2026-12-12-host-detection/task-4-brief.md "Step 1" -- the run hides the maintainer's terminals, so a plain run-repo-tests in a GUI session must not start it
  if [ "${HOST_MATRIX_RUN:-}" != 1 ]; then
    echo 'host-matrix: set HOST_MATRIX_RUN=1 to open windows and hide terminals -- skipping' >&2
    exit 77
  fi
  if [ ! -x "$CU_NATIVE_BIN" ]; then
    echo "FAIL: CU_NATIVE_BIN=$CU_NATIVE_BIN is not an executable" >&2
    exit 1
  fi
fi
engine="${CU_NATIVE_BIN:-\$CU_NATIVE_BIN}"
case "$engine" in
/*|'$CU_NATIVE_BIN') ;;
*) engine="$(pwd)/$engine" ;;
esac
py=/usr/bin/python2.7
# platform: each poll of an app's hidden state starts a python2.7 with AppKit, about 0.43 s, so a 2 s wait for hiding takes about three polls and can end near 2.5 s; an idle unhide of 3 s cannot show the terminal again before it ends, where 1 s could
idle=3
# spec: .superpowers/sdd/2026-12-12-host-detection/task-4-brief.md "Step 1" -- the default, 180 s, leaves room above the driver's worst case of about 135 s (each reply's timeout, the activation poll, the waits for hiding, for the 3 s idle unhide and for showing, and 10 s for the engine to exit)
cell_timeout="${HOST_MATRIX_CELL_TIMEOUT:-180}"
terminals='dev.mavergreen.iterm2.app com.apple.Terminal dev.mavergreen.wezterm dev.mavergreen.alacritty'
# spec: .superpowers/sdd/2026-12-12-host-detection/task-4-brief.md "Step 2" -- HOST_MATRIX_ONLY names the bundle ids to run, so one terminal can prove the plumbing before all of them run
if [ -n "${HOST_MATRIX_ONLY:-}" ]; then
  terminals="$HOST_MATRIX_ONLY"
fi
codex_vars='HOME LOGNAME PATH SHELL USER __CF_USER_TEXT_ENCODING LANG LC_ALL TERM TMPDIR TZ'
# platform: a window opened with open(1) gets launchd's PATH, so tmux is found here and named by its path
tmux="$(command -v tmux 2>/dev/null || :)"

# platform: a tmux socket's path must fit sun_path, 103 bytes and a NUL, and under TMPDIR (/private/var/folders/...) a cell's does not, so the scratch dir is short and under /tmp
scratch="$(mktemp -d /tmp/cu-hm.XXXXXX)"
scratch="$(cd "$scratch" && pwd -P)"
# platform: iTerm2 splits a window's command at spaces, so every path in it must have none
case "$scratch" in
*' '*|*"'"*) echo "FAIL: the scratch dir '$scratch' has a space or quote" >&2; rm -rf "$scratch"; exit 1 ;;
esac
started=
keep=no
cleanup() {
  status=$?
  set +e
  if [ -n "$started" ]; then
    pkill -f "$scratch/" >/dev/null 2>&1
    sleep 1
    for sock in "$scratch"/*/sock; do
      [ -S "$sock" ] && "$tmux" -S "$sock" kill-server >/dev/null 2>&1
    done
    for b in $started; do
      if [ "$("$py" "$scratch/helper.py" hidden "$b")" = yes ]; then
        "$py" "$scratch/helper.py" unhide "$b"
        echo "host-matrix: unhid $b at exit: the engine had left it hidden" >&2
        status=1
      fi
    done
    if [ -s "$scratch/opened" ]; then
      while read -r kind id rest; do
        close_window "$kind" "$id" "$rest"
      done < "$scratch/opened"
    fi
  fi
  if [ ! -d "$scratch" ]; then
    :
  elif [ "$keep" = yes ] || [ "$status" -ne 0 ]; then
    echo "host-matrix: logs kept in $scratch" >&2
  else
    rm -rf "$scratch"
  fi
  exit "$status"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

q() {
  printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

cat > "$scratch/helper.py" <<'EOF'
import sys
from AppKit import NSWorkspace, NSRunningApplication

def apps(bid):
    return [a for a in NSWorkspace.sharedWorkspace().runningApplications() if a.bundleIdentifier() == bid]

what, bid = sys.argv[1], sys.argv[2]
if what == 'path':
    p = NSWorkspace.sharedWorkspace().absolutePathForAppBundleWithIdentifier_(bid)
    if not p:
        sys.exit(1)
    print(p)
elif what == 'hidden':
    found = apps(bid)
    print('none' if not found else ('yes' if any(a.isHidden() for a in found) else 'no'))
elif what == 'unhide':
    for a in apps(bid):
        a.unhide()
elif what == 'name':
    found = apps(bid)
    print(found[0].localizedName() if found else '')
elif what == 'pids':
    print(' '.join(str(a.processIdentifier()) for a in apps(bid)))
elif what == 'front':
    a = NSWorkspace.sharedWorkspace().frontmostApplication()
    print(a.bundleIdentifier() if a else '')
elif what == 'activate':
    found = apps(bid)
    mine = [a for a in found if str(a.processIdentifier()) in sys.argv[3:]]
    target = (mine or found or [None])[0]
    if target is None:
        sys.exit(1)
    target.activateWithOptions_(2)
    print(target.processIdentifier())
else:
    sys.exit(2)
EOF

cat > "$scratch/driver.py" <<'EOF'
import json, os, select, subprocess, sys, time

out_path, bid, helper, idle = sys.argv[1], sys.argv[2], sys.argv[3], float(sys.argv[4])
argv = sys.argv[6:]
lines = []

def note(key, value):
    lines.append('%s: %s' % (key, ' '.join(str(value).split('\n'))))

def ask(what):
    return subprocess.check_output(['/usr/bin/python2.7', helper, what, bid]).strip()

def settle(want, seconds):
    deadline = time.time() + seconds
    state = ask('hidden')
    while state != want and time.time() < deadline:
        time.sleep(0.25)
        state = ask('hidden')
    return state

note('hidden_before', ask('hidden'))
stderr = open(os.path.join(os.path.dirname(out_path), 'engine.stderr'), 'w')
p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr)
buf = ['']

def send(msg):
    p.stdin.write(json.dumps(msg) + '\n')
    p.stdin.flush()

def reply(want, timeout):
    deadline = time.time() + timeout
    while True:
        while '\n' in buf[0]:
            line, buf[0] = buf[0].split('\n', 1)
            if line.strip():
                msg = json.loads(line)
                if msg.get('id') == want:
                    return msg
        left = deadline - time.time()
        if left <= 0:
            raise Exception('no reply to request %d in %d s' % (want, timeout))
        ready = select.select([p.stdout], [], [], left)[0]
        if ready:
            chunk = os.read(p.stdout.fileno(), 65536)
            if not chunk:
                raise Exception('the engine closed its output before replying to request %d' % want)
            buf[0] += chunk

def texts(msg):
    if 'error' in msg:
        return 'JSON-RPC error ' + json.dumps(msg['error'])
    result = msg.get('result', {})
    content = result.get('content', [])
    kinds = ','.join(c.get('type', '?') for c in content)
    said = ' | '.join(c.get('text', '') for c in content if c.get('type') == 'text')
    return '[%s%s] %s' % (kinds, ' isError' if result.get('isError') else '', said)

def ancestors():
    pids = []
    try:
        for line in open(os.path.join(os.path.dirname(out_path), 'ancestors')):
            if line.split():
                pids.append(line.split()[0])
    except IOError:
        pass
    return pids

def front_is_host(seconds):
    deadline = time.time() + seconds
    front = ask('front')
    while front != bid and time.time() < deadline:
        time.sleep(0.25)
        front = ask('front')
    return front

def guard(n):
    activated = subprocess.call(['/usr/bin/python2.7', helper, 'activate', bid] + ancestors(), stdout=open(os.devnull, 'w'))
    front = front_is_host(3)
    if activated != 0:
        return 'not checked: the cell\'s terminal could not be activated (frontmost: %s)' % (front or 'none')
    if front != bid:
        return 'not checked: the cell\'s terminal was not frontmost (frontmost: %s)' % (front or 'none')
    send({'jsonrpc': '2.0', 'id': n, 'method': 'tools/call',
          'params': {'name': 'type', 'arguments': {'text': ''}}})
    return texts(reply(n, 15))

def shot(n):
    send({'jsonrpc': '2.0', 'id': n, 'method': 'tools/call',
          'params': {'name': 'screenshot', 'arguments': {}}})
    return texts(reply(n, 30))

try:
    send({'jsonrpc': '2.0', 'id': 1, 'method': 'initialize',
          'params': {'protocolVersion': '2024-11-05', 'capabilities': {},
                     'clientInfo': {'name': 'host-matrix', 'version': '0'}}})
    m = reply(1, 15)
    note('initialize', 'ok' if 'result' in m else texts(m))
    send({'jsonrpc': '2.0', 'method': 'notifications/initialized'})
    note('name', ask('name'))
    note('guard', guard(2))
    note('shot1', shot(3))
    note('hidden_after_shot1', settle('yes', 2))
    note('hidden_after_idle', settle('no', idle + 6))
    note('shot2', shot(4))
    note('hidden_after_shot2', settle('yes', 2))
except Exception as e:
    note('error', e)
finally:
    p.stdin.close()
    deadline = time.time() + 10
    while p.poll() is None and time.time() < deadline:
        time.sleep(0.1)
    if p.poll() is None:
        p.kill()
        p.wait()
        note('error', 'the engine did not exit within 10 s of end of input; killed')
    note('exit', p.returncode)
    note('hidden_after_exit', settle('no', 3))
    with open(out_path + '.tmp', 'w') as f:
        f.write('\n'.join(lines) + '\n')
    os.rename(out_path + '.tmp', out_path)
EOF

cat > "$scratch/terminal-open.applescript" <<'EOF'
on run argv
  tell application id "com.apple.Terminal"
    set t to do script (item 1 of argv)
    repeat 20 times
      delay 0.25
      try
        set want to tty of t
        if want is not "" then
          repeat with w in (every window)
            repeat with x in (every tab of w)
              if tty of x is want then return (id of w as text)
            end repeat
          end repeat
        end if
      end try
    end repeat
  end tell
  return ""
end run
EOF
cat > "$scratch/terminal-close.applescript" <<'EOF'
on run argv
  set wid to (item 1 of argv) as integer
  tell application id "com.apple.Terminal"
    repeat with w in (every window)
      try
        if id of w is wid then close w
      end try
    end repeat
  end tell
end run
EOF
cat > "$scratch/iterm2-open.applescript" <<'EOF'
on run argv
  tell application id "dev.mavergreen.iterm2.app"
    set w to (create window with default profile command (item 1 of argv))
    return (id of w as text)
  end tell
end run
EOF
cat > "$scratch/iterm2-close.applescript" <<'EOF'
on run argv
  set wid to (item 1 of argv) as integer
  tell application id "dev.mavergreen.iterm2.app"
    repeat with w in (every window)
      try
        if id of w is wid then close w
      end try
    end repeat
  end tell
end run
EOF

# platform: Terminal and iTerm2 windows are closed by window id, and only while the app runs, since telling a quit app to close a window launches it again; a WezTerm or Alacritty window closes when its command exits, an instance this script started is ended by pid, and a Terminal or iTerm2 it launched is quit
close_window() {
  case "$1:$2" in
  *:untracked) ;;
  terminal:*)
    if [ -n "$("$py" "$scratch/helper.py" pids com.apple.Terminal)" ]; then
      osascript "$scratch/terminal-close.applescript" "$2" >/dev/null 2>&1
    fi ;;
  iterm2:*)
    if [ -n "$("$py" "$scratch/helper.py" pids dev.mavergreen.iterm2.app)" ]; then
      osascript "$scratch/iterm2-close.applescript" "$2" >/dev/null 2>&1
    fi ;;
  instance:*)
    case "$(ps -o comm= -p "$2" 2>/dev/null)" in
    "$3/Contents/MacOS/"*) kill -TERM "$2" 2>/dev/null ;;
    esac ;;
  quit:*)
    if [ -n "$("$py" "$scratch/helper.py" pids "$2")" ]; then
      osascript -e "tell application id \"$2\" to quit" >/dev/null 2>&1
    fi ;;
  esac
  return 0
}

short() {
  case "$1" in
  dev.mavergreen.iterm2.app) echo iterm2 ;;
  com.apple.Terminal) echo terminal ;;
  dev.mavergreen.wezterm) echo wezterm ;;
  dev.mavergreen.alacritty) echo alacritty ;;
  esac
}

close_text() {
  case "$1" in
  com.apple.Terminal|dev.mavergreen.iterm2.app) printf 'the window, by the id the open script returned' ;;
  *) printf 'the window closes as its command exits; an instance this cell started is ended by pid' ;;
  esac
  if [ "$2" = tmux ]; then printf '; kill-server on its socket\n'; else printf '\n'; fi
}

app_path() {
  "$py" "$scratch/helper.py" path "$1" 2>/dev/null || :
}

open_command() {
  bid="$1" app="$2" run="$3"
  case "$bid" in
  com.apple.Terminal)
    printf 'osascript %s %s\n' "$(q "$scratch/terminal-open.applescript")" "$(q "exec /bin/sh $run")" ;;
  dev.mavergreen.iterm2.app)
    printf 'osascript %s %s\n' "$(q "$scratch/iterm2-open.applescript")" "$(q "/bin/sh $run")" ;;
  dev.mavergreen.wezterm)
    printf '%s start -- /bin/sh %s   (when WezTerm is running: the running GUI opens it)\n' "$(q "$app/Contents/MacOS/wezterm")" "$(q "$run")"
    printf 'open -na %s --args start --always-new-process -- /bin/sh %s   (when it is not)\n' "$(q "$app")" "$(q "$run")" ;;
  dev.mavergreen.alacritty)
    printf '%s msg create-window -e /bin/sh %s   (when Alacritty is running)\n' "$(q "$app/Contents/MacOS/alacritty")" "$(q "$run")"
    printf 'open -na %s --args -e /bin/sh %s   (when it is not, or msg fails)\n' "$(q "$app")" "$(q "$run")" ;;
  esac
}

open_window() {
  bid="$1" app="$2" run="$3" dir="$4"
  case "$bid" in
  com.apple.Terminal)
    wid="$(osascript "$scratch/terminal-open.applescript" "exec /bin/sh $run" 2>> "$dir/open.err")" || return 1
    echo "terminal ${wid:-untracked}" ;;
  dev.mavergreen.iterm2.app)
    wid="$(osascript "$scratch/iterm2-open.applescript" "/bin/sh $run" 2>> "$dir/open.err")" || return 1
    echo "iterm2 ${wid:-untracked}" ;;
  dev.mavergreen.wezterm)
    if [ -n "$("$py" "$scratch/helper.py" pids "$bid")" ]; then
      "$app/Contents/MacOS/wezterm" start -- /bin/sh "$run" >> "$dir/open.err" 2>&1 &
      echo "pid $!"
    else
      open -na "$app" --args start --always-new-process -- /bin/sh "$run" 2>> "$dir/open.err" || return 1
    fi ;;
  dev.mavergreen.alacritty)
    if [ -z "$("$py" "$scratch/helper.py" pids "$bid")" ] ||
        ! "$app/Contents/MacOS/alacritty" msg create-window -e /bin/sh "$run" >> "$dir/open.err" 2>&1; then
      open -na "$app" --args -e /bin/sh "$run" 2>> "$dir/open.err" || return 1
    fi ;;
  esac
}

engine_command() {
  envmode="$1" dir="$2"
  if [ "$envmode" = codex ]; then
    printf '/usr/bin/env -i'
    for v in $codex_vars; do printf ' %s="$%s"' "$v" "$v"; done
    printf ' CU_MAVERICKS_LOG=%s CU_MAVERICKS_UNHIDE_IDLE=%s CU_MAVERICKS_APPS=%s %s   (each name only when set)\n' "$(q "$dir/engine.log")" "$idle" "$bid" "$(q "$engine")"
  else
    printf 'unset CU_MAVERICKS_HOST; /usr/bin/env CU_MAVERICKS_LOG=%s CU_MAVERICKS_UNHIDE_IDLE=%s CU_MAVERICKS_APPS=%s %s\n' "$(q "$dir/engine.log")" "$idle" "$bid" "$(q "$engine")"
  fi
}

write_cell() {
  bid="$1" mode="$2" envmode="$3" dir="$4"
  {
    echo 'set -u'
    echo "dir=$(q "$dir")"
    echo "tmux=$(q "$tmux")"
    echo 'tty > "$dir/tty" 2>&1'
    echo 'p=$$'
    echo 'while [ "${p:-1}" -gt 1 ]; do ps -o pid=,ppid=,comm= -p "$p" >> "$dir/ancestors" 2>/dev/null || break; p="$(ps -o ppid= -p "$p" | tr -d " ")"; done'
    if [ "$mode" = tmux ]; then
      # platform: 10.9's terminfo lacks some terminals' own TERM, and tmux will not start without one it knows
      echo 'case "${TERM:-}" in xterm*|screen*|tmux*) ;; *) TERM=xterm-256color; export TERM ;; esac'
      echo '"$tmux" -f /dev/null -S "$dir/sock" new-session "/bin/sh $dir/inner.sh" 2>> "$dir/tmux.err"'
      echo 'echo "tmux exit $?" >> "$dir/tmux.err"'
    else
      echo '/bin/sh "$dir/inner.sh"'
    fi
    echo ': > "$dir/done"'
    echo 'exit 0'
  } > "$dir/run.sh"
  {
    echo 'set -u'
    echo "dir=$(q "$dir")"
    echo "engine=$(q "$engine")"
    echo 'exec >> "$dir/inner.log" 2>&1'
    echo 'p=$$'
    echo 'while [ "${p:-1}" -gt 1 ]; do ps -o pid=,ppid=,comm= -p "$p" >> "$dir/inner-ancestors" 2>/dev/null || break; p="$(ps -o ppid= -p "$p" | tr -d " ")"; done'
    if [ "$envmode" = codex ]; then
      # spec: .superpowers/specs/2026-12-09-host-detection-design.md "Intent" -- Codex starts MCP servers with only its allowlist, plus the server's own configured env
      echo 'set -- /usr/bin/env -i'
      echo "for v in $codex_vars; do"
      echo '  eval "isset=\${$v+set}"'
      echo '  [ "$isset" = set ] && eval "set -- \"\$@\" \"$v=\${$v}\""'
      echo 'done'
    else
      echo 'unset CU_MAVERICKS_HOST'
      echo 'set -- /usr/bin/env'
    fi
    # spec: .superpowers/specs/2026-12-12-app-approvals-design.md "Tests" -- the engine asks the person about an app it is not told to grant, and a run with nobody there must never wait on a panel, so the terminal under test is named in CU_MAVERICKS_APPS; it stays hidden and refused as the host (the design's "The host stays stronger than any tier"), which is what the cell checks
    echo "set -- \"\$@\" CU_MAVERICKS_LOG=\"\$dir/engine.log\" CU_MAVERICKS_UNHIDE_IDLE=$idle CU_MAVERICKS_APPS=$bid"
    echo '"$@" /usr/bin/env > "$dir/engine-env"'
    echo "/usr/bin/python2.7 \"\$dir/../driver.py\" \"\$dir/result\" $(q "$bid") \"\$dir/../helper.py\" $idle -- \"\$@\" \"\$engine\""
  } > "$dir/inner.sh"
}

field() {
  sed -n "s/^$1: //p" "$2" | head -n 1
}

judge() {
  bid="$1" mode="$2" envmode="$3" dir="$4"
  r="$dir/result" log="$dir/engine.log"
  if [ ! -f "$r" ]; then
    echo "no result in ${cell_timeout} s (see $dir: open.err, tmux.err, inner.log, engine.stderr)"
    return
  fi
  err="$(field error "$r")"
  [ -z "$err" ] || echo "driver: $err"
  [ "$(field hidden_before "$r")" = no ] || echo "the terminal was not showing before the engine started ($(field hidden_before "$r"))"
  [ "$(field initialize "$r")" = ok ] || echo "initialize: $(field initialize "$r")"
  found="$(sed -n 's/^.* the hosts: //p' "$log" 2>/dev/null | head -n 1)"
  [ "$found" = "$bid" ] || echo "the engine logged the hosts as '$found', not '$bid'"
  if grep -F -e 'No host app was found' -e 'not permitted' "$log" >/dev/null 2>&1; then
    echo "the engine logged: $(grep -F -e 'No host app was found' -e 'not permitted' "$log" | head -n 1)"
  fi
  [ "$(field hidden_after_shot1 "$r")" = yes ] || echo "the first screenshot did not hide the terminal ($(field hidden_after_shot1 "$r"))"
  grep -F "idle for ${idle}s: unhid the hidden apps" "$log" >/dev/null 2>&1 || echo "the engine logged no idle unhide between the screenshots"
  [ "$(field hidden_after_idle "$r")" = no ] || echo "the terminal did not reappear after the idle unhide ($(field hidden_after_idle "$r"))"
  name="$(field name "$r")"
  case "$(field guard "$r")" in
  'not checked'*) echo "guard not checked: $(field guard "$r" | sed 's/^not checked: //')" ;;
  *'isError]'*"\"$name\" is not in the allowed applications and is currently in front"*) ;;
  *) echo "the guard did not refuse to type into \"$name\": $(field guard "$r" | cut -c1-300)" ;;
  esac
  case "$(field shot2 "$r")" in
  *"\"$name\" was open and got hidden before this screenshot"*) ;;
  *) echo "the second screenshot's note does not name \"$name\" as hidden: $(field shot2 "$r" | cut -c1-300)" ;;
  esac
  [ "$(field hidden_after_shot2 "$r")" = yes ] || echo "the second screenshot did not hide the terminal ($(field hidden_after_shot2 "$r"))"
  [ "$(field exit "$r")" = 0 ] || echo "the engine exited $(field exit "$r")"
  [ "$(field hidden_after_exit "$r")" = no ] || echo "UNHIDE MISSING: the engine left $bid hidden after it exited ($(field hidden_after_exit "$r"))"
  if [ "$mode" = tmux ] && ! grep -E ' [^ ]*tmux$' "$dir/inner-ancestors" >/dev/null 2>&1; then
    echo "the engine's parent shell had no tmux ancestor"
  fi
  if [ "$envmode" = codex ] && grep -E '^(TMUX|TERM_PROGRAM|__CFBundleIdentifier|CU_MAVERICKS_HOST)=' "$dir/engine-env" >/dev/null 2>&1; then
    echo "the Codex environment let through: $(grep -E '^(TMUX|TERM_PROGRAM|__CFBundleIdentifier|CU_MAVERICKS_HOST)=' "$dir/engine-env" | cut -d= -f1 | tr '\n' ' ')"
  fi
}

run_cell() {
  bid="$1" app="$2" mode="$3" envmode="$4"
  cell="$(short "$bid")-$mode-$envmode"
  dir="$scratch/$cell"
  mkdir -p "$dir"
  write_cell "$bid" "$mode" "$envmode" "$dir"
  before="$("$py" "$scratch/helper.py" pids "$bid")"
  if ! opened="$(open_window "$bid" "$app" "$dir/run.sh" "$dir")"; then
    echo "FAIL $cell: could not open a window: $(cat "$dir/open.err" 2>/dev/null)"
    failed=$((failed + 1))
    return
  fi
  untracked=
  case "$opened" in
  *untracked) untracked="window not tracked: the open script returned no window id, so the script cannot close it" ;;
  terminal*|iterm2*) echo "$opened" >> "$scratch/opened" ;;
  esac
  # platform: a WezTerm or Alacritty instance this cell started (not running before it) is the cell's own; one already running is the maintainer's and is left alone
  own=no
  case "$bid" in dev.mavergreen.wezterm|dev.mavergreen.alacritty) own=yes ;; esac
  host_pid=
  waited=0
  while [ ! -f "$dir/result" ] && [ ! -f "$dir/done" ] && [ "$waited" -lt "$cell_timeout" ]; do
    if [ "$own" = yes ] && [ -z "$host_pid" ] && [ -s "$dir/ancestors" ]; then
      host_pid="$(grep -F "$app/Contents/MacOS/" "$dir/ancestors" | awk '{print $1}' | head -n 1)"
      case " $before " in
      *" ${host_pid:-none} "*) ;;
      *) [ -z "$host_pid" ] || echo "instance $host_pid $app" >> "$scratch/opened" ;;
      esac
    fi
    sleep 1
    waited=$((waited + 1))
  done
  instances="$("$py" "$scratch/helper.py" pids "$bid" | wc -w | tr -d ' ')"
  # platform: run.sh marks its clean exit, so the pkill below only meets a cell that hung, never a pane closing on its own
  waited=0
  while [ ! -f "$dir/done" ] && [ "$waited" -lt 10 ]; do
    sleep 1
    waited=$((waited + 1))
  done
  # platform: the tmux server has usually exited with its only session, so kill-server fails there, and under set -e a failing last command of an && list ends the script
  if [ -S "$dir/sock" ]; then "$tmux" -S "$dir/sock" kill-server >/dev/null 2>&1 || :; fi
  [ -f "$dir/done" ] || pkill -f "$dir/" >/dev/null 2>&1 || :
  sleep 1
  case "$opened" in
  *untracked) ;;
  terminal*|iterm2*)
    close_window $opened
    grep -v -x -F "$opened" "$scratch/opened" > "$scratch/opened.new" || :
    mv "$scratch/opened.new" "$scratch/opened" ;;
  pid*)
    case "$(ps -o command= -p "${opened#pid }" 2>/dev/null)" in
    *"$dir/"*) kill -TERM "${opened#pid }" 2>/dev/null || : ;;
    esac ;;
  esac
  if [ "$own" = yes ]; then
    if [ -z "$host_pid" ]; then
      host_pid="$(grep -F "$app/Contents/MacOS/" "$dir/ancestors" 2>/dev/null | awk '{print $1}' | head -n 1)"
    fi
    case " $before " in
    *" ${host_pid:-none} "*) ;;
    *)
      if [ -n "$host_pid" ]; then
        sleep 2
        close_window instance "$host_pid" "$app"
      elif [ -z "$(echo "$before" | tr -d ' ')" ]; then
        echo "warn $cell: no $bid instance is named in the cell's ancestors; ending every instance, since none was running before the cell"
        for pid in $("$py" "$scratch/helper.py" pids "$bid"); do close_window instance "$pid" "$app"; done
      else
        echo "warn $cell: no $bid instance is named in the cell's ancestors; the maintainer's instances are left alone, so one this cell started may still be running"
      fi ;;
    esac
  fi
  problems="$(judge "$bid" "$mode" "$envmode" "$dir")
$untracked"
  if [ "$("$py" "$scratch/helper.py" hidden "$bid")" = yes ]; then
    "$py" "$scratch/helper.py" unhide "$bid"
    problems="$problems
UNHIDE MISSING: $bid was still hidden after the cell; the script unhid it"
  fi
  problems="$(printf '%s\n' "$problems" | sed '/^$/d')"
  if [ "${instances:-0}" -gt 1 ]; then
    echo "note $cell: $instances instances of $bid were running; the engine hides the first it finds"
  fi
  if [ -z "$problems" ]; then
    echo "PASS $cell: $(field shot2 "$dir/result" | sed 's/^\[[^]]*\] //' | cut -c1-120)..."
    passed=$((passed + 1))
  else
    echo "FAIL $cell:"
    printf '%s\n' "$problems" | sed 's/^/    /'
    failed=$((failed + 1))
    keep=yes
  fi
}

# platform: a tmux socket's path must fit sun_path, 103 bytes and a NUL; checked for every cell before any window opens
for bid in $terminals; do
  for envmode in full codex; do
    sock="$scratch/$(short "$bid")-tmux-$envmode/sock"
    if [ "$(printf '%s' "$sock" | wc -c | tr -d ' ')" -ge 104 ]; then
      echo "FAIL: the tmux socket path $sock is too long for sun_path (104 bytes or more)" >&2
      rm -rf "$scratch"
      exit 1
    fi
  done
done

modes='direct'
if [ -n "$tmux" ]; then
  modes='direct tmux'
else
  echo 'host-matrix: no tmux on PATH -- skipping the tmux cells'
fi
passed=0 failed=0 ran=0
for bid in $terminals; do
  app="$(app_path "$bid")"
  if [ -z "$app" ]; then
    echo "host-matrix: $bid is not installed -- skipping it"
    continue
  fi
  case "$app" in
  *"'"*) echo "host-matrix: $bid is at $app, a path with a quote -- skipping it"; continue ;;
  esac
  if [ "$dry" = 1 ]; then
    "$py" -c 'import sys, py_compile; [py_compile.compile(f, doraise=True) for f in sys.argv[1:]]' "$scratch/helper.py" "$scratch/driver.py"
    for mode in $modes; do
      for envmode in full codex; do
        cell="$(short "$bid")-$mode-$envmode"
        dir="$scratch/$cell"
        mkdir -p "$dir"
        write_cell "$bid" "$mode" "$envmode" "$dir"
        sh -n "$dir/run.sh" && sh -n "$dir/inner.sh" || { echo "FAIL: $cell's scripts do not parse" >&2; exit 1; }
        echo "cell $cell ($app)"
        echo "  open:   $(open_command "$bid" "$app" "$dir/run.sh" | sed '2,$s/^/          /')"
        if [ "$mode" = tmux ]; then
          echo "  window: $(q "$tmux") -f /dev/null -S $(q "$dir/sock") new-session $(q "/bin/sh $dir/inner.sh")"
        else
          echo "  window: /bin/sh $(q "$dir/inner.sh")"
        fi
        echo "  engine: /usr/bin/python2.7 driver.py (initialize; the cell's terminal brought to the front, then type with empty text to meet the guard; screenshot, $idle s idle, screenshot, end of input) running"
        echo "          $(engine_command "$envmode" "$dir")"
        echo "  close:  $(close_text "$bid" "$mode")"
        ran=$((ran + 1))
      done
    done
    continue
  fi
  state="$("$py" "$scratch/helper.py" hidden "$bid")"
  if [ "$state" = yes ]; then
    echo "FAIL $bid is hidden before the matrix starts; show it and run again"
    failed=$((failed + 1))
    continue
  fi
  started="$started $bid"
  was_running="$("$py" "$scratch/helper.py" pids "$bid")"
  case "$bid" in
  com.apple.Terminal|dev.mavergreen.iterm2.app) [ -n "$was_running" ] || echo "quit $bid" >> "$scratch/opened" ;;
  esac
  for mode in $modes; do
    for envmode in full codex; do
      run_cell "$bid" "$app" "$mode" "$envmode"
      ran=$((ran + 1))
    done
  done
  # platform: Terminal or iTerm2 started by a cell's AppleScript also opens its own default window, so one that was not running before is quit after
  case "$bid" in
  com.apple.Terminal|dev.mavergreen.iterm2.app)
    [ -n "$was_running" ] || close_window quit "$bid" ;;
  esac
done
if [ "$dry" = 1 ]; then
  echo "host-matrix: dry run, $ran cells; no window was opened"
  exit 0
fi
if [ "$ran" -eq 0 ] && [ "$failed" -eq 0 ]; then
  echo 'host-matrix: no family terminal is installed -- skipping' >&2
  exit 77
fi
if [ "$failed" -ne 0 ]; then
  echo "FAIL: host-matrix, $failed failed, $passed passed"
  exit 1
fi
echo "PASS: host-matrix, all $passed cells hid their terminal and showed it again"
