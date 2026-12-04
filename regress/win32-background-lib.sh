# shellcheck shell=sh
# Sourced by the win32-background tests (ATT-43, docs/at-protocol.md), each a
# concern of its own so a failure names its step: win32-background.sh (dealing
# and switching), win32-background-upgrade.sh (upgrade-server) and
# win32-background-restore.sh (the session set). It starts a server whose client
# runs in a pane of a second server; the test plays the terminal by answering
# the client's hello and sending its effects, and reads what the client was sent
# from tmux's -vv output log.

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

OUT=$(mktemp -d)
remove() { rm -rf "$OUT" 2>/dev/null; [ ! -e "$OUT" ]; }
# The pseudo-consoles beside this test's tmux.exe, ended once its servers are:
# one sometimes outlived its killed server past win32-run.sh's check, failing
# the test at random (TMUX-265). Consoles going with their panes is
# win32-pty-close.sh's to test, not these.
end_consoles() {
	powershell.exe -NoProfile -Command "
		Get-CimInstance Win32_Process -Filter \"Name='OpenConsole.exe'\" |
		    Where-Object { \$_.ExecutablePath -like '$(cygpath -aw "$(dirname "$TEST_TMUX")")\\*' } |
		    ForEach-Object { Stop-Process -Id \$_.ProcessId -Force -ErrorAction SilentlyContinue }"
}
trap '$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; end_consoles; cd /; wait_until remove' 0 1 15
cd "$OUT" || exit 1
# shellcheck disable=SC2034 # read by the tests that source this file
EXE=$(cygpath -w "$TEST_TMUX")
# shellcheck disable=SC2034 # read by the tests that source this file
T=$(printf '\t')

fail() {
	echo "FAIL: $*"
	echo "--- the windows:"
	$TMUX tab list -a -F '#{session_name}:#{tab_index} #{tab_id} [#{@ambience-effect}]' 2>&1
	echo "--- the server log's at-protocol lines:"
	# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
	grep -a -E 'at-protocol|: background|dealt effect|the terminal (draws|sent)' \
	    "$(ls -t ordos-server-*.log 2>/dev/null | head -1)" | tail -20 | cut -c1-200
	exit 1
}

PS="$(cygpath -m "$POWERSHELL_EXE")"
cat >outer.conf <<EOF
option set -g default-shell "$PS"
option set -g status off
option set -g tab-size manual
option set -g default-terminal xterm-256color
EOF
# The test's own panes run cmd, as the other tests that make and end panes do
# (win32-restore-set.sh): one ended while PowerShell was still starting kept
# its console running past the test on CI's slower runner.
cat >test.conf <<EOF
option set -g default-shell '$COMSPEC'
option set -g status off
EOF

$TMUX -vv -f test.conf session new -d -s main -x60 -y20 </dev/null || exit 1
$OUTER -f outer.conf session new -d -x60 -y20 "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" \
    </dev/null || exit 1
attached() { [ -n "$($TMUX client list 2>/dev/null)" ]; }
wait_until attached || fail "client never attached"

# The newest output log: upgrade-server starts another.
# shellcheck disable=SC2012 # the newest log by time; tmux names its logs without odd characters
log() { ls -t tmux-out-*.log 2>/dev/null | head -1; }
[ -n "$(log)" ] || fail "no output log"
ESC=$(printf '\033')

# from: where the log is now; sent: what the client was sent since.
from() { LOG=$(log); BEFORE=$(wc -c <"$LOG"); }
sent() { tail -c +"$((BEFORE + 1))" "$LOG" >sent.txt; }

# backgrounds: the effect of every background message (kind 6, a length byte
# and the name) sent since from, one a line, "-" for none.
backgrounds() {
	sent
	LC_ALL=C grep -a -o "${ESC}_at;[A-Za-z0-9+/=]*" sent.txt | cut -c6- |
	    while read -r _b; do
		printf '%s' "$_b" | base64 -d >msg.bin 2>/dev/null || continue
		[ "$(head -c1 msg.bin | od -An -tu1 | tr -d ' ')" = 6 ] || continue
		_e=$(tail -c +3 msg.bin)
		echo "${_e:--}"
	done
}
last_is() { [ "$(backgrounds | tail -1)" = "$1" ]; }
# expect EFFECT WHAT: the client was last told EFFECT ("-" for none).
expect() {
	wait_until last_is "$1" ||
	    fail "$2: the client was last told '$(backgrounds | tail -1)', want '$1'"
}

effect() { $TMUX option show -wv -t "$1" @ambience-effect 2>/dev/null | tr -d '\r'; }
current() { effect "$($TMUX message show -p '#{tab_id}' | tr -d '\r')"; }
dealt() { [ -n "$(effect "$1")" ]; }
current_dealt() { [ -n "$(current)" ]; }
# told_current WHAT: the last background the client was told, since this
# server's log began (it is sent only when it changes), is its window's effect.
told_current() {
	_was=$BEFORE
	LOG=$(log)
	BEFORE=0
	wait_until last_is "$(current)" ||
	    fail "$1: the client was last told '$(backgrounds | tail -1)', want '$(current)'"
	BEFORE=$_was
}
# The number of windows with each effect, "EFFECT COUNT" a line.
uses() {
	$TMUX tab list -a -F '#{@ambience-effect}' | tr -d '\r' | sort | uniq -c |
	    awk '{ print $2, $1 }'
}
# balanced: every effect is used, and none more than once past any other.
balanced() {
	[ "$(uses | grep -c -v '^ ')" = 3 ] || return 1
	_min=$(uses | awk '{ print $2 }' | sort -n | head -1)
	_max=$(uses | awk '{ print $2 }' | sort -n | tail -1)
	[ $((_max - _min)) -le 1 ]
}
effects_of() { $TMUX tab list -F '#{tab_id}=#{@ambience-effect}' | tr -d '\r'; }

# hello VERSION: the APC string a terminal answers with, as hex for send-keys -H.
V=$($TMUX message show -p '#{at_protocol_version}' | tr -d '\r')
[ -n "$V" ] || fail "no at_protocol_version format"
hello() {
	# shellcheck disable=SC1003,SC2059 # the string ends in a backslash on purpose; builds an octal escape for printf to decode
	printf '\033_at;%s\033\\' "$(printf '\001%s%s' "$(printf "\\$(printf '%03o' ${#1})")" "$1" | base64 -w0)" |
	    od -An -tx1 | tr -d '\n'
}
# effects NAME...: the terminal's list of effects (kind 7, the count and the
# names' length as four bytes little-endian, each name ended by '\0'), as hex.
# shellcheck disable=SC2059 # builds an octal escape for printf to decode
octal() { printf "\\$(printf '%03o' $(($1 & 255)))"; }
u32() { octal "$1"; octal $(($1 >> 8)); octal $(($1 >> 16)); octal $(($1 >> 24)); }
effects() {
	_len=0
	for _n in "$@"; do _len=$((_len + ${#_n} + 1)); done
	# shellcheck disable=SC1003 # the string ends in a backslash on purpose
	printf '\033_at;%s\033\\' "$({ printf '\007'; u32 $#; u32 $_len; for _n in "$@"; do printf '%s\000' "$_n"; done; } | base64 -w0)" |
	    od -An -tx1 | tr -d '\n'
}

# speak: the terminal says hello and sends its effects, and the window shown
# is dealt one (FIRST).
speak() {
	from
	# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
	$OUTER pane send-keys -t 0 -H $(hello "$V")
	# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
	$OUTER pane send-keys -t 0 -H $(effects aurora rain snow)
	wait_until current_dealt || fail "the window shown was dealt nothing"
	FIRST=$(current)
	expect "$FIRST" "the effects arrived"
}

# windows N: N more windows, each dealt as it is shown, then the first shown.
windows() {
	for _i in $(seq "$1"); do
		$TMUX tab new || fail "new-window"
		wait_until current_dealt || fail "a new window was dealt nothing"
	done
	$TMUX tab select -t :1
	told_current "back to the first window"
}
