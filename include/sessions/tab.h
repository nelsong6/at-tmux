// A tab (tmux's struct window, window.c): its panes in order, the active one and the stack of
// last ones, its layout, size, options, and the winlinks that show it.
#ifndef SESSIONS_TAB_H
#define SESSIONS_TAB_H

#include "base.h"
#include "language.h"

#include "sessions/ids.h"
#include "vt/image_kitty.h"
#include "sessions/layout.h"
#include "sessions/options.h"

struct sessions_core;

// A tab's flags (WINDOW_*).
#define SESSIONS_TAB_BELL 0x1u
#define SESSIONS_TAB_ACTIVITY 0x2u
#define SESSIONS_TAB_SILENCE 0x4u
#define SESSIONS_TAB_ZOOMED 0x8u
#define SESSIONS_TAB_WASZOOMED 0x10u
#define SESSIONS_TAB_RESIZE 0x20u
#define SESSIONS_TAB_KEEPALIVE 0x40u
#define SESSIONS_TAB_ALERTFLAGS (SESSIONS_TAB_BELL | SESSIONS_TAB_ACTIVITY | SESSIONS_TAB_SILENCE)

// tab-size's values (WINDOW_SIZE_*).
#define SESSIONS_SIZE_LARGEST 0
#define SESSIONS_SIZE_SMALLEST 1
#define SESSIONS_SIZE_MANUAL 2
#define SESSIONS_SIZE_LATEST 3

// pane-border-status's values.
#define SESSIONS_PANE_STATUS_OFF 0
#define SESSIONS_PANE_STATUS_TOP 1
#define SESSIONS_PANE_STATUS_BOTTOM 2

// pane-scrollbars and its position.
#define SESSIONS_PANE_SCROLLBARS_OFF 0
#define SESSIONS_PANE_SCROLLBARS_MODAL 1
#define SESSIONS_PANE_SCROLLBARS_ALWAYS 2
#define SESSIONS_PANE_SCROLLBARS_RIGHT 0
#define SESSIONS_PANE_SCROLLBARS_LEFT 1

// A tab's size bounds and default cell size (tmux.h).
#define SESSIONS_WINDOW_MINIMUM 1u
#define SESSIONS_WINDOW_MAXIMUM 10000u
#define SESSIONS_PANE_MINIMUM 1u

// A winlink showing a tab: its session and index.
struct sessions_winlink_ref {
    uint32_t session;
    uint32_t idx;
};

struct sessions_tab {
    // Its fields run from the widest to the narrowest, so the struct packs; a has_ flag, with the
    // flags at the end, says its field holds something.
    struct buf name;
    // When it was last named automatically (name_time), in milliseconds on the monotonic clock.
    uint64_t name_time;
    // In nanoseconds since the epoch.
    int64_t created;
    int64_t activity;
    // The last-pane stack, most recent first.
    struct sessions_id_list last_panes;
    // Its panes in order.
    struct sessions_id_list panes;
    struct sessions_layout layout;
    struct buf old_layout;
    // session-set.c's line for it.
    struct buf session_set_line;
    // fill-character when valid and one cell wide.
    struct buf fill_character;
    struct sessions_options options;
    // The winlinks showing it, in the order they were made.
    struct sessions_winlink_ref *winlinks;
    size_t nwinlinks;
    size_t winlinks_cap;

    uint32_t id;
    uint32_t active;
    // layout-set's last arrangement, -1 for none.
    int32_t last_layout;
    uint32_t sx;
    uint32_t sy;
    uint32_t manual_sx;
    uint32_t manual_sy;
    uint32_t xpixel;
    uint32_t ypixel;
    uint32_t new_sx;
    uint32_t new_sy;
    uint32_t new_xpixel;
    uint32_t new_ypixel;
    uint32_t flags;
    // Winlinks and holds (window_add_ref); it is destroyed when they reach none.
    uint32_t references;
    // The client that last used it (tab-size latest).
    uint32_t latest;

    bool has_name_time;
    bool has_active;
    bool has_old_layout;
    bool has_session_set_line;
    bool has_fill_character;
    bool alerts_queued;
    bool has_latest;
};

bool sessions_tab_zoomed(const struct sessions_tab *t);
// A tab's options and its active pane (false for none).
struct sessions_options *sessions_tab_options(struct sessions_tab *t);
bool sessions_tab_active_pane(const struct sessions_tab *t, uint32_t *pane);
// Frees a tab the core's map held: what it owns, not its panes.
void sessions_tab_free(struct sessions_core *core, struct sessions_tab *t);

// A winlink now shows the tab: it is listed and referenced.
void sessions_tab_link(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t idx);
// A winlink no longer shows it: unlisted and its reference dropped, which destroys a tab nothing
// else holds.
void sessions_tab_unlink(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t idx);
// A winlink showing it moved to another index.
void sessions_tab_relink(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t from, uint32_t to);
// window_add_ref, window_remove_ref (at none the tab is destroyed).
void sessions_tab_add_ref(struct sessions_core *core, uint32_t tab, const char *from);
void sessions_tab_remove_ref(struct sessions_core *core, uint32_t tab, const char *from);
// `@N`; false when there is no such tab.
bool sessions_tab_find_by_id_str(const struct sessions_core *core, str s, uint32_t *tab);
// Now, and activity is queued as an alert.
void sessions_tab_update_activity(struct sessions_core *core, uint32_t tab);
// A tab with no panes yet, its options under the global tab options.
uint32_t sessions_tab_create(struct sessions_core *core, uint32_t sx, uint32_t sy, uint32_t xpixel, uint32_t ypixel);
// Made printable, told as window-renamed.
void sessions_tab_set_name(struct sessions_core *core, uint32_t tab, str name);
// A new size; a pixel size of 0 is the default, -1 keeps it.
void sessions_tab_resize(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, int32_t xpixel,
                         int32_t ypixel);
bool sessions_tab_has_pane(const struct sessions_core *core, uint32_t tab, uint32_t pane);
// Its active pane's focus settled.
void sessions_tab_update_focus(struct sessions_core *core, uint32_t tab);
// The pane becomes active, the old one pushed on the last stack; false if it already was.
bool sessions_tab_set_active_pane(struct sessions_core *core, uint32_t tab, uint32_t pane, bool notify_change);
// If the active and inactive styles or palettes differ, the panes switching are drawn again.
void sessions_tab_redraw_active_switch(struct sessions_core *core, uint32_t tab, uint32_t pane);
// The visible pane at a cell (its scrollbar included); false for none.
bool sessions_tab_get_active_at(const struct sessions_core *core, uint32_t tab, uint32_t x, uint32_t y,
                                uint32_t *pane);
// The pane at top, bottom, left, right or a corner.
bool sessions_tab_find_string(const struct sessions_core *core, uint32_t tab, str s, uint32_t *pane);
// The pane fills the tab, the layout kept to come back to; failed if already zoomed or alone.
STATUS enum status sessions_tab_zoom(struct sessions_core *core, uint32_t pane);
// The kept layout back; false if it wasn't zoomed.
bool sessions_tab_unzoom(struct sessions_core *core, uint32_t tab, bool notify_change);
// Unzoom, remembering whether to zoom again; zoom again if push_zoom said to.
bool sessions_tab_push_zoom(struct sessions_core *core, uint32_t tab, bool always, bool flag);
bool sessions_tab_pop_zoom(struct sessions_core *core, uint32_t tab);
// A new pane the tab's size, first, or before or after other (the active pane when nullptr), or at
// the start or end with SPAWN_FULLSIZE.
uint32_t sessions_tab_add_pane(struct sessions_core *core, uint32_t tab, const uint32_t *other, uint32_t hlimit,
                               uint32_t flags);
// A pane that is in no tab (a popup's floating pane) joins the tab's panes as add_pane's would.
void sessions_tab_adopt_pane(struct sessions_core *core, uint32_t tab, uint32_t pane, const uint32_t *other,
                             uint32_t flags);
// The pane leaves; another becomes active.
void sessions_tab_lost_pane(struct sessions_core *core, uint32_t tab, uint32_t pane);
// Lost, out of the tab's list, destroyed.
void sessions_tab_remove_pane(struct sessions_core *core, uint32_t tab, uint32_t pane);
// Counting from pane-base-index; false for none.
bool sessions_tab_pane_at_index(const struct sessions_core *core, uint32_t tab, uint32_t idx, uint32_t *pane);
// n on (or back), wrapping.
uint32_t sessions_tab_pane_next_by_number(const struct sessions_core *core, uint32_t tab, uint32_t pane, uint32_t n);
uint32_t sessions_tab_pane_previous_by_number(const struct sessions_core *core, uint32_t tab, uint32_t pane,
                                              uint32_t n);
// Its number from pane-base-index; false for none.
bool sessions_tab_pane_index(const struct sessions_core *core, uint32_t pane, uint32_t *idx);
uint32_t sessions_tab_count_panes(const struct sessions_core *core, uint32_t tab);
void sessions_tab_destroy_panes(struct sessions_core *core, uint32_t tab);
// `#` activity (`##` escaped), `!` bell, `~` silence, `*` current, `-` last, `M` marked, `Z`
// zoomed, appended to out.
void sessions_tab_printable_flags(const struct sessions_core *core, uint32_t session, uint32_t idx, bool escape,
                                  struct buf *out);
// Every pane has been asked to close.
bool sessions_tab_closing(const struct sessions_core *core, uint32_t tab);
// The pane directly above, below, left or right, wrapping; pane nullptr is none. False for none.
bool sessions_tab_pane_find_up(const struct sessions_core *core, const uint32_t *pane, uint32_t *out);
bool sessions_tab_pane_find_down(const struct sessions_core *core, const uint32_t *pane, uint32_t *out);
bool sessions_tab_pane_find_left(const struct sessions_core *core, const uint32_t *pane, uint32_t *out);
bool sessions_tab_pane_find_right(const struct sessions_core *core, const uint32_t *pane, uint32_t *out);
// To the front of the tab's last-pane stack, and out of it.
void sessions_tab_pane_stack_push(struct sessions_core *core, uint32_t tab, uint32_t pane);
void sessions_tab_pane_stack_remove(struct sessions_core *core, uint32_t tab, uint32_t pane);
// fill-character if it is valid text one cell wide (window_set_fill_character).
void sessions_tab_set_fill_character(struct sessions_core *core, uint32_t tab);

// --- What a key calls, and the command for it too (kb ix-is-functions-commands-only-in-the-shell)

// Where in a session's tabs sessions_tab_go goes.
enum sessions_tab_go {
    SESSIONS_TAB_GO_NEXT,
    SESSIONS_TAB_GO_PREVIOUS,
    // The tab that was current before this one.
    SESSIONS_TAB_GO_LAST,
    // The tab at an index.
    SESSIONS_TAB_GO_INDEX,
};
// The session's current tab moves (tab select's work): the session drawn again, the tab the
// latest of client (nullptr for none), the sizes worked out again. alert: next or previous with
// an alert only. False, with why, when there is none to go to.
STATUS enum status sessions_tab_go(struct sessions_core *core, uint32_t session, enum sessions_tab_go go,
                                   uint32_t index, bool alert, const uint32_t *client, struct error *err);
// Two winlinks trade tabs (tab swap's work); detached leaves each session's current tab where it
// was. False, with why, for a winlink that isn't there or sessions grouped together.
STATUS enum status sessions_tab_swap_places(struct sessions_core *core, uint32_t s1, uint32_t idx1, uint32_t s2,
                                            uint32_t idx2, bool detached, struct error *err);
// The session's current tab trades places with the one before or after it, wrapping, and stays
// current (Ctrl+Shift+PgUp and PgDn).
void sessions_tab_shift(struct sessions_core *core, uint32_t session, bool forward, const uint32_t *client);

// --- What a menu pick or a prompt's answer calls, and the command for it too

// A new tab (tab new's work): in session, right after the tab at index after (nullptr: at the next free index), named
// name (nullptr: by its program), running program (nullptr: the default) natively or on a terminal, with options set
// on it (nullptr for none: a pane's or tab's, by name), in front unless detached. client is who asks, tc the client
// it is sized for (either nullptr for none); command names it in the log (nullptr: tab new).
struct sessions_tab_new_how {
    const uint32_t *client;
    const uint32_t *tc;
    const char *command;
    uint32_t session;
    const uint32_t *after;
    const str *name;
    const struct lang_program *program;
    // Or its app's run, typed, in place of program's words (program's folder and environment still its); nullptr:
    // none.
    const struct lang_app_run *run;
    const struct lang_pairs *options;
    bool detached;
    bool native;
    bool kill_existing;
    bool shell_fallback;
    // Its program is a line a person gave (SESSIONS_SPAWN_LINE).
    bool line;
};
// Its tab into *tab; failed with why.
STATUS enum status sessions_tab_new(struct sessions_core *core, const struct sessions_tab_new_how *how, uint32_t *tab,
                                    struct error *err);
// A tab opened by a call (tab new's work, as the world asks for it; kb ix-is-functions-commands-only-in-the-shell).
struct sessions_tab_open_how {
    uint32_t session;           // the session it opens in
    const uint32_t *at;         // a winlink index there: where it goes, or what it goes beside; nullptr: the next free
    bool after, before;         // beside at, the others moved up (tab new -a/-b)
    const str *name;            // nullptr: named by its program (or by app)
    str app;                    // "" or an app with one place (-M): its tab, open in any session, moves here instead
    const struct lang_program *program;
    const struct lang_app_run *run;   // or its app's run, typed, in place of program's words; nullptr: none
    const struct lang_pairs *options; // tab options (-o), nullptr for none
    bool detached, native, keep_shell_on_failure;
    const uint32_t *client;     // who asks, nullptr for none
    const uint32_t *show_to;    // -W: this client is switched to the tab once its pane has drawn; nullptr for none
};
// Its tab into *tab (and *idx, its winlink index, when idx isn't nullptr). Failed with why.
STATUS enum status sessions_tab_open(struct sessions_core *core, const struct sessions_tab_open_how *how, uint32_t *tab,
                                     uint32_t *idx, struct error *err);
// The tab at session's idx reduced to its first pane and started again (tab respawn's work): program nullptr runs its
// own words again; kill ends what runs there first. client is who asks (nullptr for none).
STATUS enum status sessions_tab_respawn(struct sessions_core *core, const uint32_t *client, uint32_t session,
                                        uint32_t idx, const struct lang_program *program, bool kill, bool native,
                                        struct error *err);
// A tab given a name of its own, which its program no longer changes (tab rename's work).
void sessions_tab_rename(struct sessions_core *core, uint32_t tab, str name);
// The session's tabs numbered again from base-index (tab move -r's work).
void sessions_tab_renumber(struct sessions_core *core, uint32_t session);
// The tab at from's idx goes to session to, at its next free index (tab move's work).
STATUS enum status sessions_tab_move_to_session(struct sessions_core *core, uint32_t from, uint32_t idx, uint32_t to,
                                                struct error *err);
// The tab at session's idx goes to the front or the back of the session, which is numbered again.
STATUS enum status sessions_tab_to_end(struct sessions_core *core, uint32_t session, uint32_t idx, bool front,
                                       struct error *err);

#endif
