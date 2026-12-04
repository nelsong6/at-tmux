#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

# gone PID: wait for the server PID to have exited, so the next start doesn't
# reach a server that is still exiting and drops it ("server exited
# unexpectedly"); fails after 10 s.
gone() {
	n=0
	while kill -0 "$1" 2>/dev/null; do
		n=$((n + 1))
		[ $n -gt 100 ] && return 1
		sleep 0.1
	done
	return 0
}

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

cat <<EOF >$TMP
session new -sfoo -nfoo0; tab new -nfoo1; tab new -nfoo2
session new -sbar -nbar0; tab new -nbar1; tab new -nbar2
EOF
$TMUX -f$TMP start-server </dev/null || exit 1
sleep 1
$TMUX tab list -aF '#{session_name},#{tab_name}'|sort >$TMP || exit 1
PID=$($TMUX message show -p '#{pid}') || exit 1
$TMUX ordos end 2>/dev/null
gone $PID || exit 1
cat <<EOF|cmp -s $TMP - || exit 1
bar,bar0
bar,bar1
bar,bar2
foo,foo0
foo,foo1
foo,foo2
EOF

cat <<EOF >$TMP
session new -sfoo -nfoo0
tab new -nfoo1
tab new -nfoo2
session new -sbar -nbar0
tab new -nbar1
tab new -nbar2
EOF
$TMUX -f$TMP start-server </dev/null || exit 1
sleep 1
$TMUX tab list -aF '#{session_name},#{tab_name}'|sort >$TMP || exit 1
PID=$($TMUX message show -p '#{pid}') || exit 1
$TMUX ordos end 2>/dev/null
gone $PID || exit 1
cat <<EOF|cmp -s $TMP - || exit 1
bar,bar0
bar,bar1
bar,bar2
foo,foo0
foo,foo1
foo,foo2
EOF

exit 0
