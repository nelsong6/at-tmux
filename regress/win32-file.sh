#!/bin/sh

# A command client reads and writes files for the server: source-file,
# load-buffer and save-buffer from a second client finish, keep the file's
# bytes, and report errors with exit 1. On Windows they used to wait forever
# (libevent can't watch a file descriptor that isn't a socket).
# Stdin is read as well: source-file -, load-buffer - and split-window -I
# used to get nothing and exit 0 on Windows.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; rm -rf $OUT" 0 1 15

fail() {
	echo "FAIL: $*"
	exit 1
}

# run COMMAND...: a tmux command that must finish within 10 s.
run() {
	# shellcheck disable=SC2086 # $TMUX is a tmux command with its flags, split on purpose
	timeout 10 $TMUX "$@"
	_rc=$?
	[ $_rc -eq 124 ] && fail "hung: $*"
	return $_rc
}

$TMUX -fNUL session new -d </dev/null || fail "new"

printf 'option set -g @one 1\r\noption set -g @two 2\n' >"$OUT"/good.conf
run config load "$OUT"/good.conf || fail "config load"
[ "$($TMUX option show -gv @one)" = 1 ] || fail "@one not set"
[ "$($TMUX option show -gv @two)" = 2 ] || fail "@two not set"

printf 'option set -g @three 3\nno-such-command\n' >"$OUT"/bad.conf
run config load "$OUT"/bad.conf >/dev/null 2>&1 && fail "bad file exited 0"
run config load "$OUT"/missing.conf 2>/dev/null && fail "missing file exited 0"
# -q: a missing file, or one in a missing folder, is no error (TMUX-254).
run config load -q "$OUT"/quiet-missing.conf 2>"$OUT"/err || fail "-q: missing file failed"
run config load -q "$OUT"/no-dir/quiet-missing.conf 2>>"$OUT"/err ||
    fail "-q: file in a missing folder failed"
[ -s "$OUT"/err ] && fail "-q: a missing file printed: $(cat "$OUT"/err)"
$TMUX message list | grep -q "No such file.*quiet-missing" && fail "-q: a missing file was logged"

printf 'a\r\nb\000c' >"$OUT"/in.bin
run buffer load -b in "$OUT"/in.bin || fail "buffer load"
run buffer save -b in "$OUT"/out.bin || fail "buffer save"
cmp -s "$OUT"/in.bin "$OUT"/out.bin || fail "buffer save changed the bytes"

# A command client's cwd and relative path are literal Windows paths, even
# when the server was started in a different directory.
EXE=$(cygpath -ma "$TEST_TMUX")
mkdir -p "$OUT/cwd with-[brackets].d/inner dir" || fail "relative directory"
printf 'option set -g @relative "loaded relative"\n' \
    >"$OUT/cwd with-[brackets].d/inner dir/relative.conf"
(
	cd "$OUT/cwd with-[brackets].d" || exit 1
	MSYS2_ARG_CONV_EXCL='*' timeout 10 "$EXE" "-L$TEST_SOCKET" \
	    config load "inner dir/relative.conf"
) || fail "relative source-file from a cwd with punctuation"
[ "$($TMUX option show -gv @relative | tr -d '\r')" = "loaded relative" ] ||
    fail "relative file was not executed"
(
	cd "$OUT/cwd with-[brackets].d" || exit 1
	MSYS2_ARG_CONV_EXCL='*' timeout 10 "$EXE" "-L$TEST_SOCKET" \
	    config load "inner dir/missing.conf"
) 2>/dev/null
_rc=$?
[ $_rc -eq 1 ] || fail "missing relative file exited $_rc instead of 1"

# Stdin, whatever it is, reaches the server as it was written.
printf 'option set -g @piped "h\303\251llo"\r\noption set -g @piped2 2\n' |
    run config load - || fail "piped source-file"
[ "$($TMUX option show -gv @piped)" = "$(printf 'h\303\251llo')" ] ||
    fail "piped @piped not set"
[ "$($TMUX option show -gv @piped2)" = 2 ] || fail "piped @piped2 not set"

printf 'option set -g @redirected 1\n' >"$OUT"/redirected.conf
run config load - <"$OUT"/redirected.conf || fail "redirected source-file"
[ "$($TMUX option show -gv @redirected)" = 1 ] || fail "redirected file not executed"

run config load - </dev/null || fail "config load of empty stdin"

printf 'option set -g @four 4\nno-such-command\n' |
    run config load - >/dev/null 2>&1 && fail "piped bad commands exited 0"

: >"$OUT"/unreadable
run config load - 0>"$OUT"/unreadable 2>"$OUT"/err &&
    fail "unreadable stdin exited 0"
tr -d '\r' <"$OUT"/err | grep -q ': -$' ||
    fail "unreadable stdin error: $(cat "$OUT"/err)"

# More than a pipe or a tmux message holds, with every byte value.
head -c 300000 /dev/urandom >"$OUT"/stdin.bin
run buffer load -b stdin - <"$OUT"/stdin.bin || fail "buffer load from a file"
run buffer save -b stdin "$OUT"/saved.bin || fail "save stdin buffer"
cmp -s "$OUT"/stdin.bin "$OUT"/saved.bin || fail "buffer load changed stdin's bytes"
cat "$OUT"/stdin.bin | run buffer load -b piped - || fail "buffer load from a pipe"
run buffer save -b piped "$OUT"/saved.bin || fail "save piped buffer"
cmp -s "$OUT"/stdin.bin "$OUT"/saved.bin || fail "buffer load changed piped bytes"

# A pane fed from stdin shows it as it arrives, before stdin ends.
(
	printf 'early-line\n'
	wait_for :.1 '^early-line' || touch "$OUT"/late
) | run pane split -I
[ ! -e "$OUT"/late ] || fail "stdin reached the pane only when it ended"
$TMUX pane kill -t:.1

# A stdin nobody closes doesn't keep a client whose server has gone.
(
	while [ ! -e "$OUT"/stop ]; do
		sleep 0.1
	done
) | (
	# shellcheck disable=SC2086 # $TMUX is a tmux command with its flags, split on purpose
	timeout 20 $TMUX option set -g @reading 1 \; config load - 2>/dev/null
	echo $? >"$OUT"/rc
) &
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
reading() {
	[ "$($TMUX option show -gv @reading 2>/dev/null)" = 1 ]
}
wait_until reading || fail "client reading stdin did not start"
$TMUX ordos end 2>/dev/null
wait_until test -e "$OUT"/rc
_found=$?
touch "$OUT"/stop
wait
[ $_found -eq 0 ] || fail "client kept reading stdin after its server ended"
[ "$(cat "$OUT"/rc)" != 124 ] || fail "client outlived its server"

$TMUX ordos end 2>/dev/null

echo "ALL FILE TESTS PASSED"
exit 0
