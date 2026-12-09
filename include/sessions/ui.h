// What the server draws over panes: the status line, menus and popups (status.c, menu.c,
// popup.c).
//
// Chunk 12 ports this area; chunk 3 declared what the options and the registry use. Its functions
// here are stubs in src/unported.c until then.
#ifndef SESSIONS_UI_H
#define SESSIONS_UI_H

#include "base.h"

struct sessions_core;
// A menu: its title and entries (struct menu).
struct sessions_menu;
// What runs the world's popup programs (popup.rs's PopupProvider).
struct sessions_popup_provider;

// --- Unported (chunk 12) ------------------------------------------------------------------------

// Every client's status timer started again (status_timer_start_all).
void sessions_status_timer_start_all(struct sessions_core *core);
// A session's status line cache worked out again (status_update_cache).
void sessions_status_update_cache(struct sessions_core *core, uint32_t session);

#endif
