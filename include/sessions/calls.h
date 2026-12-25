// What an app inside ix asks of the core, as calls (kb ix-is-functions-commands-only-in-the-shell): each is a
// function run on the core's thread through the app's line (door.h), and the app waits until it has run, as it once
// waited for a World's answer. Nothing is built as a request, queued behind commands or printed: the work is the one
// the typed command does, by the same functions. Arguments are the app's, borrowed; what comes back is made from the
// allocator the app gives (its own heap), and is the app's to free.
//
// The core never waits on an app (ix.md §9): each call's work returns at once. Where an app waits for something that
// happens later (an app up or ended, a channel signalled), the call only says what to tell, and the app waits on a
// queue of its own that the core sends to when it happens, or as the core ends.
//
// line: the thread's line to the core (sessions_core_line_current on the app's run thread, kept for its other
// threads). nullptr, or a line whose core has closed its door, fails as sessions_call_no_core.
#ifndef SESSIONS_CALLS_H
#define SESSIONS_CALLS_H

#include "base.h"
#include "language.h"
#include "platform/streams.h"

struct sessions_door_line;

// Why a call failed.
enum sessions_call_failure : uint8_t {
    // The core did the work and it failed: error says why.
    sessions_call_failed,
    // The target names nothing in this world.
    sessions_call_not_found,
    // No line (not an app of this ix), or the core has ended.
    sessions_call_no_core,
};
struct sessions_call_error {
    enum sessions_call_failure kind;
    struct error error;
};

// --- What the core knows

// The fields of the object target names (a pane, a tab, a session, a session by its name, a tab in a session, a
// client), or with no target the world's own: the record a typed `message show -p` would show. The caller target and typed text name nothing here: an
// app says which pane it means (lang_world_app_caller).
STATUS enum status sessions_call_record(struct sessions_door_line *line, const struct lang_target *target,
                                        const struct lang_field_ref *fields, size_t count, struct allocator *a,
                                        struct lang_record **out, struct sessions_call_error *err);
// One record per object a list names (its kind, scope, target, order and fields; a format and a filter are a
// person's, and are refused), as `pane list` and the rest would list them.
STATUS enum status sessions_call_records(struct sessions_door_line *line, const struct lang_list *list,
                                         struct allocator *a, struct lang_records **out,
                                         struct sessions_call_error *err);

// --- Options

// Where an option is: a scope, and the object target names in it (nullptr with global, or for the server's).
struct sessions_call_option_at {
    enum lang_option_scope scope;
    bool global;
    const struct lang_target *target;
};
// The option's own value there as text (an array's items, space between; name[i] one item), appended to out; *set says whether it has
// one of its own there (inherited: or from where it comes from). A target that names nothing is not_found.
STATUS enum status sessions_call_option(struct sessions_door_line *line, const struct sessions_call_option_at *at,
                                        str name, bool inherited, struct buf *out, bool *set,
                                        struct sessions_call_error *err);
// Sets it there from text, as `option set` reads it (a user option, @..., is text as it is; an array's item is
// name[i]); value nullptr unsets it (a table option goes back to its default). Who follows options is told, as after
// `option set`.
STATUS enum status sessions_call_option_set(struct sessions_door_line *line, const struct sessions_call_option_at *at,
                                            str name, const str *value, struct sessions_call_error *err);
// Each of an option set's sets in turn, told as one change: options[i] as sessions_call_option_set takes them, from a
// lang_option_set (scope, global, target, name, and value: text, a number or a flag written as text, or unset).
STATUS enum status sessions_call_options_set(struct sessions_door_line *line, const struct lang_option_set *options,
                                             size_t count, struct sessions_call_error *err);

// The tabs closed that `tab reopen` can bring back, newest first, appended to out: a line each, its reopen line's fields
// with a tab between (what @session-set-dir's closed-windows held before the session set's save). Nothing when the
// world keeps no session set.
STATUS enum status sessions_call_tabs_closed(struct sessions_door_line *line, struct buf *out,
                                             struct sessions_call_error *err);

// The global environment's variables that a program would be given (hidden ones out), into a.
STATUS enum status sessions_call_environment(struct sessions_door_line *line, struct allocator *a,
                                             struct lang_environment **out, struct sessions_call_error *err);

// --- Tabs, panes, sessions, clients

// The pane becomes the active one of its tab, as a click on it makes it.
STATUS enum status sessions_call_pane_select(struct sessions_door_line *line, uint32_t pane,
                                             struct sessions_call_error *err);
// The window shows target (a pane, a tab or a session): its session and tab current, the pane active. client names
// the client by its name ("" for the best one, as a key's own would be).
STATUS enum status sessions_call_show(struct sessions_door_line *line, const struct lang_target *target, str client,
                                      struct sessions_call_error *err);
// The tab target names (or the tab of the pane it names) gets name, which its program no longer changes.
STATUS enum status sessions_call_tab_rename(struct sessions_door_line *line, const struct lang_target *target, str name,
                                            struct sessions_call_error *err);
// What a kill names closes: a pane, a tab (all_others: every other tab of its session) or a session.
STATUS enum status sessions_call_kill(struct sessions_door_line *line, const struct lang_kill *kill,
                                      struct sessions_call_error *err);
// A new session, as `session new` makes one with these (name, tab name, program, native, detached, its size); its
// id, and its first tab's, into the answer, made from a.
STATUS enum status sessions_call_session_new(struct sessions_door_line *line, const struct lang_session_new *how,
                                             struct allocator *a, struct lang_session_new_answer **out,
                                             struct sessions_call_error *err);
// A pane split off the pane target names (below, or right), running program (nullptr: the default), natively (its
// program draws cells) or on a terminal, with the shell in its place when it can't start if keep_shell_on_failure;
// its pane into *made (nullptr: not wanted). run: its app's run, typed (an AppRun), in place of program's words, which
// the pane holds from then on (nullptr: none; borrowed for the call).
struct sessions_call_split {
    const struct lang_target *target;
    bool right;
    const struct lang_program *program;
    const struct lang_app_run *run;
    bool native;
    bool keep_shell_on_failure;
    // cells wide (or high) when has_size, else half; detached: the pane split off stays the active one.
    bool has_size;
    uint32_t cells;
    bool detached;
};
STATUS enum status sessions_call_pane_split(struct sessions_door_line *line, const struct sessions_call_split *how,
                                            uint32_t *made, struct sessions_call_error *err);
// What runs in the pane ends, and program (nullptr: its own words again) starts there, natively or on a terminal.
STATUS enum status sessions_call_pane_respawn(struct sessions_door_line *line, uint32_t pane,
                                              const struct lang_program *program, bool native,
                                              struct sessions_call_error *err);
// The same as a shell's exec asks it: program starts natively, with the shell's umask (nullptr: it has set none).
STATUS enum status sessions_call_pane_exec(struct sessions_door_line *line, uint32_t pane,
                                           const struct lang_program *program, const uint32_t *umask,
                                           struct sessions_call_error *err);
// What runs in the pane ends, and run starts there typed (an AppRun, which the app of the world's taking its case runs,
// handed its values; kb ix-names-concepts-not-words), natively: the pane holds run from then on, so a relaunch, a
// move and the session set bring it back typed. run is borrowed for the call.
STATUS enum status sessions_call_pane_run(struct sessions_door_line *line, uint32_t pane, const struct lang_app_run *run,
                                          struct sessions_call_error *err);
// A new tab (tab new's work): beside the tab beside names (a tab, or a pane's), after it; or else in the session in names
// (nullptr: the one the window shows). Named name ("": by its program), running program (nullptr: the default)
// natively or on a terminal, with the shell in its place when it can't start if keep_shell_on_failure, with tab
// options, in front unless detached; app: an app with one place, whose tab moves here instead. show_to: the client
// switched to it once it has drawn ("" for none). Its tab and pane into *tab and *pane (nullptr: not wanted). run: its
// pane's app's run, typed (an AppRun), in place of program's words, which the pane holds from then on (nullptr: none).
struct sessions_call_tab {
    const struct lang_target *beside;
    const struct lang_target *in;
    str name;
    str app;
    const struct lang_program *program;
    const struct lang_app_run *run;
    bool native;
    bool detached;
    bool keep_shell_on_failure;
    const struct lang_pair *options;
    size_t noptions;
    str show_to;
};
STATUS enum status sessions_call_tab_new(struct sessions_door_line *line, const struct sessions_call_tab *how,
                                         uint32_t *tab, uint32_t *pane, struct sessions_call_error *err);
// The system session made whole (the registry's system_session): failed with why, and when the world has none.
STATUS enum status sessions_call_system_session(struct sessions_door_line *line, struct sessions_call_error *err);
// text on the status line of client ("": the best one) for delay ms (0: until a key, -1: display-time), as the
// world says things; with no client, in the message log.
STATUS enum status sessions_call_say(struct sessions_door_line *line, str client, str text, int64_t delay,
                                     struct sessions_call_error *err);

// --- Channels

// Wakes whoever waits on the channel, or the next wait on it.
STATUS enum status sessions_call_channel_signal(struct sessions_door_line *line, str channel,
                                                struct sessions_call_error *err);

// --- The apps of ix's table (entry's, through the registry's app starter)

// Starts a run of an app in this process, not in a pane, in folder cwd ("": the world's) with these variables added;
// told: it says when it is up (sessions_call_app_up), else it is up as it starts. caller: the pane of the app that
// asks, its World's caller (has_caller false for none). Its run's number into *instance.
// A part's run is started typed (kb ix-names-concepts-not-words): run holds its values, which the part's start
// function (claude_harness_host_app_start, window_offscreen_start, ...) fills, so no caller names an app or gives it
// words. The app of ix's table that takes run's case runs it, found by the case and never by a name (ix/entry's
// entry_app takes): its typed entry is handed run, and the move carries it to the new build. Words (words[0] the app,
// its arguments after) are only a person's, typed in another process and handed on whole (replicant run's).
struct sessions_call_app_start {
    const struct lang_app_run *run; // borrowed for the call
    const str *words;
    size_t count;
    str cwd;
    const struct lang_pair *environment;
    size_t nenvironment;
    bool told;
    bool has_caller;
    uint32_t caller;
    // The streams the app is lent (platform_stdio), its starter's until the run has ended; nullptr for none.
    const struct platform_stdio *stdio;
};
STATUS enum status sessions_call_app_start(struct sessions_door_line *line, const struct sessions_call_app_start *how,
                                           uint64_t *instance, struct sessions_call_error *err);
// The app run instance (the World's caller's) says it is up: whoever waits for that is told.
STATUS enum status sessions_call_app_up(struct sessions_door_line *line, uint64_t instance,
                                        struct sessions_call_error *err);
// The app run instance is asked to end, as its pane's close asks it.
STATUS enum status sessions_call_app_stop(struct sessions_door_line *line, uint64_t instance,
                                          struct sessions_call_error *err);
// What a wait on an app run is told.
struct sessions_call_app_state {
    bool up;
    bool ended;
    int64_t exit;
    struct buf how; // how it ended, the caller's (initialised by the call)
};
// Waits until the app run is up, or with whole until it has ended (at once if so already), its state into out. Ends
// with sessions_call_no_core when the core ends first; a run this world has no record of is not_found.
STATUS enum status sessions_call_app_wait(struct sessions_door_line *line, uint64_t instance, bool whole,
                                          struct sessions_call_app_state *out, struct sessions_call_error *err);
// The apps running in this process, each with the pane it runs in, if one, into a.
STATUS enum status sessions_call_apps(struct sessions_door_line *line, struct allocator *a,
                                      struct lang_running_roles **out, struct sessions_call_error *err);

// --- A function a person types in ix's own shell

// A command a person types in ix's shell is the function it names, called (ix.md 4.2; kb ix-names-concepts-not-words,
// ix-is-functions-commands-only-in-the-shell): `pane split -h` names `pane split` and gives it `-h`. Nothing is
// queued, nothing looked up by name as it runs, and no line is parsed: the words are one command's, as the shell
// gave them.

// The function the first words name, by its place in the language's generated command table (lang_commands); false,
// with err saying why (no such command, or a noun with no verb), for words that name none. Any thread.
STATUS enum status sessions_function_find(const str *words, size_t count, size_t *function, struct error *err);

// One call of a typed function: the function (sessions_function_find's), its words as typed, its name's first (its
// arguments are what follow, read by the language: lang_words_parse), and the pane it was called from (has_caller
// false: none). Or a typed request, borrowed, in place of the function and its words: the function whose request it
// is, called with it (what another ix asks a replicant's world for, which the language read where it was typed).
struct sessions_call_function {
    const struct lang_request *request; // nullptr: function and words
    size_t function;
    const str *words;
    size_t count;
    bool has_caller;
    uint32_t caller;
    str folder; // the one its shell is in: a file it names and a program it starts are from there; empty: where ix is
};
// Calls it on the core's thread, as a person's command (struct sessions_origin's command): what it printed is appended
// to out, a line each; its failure is the call's (sessions_call_failed, its text), as is words that are no call of
// that function. It waits until the function has done (one that waits for something, `channel wait`, until that
// comes), so it is never called on the core's thread.
STATUS enum status sessions_call_function(struct sessions_door_line *line, const struct sessions_call_function *how,
                                          struct buf *out, struct sessions_call_error *err);

#endif
