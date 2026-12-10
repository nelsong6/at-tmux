// The world's shell (ORD-45, ORD-109; kb ordos-shells-not-trusted): what every pane the world
// opens for a person to type at runs. A new tab or split with no program, a restored shell pane, a
// respawn, a popup with no program and a client's -c all start the world's shell role by the role
// call: the world's own file with "shell" first, never a shell of the PC's (the caller's SHELL,
// pwsh, cmd.exe, /bin/sh) and never the role's link (shell.exe) found by its name. A command line
// the world is given to run (a pane's one word that is no file and no role, default-command, a
// popup's or pipe-pane's line) is the world's shell's too: shell -c <line>. A pane that runs a
// named program (spt, tuimail, a tool) is unchanged.
//
// tmux's default-shell option is gone and the caller's SHELL is not read: a PC's shell is a guest
// the world makes no accommodation for.
#ifndef SESSIONS_WORLD_SHELL_H
#define SESSIONS_WORLD_SHELL_H

#include "base.h"

// The role the world's shell runs as (kb ordos-shell-name): its name in the role call, and what a
// pane running it is called (#{pane_current_command}, a tab's name, the session set).
#define SESSIONS_SHELL_ROLE "shell"

// A command's words, each owned.
struct sessions_words {
    struct buf *words;
    size_t count;
};

void sessions_words_drop(struct sessions_words *w);
// The build a role call's words start from (struct platform_spawn's build): the folder of the
// world's file first, of any build (an update's new one: kb c-world-move-not-through-sessions);
// empty, the world's current build.
str sessions_words_build(const struct sessions_words *w);

// The world's file, every role's executable, appended to out.
void sessions_shell_file(struct buf *out);
// The words of the world's shell for a person to type at: the world's file, then the role.
void sessions_shell_words(struct allocator *a, struct sessions_words *out);
// The words that run line in the world's shell.
void sessions_shell_line_words(struct allocator *a, str line, struct sessions_words *out);
// The SHELL a pane's programs are given, appended to out: the role's link beside the world's file
// (which a release installs), so $SHELL -c ... in a program the shell runs reaches the world's
// shell, never the PC's.
void sessions_shell_link(struct buf *out);

#endif
