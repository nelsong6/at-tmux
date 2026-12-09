// Commands: what one is, its queue item, targets, answers (cmd.c, cmd-queue.c, cmd-find.c). A
// command's input is the language's typed request.
//
// Chunk 6 ports this area; chunk 3 declared what the options, the bindings and the registry use.
// Its functions here are stubs in src/unported.c until then.
#ifndef SESSIONS_COMMAND_H
#define SESSIONS_COMMAND_H

#include "base.h"
#include "language.h"

#include "sessions/key_bindings.h"
#include "sessions/keys.h"

struct sessions_core;
struct sessions_item;
struct sessions_hook_facts;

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

// A command runs nothing but reads (CMD_READONLY): a read-only client may run it.
#define SESSIONS_COMMAND_READ_ONLY 0x2u
// Starts the server if none runs (CMD_STARTSERVER).
#define SESSIONS_COMMAND_START_SERVER 0x1u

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

// Where the commands of a queue item came from, and what they run with (the state cmdq_state
// carried).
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

// --- Unported (chunk 6) -------------------------------------------------------------------------

// An item that fails with error when it runs (cmdq_get_error).
struct sessions_item *sessions_item_error_item(struct sessions_core *core, str error);
// Puts items after another in its queue, in order (cmdq_insert_after); the items are taken.
void sessions_queue_insert_items_after(struct sessions_core *core, const struct sessions_item *after,
                                       struct sessions_item **items, size_t count);
// Appends items to a client's queue (queue nullptr: the server's), for a client, with an origin
// (taken); the items are taken.
void sessions_queue_append_with(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                struct sessions_origin *origin, struct sessions_item **items, size_t count);
// Puts actions (taken) after an item, with their own origin (taken).
void sessions_queue_insert_after_with(struct sessions_core *core, const struct sessions_item *after,
                                      struct sessions_origin *origin, struct sessions_actions *actions);
// Runs actions (taken) on a client's queue (queue nullptr: the server's), for a client, with an
// origin (taken).
void sessions_queue_run_actions_on(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                   struct sessions_origin *origin, struct sessions_actions *actions);
// The client a command with no -c acts for (cmd_find_best_client), of a session if given; false
// for none.
bool sessions_find_best_client(const struct sessions_core *core, const uint32_t *session, uint32_t *client);
// Command text (a config line, an option's value) as typed requests, or the parser's error
// (cmd_parse_from_string): *out an array of *count requests (nullptr for none), each request and
// the array from a and the caller's (the array dropped with ALLOC_DROP(a, *out, *count)).
STATUS enum status sessions_parse_config_to_requests(struct allocator *a, str text, struct lang_request ***out,
                                                     size_t *count, struct error *err);
// What an item's target found (cmdq_get_target), into out.
void sessions_item_target(const struct sessions_item *item, struct sessions_found *out);
// An item's client (cmdq_get_client); false for none.
bool sessions_item_client(const struct sessions_item *item, uint32_t *client);
// Actions (taken) put right after an item in its queue (cmdq_insert_after of a hook's commands).
void sessions_queue_insert_actions_after(struct sessions_core *core, const struct sessions_item *item,
                                         struct sessions_actions *actions);
// cmd_find_from_client: the client's session, its current tab and that tab's active pane.
void sessions_find_from_client(const struct sessions_core *core, uint32_t client, struct sessions_found *out);
// Words as one command line, each quoted as the command line would (cmd_stringify_argv), appended to
// out.
void sessions_stringify_argv(const str *argv, size_t argc, struct buf *out);

// The empty world until chunk 6 (src/unported.c): these answer as a world with no queue and no
// hooks, and find nothing.

// cmd_find_from_nothing, cmd_find_from_window, cmd_find_from_pane: the found target into out,
// cleared when there is none.
void sessions_find_from_nothing(const struct sessions_core *core, struct sessions_found *out);
void sessions_find_from_tab(const struct sessions_core *core, uint32_t tab, struct sessions_found *out);
void sessions_find_from_pane(const struct sessions_core *core, uint32_t pane, struct sessions_found *out);
// The command running asked for no hooks (cmdq_running's CMDQ_STATE_NOHOOKS).
bool sessions_queue_running_without_hooks(const struct sessions_core *core);
// notify_add's cmdq_append of notify_callback: the hook name queued with this target, to run as a
// global queue item with no hooks of its own (the queue calls sessions_notify_run_hook).
void sessions_queue_hook(struct sessions_core *core, str name, const struct sessions_found *target);

// --- Unported (chunk 14) ------------------------------------------------------------------------

// new-window -W's waits for a pane's first drawing given up, saying why (new_tab_draw_end).
void sessions_new_tab_draw_end(struct sessions_core *core, uint32_t pane, const char *why);

// --- Unported (chunk 15) ------------------------------------------------------------------------

// args_string_percentage: a number, or a percentage of curval, between min and max.
STATUS enum status sessions_string_percentage(str s, int64_t min, int64_t max, int64_t curval, int64_t *out,
                                              struct error *err);

#endif
