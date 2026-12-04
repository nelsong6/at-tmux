#!/bin/sh

# 971
# has-session should return 1 on error

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

$TMUX -f/dev/null session has -tfoo </dev/null 2>/dev/null && exit 1
$TMUX -f/dev/null start-server\; session has -tfoo </dev/null 2>/dev/null && exit 1
$TMUX -f/dev/null session new -d\; session has -tfoo </dev/null 2>/dev/null && exit 1
$TMUX -f/dev/null session new -dsfoo\; session has -tfoo </dev/null 2>/dev/null || exit 1
$TMUX ordos end 2>/dev/null

exit 0
