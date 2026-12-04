#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

$TMUX -f/dev/null session new -d -x200 -y200 || exit 1
$TMUX -f/dev/null pane split || exit 1
sleep 1
cat <<EOF|$TMUX -C session attach >$TMP
client refresh -C 200x200
pane select -t%0
pane split
tab new
pane split
pane select -t%0
pane kill -t%1
pane swap -t%2 -s%3
tab new
pane split
pane split
layout select tiled
tab kill
EOF
sleep 1
$TMUX session has || exit 1
$TMUX pane list -aF '#{pane_id} #{tab_layout}' >$TMP || exit 1
cat <<EOF|cmp -s $TMP - || exit 1
%0 f5ab,200x200,0,0[200x50,0,0,0,200x149,0,51,3]
%3 f5ab,200x200,0,0[200x50,0,0,0,200x149,0,51,3]
%2 dcbd,200x200,0,0[200x100,0,0,2,200x99,0,101,4]
%4 dcbd,200x200,0,0[200x100,0,0,2,200x99,0,101,4]
EOF
$TMUX ordos end 2>/dev/null

exit 0
