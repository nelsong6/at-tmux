#!/bin/sh

# 947
# size in control mode should change after refresh-client -C, and -x and -y
# should work without -d for control clients

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
# Each part has a server of its own: kill-server returns before its server
# has gone, so a part reusing the name could reach the exiting one ("server
# exited unexpectedly").
T1="$TEST_TMUX -Ltest"
T2="$TEST_TMUX -Ltest-size2"
T3="$TEST_TMUX -Ltest-size3"
for T in "$T1" "$T2" "$T3"; do $T ordos end 2>/dev/null; done

TMP=$(mktemp)
OUT=$(mktemp)
trap "rm -f $TMP $OUT; for T in '$T1' '$T2' '$T3'; do \$T ordos end 2>/dev/null; done" 0 1 15

$T1 -f/dev/null session new -d || exit 1
sleep 1
cat <<EOF|$T1 -C session attach >$TMP
session list -F':#{tab_width} #{tab_height}'
client refresh -C 100,50
EOF
grep ^: $TMP >$OUT
$T1 session list -F':#{tab_width} #{tab_height}' >>$OUT
printf ":80 24\n:100 50\n"|cmp -s $OUT - || exit 1
$T1 ordos end 2>/dev/null

$T2 -f/dev/null session new -d || exit 1
sleep 1
cat <<EOF|$T2 -f/dev/null -C session attach >$TMP
session list -F':#{tab_width} #{tab_height}'
client refresh -C 80,24
EOF
grep ^: $TMP >$OUT
$T2 session list -F':#{tab_width} #{tab_height}' >>$OUT
printf ":80 24\n:80 24\n"|cmp -s $OUT - || exit 1
$T2 ordos end 2>/dev/null

cat <<EOF|$T3 -f/dev/null -C session new -x 100 -y 50 >$TMP
session list -F':#{tab_width} #{tab_height}'
client refresh -C 80,24
EOF
grep ^: $TMP >$OUT
$T3 session list -F':#{tab_width} #{tab_height}' >>$OUT
printf ":100 50\n:80 24\n"|cmp -s $OUT - || exit 1
$T3 ordos end 2>/dev/null

exit 0
