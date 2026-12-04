#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null
TMUX2="$TEST_TMUX -Ltest2"
$TMUX2 ordos end 2>/dev/null

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

$TMUX2 -f/dev/null session new -d || exit 1
$TMUX2 option set -as terminal-overrides ',*:am@' || exit 1
$TMUX2 option set -g status-right 'RRR' || exit 1
$TMUX2 option set -g status-left 'LLL' || exit 1
$TMUX2 option set -g tab-status-current-format 'WWW' || exit 1
$TMUX2 option set -g status-position bottom || exit 1
$TMUX2 option set -g status-justify left || exit 1
$TMUX -f/dev/null session new -x20 -y2 -d "$TMUX2 session attach" || exit 1
sleep 1
$TMUX pane capture -p|tail -1 >$TMP || exit 1
$TMUX ordos end 2>/dev/null
$TMUX2 ordos end 2>/dev/null
cat <<EOF|cmp -s $TMP - || exit 1
LLLWWW           RR
EOF

exit 0
