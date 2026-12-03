#!/bin/sh

# The programs at keeps running, as each app declares its own in programs.d
# (AHT-231): at-update writes a file an app, a line of JSON a program, and the
# server composes the system-session alias and @at-programs-start from them as
# home-sync composed programs.conf. Whole system-window programs come by order
# then name, the first as new-session; at-background ones are the starts. A
# program in both programs.d and programs.conf is programs.d's, a line that
# can't be taken is passed over and said in the messages, and with nothing in
# programs.d what programs.conf set stands. On the at server (socket name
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
$TMUX kill-server 2>/dev/null
$AT kill-server 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX kill-server 2>/dev/null; $AT kill-server 2>/dev/null; rm -rf $OUT" 0 1 15
M=$(cygpath -m "$OUT")
PING=$(cygpath -w "$SYSTEMROOT/System32/PING.EXE")
CMDEXE=$(cygpath -w "$SYSTEMROOT/System32/cmd.exe")
EXE=$(cygpath -wa "$TEST_TMUX")
ONCE="$(cygpath -w "$OUT")\\once"

# The servers' own programs.conf and programs.d, under the test's folder, not
# the run's (win32-run.sh, TMUX-254).
LOCALAPPDATA=$(cygpath -w "$OUT")
export LOCALAPPDATA
USERPROFILE=$(cygpath -w "$OUT")
export USERPROFILE
unset ORDOS_PROGRAMS_CONF ORDOS_PROGRAMS_D
mkdir "$OUT/at-home"
CONF="$OUT/at-home/programs.conf"

fail() {
	echo "FAIL: $1"
	$TMUX show-messages 2>&1 | grep programs
	$AT show-messages 2>&1 | grep programs
	exit 1
}

# start FOLDER: a new server reading FOLDER as its programs.d.
start() {
	$TMUX kill-server 2>/dev/null
	wait_gone
	ORDOS_PROGRAMS_D="$M/$1" $TMUX new -d -s main </dev/null ||
	    fail "start with $1"
}
alias_is() { [ "$($TMUX show -sv 'command-alias[112]' 2>/dev/null | tr -d '\r')" = "$1" ]; }
option_is() { [ "$($TMUX show -"$1"v "$2" 2>/dev/null | tr -d '\r')" = "$3" ]; }
messages_have() {
	$TMUX show-messages 2>/dev/null | tr -d '\r' | grep -q -- "$1"
}
shows() {
	echo "alias:  $($TMUX show -sv 'command-alias[112]' 2>&1)"
	echo "starts: $($TMUX show -gv @at-programs-start 2>&1)"
}

# json TEXT: TEXT inside a JSON string. again: inside a sed replacement too.
json() { printf '%s' "$1" | sed 's/\\/\\\\/g'; }
again() { json "$(json "$1")"; }
# programs_file FOLDER FILE: the lines on stdin as that programs.d file.
programs_file() {
	mkdir -p "$OUT/$1"
	sed -e "s|@PING@|$(again "$PING")|g" -e "s|@EXE@|$(again "$EXE")|g" \
	    -e "s|@CMD@|$(again "$CMDEXE")|g" -e "s|@ONCE@|$(again "$ONCE")|g" \
	    >"$OUT/$1/$2"
}

HEAD="system-session=if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { "
TAIL=" ; set -t system bell-action none }"
NEXT="-t system: -o remain-on-exit=relaunch"
first() {
	printf '%s' "new-session -d -s system -n $1 $2 ; set -w -t system:$1 @$1-window 1 ; set -w -t system:$1 remain-on-exit relaunch"
}

# home-sync's programs.conf: three windows and two starts.
CONF_ALIAS="$HEAD$(first spotify "'C:\\old\\spotify_player.exe' ''") ; new-window -d -M mail $NEXT 'C:\\old\\tuimail.exe' '' ; new-window -d -M alerts $NEXT 'C:\\old\\alerts.exe view' ''$TAIL"
CONF_STARTS="run-shell -b 'call C:\\old\\alerts.exe listen -socket #{socket_path}' ; run-shell -b 'call C:\\old\\strip-owner.exe start'"
double() { printf '%s' "$1" | sed 's/[\\"$]/\\&/g'; }
write_conf() {
	touch "$OUT/ready"
	cat >"$CONF" <<EOF
set -s command-alias[112] "$(double "$CONF_ALIAS")"
set -s command-alias-note[112] "system-session=Make the system session whole: spotify, mail and alerts"
set -s command-alias-tags[112] "system-session=system session spotify mail alerts"
set -g @at-programs-start "$(double "$CONF_STARTS")"
set -g @session-set-ready-file "$M/ready"
EOF
}

# 1. No files at all: neither programs.conf nor a programs.d folder.
start none
alias_is "" || fail "a system-session with nothing declared: $(shows)"
option_is g @at-programs-start "" || fail "starts with nothing declared: $(shows)"
$TMUX run-shell 'echo ran' >/dev/null || fail "the server stopped answering"
# programs.conf alone, with a programs.d that declares nothing, stands as it is.
write_conf
mkdir "$OUT/empty"
start empty
alias_is "$CONF_ALIAS" || fail "programs.conf's system-session changed: $(shows)"
option_is g @at-programs-start "$CONF_STARTS" ||
    fail "programs.conf's starts changed: $(shows)"
echo "PASS: with nothing in programs.d, what programs.conf set stands, or nothing"

# 2. The order: by order then name across the files, whatever the files' order,
# the first as new-session; a window that isn't whole is left out; the starts
# are the background programs', an argument quoted as a Windows command line.
rm "$CONF"
programs_file order b.conf <<'EOF'
{"name":"mail","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":2,"serves":[],"restart":[]}
{"name":"zeta","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":1,"serves":[],"restart":[]}
{"name":"activity","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":false,"keep":false,"order":0,"serves":[],"restart":[]}
{"name":"strip-owner","entry":"C:\\Program Files\\at-home\\tools\\current\\strip-owner.exe","args":["start"],"place":"at-background","whole":false,"keep":false,"order":0,"serves":["serve"],"restart":["restart"]}
EOF
programs_file order a.conf <<'EOF'
{"name":"alpha","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":1,"serves":[],"restart":[]}

{"name":"alerts listener","entry":"C:\\Program Files\\at-home\\tools\\current\\alerts.exe","args":["listen","-socket","{socket}","-from","a \"b\" c\\"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[],"later":{"field":[1,true,null]}}
EOF
start order
RUN="'$PING -n 300 127.0.0.1' ''"
alias_is "$HEAD$(first alpha "$RUN") ; new-window -d -M zeta $NEXT $RUN ; new-window -d -M mail $NEXT $RUN$TAIL" ||
    fail "the windows' order: $(shows)"
option_is s 'command-alias-note[112]' "system-session=Make the system session whole: alpha, zeta and mail" ||
    fail "the note: $($TMUX show -sv 'command-alias-note[112]')"
option_is s 'command-alias-tags[112]' "system-session=system session alpha zeta mail" ||
    fail "the tags: $($TMUX show -sv 'command-alias-tags[112]')"
option_is g @at-programs-start "run-shell -b 'call \"C:\\Program Files\\at-home\\tools\\current\\alerts.exe\" listen -socket #{socket_path} -from \"a \\\"b\\\" c\\\\\"' ; run-shell -b 'call \"C:\\Program Files\\at-home\\tools\\current\\strip-owner.exe\" start'" ||
    fail "the starts: $(shows)"
# The alias runs: each window in order, marked, relaunching, its program up.
$TMUX system-session || fail "system-session"
windows() {
	$TMUX lsw -t system -F '#{window_name} #{@alpha-window}#{@zeta-window}#{@mail-window} #{remain-on-exit} #{pane_dead}' 2>/dev/null |
	    tr -d '\r' | tr '\n' ,
}
[ "$(windows)" = "alpha 1 relaunch 0,zeta 1 relaunch 0,mail 1 relaunch 0," ] ||
    fail "the system session's windows: $(windows)"
# Not the at server: sourcing programs.conf again starts nothing.
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
option_is g @at-programs-started "" || fail "a test server ran the starts"
! messages_have "programs.d: started" || fail "a test server started a program"
echo "PASS: programs.d's programs compose system-session and the starts, in order"

# 3. A program in both: programs.d's replaces programs.conf's of its name, a
# window in its order among programs.conf's, a start by its file and first
# argument; programs.conf's ready file stays.
write_conf
programs_file both tools.conf <<'EOF'
{"name":"mail","entry":"C:\\new\\tuimail.exe","args":["--socket","{socket}"],"place":"system-window","whole":true,"keep":false,"order":2,"serves":[],"restart":[]}
{"name":"alerts listener","entry":"C:\\new\\alerts.exe","args":["listen","-socket","{socket}"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[]}
EOF
start both
SOCK=$($TMUX display -p '#{socket_path}' | tr -d '\r')
BOTH_ALIAS="$HEAD$(first spotify "'C:\\old\\spotify_player.exe' ''") ; new-window -d -M mail $NEXT 'C:\\new\\tuimail.exe --socket $SOCK' '' ; new-window -d -M alerts $NEXT 'C:\\old\\alerts.exe view' ''$TAIL"
BOTH_STARTS="run-shell -b 'call C:\\old\\strip-owner.exe start' ; run-shell -b 'call C:\\new\\alerts.exe listen -socket #{socket_path}'"
alias_is "$BOTH_ALIAS" || fail "the windows of both: $(shows)"
option_is g @at-programs-start "$BOTH_STARTS" || fail "the starts of both: $(shows)"
option_is g @session-set-ready-file "$M/ready" || fail "the ready file"
# A home-sync run sources programs.conf again: the same.
$TMUX source-file "$M/at-home/programs.conf" || fail "source programs.conf"
alias_is "$BOTH_ALIAS" || fail "the windows after a second read: $(shows)"
option_is g @at-programs-start "$BOTH_STARTS" ||
    fail "the starts after a second read: $(shows)"
# programs.conf gone, as after home-sync stops writing it: programs.d's alone.
rm "$CONF"
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
alias_is "$HEAD$(first mail "'C:\\new\\tuimail.exe --socket $SOCK' ''")$TAIL" ||
    fail "the windows without programs.conf: $(shows)"
option_is g @at-programs-start "run-shell -b 'call C:\\new\\alerts.exe listen -socket #{socket_path}'" ||
    fail "the starts without programs.conf: $(shows)"
# The app retired too: nothing is left.
rm "$OUT/both/tools.conf"
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
alias_is "" || fail "a system-session with nothing declared any more: $(shows)"
option_is g @at-programs-start "" || fail "starts with nothing declared any more: $(shows)"
echo "PASS: a program in both is programs.d's, and each source stands alone"

# 4. A line that can't be taken is passed over and said; the rest are read.
programs_file bad tools.conf <<'EOF'
{"name":"broken",
{"name":"short","entry":"@PING@","args":[],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[]}
{"name":"quoted","entry":"@PING@","args":["it's"],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[]}
{"name":"placed","entry":"@PING@","args":[],"place":"elsewhere","whole":true,"keep":false,"order":0,"serves":[],"restart":[]}
{"name":"good","entry":"@PING@","args":["-n","300","127.0.0.1"],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[]}
{"name":"good","entry":"@PING@","args":[],"place":"system-window","whole":true,"keep":false,"order":0,"serves":[],"restart":[]}
EOF
start bad
alias_is "$HEAD$(first good "$RUN")$TAIL" || fail "the good line: $(shows)"
messages_have "programs.d: tools.conf line 1 skipped: it isn't one JSON object" ||
    fail "a broken line wasn't said"
messages_have "programs.d: tools.conf line 2 skipped: it has no restart" ||
    fail "a missing field wasn't said"
messages_have "programs.d: tools.conf line 3 skipped: quoted's entry or arguments hold a single quote" ||
    fail "a single quote wasn't said"
messages_have "programs.d: tools.conf line 4 skipped: its place is elsewhere" ||
    fail "a bad place wasn't said"
messages_have "programs.d: tools.conf line 6 skipped: good is already declared" ||
    fail "a second program of one name wasn't said"
$TMUX run-shell 'echo ran' >/dev/null || fail "the server stopped answering"
$TMUX kill-server
wait_gone
echo "PASS: a bad line is skipped and said, and the others are read"

# 5. The at server starts its background programs as it starts, from the
# default folder; later, a keep one that isn't running is started when
# programs.conf is sourced again, a running one and one that isn't keep are not.
TMUX=$AT
cat >"$OUT/test.conf" <<EOF
unbind -T global Win
unbind -T global M-Tab
unbind -T global M-BTab
unbind -a -T global-no-client
EOF
programs_file at-home/programs.d tools.conf <<'EOF'
{"name":"keeper","entry":"@EXE@","args":["-S","{socket}","wait-for","keeper-waits"],"place":"at-background","whole":false,"keep":true,"order":0,"serves":[],"restart":[]}
{"name":"once","entry":"@CMD@","args":["/d","/c","echo once>>@ONCE@"],"place":"at-background","whole":false,"keep":false,"order":1,"serves":[],"restart":[]}
EOF
$TMUX -f "$(cygpath -m "$OUT/test.conf")" new -d -s primary </dev/null ||
    fail "start the at server"
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
keepers_are() {
	[ "$($TMUX show-messages -J 2>/dev/null | grep -c 'wait-for keeper-waits')" -eq "$1" ]
}
once_is() { [ "$(cat "$OUT/once" 2>/dev/null | wc -l)" -eq "$1" ]; }
started_are() {
	[ "$($TMUX show-messages 2>/dev/null | grep -c 'programs.d: started')" -eq "$1" ]
}
wait_until keepers_are 1 || fail "the at server didn't start its keep program: $(shows)"
wait_until once_is 1 || fail "the at server didn't start its other program: $(shows)"
option_is g @at-programs-started 1 || fail "the at server doesn't say its starts ran"
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
started_are 0 || fail "a running keep program was started again"
# It ends: the next read starts it, and it alone.
$TMUX wait-for -S keeper-waits || fail "end the keep program"
wait_until keepers_are 0 || fail "the keep program didn't end"
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
wait_until keepers_are 1 || fail "a keep program that wasn't running wasn't started"
messages_have "programs.d: started keeper: it was not running" ||
    fail "the start wasn't said"
$TMUX source-file -q "$M/at-home/programs.conf" || fail "source-file -q"
started_are 1 || fail "the keep program was started more than once"
once_is 1 || fail "a program that isn't keep was started again"
echo "PASS: the at server starts a keep program that isn't running, and no other"

echo 'ALL PROGRAMS.D TESTS PASSED'
exit 0
