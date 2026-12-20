// Commands: what one is, its call, runs, targets (cmd.c, cmd-queue.c, cmd-find.c, arguments.c). A command is
// a function (kb ix-is-functions-commands-only-in-the-shell): its arguments are the language's typed request, and it
// is called directly, never found by its name nor parsed from a line; nothing here reads text but parse.h's config
// files.
//
// Runs (cmd-queue.c cut to what waits): a function is called now, with its typed arguments and a sink; the calls
// after it in a run go on in order, and one that waits (a channel, a prompt, a menu, a restore) holds the rest in one
// small record on the core's loop until it is woken. Hooks, and where what a function prints or fails with goes. A
// hook's action is a function whose arguments take values from the event it runs for (lang_program's from_event),
// never `#{hook_pane}`.
#ifndef SESSIONS_COMMAND_H
#define SESSIONS_COMMAND_H

#include "base.h"
#include "language.h"

#include "sessions/key_bindings.h"
#include "sessions/keys.h"

struct sessions_core;

// An array of old_count grown to new_count (old_count 0: a new one; the allocator resizes no
// nullptr).
#define SESSIONS_ARRAY_GROW(a, ptr, old_count, new_count)                                                              \
    ((old_count) == 0 ? (typeof(ptr))alloc_grab((a), (new_count), sizeof *(ptr), alignof(typeof(*(ptr))), ALLOC_SITE)  \
                      : ALLOC_RESIZE((a), (ptr), (old_count), (new_count)))

// What `-t` (or `-s`) finds for a command (cmd-find.c's CMD_FIND_* types and flags).
enum sessions_target_kind {
    SESSIONS_TARGET_NONE,
    SESSIONS_TARGET_SESSION,
    SESSIONS_TARGET_TAB,
    SESSIONS_TARGET_TAB_INDEX,
    SESSIONS_TARGET_PANE,
    SESSIONS_TARGET_CLIENT,
};

struct sessions_sink;

// A command's function (kb ix-is-functions-commands-only-in-the-shell): the core, where it answers, and its typed
// arguments, the request whose case is its own.
typedef enum sessions_cmd_result sessions_command_call(struct sessions_core *core, struct sessions_sink *sink,
                                                       const struct lang_request *request);

// One command: its noun and verb (`pane split`), its piece, its old tmux name and alias (kept for
// the cutover's reader only; nullptr for none), what its target finds, and its function, taking its
// arguments.
struct sessions_command_entry {
    const char *piece;
    const char *noun;
    const char *verb;
    const char *old_name;
    const char *alias;
    const char *usage;
    enum sessions_target_kind target;
    uint32_t flags;
    sessions_command_call *call;
};

// A command's flags (cmd_entry's CMD_*), the C's values.
// Starts the server if none runs (CMD_STARTSERVER).
#define SESSIONS_COMMAND_START_SERVER 0x1u
// A command runs nothing but reads (CMD_READONLY): a read-only client may run it.
#define SESSIONS_COMMAND_READ_ONLY 0x2u
// Runs the after- hook (CMD_AFTERHOOK).
#define SESSIONS_COMMAND_AFTER_HOOK 0x4u
#define SESSIONS_COMMAND_CLIENT_CFLAG 0x8u
#define SESSIONS_COMMAND_CLIENT_TFLAG 0x10u
#define SESSIONS_COMMAND_CLIENT_CANFAIL 0x20u
// Waits while a restore runs in its session (CMD_WAITS_RESTORE).
#define SESSIONS_COMMAND_WAITS_RESTORE 0x40u

// What a target resolved to (struct cmd_find_state): each level by number, with its has_ flag.
// tab_index is the winlink's (the session's index of tab); idx is the index a target asked for,
// which may name no tab yet (`tab new -t :5`).
struct sessions_found {
    bool has_session;
    uint32_t session;
    bool has_tab;
    uint32_t tab;
    bool has_tab_index;
    uint32_t tab_index;
    bool has_pane;
    uint32_t pane;
    bool has_idx;
    uint32_t idx;
};

// A press of a key whose binding is a function (kb ix-is-functions-commands-only-in-the-shell): who
// pressed it and what it is for, handed to the function on the core's thread.
struct sessions_key_press {
    bool has_client;
    uint32_t client;
    // The key, and the mouse with it.
    bool has_event;
    struct sessions_key_event event;
    // What the key is for: the mouse's pane, or the pane in front of the client.
    struct sessions_found current;
};

// One thing a command gave: printed, or failed with.
enum sessions_out_kind {
    SESSIONS_OUT_PRINT,
    SESSIONS_OUT_ERROR,
};

// Where a function answers, and what it is called for (kb ix-is-functions-commands-only-in-the-shell): a function
// takes its typed arguments and this. The client it acts for (its own, else the current one), the current client
// found for it, the key or mouse event that called it, the current target (which it may move for the calls after it),
// what its target found (what its after- hook is for), whether a key's repeat called it (CMDQ_STATE_REPEAT), whether
// whoever typed it reads what it prints (ix's shell), the run it is called in (by number: one that waits keeps it, to
// be woken by it), and where what it prints, or why it fails, goes: put, told to.
struct sessions_sink {
    struct allocator *a;
    bool has_client;
    uint32_t client;
    bool has_target_client;
    uint32_t target_client;
    bool has_event;
    struct sessions_key_event event;
    struct sessions_found current;
    struct sessions_found target;
    bool repeat;
    bool typed;
    uint64_t run;
    void (*put)(void *to, enum sessions_out_kind kind, str text);
    void *to;
};

// Says text, what a function prints (cmdq_print).
void sessions_sink_print(struct sessions_sink *sink, str text);
// Says why a function fails (cmdq_error).
void sessions_sink_fail(struct sessions_sink *sink, str text);
[[gnu::format(printf, 2, 3)]] void sessions_sink_failf(struct sessions_sink *sink, const char *format, ...);

// What the event a hook runs for captured (notify.c's hook_* formats): the subject's numbers and
// names as they were, so a pane gone by then (pane-exited) still names itself. Its texts are its
// own, from the allocator given to sessions_hook_facts_init.
struct sessions_hook_facts {
    struct buf hook;
    bool has_pane;
    uint32_t pane;
    bool has_tab;
    uint32_t tab;
    bool has_tab_name;
    struct buf tab_name;
    bool has_session;
    uint32_t session;
    bool has_session_name;
    struct buf session_name;
    bool has_client;
    struct buf client;
};

// Empty facts for the hook name, from a.
struct sessions_hook_facts *sessions_hook_facts_new(struct allocator *a, str hook);
struct sessions_hook_facts *sessions_hook_facts_clone(struct allocator *a, const struct sessions_hook_facts *f);
// Frees the facts; nullptr does nothing.
void sessions_hook_facts_free(struct allocator *a, struct sessions_hook_facts *f);

// --- Runs: calls in order, and what waits --------------------------------------------------------------

// A run's flags. A key's repeat called it (CMDQ_STATE_REPEAT; SESSIONS_RUN_REPEAT is key_bindings.h's), and hooks
// don't run for what its calls do (a hook's own calls).
#define SESSIONS_RUN_NO_HOOKS 0x4u

// Who is told what a run's calls printed or why one failed, in its place: a function typed in ix's own shell
// (calls_function.c). done is told once its last call is done, or gone when the core ends first.
struct sessions_teller {
    void (*print)(void *ctx, str text);
    void (*fail)(void *ctx, str text);
    void (*done)(void *ctx, bool gone);
    void *ctx;
};

// Where a run's calls come from and what they are called for: the client (its own, else the current one), the
// current target, the key or mouse event, the run's flags, the facts of the hook it runs for, the config file and
// line it was read from, and who reads what it prints (has_teller; else a person's command says it to its client and
// the message log, a key's says its failure as a key's). Its hook facts and file are its own: a function taking an
// origin takes them.
struct sessions_origin {
    bool has_client;
    uint32_t client;
    struct sessions_found current;
    bool has_event;
    struct sessions_key_event event;
    uint32_t flags;
    struct sessions_hook_facts *hook;
    bool has_file;
    struct buf file;
    uint32_t line;
    // Its functions are a person's commands (a config file's lines, what he typed): what runs is said in the message
    // log, and their after- and command-error hooks run.
    bool command;
    bool has_teller;
    struct sessions_teller teller;
};

// Frees what an origin holds (its hook facts and file; a teller is told gone), leaving it empty.
void sessions_origin_drop(struct allocator *a, struct sessions_origin *origin);
// The origin of the run a function is called in, for calls made later in its place (a menu's, a prompt's): its client,
// current target, event, flags, hook facts and file; no teller.
void sessions_sink_origin(const struct sessions_sink *sink, struct sessions_origin *out);

// A step of the core's own in a run, in its turn: called with the run's sink and its data. One that waits
// (SESSIONS_CMD_WAIT) is called again once its run is woken. Frees its data when it goes.
typedef enum sessions_cmd_result sessions_run_fn(struct sessions_core *core, struct sessions_sink *sink, void *data);
typedef void sessions_run_data_drop(struct allocator *a, void *data);

// Calls actions (taken) in order with origin (taken), now: each function with its typed arguments and the run's sink,
// each call with who it is for. One that waits (SESSIONS_CMD_WAIT) holds the rest, which go on once it is woken
// (sessions_run_continue): the run is the one small record the core's loop keeps for it. A person's command waiting
// for a restore is held so too (the outlet's restore_hold).
void sessions_run(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions);
// The same on the loop's next pass (what a hook or a change's notice runs, after what runs now).
void sessions_run_later(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions);
// Actions (taken; nullptr for none), then a step of the core's own (fn with data, freed by drop; nullptr for none),
// in a run of their own with origin (taken): now, or on the loop's next pass (later).
void sessions_run_then(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions,
                       sessions_run_fn *fn, void *data, sessions_run_data_drop *drop, bool later);
// Actions (taken) the function sink is called in has run next in its place, before the rest (a config file's lines,
// in the turn of the load that reads it); then fn with data, if fn is not nullptr.
void sessions_sink_then(struct sessions_core *core, struct sessions_sink *sink, struct sessions_actions *actions,
                        sessions_run_fn *fn, void *data, sessions_run_data_drop *drop);
// The sink of a waiting run, by its number (sink->run as the function that waits was called), to say what it printed
// or why it failed once woken; nullptr when the run is gone.
struct sessions_sink *sessions_run_sink(struct sessions_core *core, uint64_t run);
// Wakes a waiting run (cmdq_continue): the loop goes on with it on its next pass. Nothing for a run that is gone.
void sessions_run_continue(struct sessions_core *core, uint64_t run);
// The loop's pass: the runs woken and those for later go on, each until it waits or is done; how many steps ran.
uint32_t sessions_runs_pass(struct sessions_core *core);
// Whether a run waits for anything, or has something left for later.
bool sessions_runs_waiting(const struct sessions_core *core);
// The call running is a hook's own (its run has SESSIONS_RUN_NO_HOOKS): a change's notice runs no hook.
bool sessions_runs_without_hooks(const struct sessions_core *core);
// What a person's command says to a client, said there: an error to its status line, or to the message log and the
// client with no session (cmdq_error's paths).
void sessions_run_say_error(struct sessions_core *core, uint32_t client, str text);

// What the runs need from the server and restore, handed to them at start; with none, what would go there is not
// said (a test's core).
struct sessions_run_outlet {
    // A command's text for a client (server_client_print): an attached client's view.
    void (*print)(struct sessions_core *core, uint32_t client, str text);
    // A command's error for a client with no session (file_error), which then exits 1.
    void (*error)(struct sessions_core *core, uint32_t client, str text);
    // The message on an attached client's status line (status_message_set).
    void (*status)(struct sessions_core *core, uint32_t client, str text);
    // A line of the message log (server_add_message).
    void (*message)(struct sessions_core *core, str line);
    // A config's error (cfg_add_cause).
    void (*config_cause)(struct sessions_core *core, str cause);
    // The log's "command failed" line: the function's noun and verb (nullptr for none) and its message.
    void (*failed)(struct sessions_core *core, const str *command, str message);
    // Whether a person's command waits for a restore running in its session (session_set_hold): *wait, with the run
    // that waits recorded to be woken; failing says why it can't.
    enum status (*restore_hold)(struct sessions_core *core, const struct lang_request *request, uint64_t run,
                                uint32_t client, bool *wait, struct error *err);
    // A function ran: the state saved may have changed.
    void (*changed)(struct sessions_core *core);
};

struct sessions_runs;
struct sessions_runs *sessions_runs_new(struct allocator *a);
// The runs left go, their tellers told gone.
void sessions_runs_free(struct sessions_core *core, struct sessions_runs *runs);
void sessions_runs_set_outlet(struct sessions_core *core, const struct sessions_run_outlet *outlet);

// Calls a hook (named by facts, taken) for a function's call (sink; nullptr for none), with session picking whose hook
// option (nullptr or gone: the global session options') and current as its target (cmdq_insert_hook): its functions
// now, each in its turn; its compiled calls on the loop's next pass. Nothing if it has no actions or the call is a
// hook's own.
void sessions_sink_hook(struct sessions_core *core, const struct sessions_sink *sink, const uint32_t *session,
                        const struct sessions_found *current, struct sessions_hook_facts *facts);
// notify_add's: the hook name run on the loop's next pass with this target, with no hooks of its own
// (sessions_notify_run_hook).
void sessions_run_hook_later(struct sessions_core *core, str name, const struct sessions_found *target);
// The program a request runs, where it has one (TabNew, PaneSplit, SessionNew, ...); nullptr for
// none.
struct lang_program *sessions_request_program(const struct lang_request *request);
// An error answer of kind (server_tool_new_error), from a.
struct lang_answer *sessions_answer_error(struct allocator *a, enum lang_error_kind kind, str message);

// --- Finding a target -------------------------------------------------------------------------------

// Prefer a session no client is attached to (CMD_FIND_PREFER_UNATTACHED).
#define SESSIONS_FIND_PREFER_UNATTACHED 0x1u
// Say nothing on failure (CMD_FIND_QUIET).
#define SESSIONS_FIND_QUIET 0x2u
// A tab index, which may name no tab yet (CMD_FIND_WINDOW_INDEX).
#define SESSIONS_FIND_WINDOW_INDEX 0x4u
// The marked pane is the default (CMD_FIND_DEFAULT_MARKED).
#define SESSIONS_FIND_DEFAULT_MARKED 0x8u
// Names only exactly (CMD_FIND_EXACT_SESSION, CMD_FIND_EXACT_WINDOW).
#define SESSIONS_FIND_EXACT_SESSION 0x10u
#define SESSIONS_FIND_EXACT_WINDOW 0x20u
// Failing is no error: nothing found (CMD_FIND_CANFAIL).
#define SESSIONS_FIND_CANFAIL 0x40u

// Whether a state names a live session, one of its winlinks, that winlink's tab and a pane in it
// (cmd_find_valid_state).
bool sessions_find_valid(const struct sessions_core *core, const struct sessions_found *found);
// A session's current tab and its active pane (cmd_find_from_session).
void sessions_find_from_session(const struct sessions_core *core, uint32_t session, struct sessions_found *out);
// A winlink: its session, tab and the tab's active pane (cmd_find_from_winlink); false for none.
bool sessions_find_from_winlink(const struct sessions_core *core, uint32_t session, uint32_t idx,
                                struct sessions_found *out);
// A session and a tab in it (cmd_find_from_session_window); false for none.
bool sessions_find_from_session_tab(const struct sessions_core *core, uint32_t session, uint32_t tab,
                                    struct sessions_found *out);
// A winlink and a pane in it (cmd_find_from_winlink_pane); false for none.
bool sessions_find_from_winlink_pane(const struct sessions_core *core, uint32_t session, uint32_t idx, uint32_t pane,
                                     struct sessions_found *out);
// The pane, tab and session under a mouse event (cmd_find_from_mouse); false for none.
bool sessions_find_from_mouse(const struct sessions_core *core, const struct sessions_mouse *m,
                              struct sessions_found *out);
// cmd_find_from_nothing, cmd_find_from_window, cmd_find_from_pane: the found target into out,
// cleared when there is none.
void sessions_find_from_nothing(const struct sessions_core *core, struct sessions_found *out);
void sessions_find_from_tab(const struct sessions_core *core, uint32_t tab, struct sessions_found *out);
void sessions_find_from_pane(const struct sessions_core *core, uint32_t pane, struct sessions_found *out);
// cmd_find_from_client: an attached client's session, current tab and pane; an unattached one's
// from the pane it runs in, if any, else from nothing.
void sessions_find_from_client(const struct sessions_core *core, uint32_t client, struct sessions_found *out);
// The pane a client runs in, if it runs in one of this world's (cmd_find_inside_pane): the pane
// whose terminal is the client's, else (Windows) the pane whose job holds the client's process,
// else the pane a piece says owns it.
bool sessions_find_inside_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane);
// The client a command with no -c acts for (cmd_find_best_client), of a session if given; false
// for none.
bool sessions_find_best_client(const struct sessions_core *core, const uint32_t *session, uint32_t *client);
// The text tmux reads a typed target as (the C glue's at_glue_target_text), appended to out; false
// for a target naming nothing.
bool sessions_find_target_text(const struct lang_target *target, struct buf *out);
// Splits target text (nullptr or empty for none) into its parts and resolves it for a kind
// (cmd_find_target), for what the function is called for (its current target, client and event). A failure is said
// to it as tmux says it (unless quiet) and is status_failed with err's message; with CANFAIL it is no failure but
// nothing found.
STATUS enum status sessions_find_target(const struct sessions_core *core, struct sessions_sink *sink, const str *target,
                                        enum sessions_target_kind kind, uint32_t flags, struct sessions_found *out,
                                        struct error *err);
// A command's typed target of a kind (nullptr for none), with find flags (cmd_find_target).
STATUS enum status sessions_find_resolve(const struct sessions_core *core, struct sessions_sink *sink,
                                         const struct lang_target *target, enum sessions_target_kind kind,
                                         uint32_t flags, struct sessions_found *out, struct error *err);
// A client by its name or its tty's path (with or without /dev/), attached ones only
// (cmd_find_client's search); false for none.
bool sessions_find_client_by_name(const struct sessions_core *core, str name, uint32_t *client);
// The current client (cmd_find_current_client, quiet): the function's own client if attached, else the best client of
// the session holding the pane it runs in, else of the best session.
bool sessions_find_current_client(const struct sessions_core *core, const struct sessions_sink *sink, uint32_t *client);
// The client a command names (-c or -t), or the current one with none (cmd_find_client); unless
// quiet, a failure is said to the function.
bool sessions_find_client(const struct sessions_core *core, struct sessions_sink *sink,
                          const struct lang_target *target, bool quiet, uint32_t *client);

// --- cmd.c and arguments.c ----------------------------------------------------------------------

// A mouse event's position in a pane, from the pane's top left (cmd_mouse_at): the event's, or
// with last the one before it (a drag's start); false outside the pane.
bool sessions_mouse_at(const struct sessions_core *core, uint32_t pane, const struct sessions_mouse *m, bool last,
                       uint32_t *x, uint32_t *y);
// The session and winlink index under a mouse event (cmd_mouse_window): its tab, or the session's
// current one when it names none.
bool sessions_mouse_tab(const struct sessions_core *core, const struct sessions_mouse *m, uint32_t *session,
                        uint32_t *idx);
// The session, winlink index and pane under a mouse event (cmd_mouse_pane): its pane, or the tab's
// active one when it names none; false for a pane not in that tab.
bool sessions_mouse_pane(const struct sessions_core *core, const struct sessions_mouse *m, uint32_t *session,
                         uint32_t *idx, uint32_t *pane);
// A typed size in cells (args_string_percentage): cells as given, or a percentage (0 to 100) of
// total; either must lie between min and max, with strtonum's wording.
STATUS enum status sessions_size_cells(const struct lang_size *size, int64_t min, int64_t max, int64_t total,
                                       int64_t *out, struct error *err);
// A word as command text (args_escape), appended to out: `''` for an empty word, a lone special
// character escaped, otherwise double quotes for one holding `#';${}%` or a space, single quotes for
// one holding a double quote, with the visible escapes and a leading `~` kept literal.
void sessions_args_escape(str s, struct buf *out);
// Words as one command line, each quoted as the command line would (cmd_stringify_argv), appended to
// out.
void sessions_stringify_argv(const str *argv, size_t argc, struct buf *out);

#endif
