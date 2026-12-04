#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# No terminal reply is typed into the pane, whole or in pieces, late or after
# an upgrade-server handover (TMUX-258). Over SSH to a Windows PC, the
# pseudo-console there could send what the client wrote twice, so the terminal
# answered the pixel size (CSI 14 t) and version (XTVERSION) queries twice, and
# the second answers landed in the pane as keys: at-claude's message box got
# "|tmux 3.6a-win32". With those dropped, the answers still came in pieces,
# 15 to 83 ms apart, most after a handover asked again: tmux waited
# escape-time (10 ms) for the rest, then typed the first piece as keys and the
# rest after it, and a copy of a reply could come with its start lost, so the
# message boxes got "2\". And the client asked its terminal's theme
# (CSI ? 996 n) with its other queries: over SSH the terminal's answer was lost
# with the seven bytes after it, the start of the pixel size reply, and the
# boxes got the rest, "4;2534t". The theme is asked alone now, once the other
# answers are in.
#
# The client runs in a pane of a second server, which answers it as its
# terminal. The late answers are put straight into the client's console input
# (win32-console-input.ps1), each case followed by a word, and the pane's
# program records every key it gets. escape-time is tmux's own, so a piece
# that waited only that long is typed.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$(mktemp -d)
# The server's own logs stay open until it has gone.
remove() { rm -rf "$OUT" 2>/dev/null; [ ! -e "$OUT" ]; }
trap '$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; wait; cd /; wait_until remove' 0 1 15
cd "$OUT" || exit 1
FAIL=0

fail() {
	echo "FAIL: $1"
	FAIL=1
}

CFG="$OUT/test.conf"
cat >"$CFG" <<EOF
option set -g default-shell "$(cygpath -m "$POWERSHELL_EXE")"
option set -g status off
# The outer server stands in for Windows Terminal, whose TERM is xterm-256color.
option set -g default-terminal xterm-256color
# A dark background, so the outer server answers the theme query.
option set -g tab-style bg=#101010
EOF

# The pane's program writes the code of each key it reads, so nothing a
# console or shell does with a key (an Escape clearing the line) hides one.
KEYS="$OUT/keys.txt"
cat >"$OUT/keys.ps1" <<EOF
while (\$true) {
	\$k = [Console]::ReadKey(\$true)
	[IO.File]::AppendAllText('$(cygpath -w "$KEYS")', [string][int]\$k.KeyChar + ' ')
}
EOF
# -vv writes every byte the server sends the client to tmux-out-<pid>.log.
$TMUX -vv -f "$CFG" session new -d -x80 -y24 \
    "& '$(cygpath -m "$POWERSHELL_EXE")' -NoProfile -ExecutionPolicy Bypass -File '$(cygpath -m "$OUT/keys.ps1")'" \
    </dev/null || exit 1
$OUTER -f "$CFG" session new -d -x80 -y24 -e TERM=xterm-256color \
    "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" </dev/null || exit 1

client_has() {
	[ -n "$($TMUX client list -F "$1" 2>/dev/null | tr -d '\r')" ]
}
attached() {
	client_has '#{client_name}'
}
wait_until attached || { echo "client never attached"; $OUTER pane capture -p; exit 1; }

# The first answers have been read: the version (XTVERSION) as the terminal's
# type and the pixel size as a cell size.
answered() {
	client_has '#{?client_termtype,1,}' &&
	    case "$(cell)" in [1-9]*x[1-9]*) ;; *) return 1 ;; esac
}
cell() {
	$TMUX client list -F '#{client_cell_width}x#{client_cell_height}' | tr -d '\r'
}
term() {
	$TMUX client list -F '#{client_termtype}|#{client_termfeatures}' | tr -d '\r'
}
WAIT_TIMEOUT=20 wait_until answered ||
    { echo "the terminal never answered: $(term) $(cell)"; exit 1; }

# The theme is asked after the other queries, and still answered.
dark() {
	[ "$($TMUX client list -F '#{client_theme}' | tr -d '\r')" = dark ]
}
if wait_until dark; then
	echo "PASS: the client learns its terminal's theme"
else
	fail "the client's theme is '$($TMUX client list -F '#{client_theme}' | tr -d '\r')'"
fi
# shellcheck disable=SC2012 # tmux names its logs without odd characters
LOG=$(ls tmux-out-*.log 2>/dev/null | head -1)
# at TEXT: the byte offset of the first ESC TEXT the server sent the client.
at() {
	grep -abo "$(printf '\033')$1" "$LOG" | head -1 | cut -d: -f1
}
THEME=$(at '\[?996n'); VERSION=$(at '\[>q'); SIZE=$(at '\[14t')
if [ -n "$THEME" ] && [ -n "$VERSION" ] && [ -n "$SIZE" ] &&
    [ "$THEME" -gt "$VERSION" ] && [ "$THEME" -gt "$SIZE" ]; then
	echo "PASS: the theme is asked after the pixel size and the version"
else
	fail "the theme was asked at byte '$THEME', the version at '$VERSION', the pixel size at '$SIZE'"
fi
CELL=$(cell)
TERMINAL=$(term)

E=$(printf '\033')
# The late answers reach the client as its terminal's input, byte for byte:
# put in its console's input, not through the pseudo-console's parser, which
# keeps an unfinished sequence back or drops it.
CLIENT_PID=$($TMUX client list -F '#{client_pid}' | tr -d '\r')
INPUT=$(cygpath -w "$HERE/win32-console-input.ps1")
server_pid() {
	$TMUX message show -p '#{pid}' 2>/dev/null | tr -d '\r'
}
hex() {
	printf '%s' "$1" | od -An -tx1 | tr -d ' \n'
}
# send TEXT: TEXT at once.
send() {
	"$POWERSHELL_EXE" -NoProfile -ExecutionPolicy Bypass -File "$INPUT" \
	    -ProcessId "$CLIENT_PID" -Hex "$(hex "$1")" ||
	    fail "could not send to the client's console"
}
# pieces WAITFOR PIECE...: each piece, the next only once the server's log
# says, by a line matching WAITFOR, that it has read the one before and waits
# for its rest. So each piece reaches tmux on its own, however slow the PC,
# with no time between them that tmux could be meant to wait out.
pieces() {
	_for=$1
	shift
	_hex=
	for _p in "$@"; do
		_hex="$_hex${_hex:+,}$(hex "$_p")"
	done
	"$POWERSHELL_EXE" -NoProfile -ExecutionPolicy Bypass -File "$INPUT" \
	    -ProcessId "$CLIENT_PID" -Hex "$_hex" \
	    -WaitLog "$(cygpath -w "$OUT/ordos-server-$(server_pid).log")" \
	    -WaitFor "$_for" || fail "tmux never waited for the rest of: $*"
}
REST='waiting for the rest of a reply'
# typed_only CASE [ESCAPE]: after CASE, the pane got the word and nothing
# before it (77 65 82 75 is MARK), but for an Escape if ESCAPE is given; the
# record starts again for the next case.
marked() {
	grep -q '77 65 82 75 $' "$KEYS" 2>/dev/null
}
typed_only() {
	send MARK
	if ! wait_until marked; then
		fail "$1: the word typed after the answers never arrived: $(cat "$KEYS" 2>/dev/null)"
	elif [ "$(cat "$KEYS")" = "77 65 82 75 " ]; then
		echo "PASS: $1 reach the pane as no keys"
	elif [ -n "$2" ] && [ "$(cat "$KEYS")" = "27 77 65 82 75 " ]; then
		echo "PASS: $1 reach the pane as no keys but Escape, its rest past the wait"
	else
		fail "$1: the pane got keys $(cat "$KEYS") before MARK"
	fi
	: >"$KEYS"
}

# Whole second answers: the pixel size and the version, each of another value
# than the first, and the primary and secondary device attributes. Nothing
# shows whether the console host has passed the first device attributes on
# yet, so the answers go twice: if the first of them is taken as the answer,
# the second is late. They name no features, so taking one changes nothing the
# client shows.
LATE="${E}[4;990;1990t$E""P>|late-terminal 9.9$E\\${E}[?1;2c${E}[>1;99;0c"
send "$LATE$LATE"
typed_only "whole second answers"

# The same answers in two pieces each, split where only a reply starts so.
# On the laptop the pieces came 15 to 83 ms apart, against escape-time's 10.
pieces "$REST" "${E}[4;990;" "1990t"
pieces "$REST" "$E""P>|late-ter" "minal 9.9$E\\"
pieces "$REST" "${E}[?1;" "2c"
pieces "$REST" "${E}[>1;9" "9;0c"
typed_only "second answers in pieces"

if [ "$(cell)" = "$CELL" ]; then
	echo "PASS: the client keeps the cell size of the first answer"
else
	fail "the cell was $CELL, now $(cell)"
fi
if [ "$(term)" = "$TERMINAL" ]; then
	echo "PASS: the client keeps the terminal type and features of the first answers"
else
	fail "was $TERMINAL, now $(term)"
fi

# A handover: the new server asks the terminal again, and what answers it, or
# a copy of an answer, comes in pieces or with its start lost. Each case comes
# with a whole reply first, as on the laptop: tmux watches for these while the
# terminal is answering.
PID0=$(server_pid)
handed_over() {
	_p=$(server_pid)
	[ -n "$_p" ] && [ "$_p" != "$PID0" ]
}
$TMUX upgrade-server "$(cygpath -w "$TEST_TMUX")" || fail "upgrade-server refused"
WAIT_TIMEOUT=30 wait_until handed_over ||
    { fail "the server never handed over: $($TMUX message show -p '#{upgrade_status}' 2>/dev/null)"; exit $FAIL; }
attached || { fail "the client was lost in the handover"; exit $FAIL; }
WAIT_TIMEOUT=20 wait_until answered || fail "the terminal never answered the new server"
# What the laptop's client read after a handover: a copy of the pixel size
# reply, then a copy of XTVERSION's with all but its last byte and ST gone.
send "${E}[4;1536;2560t""2$E\\"
typed_only "the handover and the end of a reply whose start was lost"
# The end of a copy of the pixel size reply, "0t" of "\033[4;1536;2560t".
send "${E}[4;990;1990t""0t"
typed_only "the end of a pixel size reply whose start was lost"

# Split after their second byte, where a key could start so too.
pieces "$REST" "${E}[4;990;1990t${E}[4" ";990;1990t"
pieces "$REST" "${E}[4;990;1990t$E""P" ">|late-terminal 9.9$E\\"
typed_only "answers in pieces split after their second byte"

# A reply's ESC alone, as on the laptop. It waits TTY_KEYS_ESCAPE_WAIT, 100 ms,
# for its rest, so the Escape key stays quick; if the rest comes later, the
# Escape goes on, but never the rest.
pieces 'waiting for what may follow Escape' "${E}[4;990;1990t$E" "P>|late-terminal 9.9$E\\"
typed_only "an answer split after its first byte" escape

exit $FAIL
