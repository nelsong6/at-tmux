// The objects: sessions, tabs, panes, layout and sizes (session.c, window.c, layout.c,
// resize.c), and what they need of the rest (alerts.c, the objects' seams).
//
// Chunks 4 and 5 port this area; chunk 3 declared what the options and the core use. Its functions
// here are stubs in src/unported.c until then.
#ifndef SESSIONS_OBJECTS_H
#define SESSIONS_OBJECTS_H

#include "base.h"

#include "sessions/colour.h"
#include "sessions/screen.h"

struct sessions_core;
struct sessions_session;
struct sessions_tab;
struct sessions_pane;
struct sessions_options;

// A pane's flags (PANE_*).
#define SESSIONS_PANE_REDRAW 0x1u
#define SESSIONS_PANE_CHANGED 0x80u
#define SESSIONS_PANE_STYLECHANGED 0x1000u
#define SESSIONS_PANE_THEMECHANGED 0x2000u
#define SESSIONS_PANE_REDRAWSCROLLBAR 0x8000u

// --- Unported (chunk 4) -------------------------------------------------------------------------

// Frees an object the core's map held.
void sessions_session_free(struct sessions_core *core, struct sessions_session *s);
void sessions_tab_free(struct sessions_core *core, struct sessions_tab *t);
void sessions_pane_free(struct sessions_core *core, struct sessions_pane *p);
// An object's own options.
struct sessions_options *sessions_session_options(struct sessions_session *s);
struct sessions_options *sessions_tab_options(struct sessions_tab *t);
struct sessions_options *sessions_pane_options(struct sessions_pane *p);
// The tab a pane is in.
uint32_t sessions_pane_tab_id(const struct sessions_pane *p);
// A session's current tab; false for none.
bool sessions_session_current_tab(const struct sessions_session *s, uint32_t *tab);
// A tab's active pane; false for none.
bool sessions_tab_active_pane(const struct sessions_tab *t, uint32_t *pane);
// Adds to a pane's flags.
void sessions_pane_add_flags(struct sessions_pane *p, uint32_t flags);
// Whether a pane is in a mode (copy mode, ...).
bool sessions_pane_has_modes(const struct sessions_pane *p);
// A pane's palette and its screen.
struct sessions_colour_palette *sessions_pane_palette(struct sessions_pane *p);
struct sessions_screen *sessions_pane_base(struct sessions_pane *p);
// A pane's cursor as cursor-colour and cursor-style say (window_pane_default_cursor).
void sessions_pane_default_cursor(struct sessions_core *core, uint32_t pane);
// A tab's fill character from its option (window_set_fill_character).
void sessions_tab_set_fill_character(struct sessions_core *core, uint32_t tab);
// Lays out a tab's panes again (layout_fix_panes), less skip if given.
void sessions_layout_fix_panes(struct sessions_core *core, uint32_t tab, const uint32_t *skip);
// Every pane of a session takes history-limit again (session_update_history).
void sessions_session_update_history(struct sessions_core *core, uint32_t session);
// Every window's size worked out again (recalculate_sizes).
void sessions_resize_recalculate_sizes(struct sessions_core *core);

// --- Unported (chunk 5) -------------------------------------------------------------------------

// The window bar's Claude state seen again (window_status_seen).
void sessions_needs_window_status_seen(struct sessions_core *core);
// A pane's styles from its options (window_pane_style_from_options's part).
void sessions_needs_pane_style_from_options(struct sessions_core *core, uint32_t pane);
// Every session's silence timers set again (alerts_reset_all).
void sessions_alerts_reset_all(struct sessions_core *core);

#endif
