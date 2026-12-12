// A client (server-client.c's struct client): the Rust's Client, ported whole by chunk 9, the first
// chunk to need its fields (ORD-253 rule 2), and what it is told and asked by number: an attached
// terminal or window, a person's command line, or a tool's connection (the client half of
// objects.c, through which the window link and other pieces act on one).
//
// Its terminal (tty.h) it holds by pointer. The overlay it shows is a menu's or popup's (chunk
// 12's), through the calls here.
#ifndef SESSIONS_CLIENT_H
#define SESSIONS_CLIENT_H

#include "base.h"

#include "vt/colour.h"
#include "sessions/draw.h"
#include "sessions/ids.h"
#include "sessions/keys.h"
#include "vt/map.h"
#include "sessions/pieces.h"
#include "sessions/proto.h"

struct sessions_actions;
struct sessions_core;
struct sessions_environment;
struct sessions_tty;

// How a client leaves (enum client_exit_type).
enum sessions_client_exit_type : uint8_t {
    SESSIONS_CLIENT_EXIT_RETURN,
    SESSIONS_CLIENT_EXIT_SHUTDOWN,
    SESSIONS_CLIENT_EXIT_DETACH,
    // The move started a new window.
    SESSIONS_CLIENT_EXIT_REPLACED,
};

// A drag's calls as it moves and when it ends: a mode's (copy mode's selection).
typedef void sessions_client_drag(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m);

// A client's mouse (struct client's mouse fields).
struct sessions_client_mouse {
    // The button dragging, plus one; 0 for none.
    uint32_t drag_flag;
    bool scrolling_flag;
    int32_t slider_mpos;
    uint32_t last_x;
    uint32_t last_y;
    uint32_t last_b;
    sessions_client_drag *drag_update;
    sessions_client_drag *drag_release;
};

// Its own active pane in a tab (client_windows), and its own size for one.
struct sessions_client_tab_pane {
    uint32_t tab;
    uint32_t pane;
};
struct sessions_client_tab_size {
    uint32_t tab;
    uint32_t sx;
    uint32_t sy;
};

// A key or mouse event from a client's terminal (the Rust's KeyEvent): a paste's bytes with it.
struct sessions_client_key {
    platform_key_code key;
    struct sessions_mouse m;
    struct buf buf;
};

// The client's timers (SESSIONS_SOURCE_TIMER's timer_kind).
#define SESSIONS_TIMER_CLIENT_REPEAT 0x60
#define SESSIONS_TIMER_CLIENT_CLICK 0x61
#define SESSIONS_TIMER_CLIENT_HOLD 0x62
#define SESSIONS_TIMER_CLIENT_OVERLAY 0x63
#define SESSIONS_TIMER_CLIENT_TIDY 0x64
#define SESSIONS_TIMER_CLIENT_PANE_RESIZE 0x65
#define SESSIONS_TIMER_CLIENT_REDRAW 0x66
#define SESSIONS_TIMER_CLIENT_ACCEPT 0x67

struct sessions_client {
    // Its fields grouped by size, the widest first (clang-tidy's padding check).
    uint64_t flags;
    // When its key table last changed (platform_timer_ms).
    uint64_t key_table_time;
    // Its terminal model (tty.c), made with the client.
    struct sessions_tty *tty;
    struct sessions_environment *environment;
    // Wall times in nanoseconds since the epoch; the others platform_timer_ms.
    int64_t creation_time;
    uint64_t activity_time;
    uint64_t last_activity_time;
    int64_t activity_wall;
    uint64_t last_key;
    // A key table held until modifiers are released, and what then runs (nullptr for none).
    uint64_t hold_modifiers;
    struct sessions_actions *hold_release;
    uint64_t redraw_panes;
    uint64_t redraw_scrollbars;
    size_t redraw;
    // The overlay it shows (chunk 12's); nullptr for none.
    struct sessions_overlay *overlay;
    // The events its queued key callbacks take, in order (server.key_events).
    struct sessions_client_key *keys;
    size_t keys_len;
    size_t keys_cap;
    // Each piece's own state for this client, by type.
    struct sessions_pieces parts;
    struct buf name;
    struct buf cwd;
    // The key table it is in (c->keytable).
    struct buf key_table;
    struct buf ttyname;
    struct buf term_name;
    struct platform_buf_list term_caps;
    struct buf exit_session;
    struct buf exit_message;
    struct buf title;
    struct buf path;
    struct sessions_client_mouse mouse;
    struct sessions_peer peer;
    // Its own active pane in each tab (entries struct sessions_client_tab_pane, by tab).
    struct vt_map tab_panes;
    // Per-tab sizes the layout reads (entries struct sessions_client_tab_size, by tab).
    struct vt_map tab_sizes;
    uint32_t id;
    uint32_t session;
    uint32_t last_session;
    uint32_t pid;
    uint32_t references;
    int32_t term_features;
    uint32_t exit_msgtype;
    int32_t retval;
    // How deep config load runs inside config load for it (source_file_depth).
    uint32_t source_file_depth;
    uint32_t click_button;
    int32_t click_where;
    uint32_t click_wp;
    struct sessions_mouse click_event;
    bool has_session;
    bool has_last_session;
    bool has_pid;
    bool has_cwd;
    // Below the server's integrity level (CLIENT_LOWTRUST kept as a field too).
    bool low_trust;
    bool has_peer;
    // It said its stdin is a terminal (MSG_IDENTIFY_STDIN): its bytes ride the connection.
    bool has_terminal;
    // It has sent something. A World's connection sends nothing until its first request (ORD-997):
    // one that hasn't is neither a tool nor a tmux client yet.
    bool heard;
    enum sessions_client_exit_type exit_type;
    bool has_exit_session;
    bool has_exit_message;
    bool has_click_wp;
    bool has_title;
    bool has_path;
    enum vt_theme theme;
    // A drawn overlay's freeze and cursor (TTY_FREEZE, TTY_NOCURSOR from an overlay).
    bool overlay_freezes;
    bool overlay_hides_cursor;
};

// A new client (server_client_create): in the core's map, in the root key table, with the
// connection's peer when conn isn't nullptr (the client takes it). Its number.
uint32_t sessions_client_create(struct sessions_core *core, struct platform_connection *conn);
// Whether a client has any of flags.
static inline bool sessions_client_has(const struct sessions_client *c, uint64_t flags) {
    return (c->flags & flags) != 0;
}
// Sends a frame to the client (proc_send); false when it can't take one.
bool sessions_client_send(struct sessions_client *c, uint32_t kind, str payload);

// The parts of a row an overlay leaves visible (struct visible_ranges): each a start and a length.
// There are at most four: a popup's two either side of each of its menu's two.
#define SESSIONS_VISIBLE_RANGES_MAX 4
struct sessions_visible_range {
    uint32_t px;
    uint32_t nx;
};
struct sessions_visible_ranges {
    struct sessions_visible_range ranges[SESSIONS_VISIBLE_RANGES_MAX];
    size_t count;
};

// Nothing is visible (server_client_ranges_is_empty).
bool sessions_visible_ranges_empty(const struct sessions_visible_ranges *r);
// Adds a range; one past SESSIONS_VISIBLE_RANGES_MAX is a fault.
void sessions_visible_ranges_push(struct sessions_visible_ranges *r, uint32_t px, uint32_t nx);
// The parts of the nx cells at px,py that an overlay at x,y of sx by sy leaves visible
// (server_client_overlay_range).
void sessions_overlay_range(uint32_t x, uint32_t y, uint32_t sx, uint32_t sy, uint32_t px, uint32_t py, uint32_t nx,
                            struct sessions_visible_ranges *out);

// What a menu or popup is while it overlays a client (server_client_set_overlay's callbacks),
// each given the overlay's own data. The client's overlay is taken out of it while one is called.
struct sessions_overlay_ops {
    // The parts of the nx cells at px,py it leaves visible (overlay_check); nullptr for an overlay
    // that checks nothing, which freezes the terminal beneath it.
    void (*check)(const struct sessions_core *core, uint32_t client, const void *data, uint32_t px, uint32_t py,
                  uint32_t nx, struct sessions_visible_ranges *out);
    // Its screen's mode and cursor, false for none (overlay_mode); nullptr for an overlay with no
    // cursor of its own, which hides the cursor.
    bool (*mode)(struct sessions_core *core, uint32_t client, void *data, uint32_t *mode, uint32_t *cx, uint32_t *cy);
    // Draws itself (overlay_draw).
    void (*draw)(struct sessions_core *core, uint32_t client, void *data);
    // A key: 0 keeps it, 1 closes it, anything else passes the key on (overlay_key); nullptr
    // passes every key on.
    int (*key)(struct sessions_core *core, uint32_t client, void *data, const struct sessions_client_key *event);
    // It follows a resize (overlay_resize); nullptr for one that is closed instead.
    void (*resize)(struct sessions_core *core, uint32_t client, void *data);
    // It is closed (overlay_free); nullptr for nothing to do.
    void (*free)(struct sessions_core *core, uint32_t client, void *data);
    // Its data freed (the Rust's Drop), after free or with the client.
    void (*drop)(struct allocator *a, void *data);
};

struct sessions_overlay {
    const struct sessions_overlay_ops *ops;
    void *data;
};

// Puts an overlay over a client, closed after delay ms unless 0 (server_client_set_overlay): the
// client takes it (a copy of *overlay).
// The overlay's terminal mode and cursor (its mode callback), for the redraw that puts them back;
// false with no overlay, or one that has none.
bool sessions_client_overlay_mode(struct sessions_core *core, uint32_t client, uint32_t *mode, uint32_t *cx,
                                  uint32_t *cy);
// The overlay draws itself (its draw callback), for the redraw.
void sessions_client_overlay_draw(struct sessions_core *core, uint32_t client);
void sessions_client_set_overlay(struct sessions_core *core, uint32_t client, uint32_t delay,
                                 const struct sessions_overlay *overlay);

// One line of a menu a piece shows (struct client_menu_line): a name starting with a dash can't
// be chosen, and a line with no name is a separator. Views for the call.
struct sessions_client_menu_line {
    str name;
    str key;
    bool has_name;
    bool has_key;
};

// What a menu a piece showed tells it once it closes: the client it was shown on, the line chosen
// (has_line false for none) and its key.
typedef void sessions_client_menu_choice(struct sessions_core *core, uint32_t client, void *data, bool has_line,
                                         uint32_t line, platform_key_code key);

// What a window tells as it attaches (struct client_window_facts): its cwd is a view, empty for
// none (home). It sends no environment (kb c-world-env-snapshot-for-panes).
struct sessions_client_window_facts {
    str cwd;
    uint32_t pid;
    bool read_only;
    bool ignore_size;
};

// A window's mouse button (enum client_mouse_button) and action, and its event (struct
// client_mouse_event).
enum sessions_client_mouse_button : uint8_t {
    SESSIONS_CLIENT_MOUSE_NONE,
    SESSIONS_CLIENT_MOUSE_LEFT,
    SESSIONS_CLIENT_MOUSE_MIDDLE,
    SESSIONS_CLIENT_MOUSE_RIGHT,
    SESSIONS_CLIENT_MOUSE_WHEEL_UP,
    SESSIONS_CLIENT_MOUSE_WHEEL_DOWN,
    SESSIONS_CLIENT_MOUSE_WHEEL_LEFT,
    SESSIONS_CLIENT_MOUSE_WHEEL_RIGHT,
    SESSIONS_CLIENT_MOUSE_B8,
    SESSIONS_CLIENT_MOUSE_B9,
    SESSIONS_CLIENT_MOUSE_B10,
    SESSIONS_CLIENT_MOUSE_B11,
};
enum sessions_client_mouse_action : uint8_t {
    SESSIONS_CLIENT_MOUSE_PRESS,
    SESSIONS_CLIENT_MOUSE_RELEASE,
    SESSIONS_CLIENT_MOUSE_MOTION,
};
struct sessions_client_window_mouse {
    uint32_t col;
    uint32_t row;
    enum sessions_client_mouse_button button;
    enum sessions_client_mouse_action action;
    bool shift;
    bool meta;
    bool ctrl;
};

// What the window link and other pieces call by number (the client half of objects.c). A client
// held past its end (sessions_client_hold) is still found by the by-number reads.

// A client by number, one held past its end included (client_by_id); nullptr for none.
struct sessions_client *sessions_client_by_id(const struct sessions_core *core, uint32_t client);
// The client named name (client_find); false for none.
bool sessions_client_find(const struct sessions_core *core, str name, uint32_t *client);
// The client a command with none acts for (client_best: cmd_find_best_client); false for none.
bool sessions_client_best(const struct sessions_core *core, uint32_t *client);
// The live client of a process, a window's only if window (client_of_process); false for none.
bool sessions_client_of_process(const struct sessions_core *core, uint32_t pid, bool window, uint32_t *client);
// Every client in the list, in order (client_list), appended to out: held ones are not in it.
void sessions_client_list(const struct sessions_core *core, struct allocator *a, struct sessions_id_list *out);

// A client becomes a window (client_become_window), its terminal blank (client_window_tty), sized
// (client_window_size: 0 for 80 or 24), and identified and named (client_identify_window).
void sessions_client_become_window(struct sessions_core *core, uint32_t client,
                                   const struct sessions_client_window_facts *facts);
void sessions_client_window_tty(struct sessions_core *core, uint32_t client);
void sessions_client_window_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                                 uint32_t ypixel);
void sessions_client_identify_window(struct sessions_core *core, uint32_t client);
// A folder a client named, if it can be entered; else home, else the root; appended to out.
void sessions_client_usable_cwd(str cwd, struct buf *out);
// The first client to come loads the configuration (client_start_config).
void sessions_client_start_config(struct sessions_core *core, uint32_t client);
// Its terminal's theme; its session's panes are told of a change (client_set_theme).
void sessions_client_set_theme(struct sessions_core *core, uint32_t client, enum vt_theme theme);
// A key for a client, as if its terminal sent it (client_fire, client_key), with a paste's bytes.
void sessions_client_fire_key(struct sessions_core *core, uint32_t client, platform_key_code key, str bytes);
// A window's mouse event, as its terminal would have sent it in SGR form (client_mouse).
void sessions_client_window_mouse(struct sessions_core *core, uint32_t client,
                                  const struct sessions_client_window_mouse *cm);
// A window's paste, bracketed into its current pane (client_paste).
void sessions_client_paste(struct sessions_core *core, uint32_t client, str bytes);
// A window gained or lost the focus (client_focus).
void sessions_client_focus(struct sessions_core *core, uint32_t client, bool focused);
// A window's new size (client_resized).
void sessions_client_resized(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                             uint32_t ypixel);
// A window's clipboard, answering what a pane asked (client_clipboard_answer).
void sessions_client_clipboard_answer(struct sessions_core *core, uint32_t client, str bytes);
// A window asked to be detached (client_detach_asked).
void sessions_client_detach_asked(struct sessions_core *core, uint32_t client);
// The move started a new window: this one leaves (client_replace).
void sessions_client_replace(struct sessions_core *core, uint32_t client);
// Shows a menu centred on a client; choice is told the line chosen once it closes (client_menu).
// False when there is no such client or it is too small for the menu.
bool sessions_client_menu(struct sessions_core *core, uint32_t client, str title,
                          const struct sessions_client_menu_line *lines, size_t count,
                          sessions_client_menu_choice *choice, void *data);
// A message on a client's status line until a key (client_show_message), and one as
// status_message_set takes it (client_status_message).
void sessions_client_show_message(struct sessions_core *core, uint32_t client, str text);
void sessions_client_status_message(struct sessions_core *core, uint32_t client, int32_t delay, bool ignore_styles,
                                    bool ignore_keys, bool no_freeze, str text);
// Why a client is leaving (client_leaving): its text a view of the client's.
struct sessions_draw_leaving sessions_client_leaving(const struct sessions_core *core, uint32_t client);
// Holds a client past its end, so its number still finds it (client_hold), and lets it go
// (client_release).
void sessions_client_hold(struct sessions_core *core, uint32_t client);
void sessions_client_release(struct sessions_core *core, uint32_t client);
// What a client is, by number: gone or dead (true for none), a tool, identified (or a window), a
// window, focused, attached, exiting, below the server's integrity level.
bool sessions_client_is_dead(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_tool(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_identified(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_window(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_focused(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_attached(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_exiting(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_low_trust(const struct sessions_core *core, uint32_t client);
// A live connection that has sent nothing and is nothing yet: no tool, window or identified client
// (ORD-997). An app typed outside the world holds its World's connection so from its start, and one
// that never asks the world anything holds it so to its end. It has nothing running.
bool sessions_client_is_silent(const struct sessions_core *core, uint32_t client);
// Tells a client to exit (client_exit).
void sessions_client_exit(struct sessions_core *core, uint32_t client);
// A connection is a tool's, named after its process (client_become_tool), and named again from
// it after the move (client_rename_tool).
void sessions_client_become_tool(struct sessions_core *core, uint32_t client, uint32_t pid);
void sessions_client_rename_tool(struct sessions_core *core, uint32_t client);
void sessions_client_set_cwd(struct sessions_core *core, uint32_t client, str cwd);
// Its current tab's active pane (client_active_pane), and its current tab (client_tab); false for
// none.
bool sessions_client_active_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane);
bool sessions_client_tab(const struct sessions_core *core, uint32_t client, uint32_t *tab);
// The piece that knows a client's caller's pane (client_caller_register), and the pane a client's
// caller runs in, if a piece knows (client_caller_pane): the one registered here, else the
// registry's hook.
typedef bool sessions_client_caller_fn(const struct sessions_core *core, uint32_t client, uint32_t *pane);
void sessions_client_caller_register(struct sessions_core *core, sessions_client_caller_fn *f);
bool sessions_client_caller_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane);
// The tab's offset and size in the client (client_tab_view); zeros for no client.
void sessions_client_tab_view(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                              uint32_t *sx, uint32_t *sy);
// The status rows above its tab (client_rows_above).
uint32_t sessions_client_rows_above(const struct sessions_core *core, uint32_t client);
// Presses a key by name on a client, as its root table binds it (client_press).
void sessions_client_press(struct sessions_core *core, uint32_t client, str keyname);
// When a client was last used, in microseconds since the epoch (client_activity); 0 for none.
uint64_t sessions_client_activity(const struct sessions_core *core, uint32_t client);

#endif
