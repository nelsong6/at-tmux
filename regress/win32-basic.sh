#!/bin/sh

# Windows-specific basic functionality tests.
# Tests ConPTY spawn, I/O, split windows, pane exit cleanup, session size,
# /dev/null config translation, Unix -S path warning, and default-shell guard.
# Must be run on Windows (Git Bash or similar).

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null

OUT=$(mktemp)
trap "rm -f $OUT; $TMUX ordos end 2>/dev/null" 0 1 15

# On Windows, -f/dev/null doesn't work (native exe can't open Unix path).
# Use NUL instead.
FNULL="-fNUL"

# 1. Session lifecycle: new, ls, kill-session
$TMUX $FNULL session new -d -sfoo < /dev/null || exit 1
$TMUX session list -F '#{session_name}' | tr -d '\r' >$OUT
printf "foo\n" | cmp -s $OUT - || exit 1
$TMUX session kill -tfoo
$TMUX ordos end 2>/dev/null
wait_gone

# 2. Send-keys + capture-pane
$TMUX $FNULL session new -d -sio < /dev/null || exit 1
wait_ready io || exit 1
$TMUX pane send-keys -tio "echo TMUX_TEST_OK" Enter
wait_for io "^TMUX_TEST_OK" || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 3. Split-window + list-panes
$TMUX $FNULL session new -d -ssplit < /dev/null || exit 1
$TMUX pane split -tsplit || exit 1
COUNT=$($TMUX pane list -tsplit | wc -l)
[ "$COUNT" -eq 2 ] || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 4. Pane exit cleanup (tests server_destroy_pane ConPTY path)
$TMUX $FNULL session new -d -sexit < /dev/null || exit 1
$TMUX pane split -texit || exit 1
wait_ready exit:^.1 || exit 1
# Kill the second pane by sending exit
$TMUX pane send-keys -texit:^.1 "exit" Enter
wait_panes exit 1
COUNT=$($TMUX pane list -texit | wc -l)
[ "$COUNT" -eq 1 ] || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 5. Detached session size with explicit dimensions
$TMUX $FNULL session new -d -x 120 -y 40 < /dev/null || exit 1
$TMUX session list -F "#{tab_width} #{tab_height}" | tr -d '\r' >$OUT
printf "120 40\n" | cmp -s $OUT - || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 6. -f /dev/null translation: should work identically to -fNUL
$TMUX -f /dev/null session new -d -snull < /dev/null || exit 1
$TMUX session list -F '#{session_name}' | tr -d '\r' >$OUT
printf "null\n" | cmp -s $OUT - || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 7. -S with Unix path: should work as IPC label and emit warning
# MSYS_NO_PATHCONV prevents Git Bash from translating /tmp to C:/...
WARN=$(MSYS_NO_PATHCONV=1 $TEST_TMUX -S /tmp/unix-test-sock -fNUL session new -d -sunix 2>&1)
echo "$WARN" | grep -qi "unix" || exit 1
MSYS_NO_PATHCONV=1 $TEST_TMUX -S /tmp/unix-test-sock session list -F '#{session_name}' | tr -d '\r' >$OUT
printf "unix\n" | cmp -s $OUT - || exit 1
MSYS_NO_PATHCONV=1 $TEST_TMUX -S /tmp/unix-test-sock ordos end 2>/dev/null
wait_gone

# 8. default-shell guard: Unix shell path falls back to cmd.exe
CFG=$(mktemp)
printf 'option set -g default-shell /bin/bash\n' >$CFG
$TMUX -f "$CFG" session new -d -sshell < /dev/null || exit 1
# Pane should still be alive (cmd.exe fallback worked)
wait_ready shell || exit 1
COUNT=$($TMUX pane list -tshell | wc -l)
[ "$COUNT" -eq 1 ] || exit 1
$TMUX ordos end 2>/dev/null
rm -f "$CFG"
wait_gone

# 9. respawn-pane -k replaces a running pane's process and keeps the server
# (it used to leave the old ConPTY running and take the server down)
$TMUX $FNULL session new -d -srespawn < /dev/null || exit 1
wait_ready respawn || exit 1
OLD=$($TMUX message show -p -trespawn '#{pane_pid}' | tr -d '\r')
$TMUX pane respawn -k -trespawn || exit 1
wait_until pane_ready respawn || exit 1
NEW=$($TMUX message show -p -trespawn '#{pane_pid}' | tr -d '\r')
[ -n "$NEW" ] && [ "$NEW" != "$OLD" ] || exit 1
$TMUX pane send-keys -trespawn "echo RESPAWN_OK" Enter
wait_for respawn "^RESPAWN_OK" || exit 1
$TMUX ordos end 2>/dev/null
wait_gone

# 10. A command whose old name an alias takes prints by its noun and verb, so a
# binding's command (run again as text by command-prompt and menus) is still
# the command, not the alias.
$TMUX $FNULL session new -d -sa -nold < /dev/null || exit 1
$TMUX key bind -T test x tab rename -t a:old renamed || exit 1
$TMUX option set -s command-alias[199] 'rename-window=message show alias' || exit 1
LINE=$($TMUX key list -T test x | tr -d '\r')
case "$LINE" in
*" x "*"tab rename -t a:old renamed") ;;
*) echo "binding printed as: $LINE"; exit 1 ;;
esac
$TMUX tab rename -t a:old renamed || exit 1
$TMUX tab list -ta -F '#{tab_name}' | tr -d '\r' | grep -qx renamed || exit 1
$TMUX ordos end 2>/dev/null

exit 0
