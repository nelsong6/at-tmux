// Making tabs and panes and starting their programs (spawn.c).
//
// A pane's environment is the session's (global then session), its start environment (what -e gave
// it), a PATH and SHELL. Its program is always an app of the world's (kb c-world-strangers-enforced): a run
// typed, which the app taking its case runs; or words, the app's name and its own words; none is the world's
// shell; words a person gave that name no app are a line for the world's shell. A folder that's gone starts in
// home.
#ifndef SESSIONS_SPAWN_H
#define SESSIONS_SPAWN_H

#include "base.h"

#include "platform/process.h"
#include "sessions/layout.h"
#include "sessions/world_shell.h"

struct sessions_core;
struct sessions_environment;
struct sessions_sink;

// What to make (struct spawn_context). Every pointer is borrowed, nullptr for none.
struct sessions_spawn_context {
    // The client of the command asking (cmdq_get_client), and its target's session
    // (cmdq_get_target(item)->s); none for the server itself.
    const uint32_t *client;
    const uint32_t *target_session;
    // The command's name, for the log.
    const char *command;
    uint32_t session;
    // The winlink (index) made or respawned.
    bool has_wl;
    uint32_t wl;
    // The client a new tab is sized for.
    const uint32_t *tc;
    bool has_wp0;
    uint32_t wp0;
    bool has_lc;
    sessions_cell_id lc;
    const str *name;
    const str *argv;
    size_t argc;
    // Or its app's run, typed (an AppRun), in place of argv: the pane holds it, and no words (kb
    // ix-names-concepts-not-words). Neither, for a respawn: what the pane had.
    const struct lang_app_run *run;
    const struct sessions_environment *environment;
    int32_t idx;
    const str *cwd;
    const uint32_t *umask; // of the shell the program was typed in; nullptr: ix's own
    // SESSIONS_SPAWN_*.
    uint32_t flags;
};

// A context for the session, from the server, every other field none (idx -1).
struct sessions_spawn_context sessions_spawn_context(uint32_t session);

// spawn_window: a new tab in the session (or with SESSIONS_SPAWN_RESPAWN the winlink's tab reduced
// to its first pane and started again); its winlink's index into *wl. Failed with why.
STATUS enum status sessions_spawn_window(struct sessions_core *core, struct sessions_spawn_context *sc, uint32_t *wl,
                                         struct error *err);
// spawn_pane: a new pane in the context's tab (beside wp0 in cell lc, or the tab's first), or with
// SESSIONS_SPAWN_RESPAWN its program replaced, and its program started; the pane into *pane.
STATUS enum status sessions_spawn_pane(struct sessions_core *core, struct sessions_spawn_context *sc, uint32_t *pane,
                                       struct error *err);
// A pane whose respawn couldn't start closes as a real exit would, unless remain-on-exit keeps it
// (spawn_pane_died).
void sessions_spawn_pane_died(struct sessions_core *core, uint32_t pane);
// spawn_relaunch: a dead pane's own program again, in its folder (remain-on-exit relaunch), for an
// function's call (its sink) or none. One that can't start leaves the pane dead with why.
STATUS enum status sessions_spawn_relaunch(struct sessions_core *core, struct sessions_sink *sink, uint32_t session,
                                           uint32_t idx, uint32_t pane, struct error *err);
// keep-alive-window's replacement tab in an emptied session (spawn_window with its name): its index
// into *idx; failed if it couldn't start.
STATUS enum status sessions_spawn_keep_alive_window(struct sessions_core *core, uint32_t session, str name,
                                                    uint32_t *idx, struct error *err);

// Starts a pane's app in native pane pane, typed (kb ix-names-concepts-not-words): words are the app's name, then
// its own words, as sessions_call_app_start's; none is the world's shell. Words that name no app of the world's are
// refused, unless line says they are a line a person gave (SESSIONS_SPAWN_LINE): they then run in the world's shell,
// shell -c <line>, which *shell_line says (the pane holds those words then). In folder cwd with env and
// umask (nullptr: ix's own); failed with why.
STATUS enum status sessions_spawn_app_start(struct sessions_core *core, uint32_t pane, const str *words, size_t count,
                                            bool line, str cwd, const struct platform_env_var *env, size_t env_count,
                                            const uint32_t *umask, bool *shell_line, struct error *err);
// Whether path is a folder, asked so that the loop, and every tab with it, waits a moment at most for a drive that is
// away: the kernel holds a question to a NAS that is off, or home while the laptop isn't, for minutes. unanswered for
// one that doesn't answer by then.
bool sessions_spawn_is_folder(str path, bool unanswered);
// Run on the looking thread before each look, for the tests; nullptr: none.
void sessions_spawn_before_look_for_tests(void (*run)(str path));
// The folder a program starts in, appended to out: its own (nullptr: "."), else home, else the root
// on Unix (as Unix's chdir fallbacks, and Windows' GetFileAttributes check). Its own too where that doesn't answer: the
// shell in it says so once a command needs the folder, and goes on in it when it answers again.
void sessions_spawn_start_folder(const str *cwd, struct buf *out);
// folder, appended to out; one of Windows' form, from a save made there, as its place on this PC (D:/repos is /d/repos), or
// home where it has none here, and true. It isn't absolute on Linux: joined to the session's folder it grew at each start.
bool sessions_spawn_folder_here(str folder, struct buf *out);

#endif
