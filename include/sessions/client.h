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
#include "sessions/did.h"
#include "sessions/draw.h"
#include "sessions/ids.h"
#include "sessions/keys.h"
#include "vt/map.h"
#include "sessions/pieces.h"

#include "platform/ipc.h"

struct sessions_actions;
struct sessions_core;
struct sessions_environment;
struct sessions_tty;

// How a client leaves (enum client_exit_type).
enum sessions_client_exit_type : uint8_t {
    SESSIONS_CLIENT_EXIT_RETURN,
    SESSIONS_CLIENT_EXIT_SHUTDOWN,
    SESSIONS_CLIENT_EXIT_DETACH,
};

// A drag's calls as it moves and when it ends: a mode's (copy mode's selection).
typedef void sessions_client_drag(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m);

// A client's mouse (struct client's mouse fields).
struct sessions_client_mouse {
    // The button dragging, plus one; 0 for none.
    uint32_t drag_flag;
    bool scrolling_flag;
    // The drag selects in drag_pane, wherever the mouse goes, until the button is let go.
    bool has_drag_pane;
    uint32_t drag_pane;
    int32_t slider_mpos;
    // The pane told last where the mouse is, to be told when it is there no more.
    bool has_over;
    uint32_t over;
    uint32_t last_x;
    uint32_t last_y;
    uint32_t last_b;
    sessions_client_drag *drag_update;
    sessions_client_drag *drag_release;
};

// Its own active pane in a tab (client_windows).
struct sessions_client_tab_pane {
    uint32_t tab;
    uint32_t pane;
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
    // When its window last got the focus, on the same clock.
    uint64_t focused_time;
    uint64_t last_activity_time;
    int64_t activity_wall;
    uint64_t last_key;
    // Its last key or paste, whoever took it; 0 for none.
    uint64_t typed_at;
    // A key table held until modifiers are released, and what then runs (nullptr for none).
    uint64_t hold_modifiers;
    struct sessions_actions *hold_release;
    // By what the hold began, the key: what runs as it ends is by that too (did.h).
    struct sessions_by hold_by;
    // The overlay it shows (chunk 12's); nullptr for none.
    struct sessions_overlay *overlay;
    // Each piece's own state for this client, by type.
    struct sessions_pieces parts;
    struct buf name;
    struct buf cwd;
    // The key table it is in (c->keytable).
    struct buf key_table;
    struct buf ttyname;
    struct buf term_name;
    struct buf exit_session;
    struct buf exit_message;
    struct buf title;
    struct buf path;
    struct sessions_client_mouse mouse;
    // Its own active pane in each tab (entries struct sessions_client_tab_pane, by tab).
    struct vt_map tab_panes;
    uint32_t id;
    uint32_t session;
    uint32_t last_session;
    uint32_t pid;
    uint32_t references;
    int32_t retval;
    // How deep config load runs inside config load for it (source_file_depth).
    uint32_t source_file_depth;
    uint32_t click_button;
    int32_t click_where;
    uint32_t click_wp;
    bool has_click_tab;
    uint32_t click_tab;
    struct sessions_mouse click_event;
    bool has_session;
    bool has_last_session;
    bool has_pid;
    bool has_cwd;
    enum sessions_client_exit_type exit_type;
    bool has_exit_session;
    bool has_exit_message;
    bool has_click_wp;
    bool has_title;
    bool has_path;
    enum vt_theme theme;
};

// A new client (server_client_create): in the core's map, in the root key table. Its number. conn
// must be nullptr: a client on a connection was the command line's, which is gone; the parameter
// goes once ix/requests stops passing it.
uint32_t sessions_client_create(struct sessions_core *core, struct platform_connection *conn);
// Whether a client has any of flags.
static inline bool sessions_client_has(const struct sessions_client *c, uint64_t flags) {
    return (c->flags & flags) != 0;
}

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
    // Whether key (a paste's too) is for what is under it, which stays as it is; typing: he typed less than
    // SESSIONS_TYPING_MS before it. nullptr: never.
    bool (*passes)(const void *data, platform_key_code key, bool typing);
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
    SESSIONS_CLIENT_MOUSE_LEAVE, // it went off the window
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

// What the window link and other pieces call by number (the client half of objects.c).

// A client by number, one still on its way out included (client_by_id); nullptr for none.
struct sessions_client *sessions_client_by_id(const struct sessions_core *core, uint32_t client);
// Every client in the list, in order (client_list), appended to out: one on its way out is not in it.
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
// Its terminal's theme; its session's panes are told of a change (client_set_theme).
void sessions_client_set_theme(struct sessions_core *core, uint32_t client, enum vt_theme theme);
// A key for a client, as if its terminal sent it (client_fire, client_key), with a paste's bytes.
void sessions_client_fire_key(struct sessions_core *core, uint32_t client, platform_key_code key, str bytes);
// A window's mouse event, as its terminal would have sent it in SGR form (client_mouse).
void sessions_client_window_mouse(struct sessions_core *core, uint32_t client,
                                  const struct sessions_client_window_mouse *cm);
// A window's paste, bracketed into pane, or nullptr for its current one (client_paste).
void sessions_client_paste(struct sessions_core *core, uint32_t client, const uint32_t *pane, str bytes);
// What he types within this of the last is running text.
#define SESSIONS_TYPING_MS 2000U
// How long ago he last typed in any window; UINT64_MAX for never.
uint64_t sessions_typed_ago(const struct sessions_core *core);
// client is typed in now, by key or paste: whether that is for what is under its overlay.
bool sessions_client_types(struct sessions_client *c, platform_key_code key);
// To pane, whatever is in front.
void sessions_client_paste_at(struct sessions_core *core, uint32_t client, uint32_t pane, str bytes);
// client's key to pane, whatever is in front; one that is bound or begins a binding is dropped.
void sessions_client_key_at(struct sessions_core *core, uint32_t client, uint32_t pane, platform_key_code key);
// A window gained or lost the focus (client_focus).
void sessions_client_focus(struct sessions_core *core, uint32_t client, bool focused);
// A window's new size (client_resized).
void sessions_client_resized(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                             uint32_t ypixel);
// A window's clipboard, answering what a pane asked (client_clipboard_answer).
void sessions_client_clipboard_answer(struct sessions_core *core, uint32_t client, str bytes);
// A window asked to be detached (client_detach_asked).
void sessions_client_detach_asked(struct sessions_core *core, uint32_t client);
// A message on a client's status line until a key (client_show_message).
void sessions_client_show_message(struct sessions_core *core, uint32_t client, str text);
// Why a client is leaving (client_leaving): its text a view of the client's.
struct sessions_draw_leaving sessions_client_leaving(const struct sessions_core *core, uint32_t client);
// What a client is, by number: gone or dead (true for none), a tool, identified (or a window), a
// window, attached, exiting.
bool sessions_client_is_dead(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_tool(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_identified(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_window(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_attached(const struct sessions_core *core, uint32_t client);
bool sessions_client_is_exiting(const struct sessions_core *core, uint32_t client);
// Tells a client to exit (client_exit).
void sessions_client_exit(struct sessions_core *core, uint32_t client);
// A client is a tool's, named after its process (client_become_tool).
void sessions_client_become_tool(struct sessions_core *core, uint32_t client, uint32_t pid);
void sessions_client_set_cwd(struct sessions_core *core, uint32_t client, str cwd);
// The pane a client's caller runs in, if the registry's caller_pane knows (client_caller_pane).
bool sessions_client_caller_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane);
// The status rows above its tab (client_rows_above).
uint32_t sessions_client_rows_above(const struct sessions_core *core, uint32_t client);
// Presses a key by name on a client, as its root table binds it (client_press).
void sessions_client_press(struct sessions_core *core, uint32_t client, str keyname);
// When a client was last used, in microseconds since the epoch (client_activity); 0 for none.
uint64_t sessions_client_activity(const struct sessions_core *core, uint32_t client);

#endif
