// Notifications (notify.c): a change is raised at once as SESSIONS_EVENT_NOTIFICATION (tools
// subscribed get it typed), then the hook of its name runs from the queue with the change's target.
// Control mode's notifications are not ported (no caller); a hook is typed actions (`@` options
// holding command text are scripting and are not run).
#ifndef SESSIONS_NOTIFY_H
#define SESSIONS_NOTIFY_H

#include "base.h"

#include "sessions/command.h"

struct sessions_core;
struct sessions_item;

// The target a session gives (cmd_find_from_session): its current tab and that tab's active pane.
struct sessions_found sessions_notify_found_from_session(const struct sessions_core *core, uint32_t session);
// cmd_find_from_winlink.
struct sessions_found sessions_notify_found_from_winlink(const struct sessions_core *core, uint32_t session,
                                                         uint32_t idx);
// cmd_find_from_session_window: the session's winlink of the tab (its current one if it has none).
struct sessions_found sessions_notify_found_from_session_tab(const struct sessions_core *core, uint32_t session,
                                                             uint32_t tab);

// notify_callback's work, when the queue reaches a queued hook: its actions run after item with
// the change's target and its subject as the hook's facts (notify_insert_hook). The queue calls
// this for what sessions_queue_hook queued.
void sessions_notify_run_hook(struct sessions_core *core, const struct sessions_item *item, str name,
                              const struct sessions_found *fs);
// notify_hook: a command's own hook (after-...), run right after it with its target.
void sessions_notify_hook(struct sessions_core *core, const struct sessions_item *item, str name);

// notify_client, notify_session (from the session if it is still alive, else from nothing),
// notify_winlink, notify_session_window, notify_window, notify_pane.
void sessions_notify_client(struct sessions_core *core, const char *name, uint32_t client);
void sessions_notify_session(struct sessions_core *core, const char *name, uint32_t session);
void sessions_notify_winlink(struct sessions_core *core, const char *name, uint32_t session, uint32_t idx);
void sessions_notify_session_tab(struct sessions_core *core, const char *name, uint32_t session, uint32_t tab);
void sessions_notify_tab(struct sessions_core *core, const char *name, uint32_t tab);
void sessions_notify_pane(struct sessions_core *core, const char *name, uint32_t pane);
// notify_paste_buffer: changed or deleted. The C told no buffer name with it (its text is a
// client's), so neither does this.
void sessions_notify_paste_buffer(struct sessions_core *core, str name, bool deleted);

#endif
