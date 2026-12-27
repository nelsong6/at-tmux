// Menus (menu.c): a list of entries drawn over a client, each with a label, a key and an action. A
// built-in menu is built in code from live state; display-menu builds one from its typed items. A
// menu is an overlay on its client; its pick runs the entry's typed action with the state of the
// item that opened it, or tells compiled code.
#ifndef SESSIONS_MENU_H
#define SESSIONS_MENU_H

#include "base.h"

#include "platform/keys.h"
#include "sessions/command.h"
#include "vt/grid.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "vt/screen.h"
#include "vt/screen_write.h"

struct sessions_core;
struct sessions_visible_ranges;

// The menu's flags (MENU_*): no mouse, so the cursor starts on a line; it stays open while the mouse
// button is up (display-menu -O).
#define SESSIONS_MENU_NOMOUSE 0x1u
#define SESSIONS_MENU_STAYOPEN 0x4u
// Opened by itself over what he types in: it takes the mouse and its lines' own keys, these only once it is open and he has
// typed nothing for SESSIONS_TYPING_MS. The rest is for what is under it.
#define SESSIONS_MENU_PASSES 0x8u
// How long after a menu opened by itself a click is still for what was there before it: it does nothing.
#define SESSIONS_MENU_FIRST_MS 500U

// One entry of a built-in menu, as its builder gives it: the label (empty for a separator), its key
// by name, and its action (none for a separator or a label shown disabled). The label and key are
// views; the action is taken by the call given it.
struct sessions_menu_entry {
    str label;
    bool has_key;
    str key;
    bool has_action;
    struct sessions_action action;
};

// Where a menu opens: at the mouse, the tab's place on the status bar, or the centre.
enum sessions_menu_place_kind : uint8_t {
    SESSIONS_MENU_PLACE_MOUSE,
    SESSIONS_MENU_PLACE_STATUS_TAB,
    SESSIONS_MENU_PLACE_CENTRE,
};
struct sessions_menu_place {
    enum sessions_menu_place_kind kind;
};

// One line of a menu (struct menu_item): a label (none for a separator line; one starting - is
// shown dimmed and can't be picked), its key and its action.
struct sessions_menu_item {
    bool has_name;
    struct buf name;
    platform_key_code key;
    bool has_action;
    struct sessions_action action;
};

// A menu (struct menu): its title, lines and the widest label.
struct sessions_menu {
    struct allocator *a;
    struct buf title;
    struct sessions_menu_item *items;
    size_t count;
    size_t cap;
    uint32_t width;
};

// An empty menu (menu_create), and freed (menu_free).
void sessions_menu_init(struct sessions_menu *m, struct allocator *a, str title);
void sessions_menu_drop(struct sessions_menu *m);
// Adds a line for a client client_sx wide (menu_add_item): name nullptr or empty is a separator
// (none first, nor two together); the key is shown at the right when it fits, and a label too
// long is cut with >. action (taken; nullptr for none) runs when it is picked.
void sessions_menu_add(struct sessions_menu *m, const str *name, platform_key_code key, struct sessions_action *action,
                       uint32_t client_sx);

// The styles a menu overrides (display-menu's -s, -H and -S): only their colours count.
struct sessions_menu_styles {
    bool has_style;
    struct buf style;
    bool has_selected;
    struct buf selected;
    bool has_border;
    struct buf border;
};
void sessions_menu_styles_drop(struct sessions_menu_styles *s);

// A menu's answer (menu_choice_cb): picked with the line and its key, or not when it closed with
// no pick. Called at most once.
typedef void sessions_menu_choice(struct sessions_core *core, uint32_t client, void *data, bool picked, uint32_t line,
                                  platform_key_code key);
// Frees a choice's data.
typedef void sessions_menu_choice_drop(struct allocator *a, void *data);

// What a key did to a menu (menu_key_cb's result, before the pick runs).
enum sessions_menu_key_result : uint8_t {
    SESSIONS_MENU_KEEP,
    // It stays and changed (CLIENT_REDRAWOVERLAY).
    SESSIONS_MENU_KEEP_REDRAW,
    SESSIONS_MENU_CLOSE,
    // The line at the choice was picked.
    SESSIONS_MENU_CHOSEN,
};

// An open menu (struct menu_data).
struct sessions_menu_data {
    struct allocator *a;
    // The run that waits for the menu to close (display-menu's item).
    bool has_run;
    uint64_t run;
    uint32_t flags;
    struct sessions_menu_styles styles;
    struct vt_grid_cell style_gc;
    struct vt_grid_cell border_style_gc;
    struct vt_grid_cell selected_style_gc;
    enum vt_box_lines border_lines;
    // The origin its action runs with (fs and the event of the function that opened it).
    bool has_origin;
    struct sessions_origin origin;
    bool has_screen;
    struct vt_screen screen;
    uint32_t px;
    uint32_t py;
    struct sessions_menu menu;
    // The line the cursor is on, -1 for none.
    int32_t choice;
    // Where the button that opened it was pressed, until it is let go: let go there, it was a click, and
    // the menu stays for the next one.
    bool pressed;
    uint32_t press_x;
    uint32_t press_y;
    // It opened by itself while a button was held for something else, such as marking text: letting that go answers nothing.
    bool stray;
    // When it opened by itself (platform_timer_ms); 0: somebody opened it.
    uint64_t by_itself;
    sessions_menu_choice *cb;
    void *cb_data;
    sessions_menu_choice_drop *cb_drop;
};

// The menu's place and first choice for a client sx by sy (menu_prepare's arithmetic): false if it
// doesn't fit. Takes the menu either way.
bool sessions_menu_data_init(struct sessions_menu_data *md, struct sessions_menu *menu, uint32_t flags,
                             int32_t starting_choice, uint32_t px, uint32_t py, uint32_t sx, uint32_t sy,
                             enum vt_box_lines lines);
void sessions_menu_data_drop(struct sessions_menu_data *md);
// Its screen's mode and the cursor, on the chosen line (menu_mode_cb).
void sessions_menu_data_cursor(const struct sessions_menu_data *md, uint32_t *mode, uint32_t *cx, uint32_t *cy);
// A key or mouse event (menu_key_cb, up to the pick).
enum sessions_menu_key_result sessions_menu_data_key(struct sessions_menu_data *md, platform_key_code key,
                                                     const struct sessions_mouse *m);
// Follows the client's new size (menu_resize_cb): moved back onto it if it now hangs off.
void sessions_menu_data_follow_resize(struct sessions_menu_data *md, uint32_t sx, uint32_t sy);
// An open menu on a client at px,py with its screen (menu_prepare): lines default takes the
// client's menu-border-lines. False if it doesn't fit; the menu is taken either way.
bool sessions_menu_prepare(struct sessions_core *core, uint32_t client, struct sessions_menu_data *md,
                           struct sessions_menu *menu, uint32_t flags, int32_t starting_choice, uint32_t px,
                           uint32_t py, enum vt_box_lines lines);
// The parts of a row it leaves visible (menu_check_cb).
void sessions_menu_data_check(const struct sessions_menu_data *md, uint32_t px, uint32_t py, uint32_t nx,
                              struct sessions_visible_ranges *out);
// Draws it on its client (menu_draw_cb).
void sessions_menu_data_draw(struct sessions_core *core, uint32_t client, struct sessions_menu_data *md);

// Shows a menu (taken) on a client at px,py (menu_display): its pick runs the line's action with
// origin (taken; nullptr for none), or cb is told it (cb nullptr for none; its data taken, freed
// with drop). The run numbered run (nullptr for none) waits until it closes. styles is taken (nullptr for none).
// False if it doesn't fit; everything taken is freed then.
bool sessions_menu_display(struct sessions_core *core, uint32_t client, struct sessions_menu *menu, uint32_t flags,
                           int32_t starting_choice, const uint64_t *run, uint32_t px, uint32_t py,
                           enum vt_box_lines lines, struct sessions_menu_styles *styles,
                           struct sessions_origin *origin, sessions_menu_choice *cb, void *cb_data,
                           sessions_menu_choice_drop *cb_drop);

// A menu's place from typed positions (cmd_display_menu_get_pos, with what were the #{popup_*}
// formats worked out directly): w by h on the client, its target tab index (nullptr for none), the
// event's mouse (nullptr for none). False if it is bigger than the client.
bool sessions_menu_position(const struct sessions_core *core, uint32_t client, const uint32_t *tab_index,
                            const struct sessions_mouse *mouse, struct sessions_menu_place x,
                            struct sessions_menu_place y, uint32_t w, uint32_t h, uint32_t *px, uint32_t *py);

// Opens a built-in menu, its entries (their actions taken), titled title, by a call: on the client
// of press, and a pick calls its entry's function then and there, for where it was opened
// (kb ix-is-functions-commands-only-in-the-shell). False, with nothing shown, if the client has a menu or
// popup up already, the menu has no lines, or it doesn't fit.
struct sessions_key_press;
bool sessions_menu_open(struct sessions_core *core, const struct sessions_key_press *press, str title,
                        struct sessions_menu_place x, struct sessions_menu_place y, struct sessions_menu_entry *entries,
                        size_t count);

// A built-in menu centred on a client with no command item (the session-set offer), which opens by itself
// (SESSIONS_MENU_PASSES): a pick runs
// its entry's action (taken) for the client, and a menu closed without one calls closed. False if
// the client isn't there or the menu doesn't fit.
typedef void sessions_menu_closed(struct sessions_core *core, uint32_t client);
bool sessions_menu_show(struct sessions_core *core, uint32_t client, str title, struct sessions_menu_entry *entries,
                        size_t count, sessions_menu_closed *closed);

#endif
