#!/bin/sh

# when we kill a session, processes running in it should be killed

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null
sleep 1

$TMUX -f/dev/null session new -d 'sleep 1000' || exit 1
P=$($TMUX message show -pt0:0.0 '#{pane_pid}')
$TMUX -f/dev/null session new -d || exit 1
sleep 1
$TMUX session kill -t0:
sleep 3
kill -0 $P 2>/dev/null && exit 1
$TMUX ordos end 2>/dev/null

exit 0
