#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# Placed images (TMUX-212): a program places an image by ID with the kitty
# graphics protocol and tmux keeps it, whatever is written or cleared over it,
# until the program deletes it. tmux draws it again over text written under it
# and on every redraw, sends it to the terminal as sixel, moves it as its rows
# scroll, answers a=q, and carries it across upgrade-server. A sixel image
# still goes when its row is cleared, as it always has. Unicode placeholders
# (TMUX-215): a virtual placement (U=1) shows only where the program writes
# placeholder characters, whose position is the text's. The client runs in a
# pane of a second server; what it sent its terminal is read from tmux's -vv
# output log, and a client redraw (refresh-client) shows what tmux holds.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TEST_TMUX=$(cd "$(dirname "$TEST_TMUX")" && pwd)/$(basename "$TEST_TMUX")
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

HELPER=$(cygpath -w "$(cd "$(dirname "$0")" && pwd)/win32-kitty.ps1")
OUT=$(mktemp -d)
remove() { rm -rf "$OUT" 2>/dev/null; [ ! -e "$OUT" ]; }
trap '$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; cd /; wait_until remove' 0 1 15
cd "$OUT" || exit 1
EXE=$(cygpath -w "$TEST_TMUX")
CMDS=$(cygpath -w "$OUT/commands.txt")
: >commands.txt

fail() {
	echo "FAIL: $*"
	echo "--- the server log's end:"
	# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
	tail -40 "$(ls -t ordos-server-*.log 2>/dev/null | head -1)" | cut -c1-200
	echo "--- the pane:"
	$TMUX pane capture -p | cat -v
	exit 1
}

PS="$(cygpath -m "$POWERSHELL_EXE")"
cat >outer.conf <<EOF
option set -g default-shell "$PS"
option set -g status off
option set -g tab-size manual
# The outer server stands in for Windows Terminal, whose TERM is xterm-256color.
option set -g default-terminal xterm-256color
EOF
cat >test.conf <<EOF
option set -g default-shell "$PS"
option set -as terminal-features ',xterm-256color:sixel'
option set -g status off
EOF

$TMUX -vv -f test.conf session new -d -x60 -y20 \
    "& '$PS' -NoProfile -ExecutionPolicy Bypass -File '$HELPER' -Commands '$CMDS'" \
    </dev/null || exit 1
$OUTER -f outer.conf session new -d -x60 -y20 "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" \
    </dev/null || exit 1
attached() { [ -n "$($TMUX client list 2>/dev/null)" ]; }
wait_until attached || fail "client never attached"
cell_known() {
	case "$($TMUX client list -F '#{client_cell_width}x#{client_cell_height}' | tr -d '\r')" in
	[1-9]*x[1-9]*) return 0 ;;
	esac
	return 1
}
wait_until cell_known || fail "the client never learned its cell size"

# The newest output log: upgrade-server starts another.
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
log() { ls -t tmux-out-*.log 2>/dev/null | head -1; }
[ -n "$(log)" ] || fail "no output log"
ESC=$(printf '\033')

# run CMD...: have the pane's program do each command, and wait until it has
# (it writes a marker last).
N=0
run() {
	for _c in "$@"; do
		echo "$_c" >>commands.txt
	done
	N=$((N + 1))
	echo "text 20 40 done-$N" >>commands.txt
	wait_until shows "done-$N" || fail "the pane never ran: $*"
}
shows() { $TMUX pane capture -p | tr -d '\r' | grep -q -- "$1"; }

# from: where the log is now; sent: what the client was sent since.
from() { LOG=$(log); BEFORE=$(wc -c <"$LOG"); }
sent() { tail -c +"$((BEFORE + 1))" "$LOG" >sent.txt; }
sixels() { LC_ALL=C grep -a -o "${ESC}P" sent.txt | wc -l; }
# held N: a redraw of the client draws N images.
held() {
	from
	$TMUX client refresh
	_want=$1
	_held() { sent; [ "$(sixels)" -eq "$_want" ]; }
	wait_until _held || fail "${2:-}: a redraw drew $(sixels) images, want $_want"
}
# at ROW COL: what was sent puts an image there (1-based, the client's rows).
at() { LC_ALL=C grep -a -q "${ESC}\[$1;$2H${ESC}P" sent.txt; }

held 0 "before anything"

# Placing draws it, and the client keeps being sent it.
from
run "place 7 3 1 2x2"
sent
[ "$(sixels)" -ge 1 ] || fail "placing an image sent no sixel"
held 1 "placed"
at 3 1 || fail "the placed image isn't at row 3: $(cat -v sent.txt | head -c 400)"

# Text beside it changes nothing about it.
from
run "text 3 10 beside"
sent
[ "$(sixels)" -eq 0 ] || fail "text beside the image sent it again"

# Writing over it, clearing its row or the screen keeps it, drawn again.
for what in "text 3 1 XX" "clearline 3" "text 4 1 YY" "clearline 4" "cls"; do
	from
	run "$what"
	_redrawn() { sent; [ "$(sixels)" -ge 1 ]; }
	wait_until _redrawn || fail "after $what the image wasn't drawn again"
	held 1 "after $what"
done

# The same ID placed elsewhere replaces it.
run "place 7 6 1 2x2"
held 1 "moved"
at 6 1 || fail "the moved image isn't at row 6"

# Deleting it by ID removes it.
run "delete 7"
held 0 "deleted"

# Chunked transmission.
run "chunked 9 10 5"
held 1 "chunked"
at 10 5 || fail "the chunked image isn't at row 10 column 5"

# Scrolling moves it with its row.
run "scroll"
held 1 "scrolled"
at 9 5 || fail "the image didn't move up a row with its text"

# a=q answers, and says why it can't take a PNG.
run "query 31" "badquery 32"
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
srv=$(ls -t ordos-server-*.log | head -1)
grep -q 'i=31;OK' "$srv" || fail "no OK answer to a=q"
grep -q 'i=32;ENOTSUP' "$srv" || fail "no ENOTSUP answer to a=q for a PNG"

# A sixel image goes when its row is cleared, as before.
run "sixel 14 20"
held 2 "with a sixel image"
run "text 14 1 ZZ" "clearline 14"
held 1 "after clearing the sixel image's row"

# A synchronized update ends in a redraw that includes it.
from
run "sync 9 30 synced"
sent
[ "$(sixels)" -ge 1 ] || fail "a synchronized update's redraw left out the image"

# Unicode placeholders (TMUX-215): a virtual placement draws nothing by
# itself. Each placeholder character draws the image cell its diacritics
# name, and since the position is the text's, text over one takes only that
# cell away, a resize keeps them and a scroll moves them with their rows.
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
srv=$(ls -t ordos-server-*.log | head -1)
# drawn ROW COL: the server drew placeholders of image 5 at ROW COL (1-based)
# since mark.
mark() { MARK=$(grep -c 'tty_draw_placeholders: id=5' "$srv"); }
drawn() {
	tail -n +$((MARK + 1)) "$srv" | grep 'tty_draw_placeholders: id=5' |
	    grep -q " at $(($2 - 1)),$(($1 - 1))\$"
}
run "virtual 5 2x2"
held 1 "a virtual placement alone"
from
mark
run "holder 5 16 1 0 0" "holder 5 16 2 0 1" "holder 5 17 1 1 0" "holder 5 17 2 1 1"
sent
[ "$(sixels)" -ge 4 ] || fail "writing 4 placeholders drew $(sixels) image cells"
drawn 16 1 || fail "the first placeholder wasn't drawn at row 16"
drawn 17 2 || fail "the last placeholder wasn't drawn at row 17 column 2"
held 3 "with placeholders"
[ "$($TMUX pane capture -p | LC_ALL=C grep -c "$(printf '\364\216\273\256')")" -eq 0 ] ||
    fail "capture-pane shows the placeholder characters"
mark
run "text 16 1 X"
held 3 "after text over a placeholder"
drawn 16 2 || fail "the row's other placeholder wasn't drawn at column 2"
# A resize frees the placed image (tmux frees every image of a resized pane,
# which is ATC-84 and why placeholders exist), and the placeholders stay.
mark
$TMUX tab resize -y 19
held 2 "after a resize"
drawn 17 1 || fail "the placeholders weren't drawn after a resize"
$TMUX tab resize -y 20
held 2 "after resizing back"
mark
run "scroll"
held 2 "scrolled with placeholders"
drawn 15 2 || fail "the placeholders didn't move up a row with their text"
drawn 16 1 || fail "the second row of placeholders didn't move up a row"

# upgrade-server carries the virtual placement.
PID=$($TMUX message show -p '#{pid}' | tr -d '\r')
$TMUX upgrade-server "$EXE" || fail "upgrade-server refused"
upgraded() {
	_p=$($TMUX message show -p '#{pid}' 2>/dev/null | tr -d '\r')
	[ -n "$_p" ] && [ "$_p" != "$PID" ] && [ "$(log)" != "$LOG" ]
}
wait_until upgraded || fail "the server was never upgraded: $($TMUX message show -p '#{server_upgrade}')"
held 2 "after upgrade-server"
drawn 15 2 || fail "the placeholders weren't drawn after upgrade-server"

# at-protocol (TMUX-217, docs/at-protocol.md): the test plays the terminal,
# answering the server's hello on the client's input. Another version is told
# so and keeps sixel; the same version is sent the picture once (its pixels
# carried by the upgrade above) and placements where sixel was, and a drop
# when the image goes.
V=$($TMUX message show -p '#{at_protocol_version}' | tr -d '\r')
[ -n "$V" ] || fail "no at_protocol_version format"
# hello VERSION: the APC string a terminal answers with, as hex for send-keys -H.
hello() {
	# shellcheck disable=SC1003,SC2059 # the string ends in a backslash on purpose; builds an octal escape for printf to decode
	printf '\033_at;%s\033\\' "$(printf '\001%s%s' "$(printf "\\$(printf '%03o' ${#1})")" "$1" | base64 -w0)" |
	    od -An -tx1 | tr -d '\n'
}
# The at-protocol messages sent, less backgrounds (kind 6, base64 B then one of
# g-v, ATT-43), which a client that speaks it is told after its hello.
at_msgs() { LC_ALL=C grep -a -o "${ESC}_at;.." sent.txt | grep -a -c -v "_at;B[g-v]"; }
from
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(hello nope)
told() { $OUTER pane capture -p | tr -d '\r' | grep -q 'speaks at-protocol nope'; }
wait_until told || fail "a hello of another version wasn't told so: $($OUTER pane capture -p | tail -2)"
held 2 "after a hello of another version"
sent
[ "$(at_msgs)" -eq 0 ] || fail "a terminal of another version was sent $(at_msgs) at-protocol messages"
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(hello "$V")
speaks() { [ "$($TMUX message show -p '#{client_flags}' 2>/dev/null)" != "" ] && [ "$(sent; at_msgs)" -ge 3 ]; }
wait_until speaks || fail "a hello of this version got $(at_msgs) at-protocol messages, want the picture and two placements"
held 0 "a terminal that speaks at-protocol"
# held 0 holds at once, before the redraw is written: wait for its messages.
two_placements() { sent; [ "$(at_msgs)" -eq 2 ]; }
wait_until two_placements ||
    fail "a redraw sent $(at_msgs) at-protocol messages, want two placements and the picture not again"

# Every pane's images go to the one terminal, so it knows each by an ID of the
# server's, never the program's (TMUX-222: every at-claude window's avatars
# are IDs 1 to 4, and every window showed the pictures of whichever was drawn
# first). A second window's image 5 is sent as a picture of its own, and
# closing that window drops only its picture.
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
srv=$(ls -t ordos-server-*.log | head -1)
stores() { grep -o 'sent image 5 as [0-9]*' "$srv" | sort -u; }
FIRST=$(stores)
[ "$(echo "$FIRST" | wc -l)" -eq 1 ] || fail "want one picture sent for image 5, got: $FIRST"
: >commands2.txt
$TMUX tab new "& '$PS' -NoProfile -ExecutionPolicy Bypass -File '$HELPER' -Commands '$(cygpath -w "$OUT/commands2.txt")'" ||
    fail "no second window"
printf '%s\n' "virtual 5 2x2" "holder 5 2 1 0 0" "text 20 40 second-done" >>commands2.txt
wait_until shows second-done || fail "the second window's program never ran"
$TMUX client refresh
both() { [ "$(stores | wc -l)" -eq 2 ]; }
wait_until both || fail "the second window's image 5 wasn't sent as a picture of its own: $(stores)"
$TMUX tab kill
held 0 "back to the first window"
[ "$(grep -c 'sent image 5 as' "$srv")" -eq 2 ] ||
    fail "closing the second window dropped the first window's picture: $(grep 'sent image 5 as' "$srv")"
from
run "delete 5"
sent
[ "$(at_msgs)" -ge 1 ] || fail "deleting the image sent the terminal no drop"
held 0 "virtual placement deleted"

echo "PASS: placed images"
exit 0
