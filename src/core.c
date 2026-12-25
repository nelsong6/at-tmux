// The one state: what tmux keeps in globals, as one struct the loop owns.
//
// From tmux's tmux.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/core.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/door.h"
#include "sessions/environment.h"
#include "sessions/native.h"
#include "sessions/resident.h"

#include "sessions/key_bindings.h"
#include "sessions/menus.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/paste.h"
#include "sessions/pieces.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/status.h"

#include "platform/core.h"
#include "platform/reactor.h"

static struct sessions_options *core_new_options(struct allocator *a) {
    struct sessions_options *oo = ALLOC(a, struct sessions_options, 1);
    sessions_options_init(oo, a);
    return oo;
}

static void core_drop_options(struct allocator *a, struct sessions_options *oo) {
    sessions_options_drop(oo);
    ALLOC_DROP(a, oo, 1);
}

struct sessions_core *sessions_core_new(struct allocator *a) {
    struct sessions_core *core = ALLOC_ZEROED(a, struct sessions_core, 1);
    core->a = a;
    VT_MAP_INIT(&core->sessions, a, struct sessions_core_session_entry, vt_map_compare_u32);
    VT_MAP_INIT(&core->tabs, a, struct sessions_core_tab_entry, vt_map_compare_u32);
    VT_MAP_INIT(&core->panes, a, struct sessions_core_pane_entry, vt_map_compare_u32);
    VT_MAP_INIT(&core->clients, a, struct sessions_core_client_entry, vt_map_compare_u32);
    core->global_options = core_new_options(a);
    core->global_session_options = core_new_options(a);
    core->global_tab_options = core_new_options(a);
    core->bindings = ALLOC(a, struct sessions_key_tables, 1);
    sessions_key_tables_init(core->bindings, a);
    core->registry = ALLOC(a, struct sessions_registry, 1);
    sessions_registry_init(core->registry, a);
    core->reactor = ALLOC(a, struct platform_reactor, 1);
    platform_reactor_init(core->reactor);
    core->pieces = ALLOC(a, struct sessions_pieces, 1);
    sessions_pieces_init(core->pieces);
    core->objects = sessions_objects_state_new(a);
    core->server = sessions_server_state_new(a);
    // The server's global environment starts empty: the platform gives no snapshot of the server's
    // own yet, and the server (chunk 9) is what fills it.
    core->environment = sessions_environment_new(a);
    core->buffers = sessions_paste_buffers_new(a);
    core->runs = sessions_runs_new(a);
    core->ui = sessions_ui_state_new(a);
    core->commands = sessions_commands_state_new(a);
    core->restore = sessions_restore_state_new(a);
    sessions_upgrade_register(core);
    sessions_native_register(core);
    sessions_menu_channels_register(core);
    sessions_menus_register(core);
    sessions_did_register(core);
    core->start_time = platform_unix_ns();
    return core;
}

void sessions_core_drop(struct sessions_core *core) {
    struct allocator *a = core->a;
    // The door closes first: every app's waiting call ends, and no envelope comes after.
    sessions_door_finish(core);
    // The runs go first: a step's data may name the objects.
    sessions_runs_free(core, core->runs);
    core->runs = nullptr;
    // The session set's job holds snapshots and steps, none of them the objects.
    sessions_restore_state_free(a, core->restore);
    core->restore = nullptr;
    // The objects are their areas' to free (chunk 4's, and chunk 10's clients); an empty map calls
    // none.
    while (vt_map_count(&core->sessions) != 0) {
        struct sessions_core_session_entry e;
        e = *(struct sessions_core_session_entry *)vt_map_at(&core->sessions, 0);
        vt_map_remove_at(&core->sessions, 0);
        sessions_session_free(core, e.session);
    }
    while (vt_map_count(&core->tabs) != 0) {
        struct sessions_core_tab_entry e = *(struct sessions_core_tab_entry *)vt_map_at(&core->tabs, 0);
        vt_map_remove_at(&core->tabs, 0);
        sessions_tab_free(core, e.tab);
    }
    while (vt_map_count(&core->panes) != 0) {
        struct sessions_core_pane_entry e = *(struct sessions_core_pane_entry *)vt_map_at(&core->panes, 0);
        vt_map_remove_at(&core->panes, 0);
        sessions_pane_free(core, e.pane);
    }
    while (vt_map_count(&core->clients) != 0) {
        struct sessions_core_client_entry e =
            *(struct sessions_core_client_entry *)vt_map_at(&core->clients, 0);
        vt_map_remove_at(&core->clients, 0);
        sessions_client_free(core, e.client);
    }
    // Clients held past their end (chunk 10's dead clients).
    while (vt_map_count(&core->server->dead) != 0) {
        struct sessions_core_client_entry e =
            *(struct sessions_core_client_entry *)vt_map_at(&core->server->dead, 0);
        vt_map_remove_at(&core->server->dead, 0);
        sessions_client_free(core, e.client);
    }
    // The screen interface's state after the clients, whose end frees their status lines.
    sessions_ui_state_free(core);
    sessions_commands_state_free(core->commands);
    sessions_objects_state_drop(a, core->objects);
    sessions_server_state_free(core->server);
    sessions_environment_free(a, core->environment);
    sessions_paste_buffers_free(core->buffers);
    vt_map_drop(&core->sessions);
    vt_map_drop(&core->tabs);
    vt_map_drop(&core->panes);
    vt_map_drop(&core->clients);
    core_drop_options(a, core->global_options);
    core_drop_options(a, core->global_session_options);
    core_drop_options(a, core->global_tab_options);
    sessions_key_tables_drop(core->bindings);
    ALLOC_DROP(a, core->bindings, 1);
    sessions_registry_drop(core->registry);
    ALLOC_DROP(a, core->registry, 1);
    platform_reactor_finish(core->reactor);
    ALLOC_DROP(a, core->reactor, 1);
    sessions_pieces_drop(a, core->pieces);
    ALLOC_DROP(a, core->pieces, 1);
    ALLOC_DROP(a, core, 1);
}

struct sessions_session *sessions_core_session(const struct sessions_core *core, uint32_t id) {
    const struct sessions_core_session_entry *e = vt_map_find(&core->sessions, &id);
    return e == nullptr ? nullptr : e->session;
}

struct sessions_tab *sessions_core_tab(const struct sessions_core *core, uint32_t id) {
    const struct sessions_core_tab_entry *e = vt_map_find(&core->tabs, &id);
    return e == nullptr ? nullptr : e->tab;
}

struct sessions_pane *sessions_core_pane(const struct sessions_core *core, uint32_t id) {
    const struct sessions_core_pane_entry *e = vt_map_find(&core->panes, &id);
    return e == nullptr ? nullptr : e->pane;
}

struct sessions_client *sessions_core_client(const struct sessions_core *core, uint32_t id) {
    const struct sessions_core_client_entry *e = vt_map_find(&core->clients, &id);
    return e == nullptr ? nullptr : e->client;
}

void sessions_core_raise(struct sessions_core *core, const struct sessions_event *event) {
    struct sessions_registry *r = core->registry;
    // The listeners are taken out while they run, so each gets the whole core; one a listener
    // registers meanwhile goes after them, as registry.c appends.
    typeof(r->listeners) listeners = r->listeners;
    r->listeners.items = nullptr;
    r->listeners.len = 0;
    r->listeners.cap = 0;
    for (size_t i = 0; i < listeners.len; i++) {
        listeners.items[i].fn(core, event, listeners.items[i].data);
    }
    typeof(r->listeners) added = r->listeners;
    r->listeners = listeners;
    for (size_t i = 0; i < added.len; i++) {
        sessions_registry_listen(r, added.items[i]);
    }
    if (added.cap != 0) {
        ALLOC_DROP(r->a, added.items, added.cap);
    }
}
