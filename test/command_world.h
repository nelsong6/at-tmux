// A small world for the commands' tests (command/testing.rs): sessions with tabs and panes made with
// the numbers asked for, with no programs, screens or layouts behind them, on a core with the option
// table's defaults (the objects read them as they are made).
//
// main ($1, most active): 1 edit @1 (%1 %2), 2 build @2 (%3), current 2, last 1.
// other ($2): 1 logs @3 (%4). work ($3): links @1 at 4.
#ifndef SESSIONS_TEST_COMMAND_WORLD_H
#define SESSIONS_TEST_COMMAND_WORLD_H

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/session.h"
#include "sessions/tab.h"

// A session named name whose activity is activity seconds after the epoch.
static uint32_t world_session(struct sessions_core *core, uint32_t id, const char *name, int64_t activity) {
    core->next.session = id;
    str n = str_from(name);
    uint32_t s = sessions_session_create(core, nullptr, &n, STR("/"), nullptr, nullptr, nullptr);
    struct sessions_session *ss = sessions_core_session(core, s);
    ss->order = id;
    ss->activity = activity * 1000000000;
    return s;
}

// Links tab t into session s at idx.
static void world_link_only(struct sessions_core *core, uint32_t s, uint32_t idx, uint32_t t) {
    uint32_t out;
    struct error err;
    if (sessions_session_attach(core, s, t, (int32_t)idx, &out, &err) != status_ok) {
        fault("link: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
}

// A tab named name at index idx of session s, with count panes numbered from first, the first
// active and each 40 columns right of the one before; it becomes the session's current tab.
static uint32_t world_tab(struct sessions_core *core, uint32_t s, uint32_t idx, uint32_t id, const char *name,
                          uint32_t first, uint32_t count) {
    core->next.tab = id;
    uint32_t t = sessions_tab_create(core, 80, 24, 0, 0);
    struct sessions_tab *tab = sessions_core_tab(core, t);
    buf_clear(&tab->name);
    buf_put(&tab->name, str_from(name));
    for (uint32_t n = 0; n < count; n++) {
        uint32_t pid = first + n;
        struct sessions_pane *p = sessions_pane_new(core, pid, t, 40, 24, 0);
        p->xoff = n * 40;
        bool added;
        struct sessions_core_pane_entry *e = sessions_map_put(&core->panes, &pid, &added);
        *e = (struct sessions_core_pane_entry){.id = pid, .pane = p};
        sessions_id_list_push(core->a, &tab->panes, pid);
    }
    tab->has_active = count != 0;
    tab->active = first;
    world_link_only(core, s, idx, t);
    struct sessions_session *ss = sessions_core_session(core, s);
    if (ss->has_current) {
        sessions_id_list_insert(core->a, &ss->last, 0, ss->current);
    }
    ss->has_current = true;
    ss->current = idx;
    return t;
}

// Links an existing tab into another session too; it is that session's current if it has none.
static void world_link(struct sessions_core *core, uint32_t s, uint32_t idx, uint32_t t) {
    world_link_only(core, s, idx, t);
    struct sessions_session *ss = sessions_core_session(core, s);
    if (!ss->has_current) {
        ss->has_current = true;
        ss->current = idx;
    }
}

// A core with every option's default (fill_globals).
[[maybe_unused]] static struct sessions_core *world_core(void) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    for (size_t i = 0; i < sessions_options_table_count(c); i++) {
        const struct sessions_option_entry *e = sessions_options_table_at(c, i);
        if ((e->scope & SESSIONS_SCOPE_SERVER) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, e);
        }
        if ((e->scope & SESSIONS_SCOPE_SESSION) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, e);
        }
        if ((e->scope & SESSIONS_SCOPE_TAB) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, e);
        }
    }
    return c;
}

[[maybe_unused]] static struct sessions_core *world(void) {
    struct sessions_core *core = world_core();
    uint32_t main = world_session(core, 1, "main", 30);
    world_tab(core, main, 1, 1, "edit", 1, 2);
    world_tab(core, main, 2, 2, "build", 3, 1);
    uint32_t other = world_session(core, 2, "other", 10);
    world_tab(core, other, 1, 3, "logs", 4, 1);
    uint32_t work = world_session(core, 3, "work", 20);
    world_link(core, work, 4, 1);
    return core;
}

static enum sessions_cmd_result world_nothing(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)core;
    (void)item;
    (void)data;
    return SESSIONS_CMD_NORMAL;
}

// A callback item no queue holds, for what finds a target.
[[maybe_unused]] static struct sessions_item *world_item(struct sessions_core *core) {
    return sessions_item_callback_new(core, "test", world_nothing, nullptr, nullptr);
}

#endif
