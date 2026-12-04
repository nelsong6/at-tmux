#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# at-protocol on macOS and Linux (TMUX-239, docs/at-protocol.md): the build speaks
# the version the portfile pins, says hello to a terminal, tells one of another
# version so, and sends one of the same version a virtual image once and its
# placeholders as a placement. The client runs in a pane of a second server; the
# test plays the terminal by answering the hello on the client's input, and reads
# what the client was sent from tmux's -vv output log. regress/win32-placed-images.sh
# covers the same on Windows, with the rest of placed images.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TEST_TMUX=$(cd "$(dirname "$TEST_TMUX")" && pwd)/$(basename "$TEST_TMUX")
PORT=$(cd "$(dirname "$0")/.." && pwd)/dep/vcpkg-overlay-ports/at-protocol/portfile.cmake
# Not a name ending in -at: that is the at server, which reads the real session set.
TMUX="$TEST_TMUX -Ltest-atp"
OUTER="$TEST_TMUX -Ltest-atp-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
trap '$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; cd /; rm -rf "$OUT"' 0 1 15
cd "$OUT" || exit 1

fail() {
	echo "FAIL: $*"
	echo "--- the server log's end:"
	# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
	tail -30 "$(ls -t ordos-server-*.log 2>/dev/null | head -1)" | cut -c1-200
	exit 1
}

# The build speaks the commit the portfile pins.
REF=$(sed -n 's/^set(REF \([0-9a-f]\{40\}\))$/\1/p' "$PORT")
[ -n "$REF" ] || fail "no REF in $PORT"

cat >outer.conf <<EOF
option set -g status off
option set -g tab-size manual
option set -g default-terminal xterm-256color
EOF
cat >test.conf <<EOF
option set -as terminal-features ',xterm-256color:sixel'
option set -g status off
EOF
# The image a pane shows: a 2x2 picture over 2x1 cells as a virtual placement
# (kitty graphics U=1), then its two placeholders, coloured with its ID.
P=$(printf '\364\216\273\256')
cat >image.sh <<EOF
printf '\033_Ga=T,U=1,i=5,f=32,s=2,v=2,c=2,r=1,q=2;/////////////////////w==\033\\\\'
# Apart from its placeholders, so they are drawn as the pane writes them, not only in
# a redraw: the other version's message is still up, and froze the screen before.
sleep 0.3
printf '\033[38;5;5m$P\314\205\314\205$P\314\205\314\215\033[m image-done\n'
exec sleep 100
EOF

$TMUX -vv -f test.conf session new -d -x60 -y20 "exec sleep 100" </dev/null || exit 1
V=$($TMUX message show -p '#{at_protocol_version}')
[ "$V" = "$REF" ] || fail "the build speaks at-protocol '$V', the portfile pins $REF"

$OUTER -f outer.conf session new -d -x60 -y20 "$TMUX session attach" </dev/null || exit 1
attached() { [ -n "$($TMUX client list 2>/dev/null)" ]; }
wait_until attached || fail "client never attached"

ESC=$(printf '\033')
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
log() { ls -t tmux-out-*.log 2>/dev/null | head -1; }
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
srv() { ls -t ordos-server-*.log 2>/dev/null | head -1; }
# The at-protocol messages sent, less backgrounds (kind 6, base64 B then one of
# g-v, ATT-43), which a client that speaks it is told after its hello.
at_msgs() { LC_ALL=C grep -a -o "${ESC}_at;.." "$(log)" | grep -a -c -v "_at;B[g-v]"; }
said_hello() { [ -n "$(log)" ] && [ "$(at_msgs)" -ge 1 ]; }
wait_until said_hello || fail "the server said no hello to the terminal"

# hello VERSION: the APC string a terminal answers with, as hex for send-keys -H.
hello() {
	# shellcheck disable=SC1003,SC2059 # the string ends in a backslash on purpose; builds an octal escape for printf to decode
	printf '\033_at;%s\033\\' "$(printf '\001%s%s' "$(printf "\\$(printf '%03o' ${#1})")" "$1" | base64 | tr -d '\n')" |
	    od -An -tx1 | tr -d ' \n' | sed 's/../& /g'
}

# Another version is told so.
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(hello nope)
told() { $OUTER pane capture -p | grep -q 'speaks at-protocol nope'; }
wait_until told || fail "a hello of another version wasn't told so: $($OUTER pane capture -p | tail -2)"

# The same version speaks it: a virtual image's picture goes once, and its
# placeholders as a placement.
BEFORE=$(at_msgs)
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(hello "$V")
same() { grep -q "at-protocol $V, the same as this build" "$(srv)"; }
wait_until same || fail "a hello of this version wasn't taken"
$TMUX pane respawn -k "sh $OUT/image.sh" || fail "respawn-pane"
shows() { $TMUX pane capture -p | grep -q image-done; }
wait_until shows || fail "the pane never drew its image"
placed() { [ "$(at_msgs)" -ge $((BEFORE + 2)) ]; }
wait_until placed || fail "the image went as $(($(at_msgs) - BEFORE)) at-protocol messages, want its picture and a placement"
grep -q 'sent image 5 as' "$(srv)" || fail "the server log has no picture sent for image 5"

echo "PASS: at-protocol"
exit 0
