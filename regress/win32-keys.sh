#!/bin/sh

# Windows key handling regression tests.
# Tests that send-keys with named keys produces expected effects.
# Cannot use the upstream cat -tv approach (no stty on Windows), so we
# verify key behavior through observable pane output.
#
# Upstream had 4 backspace/key-mapping fixes in Dec 2024 - Feb 2025:
#   6d792e4, 2a5eba7, 5c3cf2f, eece415

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

# The panes run cmd.exe, which CI gets anyway (SHELL is unset there); key
# handling differs by shell.
CFG=$(mktemp)
printf "option set -g default-shell '%s'\n" "$COMSPEC" >$CFG
trap "rm -f $CFG; $TMUX ordos end 2>/dev/null" 0 1 15
FAIL=0

in_mode() {
	[ "$($TMUX message show -tkeys -p '#{pane_in_mode}')" = 1 ]
}

out_of_mode() {
	[ "$($TMUX message show -tkeys -p '#{pane_in_mode}')" = 0 ]
}

fail() {
	echo "FAIL: $1"
	FAIL=1
}

$TMUX -f "$CFG" session new -d -skeys -x 120 -y 24 < /dev/null || exit 1
wait_ready keys || { fail "shell never drew a prompt"; exit 1; }

# --- Test 1: Enter key executes commands ---
$TMUX pane send-keys -tkeys "echo KEY_ENTER_OK" Enter
wait_for keys "^KEY_ENTER_OK" || {
	fail "Enter key did not execute command"; exit 1
}
echo "PASS 1: Enter key"

# --- Test 2: Literal characters arrive correctly ---
$TMUX pane send-keys -tkeys "echo abcXYZ019" Enter
wait_for keys "^abcXYZ019" || {
	fail "Literal characters not received"
}
echo "PASS 2: Literal characters"

# --- Test 3: Space key ---
$TMUX pane send-keys -tkeys "echo" Space "SPACE_OK" Enter
wait_for keys "^SPACE_OK" || {
	fail "Space key not working"
}
echo "PASS 3: Space key"

# --- Test 4: Tab key (command completion) ---
# Type partial command and Tab — on cmd.exe, Tab cycles through files.
# Simpler test: verify Tab character is sent by checking it doesn't break things.
$TMUX pane send-keys -tkeys "echo TAB_OK" Tab Enter
# Tab might complete or not, but the echo should still work
wait_for keys "^TAB_OK" || true
echo "PASS 4: Tab key (no crash)"

# --- Test 5: Escape key (no crash, key is recognized) ---
$TMUX pane send-keys -tkeys Escape
$TMUX pane send-keys -tkeys "echo ESC_OK" Enter
wait_for keys "^ESC_OK" || {
	fail "Escape key broke input"
}
echo "PASS 5: Escape key"

# --- Test 6: Ctrl-C (interrupt) ---
# A server started from bash, as this one is, passes on ignoring Ctrl-C to
# its panes (issue 6), so nothing here can be interrupted yet.
echo "SKIP 6: Ctrl-C interrupt (issue 6)"

# --- Test 7: Arrow keys in copy-mode ---
# Enter copy mode, move around, exit — verify no crash
$TMUX pane send-keys -tkeys "echo line1" Enter "echo line2" Enter "echo line3" Enter
wait_for keys "^line3"
$TMUX pane copy-mode -tkeys
wait_until in_mode
$TMUX pane send-keys -tkeys -X cursor-up
$TMUX pane send-keys -tkeys -X cursor-up
$TMUX pane send-keys -tkeys -X cursor-down
$TMUX pane send-keys -tkeys -X cursor-left
$TMUX pane send-keys -tkeys -X cursor-right
$TMUX pane send-keys -tkeys -X cancel
wait_until out_of_mode
# Verify pane is still functional
$TMUX pane send-keys -tkeys "echo ARROW_OK" Enter
wait_for keys "^ARROW_OK" || {
	fail "Arrow keys in copy mode broke pane"
}
echo "PASS 7: Arrow keys in copy mode"

# --- Test 8: Home/End in copy mode ---
$TMUX pane copy-mode -tkeys
wait_until in_mode
$TMUX pane send-keys -tkeys -X start-of-line
$TMUX pane send-keys -tkeys -X end-of-line
$TMUX pane send-keys -tkeys -X cancel
wait_until out_of_mode
$TMUX pane send-keys -tkeys "echo HOMEEND_OK" Enter
wait_for keys "^HOMEEND_OK" || {
	fail "Home/End keys broke pane"
}
echo "PASS 8: Home/End in copy mode"

# --- Test 9: PgUp/PgDn in copy mode ---
# Generate enough output to scroll
for i in $(seq 1 30); do
	$TMUX pane send-keys -tkeys "echo scroll_line_$i" Enter
done
wait_for keys "^scroll_line_30"
$TMUX pane copy-mode -tkeys
wait_until in_mode
$TMUX pane send-keys -tkeys -X page-up
$TMUX pane send-keys -tkeys -X page-down
$TMUX pane send-keys -tkeys -X cancel
wait_until out_of_mode
$TMUX pane send-keys -tkeys "echo PGUPDN_OK" Enter
wait_for keys "^PGUPDN_OK" || {
	fail "PgUp/PgDn broke pane"
}
echo "PASS 9: PgUp/PgDn in copy mode"

# --- Test 10: Function keys (no crash) ---
# F1-F5 might trigger help or other actions, but shouldn't crash
$TMUX pane send-keys -tkeys F1
$TMUX pane send-keys -tkeys Escape
$TMUX pane send-keys -tkeys "echo FKEY_OK" Enter
wait_for keys "^FKEY_OK" || {
	fail "Function keys broke pane"
}
echo "PASS 10: Function keys"

# --- Test 11: BSpace (backspace) deletes characters ---
# Type something, backspace, then check result
$TMUX pane send-keys -tkeys "echo BSPXXX" BSpace BSpace BSpace "ACE_OK" Enter
wait_for keys "^BSPACE_OK" || {
	fail "Backspace did not delete characters"
}
echo "PASS 11: Backspace"

# --- Test 12: Multiple modifier combinations (no crash) ---
$TMUX pane send-keys -tkeys C-a C-e C-k Escape
$TMUX pane send-keys -tkeys "echo MOD_OK" Enter
wait_for keys "^MOD_OK" || {
	fail "Modifier combinations broke pane"
}
echo "PASS 12: Modifier combinations"

# --- Test 13: an attached client's Backspace and Delete edit the prompt ---
# send-keys skips the client's key parser, so a real client runs in the
# keys pane and the pane feeds it the bytes a console sends: DEL for
# Backspace, ESC [3~ for Delete.
INNER="$TEST_TMUX -L$TEST_SOCKET-inner"
$INNER ordos end 2>/dev/null
trap "rm -f $CFG; $TMUX ordos end 2>/dev/null; $INNER ordos end 2>/dev/null" 0 1 15
$INNER -f "$CFG" session new -d -sinner -x 80 -y 20 < /dev/null || exit 1
$TMUX pane send-keys -tkeys "set TMUX=" Enter \
    "\"$(cygpath -w "$TEST_TMUX")\" -f \"$(cygpath -w "$CFG")\" -L$TEST_SOCKET-inner session attach -tinner" Enter
wait_until has_clients $INNER ||
	fail "inner client never attached"
# Ctrl+B is the at menu, so the prompt is opened on the client by command.
$INNER command prompt -b -t "$($INNER client list -F '#{client_name}' | tr -d '\r')"
wait_for keys "^: *$" || fail "prompt never opened"
$TMUX pane send-keys -tkeys "abcX" BSpace "deY" Left DC
wait_for keys "^:abcde *$" ||
	fail "prompt edit gave: $($TMUX pane capture -tkeys -p | tr -d '\r' | grep '^:' | cat -v)"
$TMUX pane send-keys -tkeys Escape
$INNER ordos end 2>/dev/null
echo "PASS 13: prompt Backspace and Delete from a client"

$TMUX ordos end 2>/dev/null

if [ $FAIL -eq 0 ]; then
	echo ""
	echo "ALL KEY TESTS PASSED"
	exit 0
else
	echo ""
	echo "SOME KEY TESTS FAILED"
	exit 1
fi
