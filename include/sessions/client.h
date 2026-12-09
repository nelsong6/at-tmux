// A client (server-client.c's struct client): the Rust's Client, ported whole by chunk 9, the first
// chunk to need its fields (ORD-253 rule 2). Its functions are chunk 10's (server.h), but for its
// making and freeing here.
//
// What later chunks own it holds by pointer until they land: its terminal (chunk 11's tty) and
// the overlay it shows (chunk 12's menus and popups).
#ifndef SESSIONS_CLIENT_H
#define SESSIONS_CLIENT_H

#include "base.h"

#include "sessions/colour.h"
#include "sessions/keys.h"
#include "sessions/map.h"
#include "sessions/pieces.h"
#include "sessions/proto.h"

struct sessions_actions;
struct sessions_core;
struct sessions_environment;
struct sessions_overlay;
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
    // Its terminal model (chunk 11's tty.c); nullptr until chunk 11 lands.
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
    struct sessions_map tab_panes;
    // Per-tab sizes the layout reads (entries struct sessions_client_tab_size, by tab).
    struct sessions_map tab_sizes;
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
    enum sessions_client_exit_type exit_type;
    bool has_exit_session;
    bool has_exit_message;
    bool has_click_wp;
    bool has_title;
    bool has_path;
    enum sessions_theme theme;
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

#endif
