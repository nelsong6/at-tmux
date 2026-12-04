#!/bin/sh

# Backgrounds (ATT-43) across upgrade-server: every window keeps the effect it
# was dealt, the client says hello to the new server and is told its window's
# effect, and a list the terminal sends before that hello counts.

. "$(dirname "$0")/win32-background-lib.sh"

speak
windows 2
DEALT=$(effects_of)

PID=$($TMUX message show -p '#{pid}' | tr -d '\r')
$TMUX upgrade-server "$EXE" || fail "upgrade-server refused"
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
upgraded() {
	_p=$($TMUX message show -p '#{pid}' 2>/dev/null | tr -d '\r')
	[ -n "$_p" ] && [ "$_p" != "$PID" ] && [ "$(log)" != "$LOG" ]
}
wait_until upgraded || fail "the server was never upgraded: $($TMUX message show -p '#{server_upgrade}')"
[ "$(effects_of)" = "$DEALT" ] ||
    fail "upgrade-server lost the effects: $(effects_of | tr '\n' ' ')"

# The list may come before the hello: the new server is sent it first, and a
# window made after the hello is dealt from it.
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(effects aurora rain snow)
from
# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
$OUTER pane send-keys -t 0 -H $(hello "$V")
expect "$FIRST" "after upgrade-server"
$TMUX tab new || fail "new-window after upgrade-server"
wait_until current_dealt || fail "a list sent before the hello was dropped"

echo "PASS: backgrounds across upgrade-server"
exit 0
