#!/bin/sh

# A window's @claude attention is the user's move: it is unset once a client
# looks at the window, where waiting stays. The tabs and the sessions row are
# coloured by the state with no config, and play-sound -t is quiet for a window
# being looked at.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest-claude-attention"
TMUX_OUTER="$TEST_TMUX -Ltest-claude-attention-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$TMUX_OUTER ordos end 2>/dev/null
wait_gone

# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; $TMUX_OUTER ordos end 2>/dev/null" 0 1 15

fail() {
	echo "claude-attention: $1" >&2
	exit 1
}

state() {
	$TMUX message show -p -t "$1" '#{@claude}'
}

$TMUX -f/dev/null session new -d -x100 -y30 -s a -n a1 </dev/null || fail "new a"
$TMUX tab new -d -t a: -n a2 || fail "new a2"
$TMUX tab new -d -t a: -n a3 || fail "new a3"
$TMUX session new -d -s b -n b1 || fail "new b"
DIR=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; $TMUX_OUTER ordos end 2>/dev/null; rm -rf $DIR" 0 1 15
mkdir "$DIR/bin"
: >"$DIR/s.wav"
for player in afplay pw-play; do
	printf '#!/bin/sh\necho played >>"%s/played"\n' "$DIR" >"$DIR/bin/$player"
	chmod +x "$DIR/bin/$player"
done
$TMUX environment set -g PATH "$DIR/bin:/bin:/usr/bin"
played() {
	[ -f "$DIR/played" ] && wc -l <"$DIR/played" | tr -d ' ' || echo 0
}

$TMUX tab set-status -t a:a2 attention || fail "set a2 attention"
$TMUX tab set-status -t a:a3 waiting || fail "set a3 waiting"
[ "$(state a:a2)" = attention ] || fail "attention not set"
$TMUX message show -p -t b '#{T:status-sessions-format}' | grep -q 'fg=#ffb454.*a' ||
	fail "session a not coloured"
$TMUX message show -p -t a:a2 '#{T:tab-status-format}' | grep -q 'fg=#ffb454' ||
	fail "attention not drawn amber with no config"
$TMUX option set -w -t a:a1 @claude working
$TMUX message show -p -t a:a1 '#{T:tab-status-format}' | grep -q 'fg=#39bae6' ||
	fail "working not drawn blue with no config"
$TMUX option set -wu -t a:a1 @claude
$TMUX tab set-status -t a:a2 bogus 2>/dev/null && fail "bogus accepted"

# No client looks at a, so selecting its windows clears nothing.
$TMUX tab select -t a:a2
[ "$(state a:a2)" = attention ] || fail "attention cleared with no client"

# A client on a looks at a2: attention goes, waiting on a3 stays.
$TMUX tab select -t a:a1
$TMUX_OUTER -f/dev/null session new -d -x100 -y30 "$TMUX session attach -t a" </dev/null ||
	fail "outer server"
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || fail "client did not attach"
[ "$(state a:a2)" = attention ] || fail "a2 cleared while not current"
$TMUX tab select -t a:a2
[ -z "$(state a:a2)" ] || fail "attention kept after it was seen"
$TMUX tab select -t a:a3
[ "$(state a:a3)" = waiting ] || fail "waiting cleared when seen"

# A sound for the window being looked at is not played; for another it is.
$TMUX sound play -t a:a3 "$DIR/s.wav" || fail "play-sound -t failed"
$TMUX sound play -t a:a1 "$DIR/s.wav" || fail "play-sound -t other failed"
sleep 1
[ "$(played)" = 1 ] || fail "played $(played) sounds, want 1"

# Set on the window being looked at, attention is seen at once.
$TMUX option set -w -t a:a3 @claude attention
[ -z "$(state a:a3)" ] || fail "attention on the current window kept"
$TMUX option set -w -t a:a1 @claude attention
[ "$(state a:a1)" = attention ] || fail "attention on another window lost"

exit 0
