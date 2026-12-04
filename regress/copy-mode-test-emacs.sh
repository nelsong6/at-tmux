#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
# A socket of its own: a kill-server just before (this test's, or a runner's
# on -Ltest) can leave a server still exiting there, which new-session reaches.
TMUX="$TEST_TMUX -f/dev/null -Lcopy-mode-$$"
$TMUX ordos end 2>/dev/null

$TMUX session new -d -x40 -y10 \
      "cat copy-mode-test.txt; printf '\e[9;15H'; cat" || exit 1
$TMUX option set -g tab-size manual || exit 1

# Enter copy mode and go to the first column of the first row.
$TMUX option set -w -g mode-keys emacs
$TMUX option set -w -g word-separators ""
$TMUX pane copy-mode
$TMUX pane send-keys -X history-top
$TMUX pane send-keys -X start-of-line

# Test that `previous-word` and `previous-space`
# do not go past the start of text.
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X previous-space
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show 2>/dev/null)" = "" ] || exit 1

# Test that `next-word-end` does not skip single-letter words.
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "A" ] || exit 1

# Test that `next-word-end` wraps around indented line breaks.
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "$(printf "words\n\tIndented")" ] || exit 1

# Test that `next-word` wraps around un-indented line breaks.
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "$(printf "line\n")" ] || exit 1

# Test that `next-word-end` treats periods as letters.
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "line..." ] || exit 1

# Test that `previous-word` and `next-word` treat periods as letters.
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "$(printf "line...\n")" ] || exit 1

# Test that `previous-space` and `next-space` treat periods as letters.
$TMUX pane send-keys -X previous-space
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-space
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "$(printf "line...\n")" ] || exit 1

# Test that `next-word` and `next-word-end` treat other symbols as letters.
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "... @nd then \$ym_bols[]{}" ] || exit 1

# Test that `previous-word` treats other symbols as letters
# and `next-word` wraps around for indented symbols
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "$(printf "\$ym_bols[]{}\n ")" ] || exit 1

# Test that `next-word-end` treats digits as letters
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = " 500xyz" ] || exit 1

# Test that `previous-word` treats digits as letters
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X previous-word
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "500xyz" ] || exit 1

# Test that `next-word` and `next-word-end` stop at the end of text.
$TMUX pane send-keys -X begin-selection
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-word-end
$TMUX pane send-keys -X next-word
$TMUX pane send-keys -X next-space
$TMUX pane send-keys -X next-space-end
$TMUX pane send-keys -X copy-selection
[ "$($TMUX buffer show)" = "500xyz" ] || exit 1

$TMUX ordos end 2>/dev/null
exit 0
