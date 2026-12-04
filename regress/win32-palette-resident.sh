#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# display-palette -S and start-program -S (resident.c, FZTA-25): a program that
# stays running draws each palette, so none starts for it. win32-resident-menu.ps1
# stands in for fzt-automate --serve, keeping what it is sent in $OUT. One
# process takes every palette: its arguments, the rows, keys (Escape as
# CSI 27 u), resizes and tmux closing it reach it, what it draws shows in the
# popup, and its pick runs. A program that ends takes its palette with it,
# saying so, and the next palette starts another. (A new build's copy replacing
# it is the move's: tests/window.rs move_starts_a_resident_from_the_new_build.)
# display-picker gives the
# same program a script's piped rows and folder, and prints its pick. The
# client runs in a pane of a second server, whose copy shows what it drew.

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

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; rm -rf $OUT" 0 1 15

PS="$(cygpath -m "$POWERSHELL_EXE")"
# The program tmux keeps running, with --serve after its own arguments.
printf '@"%s" -NoProfile -ExecutionPolicy Bypass -File "%s" %%*\r\n' \
    "$(cygpath -w "$POWERSHELL_EXE")" \
    "$(cygpath -wa "$(dirname "$0")/win32-resident-menu.ps1")" >"$OUT/menu.cmd"
MENU="$(cygpath -m "$OUT/menu.cmd")"

cat >"$OUT/test.conf" <<EOF
option set -g default-shell "$PS"
option set -g status off
option set -s escape-time 0
environment set -g RESIDENT_DIR "$(cygpath -m "$OUT")"
key bind -N 'Mark the window' M tab rename marked
key bind -n F8 palette open -S -b none -w 100% -h 100% "$MENU" alpha "two words"
EOF
$TMUX -f "$(cygpath -m "$OUT/test.conf")" session new -d -x80 -y20 -n first \
    </dev/null || exit 1
cat >"$OUT/outer.conf" <<EOF
option set -g default-shell "$PS"
option set -g status off
EOF
$OUTER -f "$(cygpath -m "$OUT/outer.conf")" session new -d -x80 -y20 \
    "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" </dev/null || exit 1

attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; $OUTER pane capture -p; exit 1; }

FAILED=0
fail() {
	echo "FAIL: $*"
	FAILED=1
}

drawn() {
	$OUTER pane capture -p 2>/dev/null | tr -d '\r'
}
shows() {
	drawn | grep -qF "$1"
}
shows_not() {
	! shows "$1"
}
exists() {
	[ -e "$OUT/$1" ]
}
starts() {
	[ -e "$OUT/starts" ] && tr -d '\r' <"$OUT/starts" | grep -c .
}
starts_are() {
	[ "$(starts)" = "$1" ]
}
pid_of() {
	tr -d '\r\n' <"$OUT/pid-$1"
}
window_name() {
	$TMUX message show -p '#{tab_name}' 2>/dev/null | tr -d '\r'
}
name_is() {
	[ "$(window_name)" = "$1" ]
}
# palette N: open the palette and wait for menu N to draw.
palette() {
	$OUTER pane send-keys F8
	if ! wait_until exists "open-$1" || ! wait_until shows "menu $1 alpha two words"; then
		fail "palette $1 never drew"
		drawn
		exit 1
	fi
}
closed() {
	shows_not "menu $1 "
}

# start-program -S starts it with no palette open, once.
$TMUX role start -S "$MENU" || fail "start-program -S failed"
$TMUX role start -S "$MENU" || fail "a second start-program -S failed"
wait_until starts_are 1 || fail "start-program -S started $(starts) programs, not 1"
FIRST=$(tr -d '\r' <"$OUT/starts" | head -1)

# A palette's arguments and rows reach the running program, and it draws.
palette 1
[ "$(pid_of 1)" = "$FIRST" ] || fail "palette 1 ran in $(pid_of 1), not $FIRST"
[ "$(tr -d '\r' <"$OUT/open-1" | head -2 | tr '\n' '|')" = "alpha|two words|" ] ||
	fail "arguments were $(head -2 "$OUT/open-1" | tr '\n' '|')"
grep -q "Mark the window" "$OUT/open-1" || fail "the rows had no binding"
[ "$(tr -d '\r' <"$OUT/size-1")" = "80 20" ] || fail "palette 1 was $(cat "$OUT/size-1")"

# Keys reach it and it draws again; Escape goes as CSI 27 u and cancels.
$OUTER pane send-keys x y
wait_until shows "got xy" || fail "keys never drew: $(drawn)"
$OUTER pane send-keys Escape
wait_until closed 1 || fail "Escape left the palette open"
tail -1 "$OUT/input-1" | tr -d '\r' | grep -qx 1b5b323775 ||
	fail "Escape went as $(tail -1 "$OUT/input-1")"
name_is first || fail "a cancel ran something: window is $(window_name)"

# Enter picks a row, which runs once the popup closes, in the same process.
printf 'Mark the window\n' >"$OUT/pick"
palette 2
$OUTER pane send-keys Enter
wait_until name_is marked || fail "the pick didn't run: window is $(window_name)"
wait_until closed 2 || fail "the palette stayed open after its pick"
[ "$(pid_of 2)" = "$FIRST" ] || fail "palette 2 ran in $(pid_of 2), not $FIRST"
starts_are 1 || fail "$(starts) programs started for two palettes"

# A smaller terminal shrinks the open palette, which is told its size, and
# tmux closing it is sent.
palette 3
$OUTER tab resize -x 70 -y 16
resized() {
	[ "$(tr -d '\r' <"$OUT/size-3")" = "70 16" ]
}
wait_until resized || fail "palette 3 is $(cat "$OUT/size-3"), not 70 16"
$TMUX popup open -C
wait_until exists closed-3 || fail "closing the popup wasn't sent"
wait_until closed 3 || fail "palette 3 still shows"

# The program ending ends its palette, saying so, until a key; the next
# palette has another program.
palette 4
$OUTER pane send-keys '!'
wait_until shows "The menu's program ended (3)" || fail "the end wasn't shown: $(drawn)"
$OUTER pane send-keys Space
wait_until closed 4 || fail "the failed palette stayed after a key"
palette 5
SECOND=$(pid_of 5)
[ "$SECOND" != "$FIRST" ] || fail "palette 5 ran in the program that ended"
starts_are 2 || fail "$(starts) programs started, not 2"
$OUTER pane send-keys Escape
wait_until closed 5 || fail "palette 5 stayed open"

# display-picker: a script's rows piped in reach the same program as a
# picker's, with the script's folder; its pick is the script's output and its
# status the exit code.
# picker N KEY: pipe two rows into display-picker, wait for menu N to draw,
# press KEY and wait for the command to end.
picker() {
	rm -f "$OUT/picked" "$OUT/picked-code"
	(printf 'one\ntwo\n' | $TMUX picker open -b none -w 100% -h 100% \
	    "$MENU" pick --title Which >"$OUT/picked"; echo $? >"$OUT/picked-code") &
	if ! wait_until exists "open-$1" || ! wait_until shows "menu $1 pick --title Which"; then
		fail "picker $1 never drew"
		drawn
		exit 1
	fi
	$OUTER pane send-keys "$2"
	wait_until exists picked-code || fail "display-picker never ended after $2"
}
picker 6 Enter
[ "$(tr -d '\r' <"$OUT/open-6" | head -3 | tr '\n' '|')" = "pick|--title|Which|" ] ||
	fail "picker arguments were $(head -3 "$OUT/open-6" | tr '\n' '|')"
grep -qx one "$OUT/open-6" && grep -qx two "$OUT/open-6" || fail "the piped rows didn't arrive"
[ "$(tr -d '\r' <"$OUT/dir-6" | tr '\' '/' | sed 's|.*/||')" = "$(basename "$PWD")" ] ||
	fail "picker ran for $(cat "$OUT/dir-6"), not $PWD"
[ "$(tr -d '\r' <"$OUT/picked")" = "one" ] || fail "display-picker printed $(cat "$OUT/picked")"
[ "$(cat "$OUT/picked-code")" = 0 ] || fail "display-picker exited $(cat "$OUT/picked-code")"
wait_until closed 6 || fail "picker 6 stayed open"
picker 7 Escape
[ "$(cat "$OUT/picked-code")" = 130 ] || fail "a cancelled picker exited $(cat "$OUT/picked-code")"
[ ! -s "$OUT/picked" ] || fail "a cancelled picker printed $(cat "$OUT/picked")"
[ "$(pid_of 7)" = "$SECOND" ] || fail "picker 7 ran in $(pid_of 7), not $SECOND"

$OUTER ordos end 2>/dev/null
$TMUX ordos end 2>/dev/null

[ "$FAILED" -eq 0 ] || exit 1
echo "ALL RESIDENT PALETTE TESTS PASSED"
exit 0
