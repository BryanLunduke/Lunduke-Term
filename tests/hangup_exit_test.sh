#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Last-window close must SIGKILL a SIGHUP-ignoring child before the process exits,
# and -e/--command must propagate the child's exit status.
# Usage: hangup_exit_test.sh path/to/lunduke-terminal
bin=$1
[ -n "$DISPLAY" ] || { echo "skip: no DISPLAY"; exit 77; }
tmp=$(mktemp -d /tmp/lterm-hangup.XXXXXX) || exit 1
trap 'rm -rf "$tmp"; [ -n "$term_pid" ] && kill "$term_pid" 2>/dev/null; [ -n "$sleep_pid" ] && kill "$sleep_pid" 2>/dev/null' EXIT
fail=0
export XDG_CONFIG_HOME="$tmp/config"
mkdir -p "$tmp/config" "$tmp/home"

# --- child exit status ---
XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}" XDG_CONFIG_HOME="$tmp/config" HOME="$tmp/home" \
    timeout -k 3 20 "$bin" --standalone --profile plain --no-crt-animation --on-exit close \
    -e /bin/sh -c 'exit 7' >"$tmp/e7.out" 2>"$tmp/e7.err"
rc=$?
echo "-e exit 7: status $rc (want 7)"
[ "$rc" = 7 ] || fail=1

XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}" XDG_CONFIG_HOME="$tmp/config" HOME="$tmp/home" \
    timeout -k 3 20 "$bin" --standalone --profile plain --no-crt-animation --on-exit close \
    -e /bin/sh -c 'exit 0' >"$tmp/e0.out" 2>"$tmp/e0.err"
rc=$?
echo "-e exit 0: status $rc (want 0)"
[ "$rc" = 0 ] || fail=1

XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}" XDG_CONFIG_HOME="$tmp/config" HOME="$tmp/home" \
    timeout -k 3 20 "$bin" --standalone --profile plain --no-crt-animation --on-exit close \
    --command="/bin/sh -c 'exit 7'" >"$tmp/cmd7.out" 2>"$tmp/cmd7.err"
rc=$?
echo "--command exit 7: status $rc (want 7)"
[ "$rc" = 7 ] || fail=1

# --- last window close reaps a SIGHUP-ignoring child ---
XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}" XDG_CONFIG_HOME="$tmp/config" HOME="$tmp/home" \
    "$bin" --standalone --profile plain --no-crt-animation --on-exit close \
    -e /bin/sh -c "trap '' HUP; exec sleep 30" >"$tmp/hup.out" 2>"$tmp/hup.err" &
term_pid=$!
n=0
wid=""
while [ $n -lt 60 ]; do
    if command -v wmctrl >/dev/null 2>&1; then
        wid=$(wmctrl -l -p 2>/dev/null | awk -v p="$term_pid" '$3==p {print $1; exit}')
    fi
    [ -n "$wid" ] || wid=$(xdotool search --onlyvisible --pid "$term_pid" 2>/dev/null | head -1)
    [ -n "$wid" ] && break
    sleep 0.25
    n=$((n + 1))
done
[ -n "$wid" ] || { echo "hangup: window did not appear"; cat "$tmp/hup.err"; fail=1; }
# ASan startups are slower; wait until the exec'd sleep is a descendant.
sleep_pid=""
n=0
while [ $n -lt 40 ]; do
    sleep_pid=$(ps -eo pid=,ppid=,cmd= | awk -v t="$term_pid" '
        $3 ~ /sleep/ && $4 == "30" {
            pid=$1; pp=$2
            if (pp == t) { print pid; exit }
        }')
    if [ -z "$sleep_pid" ]; then
        for c in $(ps --ppid "$term_pid" -o pid= 2>/dev/null); do
            sleep_pid=$(ps --ppid "$c" -o pid=,cmd= 2>/dev/null | awk '/sleep 30/{print $1; exit}')
            [ -n "$sleep_pid" ] && break
        done
    fi
    [ -n "$sleep_pid" ] && break
    sleep 0.25
    n=$((n + 1))
done
echo "hangup: terminal $term_pid child ${sleep_pid:-none} window ${wid:-none}"
[ -n "$sleep_pid" ] || { echo "hangup: sleep 30 child not found"; ps --ppid "$term_pid" -o pid,cmd; fail=1; }
if [ -n "$wid" ]; then
    # Ask the WM to close (WM_DELETE). xdotool windowclose can hit a helper window
    # and skip the terminal's destructor path.
    if command -v wmctrl >/dev/null 2>&1; then
        wmctrl -i -c "$wid" 2>/dev/null || true
    else
        xdotool windowclose "$wid" 2>/dev/null || true
    fi
fi
n=0
while kill -0 "$term_pid" 2>/dev/null && [ $n -lt 75 ]; do
    sleep 0.2
    n=$((n + 1))
done
if kill -0 "$term_pid" 2>/dev/null; then
    echo "hangup: terminal did not exit after close"
    kill "$term_pid" 2>/dev/null
    fail=1
fi
wait "$term_pid" 2>/dev/null
if [ -n "$sleep_pid" ] && [ -d "/proc/$sleep_pid" ]; then
    ppid=$(awk '/^PPid:/{print $2}' "/proc/$sleep_pid/status" 2>/dev/null)
    echo "hangup: sleep 30 still alive pid $sleep_pid ppid ${ppid:-?}"
    fail=1
    kill "$sleep_pid" 2>/dev/null
else
    echo "hangup: sleep 30 child is gone"
fi

[ "$fail" = 0 ] && echo "hangup-exit: ok"
exit $fail
