#!/bin/sh

# The programs at keeps running, as each app declares its own in its ordos.toml
# (AHT-231, ordos.md 1.3): the world's build compiles them into its program
# table, a line of JSON a program, and the server composes the system-session
# alias and @at-programs-start from it as home-sync composed programs.conf. The
# world hands the table to the library; this repo's tmux takes it from the file
# ORDOS_PROGRAMS_TABLE names. Whole system-window programs come by order then
# name, the first as new-session; at-background ones are the starts, each a
# role of the world's own file run directly (start-program -R, started.c: in
# this repo's tmux that file is tmux.exe), its arguments led by its role and
# its readiness given (-r told, -w connected). A program
# in both the table and programs.conf is the table's, a line that can't be
# taken is passed over and said in the messages, and with nothing in the table
# what programs.conf set stands. On the at server (socket name
# ending in -at, its desktop keys unbound by its config), once its starts have
# run, a keep program found not running when programs.conf is sourced again is
# started, and no other is.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
AT="$TEST_TMUX -L$TEST_SOCKET-at"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$AT ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; $AT ordos end 2>/dev/null; rm -rf $OUT" 0 1 15
M=$(cygpath -m "$OUT")
PING=$(cygpath -w "$SYSTEMROOT/System32/PING.EXE")
CMDEXE=$(cygpath -w "$SYSTEMROOT/System32/cmd.exe")
EXE=$(cygpath -wa "$TEST_TMUX")
ONCE="$(cygpath -w "$OUT")\\once"

# The servers' own programs.conf and program tables, under the test's folder,
# not the run's (win32-run.sh, TMUX-254).
LOCALAPPDATA=$(cygpath -w "$OUT")
export LOCALAPPDATA
USERPROFILE=$(cygpath -w "$OUT")
export USERPROFILE
unset ORDOS_PROGRAMS_CONF ORDOS_PROGRAMS_TABLE
mkdir "$OUT/at-home"
CONF="$OUT/at-home/programs.conf"

fail() {
	echo "FAIL: $1"
	$TMUX message list 2>&1 | grep programs
	$AT message list 2>&1 | grep programs
	exit 1
}

# start TABLE: a new server with the program table TABLE (none if it isn't there).
start() {
	$TMUX ordos end 2>/dev/null
	wait_gone
	ORDOS_PROGRAMS_TABLE="$M/$1" $TMUX session new -d -s main </dev/null ||
	    fail "start with $1"
}
alias_is() { [ "$($TMUX option show -sv 'command-alias[112]' 2>/dev/null | tr -d '\r')" = "$1" ]; }
option_is() { [ "$($TMUX option show -"$1"v "$2" 2>/dev/null | tr -d '\r')" = "$3" ]; }
messages_have() {
	$TMUX message list 2>/dev/null | tr -d '\r' | grep -q -- "$1"
}
shows() {
	echo "alias:  $($TMUX option show -sv 'command-alias[112]' 2>&1)"
	echo "starts: $($TMUX option show -gv @at-programs-start 2>&1)"
}

# json TEXT: TEXT inside a JSON string. again: inside a sed replacement too.
json() { printf '%s' "$1" | sed 's/\\/\\\\/g'; }
again() { json "$(json "$1")"; }
# table TABLE: the lines on stdin added to that program table.
table() {
	sed -e "s|@PING@|$(again "$PING")|g" -e "s|@EXE@|$(again "$EXE")|g" \
	    -e "s|@CMD@|$(again "$CMDEXE")|g" -e "s|@ONCE@|$(again "$ONCE")|g" \
	    >>"$OUT/$1"
}

# What the world composes, by noun and verb (ORD-23).
HEAD="system-session=shell if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { "
TAIL=" ; option set -t system bell-action none }"
NEXT="-t system: -o remain-on-exit=relaunch"
# A table window's pane carries its start's readiness, which the move judges it by.
mark() { printf ' ; option set -p -t system:%s @ordos-readiness %s' "$1" "${2:-started}"; }
first() {
	printf '%s' "session new -d -s system -n $1 $2 ; option set -w -t system:$1 @$1-window 1 ; option set -w -t system:$1 remain-on-exit relaunch"
}

# home-sync's programs.conf: three windows and two starts, in the old
# spelling home-sync still writes, which the world reads too.
CONF_HEAD="system-session=shell if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { "
CONF_TAIL=" ; option set -t system bell-action none }"
conf_first() {
	printf '%s' "session new -d -s system -n $1 $2 ; option set -w -t system:$1 @$1-window 1 ; option set -w -t system:$1 remain-on-exit relaunch"
}
CONF_ALIAS="$CONF_HEAD$(conf_first spotify "'C:\\old\\spotify_player.exe' ''") ; tab new -d -M mail $NEXT 'C:\\old\\tuimail.exe' '' ; tab new -d -M alerts $NEXT 'C:\\old\\alerts.exe view' ''$CONF_TAIL"
CONF_STARTS="shell run -b 'call C:\\old\\alerts.exe listen -socket #{socket_path}' ; shell run -b 'call C:\\old\\strip-owner.exe start'"
double() { printf '%s' "$1" | sed 's/[\\"$]/\\&/g'; }
write_conf() {
	touch "$OUT/ready"
	cat >"$CONF" <<EOF
option set -s command-alias[112] "$(double "$CONF_ALIAS")"
option set -s command-alias-note[112] "system-session=Make the system session whole: spotify, mail and alerts"
option set -s command-alias-tags[112] "system-session=system session spotify mail alerts"
option set -g @at-programs-start "$(double "$CONF_STARTS")"
option set -g @session-set-ready-file "$M/ready"
EOF
}

# 1. Nothing at all: neither programs.conf nor a program table.
start none
alias_is "" || fail "a system-session with nothing declared: $(shows)"
option_is g @at-programs-start "" || fail "starts with nothing declared: $(shows)"
$TMUX shell run 'echo ran' >/dev/null || fail "the server stopped answering"
# programs.conf alone, with a table that declares nothing, stands as it is.
write_conf
: >"$OUT/empty"
start empty
alias_is "$CONF_ALIAS" || fail "programs.conf's system-session changed: $(shows)"
option_is g @at-programs-start "$CONF_STARTS" ||
    fail "programs.conf's starts changed: $(shows)"
echo "PASS: with nothing in the table, what programs.conf set stands, or nothing"

# 2. The order: by order then name, whatever the lines' order, the first as
# new-session; a window that isn't whole is left out; the starts
# are the background programs', an argument quoted as a Windows command line.
rm "$CONF"
table order <<'EOF'
{"name":"mail","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":2,"serves":[],"restart":[],"readiness":"started"}
{"name":"zeta","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":1,"serves":[],"restart":[],"readiness":"connected"}
{"name":"activity","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":false,"keep":false,"order":0,"serves":[],"restart":[],"readiness":"started"}
{"name":"strip-owner","entry":"@EXE@","args":["strip-owner","start"],"place":"at-background","whole":false,"keep":false,"order":0,"serves":["serve"],"restart":["restart"],"readiness":"started"}
EOF
table order <<'EOF'
{"name":"alpha","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":1,"serves":[],"restart":[],"readiness":"started"}

{"name":"alerts listener","entry":"@EXE@","args":["feed","alerts","listen","-socket","{socket}","-from","a \"b\" c\\"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[],"readiness":"connected","later":{"field":[1,true,null]}}
EOF
start order
RUN="'$PING -n 300 127.0.0.1' ''"
alias_is "$HEAD$(first alpha "$RUN")$(mark alpha) ; tab new -d -M zeta $NEXT $RUN$(mark zeta connected) ; tab new -d -M mail $NEXT $RUN$(mark mail)$TAIL" ||
    fail "the windows' order: $(shows)"
option_is s 'command-alias-note[112]' "system-session=Make the system session whole: alpha, zeta and mail" ||
    fail "the note: $($TMUX option show -sv 'command-alias-note[112]')"
option_is s 'command-alias-tags[112]' "system-session=system session alpha zeta mail" ||
    fail "the tags: $($TMUX option show -sv 'command-alias-tags[112]')"
option_is g @at-programs-start "role start -R -w -- 'feed' 'alerts' 'listen' '-socket' '#{socket_path}' '-from' 'a \"b\" c\\' ; role start -R -- 'strip-owner' 'start'" ||
    fail "the starts: $(shows)"
# The alias runs: each window in order, marked, relaunching, its program up.
$TMUX system-session || fail "system-session"
windows() {
	$TMUX tab list -t system -F '#{tab_name} #{@alpha-window}#{@zeta-window}#{@mail-window} #{remain-on-exit} #{pane_dead}' 2>/dev/null |
	    tr -d '\r' | tr '\n' ,
}
[ "$(windows)" = "alpha 1 relaunch 0,zeta 1 relaunch 0,mail 1 relaunch 0," ] ||
    fail "the system session's windows: $(windows)"
# Not the at server: sourcing programs.conf again starts nothing.
$TMUX config load -q "$M/at-home/programs.conf" || fail "source-file -q"
option_is g @at-programs-started "" || fail "a test server ran the starts"
! messages_have "programs: started" || fail "a test server started a program"
echo "PASS: the table's programs compose system-session and the starts, in order"

# 3. A program in both: the table's replaces programs.conf's of its name, a
# window in its order among programs.conf's, a start by its file and first
# argument; programs.conf's ready file stays.
write_conf
table both <<'EOF'
{"name":"mail","entry":"C:\\new\\tuimail.exe","args":["--socket","{socket}"],"place":"system-window","whole":true,"keep":false,"order":2,"serves":[],"restart":[],"readiness":"started"}
{"name":"alerts listener","entry":"C:\\new\\alerts.exe","args":["listen","-socket","{socket}"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[],"readiness":"started"}
EOF
start both
SOCK=$($TMUX message show -p '#{socket_path}' | tr -d '\r')
BOTH_ALIAS="$HEAD$(first spotify "'C:\\old\\spotify_player.exe' ''") ; tab new -d -M mail $NEXT 'C:\\new\\tuimail.exe --socket $SOCK' ''$(mark mail) ; tab new -d -M alerts $NEXT 'C:\\old\\alerts.exe view' ''$TAIL"
BOTH_STARTS="shell run -b 'call C:\\old\\strip-owner.exe start' ; role start -R -- 'listen' '-socket' '#{socket_path}'"
alias_is "$BOTH_ALIAS" || fail "the windows of both: $(shows)"
option_is g @at-programs-start "$BOTH_STARTS" || fail "the starts of both: $(shows)"
option_is g @session-set-ready-file "$M/ready" || fail "the ready file"
# A home-sync run sources programs.conf again: the same.
$TMUX config load "$M/at-home/programs.conf" || fail "source programs.conf"
alias_is "$BOTH_ALIAS" || fail "the windows after a second read: $(shows)"
option_is g @at-programs-start "$BOTH_STARTS" ||
    fail "the starts after a second read: $(shows)"
# programs.conf gone, as after home-sync stops writing it: the table's alone.
rm "$CONF"
$TMUX config load -q "$M/at-home/programs.conf" || fail "source-file -q"
alias_is "$HEAD$(first mail "'C:\\new\\tuimail.exe --socket $SOCK' ''")$(mark mail)$TAIL" ||
    fail "the windows without programs.conf: $(shows)"
option_is g @at-programs-start "role start -R -- 'listen' '-socket' '#{socket_path}'" ||
    fail "the starts without programs.conf: $(shows)"
echo "PASS: a program in both is the table's, and each source stands alone"

# 4. A line that can't be taken is passed over and said; the rest are read.
table bad <<'EOF'
{"name":"broken",
{"name":"short","entry":"@PING@","args":[],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[]}
{"name":"quoted","entry":"@PING@","args":["it's"],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[],"readiness":"started"}
{"name":"placed","entry":"@PING@","args":[],"place":"elsewhere","whole":true,"keep":false,"order":0,"serves":[],"restart":[],"readiness":"started"}
{"name":"good","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[],"readiness":"started"}
{"name":"good","entry":"@PING@","args":[],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[],"readiness":"started"}
EOF
start bad
alias_is "$HEAD$(first good "$RUN")$(mark good)$TAIL" || fail "the good line: $(shows)"
messages_have "programs: line 1 skipped: it isn't one JSON object" ||
    fail "a broken line wasn't said"
messages_have "programs: line 2 skipped: it has no restart" ||
    fail "a missing field wasn't said"
messages_have "programs: line 3 skipped: quoted's entry or arguments hold a single quote" ||
    fail "a single quote wasn't said"
messages_have "programs: line 4 skipped: its place is elsewhere" ||
    fail "a bad place wasn't said"
messages_have "programs: line 6 skipped: good is already declared" ||
    fail "a second program of one name wasn't said"
$TMUX shell run 'echo ran' >/dev/null || fail "the server stopped answering"
$TMUX ordos end
wait_gone
echo "PASS: a bad line is skipped and said, and the others are read"

# 5. The at server starts its background programs as it starts; later, a keep one that isn't running is started when
# programs.conf is sourced again, a running one and one that isn't keep are not.
TMUX=$AT
cat >"$OUT/test.conf" <<EOF
key unbind -T global Win
key unbind -T global M-Tab
key unbind -T global M-BTab
key unbind -a -T global-no-client
EOF
table at.table <<'EOF'
{"name":"keeper","entry":"@EXE@","args":["-S","{socket}","channel","wait","keeper-waits"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[],"readiness":"started"}
{"name":"once","entry":"@EXE@","args":["-S","{socket}","shell","run","echo once>>@ONCE@"],"place":"at-background","whole":false,"keep":false,"order":1,"serves":[],"restart":[],"readiness":"started"}
EOF
ORDOS_PROGRAMS_TABLE="$M/at.table" $TMUX -f "$(cygpath -m "$OUT/test.conf")" session new -d -s primary </dev/null ||
    fail "start the at server"
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
keepers_are() {
	# What the world started and still runs (its jobs' running processes).
	[ "$($TMUX role processes -R 2>/dev/null | grep -c 'channel.wait.keeper-waits')" -eq "$1" ]
}
once_is() { [ "$(cat "$OUT/once" 2>/dev/null | wc -l)" -eq "$1" ]; }
started_are() {
	[ "$($TMUX message list 2>/dev/null | grep -c 'programs: started')" -eq "$1" ]
}
wait_until keepers_are 1 || fail "the at server didn't start its keep program: $(shows)"
wait_until once_is 1 || fail "the at server didn't start its other program: $(shows)"
option_is g @at-programs-started 1 || fail "the at server doesn't say its starts ran"
$TMUX config load -q "$M/at-home/programs.conf" || fail "source-file -q"
started_are 0 || fail "a running keep program was started again"
# It ends: the next read starts it, and it alone.
$TMUX channel signal keeper-waits || fail "end the keep program"
wait_until keepers_are 0 || fail "the keep program didn't end"
$TMUX config load -q "$M/at-home/programs.conf" || fail "source-file -q"
wait_until keepers_are 1 || fail "a keep program that wasn't running wasn't started"
messages_have "programs: started keeper: it was not running" ||
    fail "the start wasn't said"
$TMUX config load -q "$M/at-home/programs.conf" || fail "source-file -q"
started_are 1 || fail "the keep program was started more than once"
once_is 1 || fail "a program that isn't keep was started again"
echo "PASS: the at server starts a keep program that isn't running, and no other"

echo 'ALL PROGRAMS TESTS PASSED'
exit 0
