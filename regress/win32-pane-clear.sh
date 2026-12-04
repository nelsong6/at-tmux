#!/bin/sh

# A pane clearing its screen must preserve its neighbours and native borders.
# The Windows client's console consumes DECSLRM, so a margin-based scroll clear
# used to erase full terminal rows instead of the requested pane rectangle.
PATH=/bin:/usr/bin
TERM=screen
[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
. "$(dirname "$0")/win32-wait.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
OUT=$(mktemp -d)
trap '$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; rm -rf "$OUT"' 0 1 15
PS="$(cygpath -m "$POWERSHELL_EXE")"
cat >"$OUT/clear.ps1" <<'EOF'
param([string]$Signal, [string]$Label)
$esc = [char]27
[Console]::Write("$esc[H$esc[2J$Label")
while (-not (Test-Path -LiteralPath $Signal)) { Start-Sleep -Milliseconds 25 }
[Console]::Write("$esc[H$esc[2J$Label-2")
while ($true) { Start-Sleep -Seconds 1 }
EOF
cat >"$OUT/tmux.conf" <<EOF
option set -g status off
option set -gw pane-border-lines double
option set -s terminal-features[90] 'xterm-256color:margins'
option set -s terminal-features[91] 'screen:margins'
option set -s terminal-features[92] 'ordos-256color:margins'
EOF
SCRIPT=$(cygpath -ma "$OUT/clear.ps1")
LEFT=$(cygpath -ma "$OUT/left")
RIGHT=$(cygpath -ma "$OUT/right")
OWNER=$($TMUX -f "$OUT/tmux.conf" session new -d -x60 -y12 -P -F '#{pane_id}' \
    "$PS" -NoProfile -File "$SCRIPT" "$LEFT" LEFT </dev/null | tr -d '\r') || exit 1
OTHER=$($TMUX pane split -d -h -l29 -P -F '#{pane_id}' \
    "$PS" -NoProfile -File "$SCRIPT" "$RIGHT" RIGHT | tr -d '\r') || exit 1
$OUTER -f "$OUT/tmux.conf" session new -d -x60 -y12 \
    "$(cygpath -ma "$TEST_TMUX")" -L"$TEST_SOCKET" session attach </dev/null || exit 1
attached() { [ -n "$($TMUX client list 2>/dev/null)" ]; }
wait_until attached || { echo 'client never attached'; exit 1; }
initial() {
    $OUTER pane capture -p 2>/dev/null | head -1 | tr -d '\r' | \
        grep -q 'LEFT.*║RIGHT'
}
wait_until initial || { echo 'initial panes or border not drawn'; $OUTER pane capture -p; exit 1; }
touch "$OUT/left"
left_cleared() {
    $TMUX pane capture -p -t "$OWNER" 2>/dev/null | head -1 | tr -d '\r' | grep -q '^LEFT-2'
}
wait_until left_cleared || { echo 'left fixture did not clear'; exit 1; }
left_preserved() {
    $OUTER pane capture -p 2>/dev/null | head -1 | tr -d '\r' | \
        grep -q 'LEFT-2.*║RIGHT'
}
wait_until left_preserved || { echo 'left clear erased neighbour or border'; $OUTER pane capture -p; exit 1; }
touch "$OUT/right"
right_cleared() {
    $TMUX pane capture -p -t "$OTHER" 2>/dev/null | head -1 | tr -d '\r' | grep -q '^RIGHT-2'
}
wait_until right_cleared || { echo 'right fixture did not clear'; exit 1; }
both_preserved() {
    $OUTER pane capture -p 2>/dev/null | head -1 | tr -d '\r' | \
        grep -q 'LEFT-2.*║RIGHT-2'
}
wait_until both_preserved || { echo 'right clear erased neighbour or border'; $OUTER pane capture -p; exit 1; }
echo 'ALL PANE CLEAR TESTS PASSED'
