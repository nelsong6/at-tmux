// Everything a piece registers at start (interfaces.md 3; registry.c). The core keeps the lists
// and calls through them; it never names a piece.
#ifndef SESSIONS_REGISTRY_H
#define SESSIONS_REGISTRY_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "sessions/command.h"
#include "sessions/draw.h"
#include "sessions/events.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/options.h"
#include "sessions/server.h"
#include "sessions/ui.h"
#include "sessions/waits.h"

struct sessions_core;
struct sessions_item;
// A piece's part of the move (restore.h, which includes this file): the registry holds pointers.
struct sessions_handover_part;

// A tap on what a client is sent (interfaces.md 3.5).
struct sessions_draw_tap {
    bool (*wanted)(const struct sessions_core *core, uint32_t client);
    void (*sent)(struct sessions_core *core, uint32_t client, str bytes);
    // What a window's draw backend sent it (sessions_draw_sent_window): a record, borrowed.
    void (*sent_window)(struct sessions_core *core, uint32_t client, const struct lang_to_window *m);
    void (*discarded)(struct sessions_core *core, uint32_t client, size_t count);
};

// How a server ended, as its flight record says (the C's flight_how).
enum sessions_ending_how {
    SESSIONS_ENDING_UNKNOWN,
    SESSIONS_ENDING_KILLED,
    SESSIONS_ENDING_CRASHED,
    SESSIONS_ENDING_WINDOWS,
    SESSIONS_ENDING_SIGNED_IN,
};

// What the flight record says of a server that ended: how, its report's path and the crash's
// reason (has_ false for none; the texts the caller's, initialised before the call).
struct sessions_flight_ending {
    enum sessions_ending_how how;
    bool has_report;
    struct buf report;
    bool has_reason;
    struct buf reason;
};

// What the flight record says of the server that ran before (flight_ended, flight_signed_in).
struct sessions_flight_query {
    // For a server of pid pid since since: how it ended, into out.
    void (*ended)(uint32_t pid, int64_t since, struct sessions_flight_ending *out);
    // When this sign-in began (seconds).
    int64_t (*signed_in)(void);
};

// Where a client's request came from (requests' caller facts).
enum sessions_caller_pane_kind {
    SESSIONS_CALLER_PANE,
    SESSIONS_CALLER_NO_PANE,
    SESSIONS_CALLER_NOT_HERE,
};

struct sessions_caller_pane {
    enum sessions_caller_pane_kind kind;
    uint32_t pane; // SESSIONS_CALLER_PANE
};

// Who owns a noun (kb ordos-command-names: one piece, or shared like `ix`), and a noun another
// piece may add a verb under.
struct sessions_registry_noun {
    struct buf noun;
    struct buf piece;
};

struct sessions_registry_option_default {
    const char *name;
    const char *value;
};

struct sessions_registry_format {
    const char *name;
    sessions_format_callback *callback;
};

struct sessions_registry_connection {
    uint32_t first;
    uint32_t last;
    sessions_connection_handler *handler;
};

// What handles a kind of channel an app opens on its World in process (door.h): the window
// link's window, native.c's pane. The envelope is taken.
struct sessions_registry_channel {
    enum lang_channel_kind kind;
    void (*envelope)(struct sessions_core *core, struct lang_envelope *e);
};

struct sessions_registry_timer {
    uint8_t kind;
    void (*fire)(struct sessions_core *core, uint32_t n);
};

// The menu a handler opens, built from state (owned by the caller), for the palette to show as a
// folder; nullptr for none.
struct sessions_registry_handler_menu {
    const char *handler;
    struct sessions_menu *(*build)(const struct sessions_core *core);
};

// Whether a piece composes over a file config load reads.
typedef bool sessions_registry_composes_over(const struct sessions_core *core, str path);
// A pane program's APC message: true if the piece took it.
typedef bool sessions_registry_pane_message(struct sessions_core *core, uint32_t pane, str message);
// A child's exit, before the core handles it: true if the piece took it.
typedef bool sessions_registry_child_exiting(struct sessions_core *core, uint32_t pid,
                                             struct platform_exit_status status);

// A list of T: items, len, cap.
#define SESSIONS_REGISTRY_LIST(T)                                                                                 \
    struct {                                                                                                       \
        T *items;                                                                                                  \
        size_t len;                                                                                                \
        size_t cap;                                                                                                \
    }

// How a native pane's program is started as an app on a thread of the one process rather than as a
// process (ix.exe's entry fills it in from its app table; ORD-658). Everything here runs on the
// core's thread.
enum sessions_app_start {
    // No app of that name runs in process here: the pane's program is started as a process.
    sessions_app_not_one,
    sessions_app_started,
    // err says why.
    sessions_app_failed,
};
// What an app is started in its pane with: its name and arguments, its pane, and the folder and
// environment the pane's program is given (spawn.c's: -c's folder or the client's, the session's
// environment with -e's, SHELL and PWD).
struct sessions_app_starting {
    str app;
    size_t count;
    const str *args;
    uint32_t pane;
    str cwd;
    size_t env_count;
    const struct platform_env_var *env;
};
// What a watch on an app run is told (sessions_app_starter's watch): borrowed for the call.
struct sessions_app_told {
    bool up;
    bool ended;
    bool gone; // the core ended first
    int64_t exit;
    str how;
};
struct sessions_call_app_start;
struct sessions_app_starter {
    // Starts the app how names, with its arguments, in its pane (its World's caller), in the
    // pane's folder with its environment; its instance goes in *instance. Its end comes back as
    // sessions_native_app_ended, posted to the loop. nullptr for none: every pane's program is a
    // process.
    enum sessions_app_start (*start_in)(struct sessions_core *core, void *ctx, const struct sessions_app_starting *how,
                                        uint64_t *instance, struct error *err);
    // Asks a running instance to end (its pane killed); it ends when its run returns. nullptr for
    // never asked.
    void (*stop)(struct sessions_core *core, void *ctx, uint64_t instance);
    // What an app's call asks of the app table (calls.h; kb ix-is-functions-commands-only-in-the-shell), each nullptr
    // where the world has no table. An app started by name, not in a pane (role start's work), as
    // sessions_call_app_start says; failed with why.
    STATUS enum status (*start)(struct sessions_core *core, void *ctx, const struct sessions_call_app_start *how,
                                uint64_t *instance, struct error *err);
    // The run says it is up; false for no run of that number still running.
    bool (*up)(struct sessions_core *core, void *ctx, uint64_t instance);
    // told(data, state) once the run is up, or with whole once it has ended: at once (before this returns) if it is
    // already; on the core's thread, never waiting. With the core's end before that, told with gone true. False, and
    // told never, for no run of that number.
    bool (*watch)(struct sessions_core *core, void *ctx, uint64_t instance, bool whole,
                  void (*told)(void *data, const struct sessions_app_told *state), void *data);
    // The apps running, each with its pane, if one, pushed to out from a.
    void (*list)(struct sessions_core *core, void *ctx, struct allocator *a, struct lang_running_roles *out);
    void *ctx;
};

struct sessions_registry {
    struct allocator *a;
    SESSIONS_REGISTRY_LIST(const struct sessions_command_entry *) commands;
    // Who owns each noun.
    SESSIONS_REGISTRY_LIST(struct sessions_registry_noun) nouns;
    SESSIONS_REGISTRY_LIST(struct sessions_listener) listeners;
    SESSIONS_REGISTRY_LIST(const struct sessions_option_entry *) options;
    // The world's defaults over the table's ("name" or "name[i]", value text): at-defaults'
    // options, which option set -u returns to.
    SESSIONS_REGISTRY_LIST(struct sessions_registry_option_default) option_defaults;
    // The world's built-in key bindings (bound at start, as defaults). Their actions are the
    // registry's.
    SESSIONS_REGISTRY_LIST(struct sessions_default_binding) default_bindings;
    // Whether a piece composes over a file config load reads (roles' program table over
    // programs.conf): asked before ConfigSourcing.
    SESSIONS_REGISTRY_LIST(sessions_registry_composes_over *) composes_over;
    SESSIONS_REGISTRY_LIST(struct sessions_registry_format) formats;
    SESSIONS_REGISTRY_LIST(struct sessions_handler) handlers;
    // The move's parts and the popup provider are the pieces' own: the registry borrows them.
    SESSIONS_REGISTRY_LIST(struct sessions_handover_part *) parts;
    struct sessions_popup_provider *popup_provider;
    SESSIONS_REGISTRY_LIST(struct sessions_registry_connection) connections;
    // Where a tool's typed answer goes (requests: server-tool.c's sink), by request number; the
    // answer is taken.
    void (*answer_sink)(struct sessions_core *core, uint64_t request, struct lang_answer *answer);
    // The move's restore at start (handover_restore_set): the server's start calls it when it was
    // started as a move's new build, with the --upgrade value (the move's two pipes, "<state>,<ack>"),
    // and listens on the socket a part took over (true when one did).
    bool (*restore)(struct sessions_core *core, str upgrade);
    // The system session made whole, by its owner's call (entry's: its windows are the app table's); nullptr: this
    // world has none (sessions_session_system).
    STATUS enum status (*system_session)(struct sessions_core *core, struct error *err);
    // The pieces' waits (channels, the move, roles, the window; waits.h).
    SESSIONS_REGISTRY_LIST(struct sessions_waiter) waiters;
    // What an app's World in process sends through the core's door (door.h): requests' handler,
    // on the loop, the envelope taken; nullptr frees each unanswered. A channel's envelope goes to
    // its kind's handler instead (channels).
    void (*envelope)(struct sessions_core *core, struct lang_envelope *e);
    SESSIONS_REGISTRY_LIST(struct sessions_registry_channel) channels;
    // How a native pane starts a world app in the one process (ix.exe's entry; native.h).
    struct sessions_app_starter app_starter;
    // requests' answer to a held wait that ended (sessions_waits_waited); the result is taken.
    void (*wait_answered)(struct sessions_core *core, uint64_t ticket, struct sessions_wait_result *result);
    // requests holding an item's answer until a window shows (window wait-shown): true if it held
    // it (a tool's request off the queue), false if the command waits on the queue itself.
    bool (*answer_hold)(struct sessions_core *core, const struct sessions_item *item, uint32_t window, bool shown);
    // The pane a client's process runs in (requests' caller facts).
    struct sessions_caller_pane (*caller_pane)(const struct sessions_core *core, uint32_t client);
    // Whether a pane's one-string line is a role started as its own process, and its words into
    // out (roles' pane_line_register; TMUX-292); with none, every line is the shell's.
    bool (*pane_line)(const struct sessions_core *core, str line, struct allocator *a, struct lang_strs *out);
    // A pane program's APC message (EVENT_PANE_MESSAGE): the first that returns true took it.
    SESSIONS_REGISTRY_LIST(sessions_registry_pane_message *) pane_messages;
    // The in-band dialect the escape-code terminal speaks (the window link's).
    const struct sessions_terminal_dialect *dialect;
    // Who hears what is sent to or dropped for a client (flight's output recording); the tty and
    // the window link ask wanted before copying anything.
    SESSIONS_REGISTRY_LIST(struct sessions_draw_tap) draw_taps;
    // How the last server of this world ended, for the session set's offer (flight's record).
    bool has_flight;
    struct sessions_flight_query flight;
    // The flight record's look at each format before it is expanded (EVENT_FORMAT_EXPANDING; the
    // Rust's set_expanding_hook): a format's text can be what brings a server down. A hook, not an
    // event, since expanding holds the core only to read it; nullptr for none.
    void (*format_expanding)(str format);
    // Timers of pieces outside sessions, by kind (flight's is 32): the server's loop calls the one
    // whose kind fired.
    SESSIONS_REGISTRY_LIST(struct sessions_registry_timer) timers;
    // Asked before the core handles a child's exit (EVENT_CHILD_EXITING): true means the piece
    // took it and the core does nothing more.
    SESSIONS_REGISTRY_LIST(sessions_registry_child_exiting *) child_exiting;
    // Nouns another piece may add a verb under (registry_noun_also): `session` takes roles'
    // `session system`.
    SESSIONS_REGISTRY_LIST(struct sessions_registry_noun) noun_also;
    // The menu a handler opens, by handler name.
    SESSIONS_REGISTRY_LIST(struct sessions_registry_handler_menu) handler_menus;
    // The keys the desktop hands ix, each with the function its press calls (key_bindings.h).
    SESSIONS_REGISTRY_LIST(struct sessions_desktop_key) desktop_keys;
};

void sessions_registry_init(struct sessions_registry *r, struct allocator *a);
void sessions_registry_drop(struct sessions_registry *r);

// A noun belongs to the first piece registering it; another piece's verb under it is refused
// (ix's build checks the same before linking), as is a command registered twice.
STATUS enum status sessions_registry_command(struct sessions_registry *r, str piece,
                                             const struct sessions_command_entry *entry, struct error *err);
// Makes a noun one several pieces add verbs to (command_noun_share): `ix`.
void sessions_registry_share_noun(struct sessions_registry *r, str noun);
// Lets piece add verbs under another piece's noun.
void sessions_registry_allow_noun(struct sessions_registry *r, str noun, str piece);
// The command a noun and verb name, or nullptr.
const struct sessions_command_entry *sessions_registry_find(const struct sessions_registry *r, str noun, str verb);
void sessions_registry_listen(struct sessions_registry *r, struct sessions_listener listener);
// A handler for a range of message types on the world's connections (dispatch_registered).
void sessions_registry_connection(struct sessions_registry *r, struct sessions_registry_connection connection);
// The handler of a kind of channel in process; one a kind.
void sessions_registry_channel(struct sessions_registry *r, struct sessions_registry_channel channel);
// A piece's options join the table before any config is read (option_table_register).
void sessions_registry_options(struct sessions_registry *r, const struct sessions_option_entry *entries,
                               size_t count);
// The handler a binding or hook names, or nullptr.
const struct sessions_handler *sessions_registry_find_handler(const struct sessions_registry *r, str name);
void sessions_registry_handler(struct sessions_registry *r, struct sessions_handler handler);
void sessions_registry_part(struct sessions_registry *r, struct sessions_handover_part *part);
// Adds a waiter (its state the registry's from now on).
void sessions_registry_waiter(struct sessions_registry *r, struct sessions_waiter waiter);
// Adds a built-in key binding (its action taken).
void sessions_registry_default_binding(struct sessions_registry *r, struct sessions_default_binding binding);
// A key the desktop hands ix, and the function its press calls.
void sessions_registry_desktop_key(struct sessions_registry *r, struct sessions_desktop_key key);

#endif
