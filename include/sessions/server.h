// The server: its log, the low-trust gate, the client protocol (chunk 9), and its clients and
// redraw (server-client.c, server-fn.c; chunk 10).
//
// Chunk 3 declared what the options, the bindings, the registry and the core use. Its functions
// here are stubs in src/unported.c until those chunks land.
#ifndef SESSIONS_SERVER_H
#define SESSIONS_SERVER_H

#include "base.h"

#include "sessions/colour.h"
#include "sessions/map.h"

#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/keys.h"
#include "platform/reactor.h"

struct sessions_client_key;
struct sessions_core;
struct sessions_client;
struct sessions_item;
struct sessions_start_options;

// A client's flags (CLIENT_*).
#define SESSIONS_CLIENT_TERMINAL 0x1ull
#define SESSIONS_CLIENT_LOGIN 0x2ull
#define SESSIONS_CLIENT_EXIT 0x4ull
#define SESSIONS_CLIENT_REDRAWWINDOW 0x8ull
#define SESSIONS_CLIENT_REDRAWSTATUS 0x10ull
#define SESSIONS_CLIENT_REPEAT 0x20ull
#define SESSIONS_CLIENT_SUSPENDED 0x40ull
#define SESSIONS_CLIENT_ATTACHED 0x80ull
#define SESSIONS_CLIENT_EXITED 0x100ull
#define SESSIONS_CLIENT_DEAD 0x200ull
#define SESSIONS_CLIENT_REDRAWBORDERS 0x400ull
#define SESSIONS_CLIENT_READONLY 0x800ull
#define SESSIONS_CLIENT_NOSTARTSERVER 0x1000ull
#define SESSIONS_CLIENT_CONTROL 0x2000ull
#define SESSIONS_CLIENT_CONTROLCONTROL 0x4000ull
#define SESSIONS_CLIENT_FOCUSED 0x8000ull
#define SESSIONS_CLIENT_UTF8 0x10000ull
#define SESSIONS_CLIENT_IGNORESIZE 0x20000ull
#define SESSIONS_CLIENT_IDENTIFIED 0x40000ull
#define SESSIONS_CLIENT_STATUSFORCE 0x80000ull
#define SESSIONS_CLIENT_DOUBLECLICK 0x100000ull
#define SESSIONS_CLIENT_TRIPLECLICK 0x200000ull
#define SESSIONS_CLIENT_SIZECHANGED 0x400000ull
#define SESSIONS_CLIENT_STATUSOFF 0x800000ull
#define SESSIONS_CLIENT_REDRAWSTATUSALWAYS 0x1000000ull
#define SESSIONS_CLIENT_REDRAWOVERLAY 0x2000000ull
#define SESSIONS_CLIENT_DEFAULTSOCKET 0x8000000ull
#define SESSIONS_CLIENT_STARTSERVER 0x10000000ull
#define SESSIONS_CLIENT_REDRAWPANES 0x20000000ull
#define SESSIONS_CLIENT_NOFORK 0x40000000ull
#define SESSIONS_CLIENT_ACTIVEPANE 0x80000000ull
#define SESSIONS_CLIENT_WINDOWSIZECHANGED 0x400000000ull
#define SESSIONS_CLIENT_LOWTRUST 0x800000000ull
#define SESSIONS_CLIENT_BRACKETPASTING 0x1000000000ull
#define SESSIONS_CLIENT_ASSUMEPASTING 0x2000000000ull
#define SESSIONS_CLIENT_REDRAWSCROLLBARS 0x4000000000ull
#define SESSIONS_CLIENT_CELLS 0x10000000000ull
#define SESSIONS_CLIENT_TOOL 0x20000000000ull
// Every redraw a client can be waiting for (CLIENT_ALLREDRAWFLAGS).
#define SESSIONS_CLIENT_ALLREDRAWFLAGS                                                                                 (SESSIONS_CLIENT_REDRAWWINDOW | SESSIONS_CLIENT_REDRAWSTATUS | SESSIONS_CLIENT_REDRAWSTATUSALWAYS |                     SESSIONS_CLIENT_REDRAWBORDERS | SESSIONS_CLIENT_REDRAWOVERLAY | SESSIONS_CLIENT_REDRAWPANES |                           SESSIONS_CLIENT_REDRAWSCROLLBARS)
// A client no longer shown anything (CLIENT_UNATTACHEDFLAGS), or not counted for sizes
// (CLIENT_NOSIZEFLAGS).
#define SESSIONS_CLIENT_UNATTACHEDFLAGS (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_SUSPENDED | SESSIONS_CLIENT_EXIT)
#define SESSIONS_CLIENT_NOSIZEFLAGS (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_SUSPENDED | SESSIONS_CLIENT_EXIT)
// A client that can't be detached (CLIENT_NODETACHFLAGS).
#define SESSIONS_CLIENT_NODETACHFLAGS (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXIT)

// One line of the message log (struct message_entry): when, in nanoseconds since the epoch.
struct sessions_server_message {
    uint32_t num;
    int64_t time;
    struct buf text;
};

// The marked pane (marked_pane): a session's winlink and its pane.
struct sessions_server_marked {
    uint32_t session;
    uint32_t index;
    uint32_t tab;
    uint32_t pane;
};

// A user the access list allows, by number (server-acl.c's server_acl_user).
struct sessions_acl_user {
    uint32_t uid;
    uint32_t flags;
};

// What server.c, server-client.c, cfg.c and file.c kept as globals.
struct sessions_server_state {
    // Its fields grouped by size, the widest first (clang-tidy's padding check).
    struct allocator *a;
    // The flags the server started with (server_client_flags).
    uint64_t client_flags;
    // The message log, oldest first.
    struct sessions_server_message *messages;
    size_t messages_len;
    size_t messages_cap;
    // The config (cfg.c): the item holding the first client's command back (cfg_item).
    uint64_t cfg_item;
    // Files through clients (file.c).
    struct sessions_files *files;
    // The listener clients connect on (server_fd); nullptr once the server ends or before it
    // listens.
    struct platform_listener *listener;
    // The socket's path or, on Windows, the pipe's label (socket_path).
    struct buf socket_path;
    // The config's errors not yet shown (cfg_causes), and its files.
    struct platform_buf_list cfg_causes;
    struct platform_buf_list cfg_files;
    // The users allowed (entries struct sessions_acl_user, by uid).
    struct sessions_map acl;
    uint32_t message_next;
    // The config's first client, whose command waits for it (cfg_client).
    uint32_t cfg_client;
    // The next file stream (file_next_stream), from 3.
    int32_t next_stream;
    struct sessions_server_marked marked;
    // Whether the socket was last marked attached: -1 for not yet (update_socket).
    int8_t socket_attached;
    // Told to exit (server_exit).
    bool exit;
    // A redraw waits for its timer (server_client_loop's deferred redraw).
    bool redraw_deferred;
    // A world started in the foreground by name keeps serving with no session.
    bool keep_empty;
    bool has_marked;
    bool has_cfg_client;
    bool has_cfg_item;
    // A missing config file is no error (cfg_quiet: no -f named one).
    bool cfg_quiet;
};

struct sessions_server_state *sessions_server_state_new(struct allocator *a);
void sessions_server_state_free(struct sessions_server_state *s);
// The next file stream (file_next_stream): 3 first.
int32_t sessions_server_next_stream(struct sessions_server_state *s);
// A line in the message log (server_add_message), kept to message-limit lines.
void sessions_server_add_message(struct sessions_core *core, str text);
// Marks a pane (server_set_marked): none when the session has no such winlink.
void sessions_server_set_marked(struct sessions_core *core, uint32_t session, uint32_t index, uint32_t pane);
// Whether this is the marked pane, and the mark still holds (server_is_marked).
bool sessions_server_is_marked(const struct sessions_core *core, uint32_t session, uint32_t index, uint32_t pane);

// What the low-trust gate says of an item from a client below the server's integrity level
// (server-low.c): fine, or why not into err.
typedef enum status sessions_gate(const struct sessions_core *core, const struct sessions_item *item,
                                  struct error *err);

// A handler for one kind of message on a client's connection (the protocol's extensions): the
// client, the message type and its bytes; true if it took it.
typedef bool sessions_connection_handler(struct sessions_core *core, uint32_t client, uint32_t type, str bytes);

// fatalx: says why in the log and ends the server (log.c).
[[noreturn]] void sessions_log_fatalx(str text);
// A line in the log at debug level (log.c).
[[gnu::format(printf, 1, 2)]] void sessions_log_debug(const char *format, ...);
// The marked pane (server_check_marked, marked_pane): its session and winlink, and its pane; false
// for none. Set to another winlink of the same pane, and cleared.
bool sessions_server_check_marked(const struct sessions_core *core);
bool sessions_server_marked_winlink(const struct sessions_core *core, uint32_t *session, uint32_t *idx);
bool sessions_server_marked_pane(const struct sessions_core *core, uint32_t *pane);
void sessions_server_set_marked_winlink(struct sessions_core *core, uint32_t session, uint32_t idx);
void sessions_server_clear_marked(struct sessions_core *core);
// Whether debug logging is on (log_get_level).
bool sessions_log_enabled(void);
// The config files loaded, joined by commas (cfg_files), appended to out.
void sessions_config_files(const struct sessions_core *core, struct buf *out);
// The user a client's peer runs as (proc_get_peer_uid); false when it isn't known.
bool sessions_server_peer_uid(const struct sessions_core *core, uint32_t client, uint32_t *uid);
// The server's socket path (socket_path, tmux.c's global), a view of the server's.
str sessions_socket_path(const struct sessions_core *core);
// The build's version (getversion).
str sessions_version(void);
// A client's standard input read into an empty pane (split -I, window_pane_start_input's
// file_read): whether it is being read (the item waits).
STATUS enum status sessions_needs_pane_read_client_stdin(struct sessions_core *core, uint32_t pane,
                                                         struct sessions_item *item, bool *reading,
                                                         struct error *err);

// The two roles (tmux.c main): the server's, started in the foreground or by a client, and the
// command client's (client.c client_main), from the command line without the program's name. log_path
// is the log's record (empty for none). Each returns the process's exit status.
int32_t sessions_run(const str *args, size_t count, str log_path);
int32_t sessions_command(const str *args, size_t count, str log_path);
// What the entry registers (every piece, then the world's built-ins), run as the server starts:
// sessions can't name the entry.
void sessions_set_register(void (*f)(struct sessions_core *core));
// The command client (client.c client_main) at the socket path: its exit status.
int32_t sessions_cli_main(struct sessions_start_options *o, str path);

// What the client half tells pieces registered there before it runs (client_hooks): flight's
// moment a client lost its server, and why a server is crashing. Each is set once by the entry.
void sessions_client_hooks_set_lost_server(void (*f)(str socket_path));
void sessions_client_hooks_set_crashed(void (*f)(str why));
void sessions_client_hooks_lost_server(str socket_path);
void sessions_client_hooks_crashed(str why);

// The loop's parts (server.c): one input to its owner (the input is freed), one pass after the
// inputs (server_loop: true when the server ends), the end told to every client and session
// (server_send_exit), a connection accepted (server_accept), a child's exit (server_child_exited),
// the socket's mode kept with whether a session is attached (server_update_socket), and the
// hourly tidy (server_tidy_event).
void sessions_server_handle(struct sessions_core *core, struct platform_input *in);
bool sessions_server_loop(struct sessions_core *core);
void sessions_server_send_exit(struct sessions_core *core);
void sessions_server_accept(struct sessions_core *core, struct platform_connection *conn);
void sessions_server_child_exited(struct sessions_core *core, uint32_t pid, struct platform_exit_status status);
void sessions_server_update_socket(struct sessions_core *core);
void sessions_server_tidy(struct sessions_core *core);

// --- Unported (chunk 10) ------------------------------------------------------------------------

// Prints to a client (server_client_print): a command client's stdout, a control client's stream,
// or an attached client's view mode; parse text is shown as lines, else made visible. client
// nullptr for none.
void sessions_client_print(struct sessions_core *core, const uint32_t *client, bool parse, str text);
// Every client checked and drawn, once a pass (server_client_loop).
void sessions_server_client_loop(struct sessions_core *core);
// A pane's resize timer fired (server_client_check_pane_resize's timer).
void sessions_server_resize_timer(struct sessions_core *core, uint32_t pane);
// A client's repeat, click and hold timers fired (server_client_repeat_timer, _click_timer).
void sessions_client_repeat_timer(struct sessions_core *core, uint32_t client);
void sessions_client_click_timer(struct sessions_core *core, uint32_t client);
void sessions_client_hold_timer(struct sessions_core *core, uint32_t client);
// Clients no reference holds any more freed (server_client_free's deferred free).
void sessions_client_free_unreferenced(struct sessions_core *core);
// A theme the client's terminal reported (server_client_report_theme).
void sessions_client_report_theme(struct sessions_core *core, uint32_t client, enum sessions_theme theme);
// A client's overlay gone (server_client_clear_overlay).
void sessions_client_clear_overlay(struct sessions_core *core, uint32_t client);
// A client's status line drawn again (server_status_client).
void sessions_server_status_client(struct sessions_core *core, uint32_t client);
// The mouse key a mouse event is (server_client_check_mouse): PLATFORM_KEYC_UNKNOWN for none.
platform_key_code sessions_client_check_mouse(struct sessions_core *core, uint32_t client, struct sessions_client_key *event);

// A client gone: its connection closed or bad (server_client_lost).
void sessions_client_lost(struct sessions_core *core, uint32_t client);
// A client's session set, nullptr for none (server_client_set_session).
void sessions_client_set_session(struct sessions_core *core, uint32_t client, const uint32_t *session);
// A client the latest of its tabs' (server_client_update_latest).
void sessions_client_update_latest(struct sessions_core *core, uint32_t client);
// What follows a client's resize: sizes worked out, redrawn.
void sessions_client_after_resize(struct sessions_core *core, uint32_t client);
// A client's name from its tty or pid (server_client_set_name).
void sessions_client_set_name(struct sessions_core *core, uint32_t client);

// Drops a reference to a client; the last frees it (server_client_unref).
void sessions_client_unref(struct sessions_core *core, uint32_t client);

// The folder programs a client starts start in (server_client_get_cwd), for a client and session,
// each nullptr for none; appended to out.
void sessions_client_cwd(const struct sessions_core *core, const uint32_t *client, const uint32_t *session,
                         struct buf *out);
// A client's name, appended to out; false for a client that has none (or is gone).
bool sessions_client_name(const struct sessions_core *core, uint32_t client, struct buf *out);
// A pane's going told to the clients (server_client_remove_pane).
void sessions_server_client_remove_pane(struct sessions_core *core, uint32_t pane);

// Frees a client the core's map held.
void sessions_client_free(struct sessions_core *core, struct sessions_client *c);
uint64_t sessions_client_flags(const struct sessions_client *c);
// The client's process.
uint32_t sessions_client_pid(const struct sessions_client *c);
void sessions_client_add_flags(struct sessions_client *c, uint64_t flags);
// The key table a client is in.
str sessions_client_key_table(const struct sessions_client *c);
// Whether a client shows a menu or popup (its overlay).
bool sessions_client_has_overlay(const struct sessions_client *c);
// The path of a client's terminal (client->ttyname); empty for none.
str sessions_client_ttyname(const struct sessions_client *c);
// Whether a client runs below the server's integrity level (server-low.c's CLIENT_LOWTRUST).
bool sessions_client_low_trust(const struct sessions_client *c);
// The session a client is on; false for none.
bool sessions_client_session(const struct sessions_client *c, uint32_t *session);
// Whether a client's terminal is open (TTY_OPENED).
bool sessions_client_tty_opened(const struct sessions_client *c);
// Whether a client's terminal has started (TTY_STARTED).
bool sessions_client_tty_started(const struct sessions_client *c);
// Puts a client in a key table, or its default table when name is nullptr
// (server_client_set_key_table).
void sessions_client_set_key_table(struct sessions_core *core, uint32_t client, const str *name);
// Redraws a client whole (server_redraw_client).
void sessions_server_redraw_client(struct sessions_core *core, uint32_t client);
// A client's terminal's colours as it answered them (tty.bg, tty.fg), -1 when unknown, and its
// theme.
int32_t sessions_client_tty_bg(const struct sessions_client *c);
int32_t sessions_client_tty_fg(const struct sessions_client *c);
enum sessions_theme sessions_client_theme(const struct sessions_client *c);
// Waiting for its terminal's cell size (TTY_CELLWAIT).
bool sessions_client_cell_wait(const struct sessions_client *c);
// Its terminal's size and cell size (tty.sx, tty.sy, tty.xpixel, tty.ypixel).
void sessions_client_tty_size(const struct sessions_client *c, uint32_t *sx, uint32_t *sy, uint32_t *xpixel,
                              uint32_t *ypixel);
// Its own size for a tab (server_client_get_client_window); false for none.
bool sessions_client_tab_size(const struct sessions_client *c, uint32_t tab, uint32_t *sx, uint32_t *sy);
// CLIENT_STATUSOFF set or cleared.
void sessions_client_set_status_off(struct sessions_client *c, bool off);
// What sort.c compares a client by: its name (a view of the client's), terminal size, and when it
// was made and last active (nanoseconds since the epoch).
struct sessions_client_sort_key {
    str name;
    uint32_t sx;
    uint32_t sy;
    int64_t created;
    int64_t activity;
};
struct sessions_client_sort_key sessions_client_sort_key(const struct sessions_client *c);
// What formats show of a client that its other accessors don't (struct client, struct tty): its
// terminal started (TTY_STARTED), UTF-8 (CLIENT_UTF8), bytes discarded and written, its last
// session, its flags as text (server_client_get_flags), its terminal's name, type (has_term_type)
// and features (tty_get_features), and the key table it is in with no key pressed
// (server_client_get_key_table). The caller initialises the bufs.
struct sessions_client_facts {
    bool started;
    bool utf8;
    bool has_last_session;
    bool has_term_type;
    uint32_t last_session;
    uint64_t discarded;
    uint64_t written;
    struct buf flags;
    struct buf term_name;
    struct buf term_type;
    struct buf term_features;
    struct buf default_key_table;
};
void sessions_client_format_facts(const struct sessions_core *core, uint32_t client,
                                  struct sessions_client_facts *out);
// server-fn.c: a session's clients locked; a tab's clients redrawn, their borders, or status lines;
// a session's status lines; a pane gone, its tab with it when it was the last (notify: hooks).
void sessions_server_lock_session(struct sessions_core *core, uint32_t session);
void sessions_server_redraw_window(struct sessions_core *core, uint32_t tab);
void sessions_server_redraw_window_borders(struct sessions_core *core, uint32_t tab);
void sessions_server_status_window(struct sessions_core *core, uint32_t tab);
void sessions_server_status_session(struct sessions_core *core, uint32_t session);
void sessions_server_destroy_pane(struct sessions_core *core, uint32_t pane, bool notify);

#endif
