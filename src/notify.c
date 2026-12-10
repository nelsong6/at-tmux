// Notifications: a change raised at once as an event, then the hook of its name run from the queue
// with the change's target.
//
// From tmux's notify.c and cmd-find.c:
// Copyright (c) 2012 George Nachman <tmux@georgester.com>
// Copyright (c) 2015 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/notify.h"

#include "sessions/core.h"
#include "sessions/objects.h"
#include "sessions/restore.h"
#include "sessions/server.h"

// The actions an option holds: a command option's, or each item of an array of them, cloned onto
// out.
static void notify_actions_of(struct allocator *a, const struct sessions_option_value *v,
                              struct sessions_actions *out) {
    switch (v->kind) {
    case SESSIONS_VALUE_COMMANDS:
        sessions_actions_clone(a, out, &v->commands);
        break;
    case SESSIONS_VALUE_ARRAY:
        for (size_t i = 0; i < vt_map_count(&v->array); i++) {
            const struct sessions_option_array_item *item = vt_map_at(&v->array, i);
            notify_actions_of(a, &item->value, out);
        }
        break;
    case SESSIONS_VALUE_STRING:
    case SESSIONS_VALUE_NUMBER:
        break;
    }
}

// notify_insert_hook's lookup: the hook in the target's session (or the global session options),
// else its pane's, else its tab's, into out (initialised); false for none.
static bool notify_hook_actions(const struct sessions_core *core, str name, const struct sessions_found *fs,
                                struct sessions_actions *out) {
    if (str_starts_with(name, STR("@"))) {
        sessions_log_debug("notify_insert_hook: hook %.*s is text, not run", (int)name.len, name.ptr);
        return false;
    }
    struct sessions_place places[3];
    size_t n = 0;
    places[n] = fs->has_session ? (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = fs->session}
                                : (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    n++;
    if (fs->has_pane) {
        places[n] = (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = fs->pane};
        n++;
    }
    if (fs->has_tab) {
        places[n] = (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = fs->tab};
        n++;
    }
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_item *item = sessions_options_get_item(core, places[i], name, nullptr);
        if (item != nullptr) {
            notify_actions_of(core->a, &item->value, out);
            return true;
        }
    }
    sessions_log_debug("notify_insert_hook: hook %.*s not found", (int)name.len, name.ptr);
    return false;
}

// The active pane of a tab, into fs.
static void notify_found_pane(const struct sessions_core *core, struct sessions_found *fs) {
    if (!fs->has_tab) {
        return;
    }
    const struct sessions_tab *t = sessions_core_tab(core, fs->tab);
    if (t != nullptr && t->has_active) {
        fs->has_pane = true;
        fs->pane = t->active;
    }
}

struct sessions_found sessions_notify_found_from_session(const struct sessions_core *core, uint32_t session) {
    struct sessions_found fs = {.has_session = true, .session = session};
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s != nullptr && s->has_current) {
        fs.has_idx = true;
        fs.idx = s->current;
        fs.has_tab_index = true;
        fs.tab_index = s->current;
    }
    if (s != nullptr) {
        fs.has_tab = sessions_session_current_tab(s, &fs.tab);
    }
    notify_found_pane(core, &fs);
    return fs;
}

struct sessions_found sessions_notify_found_from_winlink(const struct sessions_core *core, uint32_t session,
                                                         uint32_t idx) {
    struct sessions_found fs = {
        .has_session = true, .session = session, .has_tab_index = true, .tab_index = idx, .has_idx = true, .idx = idx};
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl != nullptr) {
        fs.has_tab = true;
        fs.tab = wl->tab;
    }
    notify_found_pane(core, &fs);
    return fs;
}

struct sessions_found sessions_notify_found_from_session_tab(const struct sessions_core *core, uint32_t session,
                                                             uint32_t tab) {
    struct sessions_found fs = {.has_session = true, .session = session, .has_tab = true, .tab = tab};
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s != nullptr) {
        uint32_t idx;
        if (sessions_winlink_find_by_tab(s, tab, &idx)) {
            fs.has_idx = true;
            fs.idx = idx;
        } else if (s->has_current) {
            fs.has_idx = true;
            fs.idx = s->current;
        }
    }
    fs.has_tab_index = fs.has_idx;
    fs.tab_index = fs.idx;
    notify_found_pane(core, &fs);
    return fs;
}

// What a notification is about, past its name and target.
struct notify_about {
    bool has_client;
    uint32_t client;
    bool has_session;
    uint32_t session;
    bool has_tab;
    uint32_t tab;
    bool has_pane;
    uint32_t pane;
};

// notify_add: raise it, then queue its hook unless the command running asked for none.
static void notify_add(struct sessions_core *core, str name, const struct sessions_found *fs,
                       const struct notify_about *about) {
    sessions_restore_set_changed(core);
    // A server taking over from another is not a change to report.
    if (sessions_restore_handing_over(core)) {
        return;
    }
    struct sessions_event ev = {.kind = SESSIONS_EVENT_NOTIFICATION};
    ev.notification.name = name;
    ev.notification.has_client = about->has_client;
    ev.notification.client = about->client;
    ev.notification.has_session = about->has_session;
    ev.notification.session = about->session;
    ev.notification.has_tab = about->has_tab;
    ev.notification.tab = about->tab;
    ev.notification.has_pane = about->has_pane;
    ev.notification.pane = about->pane;
    // Its name too: client-detached is told once the client has left the list.
    struct buf text;
    buf_init(&text, core->a);
    if (about->has_client) {
        ev.notification.has_text = sessions_client_name(core, about->client, &text);
        ev.notification.text = buf_str(&text);
    }
    sessions_core_raise(core, &ev);
    buf_drop(&text);

    if (sessions_queue_running_without_hooks(core)) {
        return;
    }
    sessions_queue_hook(core, name, fs);
}

void sessions_notify_run_hook(struct sessions_core *core, const struct sessions_item *item, str name,
                              const struct sessions_found *fs) {
    struct sessions_found target = *fs;
    if (fs->has_session && !sessions_session_alive(core, fs->session)) {
        sessions_find_from_nothing(core, &target);
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    if (!notify_hook_actions(core, name, &target, &actions) || actions.len == 0) {
        sessions_actions_drop(core->a, &actions);
        return;
    }
    // The actions get a state of their own with the change's target and its subject as the hook's
    // facts (notify_insert_hook's cmdq_new_state and cmdq_add_formats), so a program's from_event
    // arguments fill from it: pane-died's names the dead pane.
    struct sessions_hook_facts *facts = sessions_hook_facts_new(core->a, name);
    facts->has_pane = fs->has_pane;
    facts->pane = fs->pane;
    facts->has_tab = fs->has_tab;
    facts->tab = fs->tab;
    facts->has_session = fs->has_session;
    facts->session = fs->session;
    struct sessions_origin origin = {.current = target, .flags = SESSIONS_STATE_NO_HOOKS, .hook = facts};
    sessions_queue_insert_after_with(core, item, &origin, &actions);
}

void sessions_notify_hook(struct sessions_core *core, const struct sessions_item *item, str name) {
    struct sessions_found target;
    sessions_item_target(item, &target);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    if (notify_hook_actions(core, name, &target, &actions) && actions.len != 0) {
        sessions_queue_insert_actions_after(core, item, &actions);
    }
    sessions_actions_drop(core->a, &actions);
}

void sessions_notify_client(struct sessions_core *core, const char *name, uint32_t client) {
    struct sessions_found fs;
    sessions_find_from_client(core, client, &fs);
    notify_add(core, str_from(name), &fs, &(struct notify_about){.has_client = true, .client = client});
}

void sessions_notify_session(struct sessions_core *core, const char *name, uint32_t session) {
    struct sessions_found fs;
    if (sessions_session_alive(core, session)) {
        fs = sessions_notify_found_from_session(core, session);
    } else {
        sessions_find_from_nothing(core, &fs);
    }
    notify_add(core, str_from(name), &fs, &(struct notify_about){.has_session = true, .session = session});
}

void sessions_notify_winlink(struct sessions_core *core, const char *name, uint32_t session, uint32_t idx) {
    struct sessions_found fs = sessions_notify_found_from_winlink(core, session, idx);
    notify_add(core, str_from(name), &fs,
               &(struct notify_about){.has_session = true, .session = session, .has_tab = fs.has_tab, .tab = fs.tab});
}

void sessions_notify_session_tab(struct sessions_core *core, const char *name, uint32_t session, uint32_t tab) {
    struct sessions_found fs = sessions_notify_found_from_session_tab(core, session, tab);
    notify_add(core, str_from(name), &fs,
               &(struct notify_about){.has_session = true, .session = session, .has_tab = true, .tab = tab});
}

void sessions_notify_tab(struct sessions_core *core, const char *name, uint32_t tab) {
    struct sessions_found fs;
    sessions_find_from_tab(core, tab, &fs);
    notify_add(core, str_from(name), &fs, &(struct notify_about){.has_tab = true, .tab = tab});
}

void sessions_notify_pane(struct sessions_core *core, const char *name, uint32_t pane) {
    struct sessions_found fs;
    sessions_find_from_pane(core, pane, &fs);
    notify_add(core, str_from(name), &fs, &(struct notify_about){.has_pane = true, .pane = pane});
}

void sessions_notify_paste_buffer(struct sessions_core *core, str name, bool deleted) {
    (void)name;
    struct sessions_found fs = {0};
    notify_add(core, deleted ? STR("paste-buffer-deleted") : STR("paste-buffer-changed"), &fs,
               &(struct notify_about){0});
}
