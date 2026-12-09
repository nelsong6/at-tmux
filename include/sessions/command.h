// Commands: what one is, its queue item, the queue, targets (cmd.c, cmd-queue.c, cmd-find.c,
// arguments.c). A command's input is the language's typed request; nothing here parses text but
// parse.h, a person's command line and config files.
//
// The queue: the global queue and one per client, items that run, wait and continue, the state a
// run of commands shares (the current target, the event that ran them, its flags, the tool
// request they answer), hooks, and where what a command prints or fails with goes. An item is a
// typed request, a compiled handler or a callback. A hook's action is a typed request whose
// program takes arguments from the event it runs for (lang_program's from_event), never
// `#{hook_pane}`.
#ifndef SESSIONS_COMMAND_H
#define SESSIONS_COMMAND_H

#include "base.h"
#include "language.h"

#include "sessions/key_bindings.h"
#include "sessions/keys.h"

struct sessions_core;
struct sessions_item;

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

// A command's function: the core, its queue item (the typed request is the item's).
typedef enum sessions_cmd_result sessions_command_exec(struct sessions_core *core, struct sessions_item *item);

// One command: its noun and verb (`pane split`), its piece, its old tmux name and alias (kept for
// the cutover's reader only; nullptr for none), what its target finds, and its function.
struct sessions_command_entry {
    const char *piece;
    const char *noun;
    const char *verb;
    const char *old_name;
    const char *alias;
    const char *usage;
    enum sessions_target_kind target;
    uint32_t flags;
    sessions_command_exec *exec;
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

// Where the commands of a queue item came from, and what they run with (the state cmdq_state
// carried): what a menu or prompt keeps to run its action later "with the item's state". Its hook
// facts and file are its own; a function taking an origin takes them.
struct sessions_origin {
    struct sessions_found current;
    bool has_event;
    struct sessions_key_event event;
    uint32_t flags;
    // The tool request the commands answer (server-tool.c's sink), by its number.
    bool has_answer;
    uint64_t answer;
    struct sessions_hook_facts *hook;
    // The config file and line the commands were read from.
    bool has_file;
    struct buf file;
    uint32_t line;
    // A global key's: whether the client's terminal had the focus when it was pressed
    // (global_key_terminal_foreground).
    bool has_terminal_foreground;
    bool terminal_foreground;
};

// Frees what an origin holds (its hook facts and file), leaving it empty.
void sessions_origin_drop(struct allocator *a, struct sessions_origin *origin);

// --- Items ----------------------------------------------------------------------------------------

// A state's flags (CMDQ_STATE_*); SESSIONS_STATE_REPEAT (0x1) is key_bindings.h's.
// Hooks don't run for what this state's items do (a hook's own commands).
#define SESSIONS_STATE_NO_HOOKS 0x4u
// Its commands came from a client below the server's integrity level (server-low.c).
#define SESSIONS_STATE_LOW_TRUST 0x8u

// A callback item's function (cmdq_get_callback): the core and the item, for its client and so
// it can print or fail, with its data.
typedef enum sessions_cmd_result sessions_item_callback(struct sessions_core *core, struct sessions_item *item,
                                                        void *data);
// Frees a callback's data when its item goes.
typedef void sessions_item_data_drop(struct allocator *a, void *data);

enum sessions_work_kind {
    // A typed request; its entry, once known (found from the request's command name).
    SESSIONS_WORK_COMMAND,
    // A compiled handler, by the name the registry knows it by.
    SESSIONS_WORK_HANDLER,
    // A callback, with the name sessions_queue_waits_last knows it by.
    SESSIONS_WORK_CALLBACK,
};

// One thing a command gave: printed, failed with, or its typed answer.
enum sessions_out_kind {
    SESSIONS_OUT_PRINT,
    SESSIONS_OUT_ERROR,
    // The error just given was a target that doesn't exist.
    SESSIONS_OUT_NOT_FOUND,
    SESSIONS_OUT_ANSWER,
};

struct sessions_out {
    enum sessions_out_kind kind;
    struct buf text;
    struct lang_answer *answer; // SESSIONS_OUT_ANSWER, owned
};

struct sessions_queue_state;

struct sessions_item {
    struct allocator *a;
    // SESSIONS_WORK_COMMAND: the request (owned) and its entry once known.
    struct lang_request *request;
    const struct sessions_command_entry *entry;
    // SESSIONS_WORK_HANDLER's static name, or SESSIONS_WORK_CALLBACK's.
    const char *handler;
    sessions_item_callback *callback;
    void *data;
    sessions_item_data_drop *data_drop;
    // The event a hook's item runs for (owned), or nullptr.
    struct sessions_hook_facts *hook;
    uint64_t id;
    // What it gave, delivered after each run (to its client, the message log or its tool).
    struct sessions_out *out;
    size_t nout;
    size_t out_cap;
    // When it ran, in nanoseconds since the epoch; 0 before.
    int64_t time;
    // The queue's own.
    struct sessions_queue_state *state;
    // `[pane split/7]`, for the log.
    struct buf name;
    // The config file and line it was read from (has_file).
    struct buf file;
    // The key or mouse event that ran it, if a binding did (cmdq_get_event; has_event).
    struct sessions_key_event event;
    enum sessions_work_kind kind;
    uint32_t client;        // has_client
    uint32_t target_client; // has_target_client
    uint32_t line;
    // Items of one command line or file; an error drops the rest of its group.
    uint32_t group;
    uint32_t number;
    uint32_t queue; // has_queue
    struct sessions_found source;
    struct sessions_found target;
    // The state's current target, which a command may change for those after it.
    struct sessions_found current;
    bool has_client;
    bool has_target_client;
    bool has_event;
    // Ran by a client below the server's integrity level (server-low.c).
    bool low_trust;
    bool has_file;
    // A global key's: whether the client's terminal had the focus.
    bool has_terminal_foreground;
    bool terminal_foreground;
    bool has_queue;
    bool fired;
    bool waiting;
};

// An item running a request (taken; cmdq_get_command's one command); its entry is found when it
// runs.
struct sessions_item *sessions_item_command(struct sessions_core *core, struct lang_request *request);
// An item running a request (taken) by a known entry (the queue's own tests, a piece holding it).
struct sessions_item *sessions_item_with_entry(struct sessions_core *core, const struct sessions_command_entry *entry,
                                               struct lang_request *request);
// An item running a handler by name.
struct sessions_item *sessions_item_handler(struct sessions_core *core, const char *name);
// A callback item (cmdq_get_callback): its static name, function and data (taken; drop frees it,
// nullptr for none).
struct sessions_item *sessions_item_callback_new(struct sessions_core *core, const char *name,
                                                 sessions_item_callback *callback, void *data,
                                                 sessions_item_data_drop *drop);
// An item that fails with error when it runs (cmdq_get_error).
struct sessions_item *sessions_item_error_item(struct sessions_core *core, str error);
// Frees an item no queue holds, and its share of its state (answering no tool).
void sessions_item_free(struct sessions_item *item);

// Shows text from the command (cmdq_print).
void sessions_item_print(struct sessions_item *item, str text);
// Shows the command's error (cmdq_error).
void sessions_item_error(struct sessions_item *item, str text);
[[gnu::format(printf, 2, 3)]] void sessions_item_errorf(struct sessions_item *item, const char *format, ...);
// The error just given was a target not found (a tool's answer says so).
void sessions_item_not_found(struct sessions_item *item);
// The command's typed answer (taken), for a tool that asked (answer.c).
void sessions_item_answer(struct sessions_item *item, struct lang_answer *answer);
// Whether a tool takes this item's answer (answer_wanted).
bool sessions_item_answer_wanted(const struct sessions_item *item);
// The tool request this item's commands answer, by its number; false for none.
bool sessions_item_answer_request(const struct sessions_item *item, uint64_t *request);
// What a menu, prompt or delayed action keeps to run later as this item's commands would: its
// current target, event and flags (never its tool's answer), into out (the caller's to drop).
void sessions_item_origin(const struct sessions_item *item, struct sessions_origin *out);
// What an item's target found (cmdq_get_target), into out.
void sessions_item_target(const struct sessions_item *item, struct sessions_found *out);
// An item's client (cmdq_get_client); false for none.
bool sessions_item_client(const struct sessions_item *item, uint32_t *client);

// --- The queue --------------------------------------------------------------------------------------

// What the queue needs from the server and restore (chunks 9, 10, 17), handed to it at start;
// without one, what would go there is kept in the queue's undelivered list (tests, a server not
// yet started).
struct sessions_queue_outlet {
    // A command's text for a client (server_client_print): a command-line client's stdout, an
    // attached client's view.
    void (*print)(struct sessions_core *core, uint32_t client, str text);
    // A command's error for a client with no session (file_error), which then exits 1.
    void (*error)(struct sessions_core *core, uint32_t client, str text);
    // The message on an attached client's status line (status_message_set).
    void (*status)(struct sessions_core *core, uint32_t client, str text);
    // A line in the message log (server_add_message).
    void (*message)(struct sessions_core *core, str line);
    // A config file's error, `file:line: message` (cfg_add_cause).
    void (*config_cause)(struct sessions_core *core, str cause);
    // The log's "command failed" line (log_message); command nullptr for an item with none.
    void (*failed)(struct sessions_core *core, const str *command, str message);
    // Whether a command that waits for a restore runs now (session_set_hold): status_ok with
    // *wait true holds it, status_failed fails it with err's reason.
    enum status (*restore_hold)(struct sessions_core *core, const struct sessions_item *item, uint32_t client,
                                bool *wait, struct error *err);
    // A command ran: the session set may have changed (session_set_changed).
    void (*changed)(struct sessions_core *core);
};

// What a command gave with no outlet to deliver it to, as the outlet's function would have had it.
enum sessions_undelivered_kind {
    SESSIONS_UNDELIVERED_PRINT,
    SESSIONS_UNDELIVERED_ERROR,
    SESSIONS_UNDELIVERED_STATUS,
    SESSIONS_UNDELIVERED_MESSAGE,
    SESSIONS_UNDELIVERED_CONFIG_CAUSE,
};

struct sessions_undelivered {
    enum sessions_undelivered_kind kind;
    bool has_client;
    uint32_t client;
    struct buf text;
};

// A tool's answer with no sink registered.
struct sessions_answered {
    uint64_t request;
    struct lang_answer *answer;
};

struct sessions_queue_list;
struct sessions_queue_delayed;

struct sessions_queue {
    struct allocator *a;
    // The global queue first, then each client's by number.
    struct sessions_queue_list *queues;
    size_t nqueues;
    size_t queues_cap;
    struct sessions_queue_delayed *delayed;
    size_t ndelayed;
    size_t delayed_cap;
    uint64_t next_id;
    uint32_t next_group;
    uint32_t number;
    bool has_outlet;
    struct sessions_queue_outlet outlet;
    struct sessions_undelivered *undelivered;
    size_t nundelivered;
    size_t undelivered_cap;
    struct sessions_answered *answered;
    size_t nanswered;
    size_t answered_cap;
};

// The core's queue (core.c makes and frees it); its items and states go with it.
struct sessions_queue *sessions_queue_new(struct allocator *a);
void sessions_queue_free(struct sessions_core *core, struct sessions_queue *q);
// Drops the undelivered and answered lists' entries.
void sessions_queue_clear_undelivered(struct sessions_queue *q);

// Appends an item (taken) to a client's queue (nullptr: the global one), run for that client, with
// a state of its own (cmdq_append).
void sessions_queue_append(struct sessions_core *core, const uint32_t *client, struct sessions_item *item);
// Appends items to a client's queue (queue nullptr: the server's), for a client, sharing one state
// made from origin (taken) and one group (cmdq_get_command and cmdq_append_to); the items are
// taken. A client's item on the global queue doesn't wait behind a command holding the client's
// own queue (cmdq_append_server).
void sessions_queue_append_with(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                struct sessions_origin *origin, struct sessions_item **items, size_t count);
// Runs actions (taken) on a client's queue (queue nullptr: the server's), for a client, with an
// origin (taken): a binding while its client shows a menu runs from the server's queue.
void sessions_queue_run_actions_on(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                   struct sessions_origin *origin, struct sessions_actions *actions);
// Runs actions (taken; a binding's, a menu pick's, a prompt's answer) for a client on its queue,
// with an origin (taken).
void sessions_queue_run_actions(struct sessions_core *core, const uint32_t *client, struct sessions_origin *origin,
                                struct sessions_actions *actions);
// Actions (taken) run next, right after an item and with its state (its client, target and
// event), as cmdq_insert_after does: how a handler acts, and a hook's commands.
void sessions_queue_insert_actions_after(struct sessions_core *core, const struct sessions_item *item,
                                         struct sessions_actions *actions);
// Puts actions (taken; a key's binding) after an item with a state of their own made from origin
// (taken): the key's event, target and flags (key_bindings_dispatch's cmdq_new_state).
void sessions_queue_insert_after_with(struct sessions_core *core, const struct sessions_item *after,
                                      struct sessions_origin *origin, struct sessions_actions *actions);
// Puts items (taken; a callback, a config's commands) after another, in order, sharing its state
// (cmdq_insert_after).
void sessions_queue_insert_items_after(struct sessions_core *core, const struct sessions_item *after,
                                       struct sessions_item **items, size_t count);
// The same for an item known only by its number (one that is waiting: config load's next file, a
// prompt's or confirm's answer, display-panes' pick), sharing its state. The number of the last
// item inserted into *last; false (the items freed) if after is no longer queued.
bool sessions_queue_insert_items_after_id(struct sessions_core *core, uint64_t after, struct sessions_item **items,
                                          size_t count, uint64_t *last);
// Actions (taken) right after the item numbered after, with its state.
bool sessions_queue_insert_after_id(struct sessions_core *core, uint64_t after, struct sessions_actions *actions,
                                    uint64_t *last);
// Actions (taken) run on an item's queue for its client with its origin once delay_ms has passed
// (a compiled pause: double-click's copy waits 0.3 s so the selection shows). The item does not
// wait for it.
void sessions_queue_insert_after_delay(struct sessions_core *core, const struct sessions_item *after, uint64_t delay_ms,
                                       struct sessions_actions *actions);
// The queue's timer kind (SESSIONS_SOURCE_TIMER's timer_kind) for a delayed insert.
#define SESSIONS_TIMER_QUEUE_DELAY 16
// A delayed insert's timer fired: its actions are queued. False if it was no delayed insert's.
bool sessions_queue_timer(struct sessions_core *core, uint32_t n);
// Queues the hook named by facts (taken), after item (or on the global queue), with a state of its
// own that runs no hooks, for the event the facts describe and with current as its target
// (cmdq_insert_hook). Nothing if the hook has no actions or item's state runs none. session picks
// whose hook option (nullptr or gone: the global session options').
void sessions_queue_insert_hook(struct sessions_core *core, const struct sessions_item *item, const uint32_t *session,
                                const struct sessions_found *current, struct sessions_hook_facts *facts);
// notify_add's cmdq_append of notify_callback: the hook name queued with this target, to run as a
// global queue item with no hooks of its own (the queue calls sessions_notify_run_hook).
void sessions_queue_hook(struct sessions_core *core, str name, const struct sessions_found *target);
// Resumes a waiting item (cmdq_continue); the loop runs it on its next pass.
void sessions_queue_continue(struct sessions_core *core, uint64_t id);
// The queued item numbered id, or nullptr: a waiting item's own, to print, fail or answer once
// woken; sessions_queue_deliver then delivers what it gave.
struct sessions_item *sessions_queue_find(struct sessions_core *core, uint64_t id);
void sessions_queue_deliver(struct sessions_core *core, struct sessions_item *item);
// Whether item id waits and is all its queue has left to run but a callback named callback after
// it (cmdq_waits_last: a command client's done callback).
bool sessions_queue_waits_last(const struct sessions_core *core, uint64_t id, const char *callback);
// A gone client's commands not run yet are dropped; its callbacks still run (so its done callback
// ends it). Whether anything is left on its queue (cmdq_drop_commands).
bool sessions_queue_drop_commands(struct sessions_core *core, uint32_t client);
// A client's queue goes with it (cmdq_free); anything still on it is dropped.
void sessions_queue_free_client(struct sessions_core *core, uint32_t client);
// Whether a client's (nullptr: the global) queue is empty (cmdq_empty).
bool sessions_queue_is_empty(const struct sessions_core *core, const uint32_t *client);
// The command running asked for no hooks (cmdq_running's CMDQ_STATE_NOHOOKS).
bool sessions_queue_running_without_hooks(const struct sessions_core *core);
// The item a queue is running (cmdq_running), by number; false for none.
bool sessions_queue_running(const struct sessions_core *core, const uint32_t *client, uint64_t *id);
// How many items a queue holds, and the number of the one at a place from its front (0 for none).
size_t sessions_queue_count(const struct sessions_core *core, const uint32_t *client);
uint64_t sessions_queue_id_at(const struct sessions_core *core, const uint32_t *client, size_t at);
// Runs the global queue, then every client's (cmdq_next for each); the number of items run.
uint32_t sessions_queue_run(struct sessions_core *core);
// Runs one queue until it is empty or its first item waits (cmdq_next); the number of items run.
uint32_t sessions_queue_next(struct sessions_core *core, const uint32_t *client);
// Runs one command item now, as the queue would (cmdq_fire_command), for a test that reaches past
// the queue's loop.
enum sessions_cmd_result sessions_queue_fire_command(struct sessions_core *core, struct sessions_item *item);
// Takes the front item off a queue, for the same tests; nullptr for none.
struct sessions_item *sessions_queue_pop_front(struct sessions_core *core, const uint32_t *client);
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
// (cmd_find_target). A failure is given to the item as tmux gives it (unless quiet) and is
// status_failed with err's message; with CANFAIL it is no failure but nothing found.
STATUS enum status sessions_find_target(const struct sessions_core *core, struct sessions_item *item, const str *target,
                                        enum sessions_target_kind kind, uint32_t flags, struct sessions_found *out,
                                        struct error *err);
// A command's typed target of a kind (nullptr for none), with find flags (cmd_find_target).
STATUS enum status sessions_find_resolve(const struct sessions_core *core, struct sessions_item *item,
                                         const struct lang_target *target, enum sessions_target_kind kind,
                                         uint32_t flags, struct sessions_found *out, struct error *err);
// A client by its name or its tty's path (with or without /dev/), attached ones only
// (cmd_find_client's search); false for none.
bool sessions_find_client_by_name(const struct sessions_core *core, str name, uint32_t *client);
// The current client (cmd_find_current_client, quiet): the item's own if attached, else the best
// client of the session holding the pane it runs in, else of the best session.
bool sessions_find_current_client(const struct sessions_core *core, const struct sessions_item *item, uint32_t *client);
// The client a command names (-c or -t), or the current one with none (cmd_find_client); unless
// quiet, a failure is given to the item.
bool sessions_find_client(const struct sessions_core *core, struct sessions_item *item,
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
// The template with its first `%%` or `%idx` replaced by s (cmd_template_replace), appended to
// out; `%%%` or `%idx%` puts s with `"`, `\`, `$`, `;` and `~` escaped by a backslash. A person's
// prompt template is the only text this is for.
void sessions_template_replace(str template, str s, uint32_t idx, struct buf *out);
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

// --- Unported (chunk 14) ------------------------------------------------------------------------

// Every wait-for channel woken and its waiters let go, as the server ends (wait_for_flush).
void sessions_channel_flush(struct sessions_core *core);

// new-window -W's waits for a pane's first drawing given up, saying why (new_tab_draw_end).
void sessions_new_tab_draw_end(struct sessions_core *core, uint32_t pane, const char *why);
// A pane that drew lets a new-window -W waiting for it go on (new_tab_draw_check).
void sessions_new_tab_draw_check(struct sessions_core *core, uint32_t pane);
// A client has gone: a new-window -W it was waiting in is given up (new_tab_draw_client_lost).
void sessions_new_tab_draw_client_lost(struct sessions_core *core, uint32_t client);

// --- Unported (chunk 15) ------------------------------------------------------------------------

// args_string_percentage: a number, or a percentage of curval, between min and max.
STATUS enum status sessions_string_percentage(str s, int64_t min, int64_t max, int64_t curval, int64_t *out,
                                              struct error *err);

// The wait-for waits a move carried for a client given up (cmd_wait_for's cancel of a client):
// how many there were.
size_t sessions_channel_cancel_client(struct sessions_core *core, uint32_t client);

#endif
