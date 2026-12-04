#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# Backgrounds (ATT-43) in the session set: a snapshot saves each window's
# effect in a field of its own (version 3), not as an app's mark, and
# restore-set and reopen-window set it again rather than dealing another; a
# version 2 snapshot, with no effect field, still restores.

. "$(dirname "$0")/win32-background-lib.sh"

speak
windows 2
SECOND=$(effect :2)

DIR=$OUT/set
mkdir -p "$DIR"
$TMUX option set -g @session-set-dir "$(cygpath -m "$DIR")" || fail "set the session set's folder"
SNAP="$DIR/live/$(basename "$($TMUX message show -p '#{socket_path}' | tr -d '\r').set")"
# A window line's 13th field, after its marks, is its effect.
saved_effects() { awk -F"$T" '$1 == "window" { print $13 }' "$SNAP" 2>/dev/null | tr -d '\r'; }
saved() { [ "$(saved_effects)" = "$($TMUX tab list -F '#{@ambience-effect}' | tr -d '\r')" ]; }
wait_until saved || fail "the snapshot's effect fields are '$(saved_effects | tr '\n' ' ')'"
head -1 "$SNAP" | grep -q '^tmux-session-set 3' || fail "the snapshot isn't version 3"
grep -q '@ambience-effect' "$SNAP" && fail "the effect is saved as a mark"

# restore-set: each window comes back with its effect, and shown, isn't dealt
# another.
cp "$SNAP" "$OUT/saved.set"
$TMUX session restore -d "$(cygpath -m "$OUT/saved.set")" || fail "restore-set"
[ "$($TMUX tab list -t =main-2 -F '#{@ambience-effect}' | tr -d '\r')" = \
    "$($TMUX tab list -t =main -F '#{@ambience-effect}' | tr -d '\r')" ] ||
    fail "the restore didn't keep each window's effect: $($TMUX tab list -t =main-2 -F '#{@ambience-effect}' | tr '\n' ' ')"
from
$TMUX client switch -t =main-2:2 || fail "switch-client"
expect "$SECOND" "a restored window shown"
[ "$(effect '=main-2:2')" = "$SECOND" ] || fail "a restored window was dealt again"
$TMUX client switch -t =main:1
$TMUX session kill -t =main-2

# reopen-window brings a closed window back with its effect.
: >"$DIR/closed-windows"
$TMUX tab kill -t :2 || fail "kill-window 2"
closed() { grep -c -v '^tmux-session-set ' "$DIR/closed-windows" 2>/dev/null; }
closed_is() { [ "$(closed)" = "$1" ]; }
wait_until closed_is 1 || fail "the window wasn't put in closed-windows"
$TMUX tab reopen -d || fail "reopen-window"
reopened() { $TMUX tab list -F '#{tab_index}' | tr -d '\r' | grep -qx 2; }
wait_until reopened || fail "the window wasn't reopened"
[ "$(effect :2)" = "$SECOND" ] || fail "the reopened window has '$(effect :2)', want $SECOND"

# A version 2 snapshot (no effect field) still restores, its windows undealt.
layout=$($TMUX message show -p -t :1 '#{tab_layout}' | tr -d '\r')
{
	printf 'tmux-session-set 2\nstart\t1\npid\t1\nseen\t1\nclosed\t0\n'
	printf 'restoring\t0\nattached\tv2\nsocket\tv2\n'
	printf 'window\t1\t60\t20\tv2\tC:/\t1\t0\tone\t%s\t0\t@x-window=1\tC:/\t\t\t\n' "$layout"
} >"$OUT/v2.set"
$TMUX session restore -d "$(cygpath -m "$OUT/v2.set")" || fail "restore a version 2 snapshot"
[ "$($TMUX option show -wv -t =v2:1 @x-window | tr -d '\r')" = 1 ] ||
    fail "a version 2 snapshot lost its mark"
[ -z "$(effect '=v2:1')" ] || fail "a version 2 window came back with '$(effect '=v2:1')'"
$TMUX session kill -t =v2

echo "PASS: backgrounds in the session set"
exit 0
