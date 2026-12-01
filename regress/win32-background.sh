#!/bin/sh

# Backgrounds (ATT-43, docs/at-protocol.md), dealing and switching: every
# window is dealt an ambience effect, its option @ambience-effect, which
# at-terminal draws behind it. A terminal sends the effects it draws at any
# time; a window with none is dealt one when first shown to a client that has
# sent them (one no other window has, else one of the least used), and each
# client is sent its window's effect whenever that changes. upgrade-server and
# the session set are win32-background-upgrade.sh and -restore.sh.

. "$(dirname "$0")/win32-background-lib.sh"

# A terminal that hasn't said hello is told nothing, and its window isn't
# dealt an effect.
from
$TMUX new-window || fail "new-window"
$TMUX refresh-client
[ "$($TMUX display -p '#{window_index}' | tr -d '\r')" = 2 ] ||
    fail "the new window isn't current"
[ -z "$(backgrounds)" ] || fail "a terminal that doesn't speak at-protocol was told $(backgrounds)"
[ -z "$(current)" ] || fail "a window was dealt $(current) with no terminal's list"
$TMUX kill-window || fail "kill-window"

# Said hello with no effects: it is told none, and nothing is dealt.
from
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER send-keys -t 0 -H $(hello "$V")
expect - "hello, before the effects"
[ -z "$(current)" ] || fail "a window was dealt $(current) before the terminal's list"

# The effects: the window shown is dealt one of them, and the client told.
from
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER send-keys -t 0 -H $(effects aurora rain snow)
wait_until current_dealt || fail "the window shown was dealt nothing"
case "$(current)" in
aurora|rain|snow) ;;
*) fail "the window was dealt $(current), not one of the terminal's" ;;
esac
FIRST=$(current)
expect "$FIRST" "the effects arrived"

# Two new windows: each dealt one no other window has.
for _i in 2 3; do
	from
	$TMUX new-window || fail "new-window $_i"
	wait_until current_dealt || fail "window $_i was dealt nothing"
	told_current "window $_i"
done
{ [ "$(uses | wc -l)" = 3 ] && balanced; } ||
    fail "three windows don't have three effects: $(uses | tr '\n' ' ')"

# A window made without being shown (new-window -d) isn't dealt until shown.
W=$($TMUX new-window -d -P -F '#{window_id}' | tr -d '\r')
[ -z "$(effect "$W")" ] || fail "a window nobody has seen was dealt $(effect "$W")"

# More windows than effects: each is dealt one of the least used.
from
$TMUX select-window -t "$W" || fail "select-window"
wait_until dealt "$W" || fail "the window was dealt nothing when shown"
told_current "a new-window -d window shown"
balanced || fail "a fourth window not among the least used: $(uses | tr '\n' ' ')"
for _i in 5 6; do
	$TMUX new-window || fail "new-window $_i"
	wait_until current_dealt || fail "window $_i was dealt nothing"
	told_current "window $_i"
	balanced || fail "window $_i not among the least used: $(uses | tr '\n' ' ')"
done
[ "$(uses | awk '{ print $2 }' | sort -u)" = 2 ] ||
    fail "six windows don't have each effect twice: $(uses | tr '\n' ' ')"

# Switching windows tells the client the window's effect, and a redraw that
# changes nothing tells it nothing. The first three windows' effects differ.
DEALT=$(effects_of)
SECOND=$(effect :2)
$TMUX select-window -t :3 || fail "select-window 3"
told_current "the third window"
from
$TMUX select-window -t :2 || fail "select-window 2"
expect "$SECOND" "the second window"
$TMUX select-window -t :1 || fail "select-window 1"
expect "$FIRST" "back to the first window"
from
$TMUX refresh-client
$TMUX select-window -t :2
expect "$SECOND" "the second window again"
[ "$(backgrounds | wc -l)" = 1 ] ||
    fail "a redraw that changed nothing told the client: $(backgrounds | tr '\n' ' ')"
[ "$(effects_of)" = "$DEALT" ] || fail "a window was dealt again"

# Setting the option by hand tells the client showing the window.
$TMUX select-window -t :1
expect "$FIRST" "back to the first window again"
from
$TMUX set -w -t :1 @ambience-effect meadow || fail "set the effect"
expect meadow "the effect set by hand"
$TMUX set -w -t :1 @ambience-effect "$FIRST"
expect "$FIRST" "the effect set back"

# A new list replaces the last, and a new hello keeps it: a window made after
# the second hello is dealt from the second list.
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER send-keys -t 0 -H $(effects dunes)
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER send-keys -t 0 -H $(hello "$V")
told_current "a hello after a new list"
$TMUX new-window || fail "new-window after a new list"
wait_until current_dealt || fail "a hello dropped the list"
[ "$(current)" = dunes ] || fail "a window was dealt $(current) from the old list"

echo "PASS: backgrounds"
exit 0
