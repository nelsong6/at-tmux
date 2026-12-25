// Menus in panes (menus.c): a menu an app of the world draws (resident.h), shown where it belongs, in a pane, never
// over the window (kb ix-menu-is-a-tab-beside). There are two:
//
// - The main menu (sessions_palette_open): a tab named menu, of its own beside the one it was opened from, its pane the
//   menu's alone. There is never more than one. Leaving the tab closes it, and closing it goes back to the tab it
//   was opened from. What it runs acts on that tab.
// - A pane's own (picker open, an app's `/`): a box in the pane of the app that asked, over what the app shows. It
//   is that pane's: another tab leaves it as it is, and coming back finds it.
//
// Either is a mode of its pane (ui.h), so its keys, clicks and pastes are the menu's while it is up.
#ifndef SESSIONS_MENUS_H
#define SESSIONS_MENUS_H

#include "base.h"
#include "language.h"

#include "sessions/command.h"
#include "vt/screen_write.h"

struct sessions_core;

// The menu: its program and arguments, or its app's run typed (an AppRun, in their place: the main menu's), the folder
// it runs in, its rows (copied); and for a box its lines and the size asked of the pane. Borrowed.
struct sessions_menus_spec {
    const str *argv;
    size_t argc;
    const struct lang_app_run *run;
    const str *cwd;
    const struct lang_row *rows;
    size_t row_count;
    enum vt_box_lines lines;
    uint32_t sx;
    uint32_t sy;
};

// What its opener is told once, as it has gone from the pane: its status (130 when it was closed), the pick it ended
// with or nullptr, and what it printed, all borrowed. drop frees data either way.
struct sessions_menus_callback {
    void (*closed)(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick, str output,
                   void *data);
    void (*drop)(struct allocator *a, void *data);
    void *data;
};

// Opens a pane's own menu. False with why when it can't, as when the pane has one up already; cb is taken either way.
STATUS enum status sessions_menus_open_in(struct sessions_core *core, uint32_t pane,
                                          const struct sessions_menus_spec *spec,
                                          const struct sessions_menus_callback *cb, struct error *err);
// Opens the main menu beside target's tab, shown on client; one that is up is closed first, and asked for from the
// main menu it takes that one's place, for the same tab. cb is taken either way.
STATUS enum status sessions_menus_open_tab(struct sessions_core *core, const struct sessions_found *target,
                                           uint32_t client,
                                           const struct sessions_menus_spec *spec,
                                           const struct sessions_menus_callback *cb, struct error *err);
// Whether tab is the main menu's, and the target it is for: the pane it was opened from, or where its session is now
// if that has gone.
bool sessions_menus_is_main(const struct sessions_core *core, uint32_t tab);
bool sessions_menus_target(const struct sessions_core *core, uint32_t tab, struct sessions_found *target);

// The person closes pane: the menu up in it is closed, the main menu's tab with it. False with none up.
bool sessions_menus_close(struct sessions_core *core, uint32_t pane);
// The main menu closed, if it is up (Win again).
bool sessions_menus_close_main(struct sessions_core *core);
// Every menu closed, for what can't go on with one up (a move). Each one's pick says it was withdrawn. And whether one is
// up, for whoever would rather not close it yet.
void sessions_menus_close_all(struct sessions_core *core);
bool sessions_menus_up(const struct sessions_core *core);
// A paste for pane's menu; false with none up.
bool sessions_menus_paste(struct sessions_core *core, uint32_t pane, bool keys, str text);
// The app under pane's menu drew.
void sessions_menus_under(struct sessions_core *core, uint32_t pane);

void sessions_menus_register(struct sessions_core *core);

#endif
