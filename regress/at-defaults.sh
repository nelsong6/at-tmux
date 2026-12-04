#!/bin/sh

# The at system's settings on every platform (docs/built-in-settings.md, TMUX-210):
# a server with no config file starts with them, as win32-at-defaults.sh checks on
# Windows. Its keys are the at system's, and the terminal at-terminal presents
# (xterm-256color) is asked for the kitty keyboard protocol, without which
# Ctrl+Tab reaches tmux as a bare Tab (ATT-31).

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest-atd"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone
trap '$TMUX ordos end 2>/dev/null' 0 1 15
FAIL=0
fail() {
	echo "FAIL: $1"
	FAIL=1
}

$TMUX -f /dev/null session new -d -x80 -y24 </dev/null || exit 1

[ "$($TMUX option show -gv base-index)" = 1 ] || fail "windows aren't numbered from 1"
[ "$($TMUX option show -gv prefix)" = None ] || fail "there is a prefix: $($TMUX option show -gv prefix)"
$TMUX option show -g terminal-overrides | grep -q 'xterm-256color:Eneks=' ||
	fail "xterm-256color isn't asked for the kitty keyboard protocol"
$TMUX option show -g terminal-features | grep -q 'xterm-256color:extkeys' ||
	fail "xterm-256color has no extended keys"
$TMUX key list -T root C-Tab 2>/dev/null | grep -q 'next-window$' ||
	fail "Ctrl+Tab isn't the next window"
$TMUX key list -T root C-b 2>/dev/null | grep -q '@at-menu' ||
	fail "Ctrl+B isn't the at menu"
$TMUX key list -T ctrl-t C-c 2>/dev/null | grep -q -e '-pick-repo' ||
	fail "Ctrl+T Ctrl+C doesn't start at-claude on its repo list"
$TMUX key list -T ctrl-t C-c 2>/dev/null | grep -q 'launch-claude' ||
	fail "Ctrl+T Ctrl+C doesn't start Claude Code through fzt-automate"
[ "$($TMUX option show -gv @fzt-automate)" = fzt-automate ] ||
	fail "@fzt-automate isn't its role: $($TMUX option show -gv @fzt-automate)"
# The world's tools are roles of its one file (ordos.md 2.1), started as
# "#{world_file}" <role>, never from an install folder or by a name on the PATH.
$TMUX key list -T ctrl-t C-c 2>/dev/null | grep -q 'world_file}[^ ]* at-claude -pick-repo' ||
	fail "Ctrl+T Ctrl+C doesn't start at-claude from the world's file"
BY_PATH=$({ $TMUX key list; $TMUX option show -g; $TMUX option show -gw; $TMUX option show -s; } 2>/dev/null |
	grep -e '^bind-key' -e '^@' -e '^command-alias' |
	grep -i -e 'program files' -e '/current/' -e '/at-home/[^ ]*\.exe')
[ -z "$BY_PATH" ] || fail "a default starts a program by a path: $BY_PATH"
case "$($TMUX message show -p '#{world_file}')" in
/*/tmux) ;;
*) fail "#{world_file} isn't this server's own file: $($TMUX message show -p '#{world_file}')" ;;
esac

# The at server, -L at, gets the Win key (raise-window: the sessions role shows the world's one window) and its session set;
# a server of another name, as above, gets neither. Its HOME is the test's, so the
# session set is the test's too.
$TMUX key list -T global 2>/dev/null | grep -q . && fail "a server not named at has global keys"
AT_DIR=$(mktemp -d)
AT="$TEST_TMUX -S $AT_DIR/at"
trap '$TMUX ordos end 2>/dev/null; $AT ordos end 2>/dev/null; rm -rf "$AT_DIR"' 0 1 15
HOME=$AT_DIR $AT -f /dev/null session new -d -x80 -y24 </dev/null || exit 1
$AT key list -T global Win 2>/dev/null | grep -q "raise-window" || fail "the at server has no Win key"
$AT key list -T global Win 2>/dev/null | grep '@at-menu-done' | grep -q 'display-popup -C' ||
	fail "the at server's Win doesn't close a menu resting on a success: $($AT key list -T global Win 2>&1)"
$AT key list -T global C-Win 2>/dev/null | grep -q "raise-window" ||
	fail "the at server has no Ctrl+Win"
$AT key list -T global C-Win 2>/dev/null | grep -q 'display-popup' &&
	fail "the at server's Ctrl+Win closes the menu: $($AT key list -T global C-Win 2>&1)"
$AT key list -T global-no-client C-Win 2>/dev/null | grep -q "raise-window" ||
	fail "the at server has no Ctrl+Win with no client"
[ "$($AT option show -gv @session-set-dir)" = "$AT_DIR/.tmux-session-set" ] ||
	fail "the at server's session set is $($AT option show -gv @session-set-dir)"

[ $FAIL -eq 0 ] && echo "PASS: at-defaults" && exit 0
exit 1
