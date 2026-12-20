// Key tables (key-bindings.c): root, copy-mode, global, ... Each binding's action is a function of
// the table the build generates (named as its command is, with the arguments the binding gives it)
// or a compiled function with its data, with its note; the world's own bindings come from the registry
// (E1's default_bindings), bound at start and kept as each table's defaults so the move and
// `key reset` tell them from what a person set.
#ifndef SESSIONS_KEY_BINDINGS_H
#define SESSIONS_KEY_BINDINGS_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "sessions/keys.h"
#include "vt/map.h"

struct sessions_core;
struct sessions_found;
struct sessions_action;
struct sessions_key_press;
struct sessions_key_event;
struct sessions_hook_facts;
struct sessions_origin;

// A function the world calls to do something (kb ix-is-functions-commands-only-in-the-shell): a key's,
// a menu pick's, a prompt's answer. press says who it is for (the client, the key, where); data is
// what it was given.
typedef void sessions_call_fn(struct sessions_core *core, const struct sessions_key_press *press, const void *data);

// Actions in order: a command option's value (a hook's), a sequence's members.
struct sessions_actions {
    struct sessions_action *items;
    size_t len;
    size_t cap;
};

enum sessions_action_kind {
    // Several, in order, as one (a menu entry that leaves copy mode and types a word). An empty one is nothing: what
    // an action is left as once it is taken, and what a zeroed one is.
    SESSIONS_ACTION_SEQUENCE,
    // A compiled function with what it was given, called directly, nothing looked up as it runs: a built-in key's
    // (`{handlers_mouse, nullptr}`), a built-in menu's entry, a function a person named as he bound it (`key bind F7
    // handler rename-tab`, resolved once, then).
    SESSIONS_ACTION_CALL,
    // A function of the language's generated command table (ix.md 4.2; kb ix-is-functions-commands-only-in-the-shell),
    // by its place in the table, with its arguments, read once as it was made: what a person binds a key, a hook or a
    // menu item to (`pane select -L`), a line of a config file, a prompt's answer. Called directly
    // (sessions_run): no text is read and no name looked up as it runs; when it waits for something (a channel, a
    // menu's pick), what follows it in its run waits behind it.
    SESSIONS_ACTION_FUNCTION,
};

struct sessions_action {
    enum sessions_action_kind kind;
    // SESSIONS_ACTION_FUNCTION: the function's arguments, as the request its command's words are (owned, from the
    // allocator the action was made with).
    struct lang_request *request;
    // SESSIONS_ACTION_FUNCTION: the function, by its index in the generated table (lang_commands).
    size_t function;
    // SESSIONS_ACTION_SEQUENCE.
    struct sessions_actions sequence;
    // SESSIONS_ACTION_CALL: the function, its name (static: what a listing shows, and, for a function the registry
    // has, the stable name the move carries and a new build resolves again), and its data: call_size owned bytes
    // copied whole (so nothing in them points anywhere), or with call_size 0 the data it was made with, which lives
    // as long as the process (a registered function's), or nothing.
    sessions_call_fn *call;
    const char *call_name;
    void *call_data;
    size_t call_size;
};

// The function a request's command names, with its arguments (request taken): a chain of them (a Batch, `\;`
// between) a sequence of functions. Fails, with request freed, for a request no function is named by.
STATUS enum status sessions_action_function(struct allocator *a, struct lang_request *request,
                                            struct sessions_action *out, struct error *err);
// Calls an action now for press, as a key's, in a run of its own (sessions_run): a function, a call, or a sequence of
// them in order. flags are the run's; hook, taken (nullptr for none), the facts of the hook it runs for.
void sessions_function_call(struct sessions_core *core, const struct sessions_key_press *press,
                            const struct sessions_action *action, uint32_t flags, struct sessions_hook_facts *hook);
struct sessions_action sessions_action_sequence(void);
// An action calling fn with a copy of data's size bytes, named name; with size 0, with data itself (nullptr for
// none), which must live as long as the process.
struct sessions_action sessions_action_call(struct allocator *a, const char *name, sessions_call_fn *fn,
                                            const void *data, size_t size);
// The action calling a function the registry has (struct sessions_handler): its function and data, by its name.
struct sessions_action sessions_action_of_handler(const struct sessions_handler *h);
// Runs an action (taken) now, for client (nullptr for none) at current with event (nullptr for none):
// a call and a function are called; a sequence's each in order in one run, one that waits holding the rest.
void sessions_action_run_now(struct sessions_core *core, const uint32_t *client, const struct sessions_found *current,
                             const struct sessions_key_event *event, struct sessions_action *action);
// A copy of a request, from a: through its encoding, which the language keeps whole.
struct lang_request *sessions_request_clone(struct allocator *a, const struct lang_request *from);
// A deep copy, from a.
void sessions_action_clone(struct allocator *a, struct sessions_action *to, const struct sessions_action *from);
// Frees what it owns, from a.
void sessions_action_drop(struct allocator *a, struct sessions_action *action);

void sessions_actions_init(struct sessions_actions *l);
// Appends an action, taken.
void sessions_actions_push(struct allocator *a, struct sessions_actions *l, struct sessions_action action);
void sessions_actions_clone(struct allocator *a, struct sessions_actions *to, const struct sessions_actions *from);
// Drops every action and the list's memory, leaving it empty.
void sessions_actions_drop(struct allocator *a, struct sessions_actions *l);

// A binding: a table's map entry, keyed by its key (no flags).
struct sessions_binding {
    platform_key_code key;
    struct sessions_action action;
    bool has_note;
    struct buf note;
    bool repeat;
};

struct sessions_key_table {
    struct buf name;
    // struct sessions_binding by key.
    struct vt_map bindings;
    // This build's defaults, from which the move tells what a person set.
    struct vt_map defaults;
};

// Every table, by name: entries { str name; struct sessions_key_table *table; }, the name the
// table's own.
struct sessions_key_tables {
    struct allocator *a;
    struct vt_map tables;
};

struct sessions_key_table_entry {
    str name;
    struct sessions_key_table *table;
};

void sessions_key_tables_init(struct sessions_key_tables *kt, struct allocator *a);
void sessions_key_tables_drop(struct sessions_key_tables *kt);

// A built-in binding the world starts with (key_bindings_init's table, at-defaults' key binds),
// by key name; each is added as a default when the server starts, so the move tells them from what
// a person set. The registry owns its action.
struct sessions_default_binding {
    const char *table;
    const char *key;
    const char *note; // nullptr for none
    bool repeat;
    struct sessions_action action;
};

// A run's flag: its calls are a repeating binding's (CMDQ_STATE_REPEAT).
#define SESSIONS_RUN_REPEAT 0x1u

// A table, made if create (key_bindings_get_table); nullptr when there is none.
struct sessions_key_table *sessions_key_bindings_table(struct sessions_core *core, str name, bool create);
// A table's binding for a key (key_bindings_get), or nullptr. Good until the table next changes.
const struct sessions_binding *sessions_key_bindings_get(const struct sessions_core *core, str table,
                                                         platform_key_code key);
// A table's default for a key (key_bindings_get_default), or nullptr.
const struct sessions_binding *sessions_key_bindings_get_default(const struct sessions_core *core, str table,
                                                                 platform_key_code key);
// Binds a key (key_bindings_add): with no action (nullptr) only the note (nullptr for none) and
// repeat of an existing binding change. The action is taken.
void sessions_key_bindings_add(struct sessions_core *core, str table, platform_key_code key, const str *note,
                               bool repeat, struct sessions_action *action);
// Unbinds a key (key_bindings_remove); a table left with no bindings and no defaults goes.
void sessions_key_bindings_remove(struct sessions_core *core, str table, platform_key_code key);
// A key back to its default, or unbound if it has none (key_bindings_reset).
void sessions_key_bindings_reset(struct sessions_core *core, str table, platform_key_code key);
// Removes a table; a client in it goes back to its default table (key_bindings_remove_table).
void sessions_key_bindings_remove_table(struct sessions_core *core, str table);
// Every binding of a table back to its default; a table with no defaults goes
// (key_bindings_reset_table).
void sessions_key_bindings_reset_table(struct sessions_core *core, str table);
// Binds the world's built-ins (the registry's default_bindings) and keeps every binding as its
// table's default (key_bindings_init and key_bindings_init_done). A built-in whose key doesn't
// read is a fault naming it. handed_over says this server took over from another by a move (the
// server reads it from platform_handover_take_pipes): it raises DefaultsLate itself once it has
// read the old build's state, so the starts see the options saying what already ran.
void sessions_key_bindings_init(struct sessions_core *core, bool handed_over);
// Runs a binding for a client (key_bindings_dispatch): its action called now, with the key event and target. A
// read-only client runs only read-only commands; anything else fails with "client is read-only". client, event and
// current may be nullptr.
void sessions_key_bindings_dispatch(struct sessions_core *core, const struct sessions_binding *binding,
                                    const uint32_t *client, const struct sessions_key_event *event,
                                    const struct sessions_found *current);
// A key's function couldn't do what it is for: one short line in ix's log, and on the status line
// of the client that pressed it. Nothing else shows.
struct sessions_key_press;
void sessions_key_failed(struct sessions_core *core, const struct sessions_key_press *press, str why);
// Whether every command an action runs is read-only (cmd_list_all_have CMD_READONLY); a call is not.
bool sessions_key_bindings_all_read_only(const struct sessions_core *core, const struct sessions_action *action);
// A key the desktop hands ix (the Win key's taps; kb ix-is-functions-commands-only-in-the-shell): the
// function its press calls, on the core's thread, with no command in between. client is the
// window most recently active, nullptr with none; in_front, whether it had the focus as the key went
// down.
typedef void sessions_desktop_key_fn(struct sessions_core *core, platform_key_code key, const uint32_t *client,
                                     bool in_front);
struct sessions_desktop_key {
    platform_key_code key;
    sessions_desktop_key_fn *pressed;
};

// The registry's desktop keys are taken from the desktop from now on: called as the server starts to
// serve, by a first start and a take-over alike, where sessions_set_desktop_keys said so.
void sessions_key_bindings_desktop(struct sessions_core *core);
// A desktop key, pressed anywhere on the desktop (server_main's platform_input_global_key): its
// function is called. Whether the window had the focus is, on Windows, as the platform tells from the
// process in front when the key went down (foreground, if has_foreground), elsewhere as the window
// last reported.
void sessions_key_bindings_desktop_pressed(struct sessions_core *core, platform_key_code key, bool has_foreground,
                                           uint32_t foreground);
// A terminal started with a key to deliver has attached: its root binding runs once
// (key_bindings_client_attached; the `@start-program-key` session option, then unset).
void sessions_key_bindings_client_attached(struct sessions_core *core, uint32_t client);
// A language action (a tool's or a person's key bind, hook set, menu item, confirm, release) as
// the core's, into out: a request as it is (copied), a handler's name as the call of the function the registry has
// by that name, resolved now, once. False for a name nobody registered or an empty action.
bool sessions_key_bindings_from_language(const struct sessions_core *core, const struct lang_action *action,
                                         struct sessions_action *out);

#endif
