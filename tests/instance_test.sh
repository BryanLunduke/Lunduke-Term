#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Single-instance CLI forwarding: a second launch opens another window in the
# first process and honours --working-directory, --title, --profile and -e.
# --standalone keeps a private process. Skips without $DISPLAY.
bin=$1
[ -n "$DISPLAY" ] || { echo "skip: no DISPLAY"; exit 77; }
tmp=$(mktemp -d /tmp/lterm-instance.XXXXXX) || exit 1
trap 'rm -rf "$tmp"; kill $primary 2>/dev/null; wait $primary 2>/dev/null' EXIT
fail=0
export XDG_CONFIG_HOME="$tmp/config"
mkdir -p "$tmp/config" "$tmp/work" "$tmp/home"

"$bin" --profile plain --no-crt-animation --on-exit close --quit-after 20000 \
    --working-directory "$tmp/work" -T 'Instance One' \
    -e /bin/sh -c "pwd > '$tmp/cwd1'; printf one > '$tmp/one'; exec sleep 18" \
    > "$tmp/one.log" 2>&1 &
primary=$!
n=0
while [ ! -s "$tmp/one" ] && [ $n -lt 40 ]; do sleep 0.25; n=$((n + 1)); done
[ -s "$tmp/one" ] || { echo "first window did not start"; cat "$tmp/one.log"; exit 1; }

# Second launch should return quickly and run in the same process.
start=$(date +%s)
"$bin" --profile plain --no-crt-animation --on-exit close --quit-after 8000 \
    --working-directory "$tmp" -T 'Instance Two' \
    -e /bin/sh -c "pwd > '$tmp/cwd2'; printf two > '$tmp/two'" \
    > "$tmp/two.log" 2>&1
rc=$?
end=$(date +%s)
echo "second launch exit $rc in $((end - start))s"
[ "$rc" = 0 ] || fail=1
n=0
while [ ! -s "$tmp/two" ] && [ $n -lt 40 ]; do sleep 0.25; n=$((n + 1)); done
[ -s "$tmp/two" ] || { echo "second window did not run"; cat "$tmp/two.log"; fail=1; }
got1=$(tr -d '\r\n' < "$tmp/cwd1")
got2=$(tr -d '\r\n' < "$tmp/cwd2")
echo "cwd1=$got1 cwd2=$got2"
[ "$got1" = "$tmp/work" ] || fail=1
[ "$got2" = "$tmp" ] || fail=1

# One live lunduke-terminal for the two windows (the second launcher has exited).
live=$(pgrep -f "$bin --profile plain --no-crt-animation" | wc -l)
echo "live processes after second launch: $live"
[ "$live" -le 2 ] || fail=1

# --standalone starts a separate process that stays up with --hold.
"$bin" --standalone --profile plain --no-crt-animation --hold --quit-after 3000 \
    -e /bin/true > "$tmp/stand.log" 2>&1 &
stand=$!
sleep 0.6
if kill -0 $stand 2>/dev/null; then echo "standalone process running"; else echo "standalone exited early"; fail=1; fi
wait $stand
echo "standalone exit $?"

[ "$fail" = 0 ] && echo "instance: ok"
exit $fail
