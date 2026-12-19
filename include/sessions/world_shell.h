// The world's shell (ORD-45, ORD-109; kb ordos-shells-not-trusted): what every pane the world
// opens for a person to type at runs. A new tab or split with no program, a restored shell pane, a
// respawn and a popup with no program run the world's shell, an app of the world's called by its
// name, "shell" (never a shell of the PC's: the caller's SHELL, pwsh, cmd.exe, /bin/sh). A line a
// person gave a pane to run (a typed `tab new "<line>"`, default-command, a popup's line), and words
// that name no app of the world's, are the world's shell's too: shell -c <line>. The shell is an
// app of the world's: a pane runs it as a native pane, through the registry's app starter
// (ORD-856). A client's own lines (-c, detach-client -E's, lock-command) are run by the shell in
// the client's process (sessions_shell_run_line). A pane that runs a named app (spt, tuimail, a
// tool) holds that app and its words.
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

// The world's file, every role's executable, appended to out: what a client's own lines are logged
// with (client.c, dispatch.c). A pane never names it: a pane holds its app, typed.
void sessions_shell_file(struct buf *out);
// A pane's app, typed (kb ix-names-concepts-not-words): its words are the app's name, then the
// app's own words, as sessions_call_app_start's are, never ix.exe's path and never a command line.
// The words of the world's shell for a person to type at: the shell's app alone.
void sessions_shell_words(struct allocator *a, struct sessions_words *out);
// The words that run line in the world's shell: a pane's or popup's line a person gave (a typed
// `tab new "<line>"`, default-command), `-c line` to the shell's app.
void sessions_shell_line_words(struct allocator *a, str line, struct sessions_words *out);
// Where the app starts in words a pane was given in the command-line form a build before this one
// wrote (ix.exe's path or the session set's SESSIONS_SET_WORLD token, then the app): 1 for that, read
// once and converted where words come in (spawn.c, the move, the set's restore); 0 for words that
// already start with their app.
size_t sessions_words_app_at(const str *words, size_t count);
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
