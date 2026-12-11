// The world's shell (ORD-45, ORD-109; kb ordos-shells-not-trusted): what every pane the world
// opens for a person to type at runs. A new tab or split with no program, a restored shell pane, a
// respawn and a popup with no program start the world's shell role: the world's own file with
// "shell" first, never a shell of the PC's (the caller's SHELL, pwsh, cmd.exe, /bin/sh) and never
// the role's link (shell.exe) found by its name. A command line the world is given to run (a pane's
// one word that is no file and no role, default-command, a popup's line) is the world's shell's
// too: shell -c <line>. The shell is an app of the world's: a pane runs it as a native pane,
// through the registry's app starter (ORD-856). A client's own lines (-c, detach-client -E's,
// lock-command) are run by the shell in the client's process (sessions_shell_run_line). A pane that
// runs a named program (spt, tuimail, a tool) is unchanged.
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

// The world's file, every role's executable, appended to out.
void sessions_shell_file(struct buf *out);
// The words of the world's shell for a person to type at: the world's file, then the role.
void sessions_shell_words(struct allocator *a, struct sessions_words *out);
// The words that run line in the world's shell: a pane's or popup's line, `-c line` to the shell's
// role.
void sessions_shell_line_words(struct allocator *a, str line, struct sessions_words *out);
// Whether the words start the world's shell (sessions_shell_words or sessions_shell_line_words):
// the world's file, then the shell's role. The shell is an app of the world's, so the pane it runs
// in is a native pane, started through the registry's app starter (ORD-856).
bool sessions_words_are_shell(const struct sessions_words *w);
// Runs line in the world's shell in this process, on its own terminal, and waits for it (a client's
// -c, detach-client -E's command and lock-command; ORD-632 chunk 11): ix/shell's shell_run with
// `-c line`, no shell process started (kb c-world-strangers-enforced (1)). It starts in this
// process's folder, with its environment and SHELL the role's link, the world's folder first on its
// PATH. The wait has no limit: a person's command runs as long as they use it. Its exit status, 1
// when the shell fails.
int32_t sessions_shell_run_line(str line);
// The SHELL a pane's programs are given, appended to out: the role's link beside the world's file
// (which a release installs), so $SHELL -c ... in a program the shell runs reaches the world's
// shell, never the PC's.
void sessions_shell_link(struct buf *out);

#endif
