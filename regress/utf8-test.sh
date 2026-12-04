#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15
$TMUX ordos end 2>/dev/null

# The pane's program waits on a channel once it has printed the file, and the
# test lets it go only when the file's last line is on the screen: a program
# that ends as soon as it has written can lose the end of its output, which
# tmux hasn't read yet, so the capture stopped at a different line each run.
$TMUX -f/dev/null \
	  option set -g remain-on-exit on \; \
	  option set -g remain-on-exit-format '' \; \
      session new -d -- sh -c "cat UTF-8-test.txt; $TMUX channel wait drawn"
tries=100
until $TMUX pane capture -p | grep -q '^THE END'; do
	tries=$((tries - 1))
	[ $tries -gt 0 ] || exit 1
	sleep 0.1
done
$TMUX channel signal drawn
tries=100
until [ "$($TMUX message show -p '#{pane_dead}')" = 1 ]; do
	tries=$((tries - 1))
	[ $tries -gt 0 ] || exit 1
	sleep 0.1
done
$TMUX pane capture -pCeJS- >$TMP
$TMUX ordos end

cmp -s $TMP utf8-test.result || exit 1
exit 0
