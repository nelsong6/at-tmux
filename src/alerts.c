// Alerts: bell, activity and silence in a tab, checked at the end of the turn they happened in,
// then told to each winlink showing the tab (its flag, the status line), as hooks, and to the
// attached clients as a bell or a message.
//
// From tmux's alerts.c:
// Copyright (c) 2015 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/objects.h"

#include "sessions/core.h"
#include "sessions/log.h"
#include "sessions/notify.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// bell-action and friends' values.
enum alerts_action : uint8_t {
    ALERTS_ACTION_NONE,
    ALERTS_ACTION_ANY,
    ALERTS_ACTION_CURRENT,
    ALERTS_ACTION_OTHER,
};

// visual-bell and friends' values.
#define ALERTS_VISUAL_OFF 0
#define ALERTS_VISUAL_BOTH 2

void sessions_alerts_silence_timer(struct sessions_core *core, uint32_t tab) {
    sessions_log_debug("@%u alerts timer expired", tab);
    sessions_alerts_queue(core, tab, SESSIONS_TAB_SILENCE);
}

static uint32_t alerts_check_all(struct sessions_core *core, uint32_t tab);

void sessions_alerts_callback(struct sessions_core *core) {
    struct sessions_objects_state *st = core->objects;
    struct sessions_id_list list = st->alerts;
    st->alerts = (struct sessions_id_list){0};
    for (size_t i = 0; i < list.len; i++) {
        uint32_t t = list.items[i];
        uint32_t alerts = alerts_check_all(core, t);
        sessions_log_debug("@%u alerts check, alerts %#x", t, alerts);
        struct sessions_tab *w = sessions_core_tab(core, t);
        if (w != nullptr) {
            w->alerts_queued = false;
            w->flags &= ~SESSIONS_TAB_ALERTFLAGS;
        }
        sessions_tab_remove_ref(core, t, "alerts_callback");
    }
    sessions_id_list_drop(core->a, &list);
    st->alerts_fired = false;
}

// alerts_action_applies: none, any, the current tab only, or other tabs only.
static bool alerts_action_applies(const struct sessions_core *core, uint32_t session, uint32_t idx, str name) {
    int64_t action = sessions_opts_session_number(core, &session, name);
    const struct sessions_session *s = sessions_core_session(core, session);
    bool current = s != nullptr && s->has_current && s->current == idx;
    if (action == ALERTS_ACTION_ANY) {
        return true;
    }
    if (action == ALERTS_ACTION_CURRENT) {
        return current;
    }
    if (action == ALERTS_ACTION_OTHER) {
        return !current;
    }
    return false;
}

// alerts_enabled: the tab monitors one of the flags.
static bool alerts_enabled(const struct sessions_core *core, uint32_t tab, uint32_t flags) {
    return ((flags & SESSIONS_TAB_BELL) != 0 && sessions_opts_tab_number(core, tab, STR("monitor-bell")) != 0) ||
           ((flags & SESSIONS_TAB_ACTIVITY) != 0 &&
            sessions_opts_tab_number(core, tab, STR("monitor-activity")) != 0) ||
           ((flags & SESSIONS_TAB_SILENCE) != 0 && sessions_opts_tab_number(core, tab, STR("monitor-silence")) != 0);
}

// alerts_reset: silence starts again from now.
static void alerts_reset(struct sessions_core *core, uint32_t tab) {
    struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w != nullptr) {
        w->flags &= ~SESSIONS_TAB_SILENCE;
    }
    sessions_objects_disarm(core, SESSIONS_TIMER_ALERTS_SILENCE, tab);
    int64_t secs = sessions_opts_tab_number(core, tab, STR("monitor-silence"));
    sessions_log_debug("@%u alerts timer reset %lld", tab, (long long)secs);
    if (secs != 0) {
        uint64_t s = secs < 0 ? 0 : (uint64_t)secs;
        sessions_objects_arm(core, SESSIONS_TIMER_ALERTS_SILENCE, tab, s * 1000);
    }
}

void sessions_alerts_reset_all(struct sessions_core *core) {
    // The tabs as they are now: a reset changes none of the map.
    size_t n = vt_map_count(&core->tabs);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        alerts_reset(core, e->id);
    }
}

void sessions_alerts_queue(struct sessions_core *core, uint32_t tab, uint32_t flags) {
    struct sessions_objects_state *st = core->objects;
    if (sessions_core_tab(core, tab) == nullptr) {
        return;
    }
    alerts_reset(core, tab);
    struct sessions_tab *w = sessions_core_tab(core, tab);
    if ((w->flags & flags) != flags) {
        w->flags |= flags;
        sessions_log_debug("@%u alerts flags added %#x", tab, flags);
    }
    if (alerts_enabled(core, tab, flags)) {
        if (!w->alerts_queued) {
            w->alerts_queued = true;
            sessions_id_list_push(core->a, &st->alerts, tab);
            sessions_tab_add_ref(core, tab, "alerts_queue");
        }
        if (!st->alerts_fired) {
            sessions_log_debug("alerts check queued (by @%u)", tab);
            sessions_objects_arm(core, SESSIONS_TIMER_ALERTS_CHECK, 0, 0);
            st->alerts_fired = true;
        }
    }
}

// One kind of alert and its options.
struct alerts_kind {
    bool bell;
    uint32_t tab_flag;
    uint32_t wl_flag;
    str monitor;
    str action;
    const char *hook;
    const char *word;
    str visual;
};

// alerts_set_message: each client on the session gets a bell, a message, or both, as
// visual-<alert> says.
static void alerts_set_message(struct sessions_core *core, uint32_t session, uint32_t idx, const char *word,
                               str option) {
    int64_t visual = sessions_opts_session_number(core, &session, option);
    const struct sessions_session *s = sessions_core_session(core, session);
    bool current = s != nullptr && s->has_current && s->current == idx;
    struct sessions_id_list clients = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t cs;
        if (sessions_client_session(e->client, &cs) && cs == session) {
            sessions_id_list_push(core->a, &clients, e->id);
        }
    }
    struct buf text;
    buf_init(&text, core->a);
    for (size_t i = 0; i < clients.len; i++) {
        uint32_t c = clients.items[i];
        struct sessions_client *cl = sessions_core_client(core, c);
        if (cl == nullptr) {
            continue;
        }
        if (visual == ALERTS_VISUAL_OFF || visual == ALERTS_VISUAL_BOTH) {
            sessions_client_bell(core, c);
        }
        if (visual == ALERTS_VISUAL_OFF) {
            continue;
        }
        buf_clear(&text);
        if (current) {
            buf_format(&text, "%s in current window", word);
        } else {
            buf_format(&text, "%s in window %u", word, idx);
        }
        sessions_status_message_set(core, c, buf_str(&text));
    }
    buf_drop(&text);
    sessions_id_list_drop(core->a, &clients);
}

// alerts_check_bell, alerts_check_activity, alerts_check_silence: one shape, three options. A bell
// is told even over a bell already shown; activity and silence once.
static uint32_t alerts_check(struct sessions_core *core, uint32_t tab, const struct alerts_kind *k) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr || (w->flags & k->tab_flag) == 0 || sessions_opts_tab_number(core, tab, k->monitor) == 0) {
        return 0;
    }
    size_t n = w->nwinlinks;
    struct sessions_winlink_ref *links = n == 0 ? nullptr : ALLOC(core->a, struct sessions_winlink_ref, n);
    for (size_t i = 0; i < n; i++) {
        links[i] = w->winlinks[i];
    }
    for (size_t i = 0; i < n; i++) {
        struct sessions_session *s = sessions_core_session(core, links[i].session);
        if (s != nullptr) {
            s->flags &= ~SESSIONS_SESSION_ALERTED;
        }
    }
    for (size_t i = 0; i < n; i++) {
        uint32_t session = links[i].session;
        uint32_t idx = links[i].idx;
        struct sessions_session *s = sessions_core_session(core, session);
        if (s == nullptr) {
            continue;
        }
        struct sessions_winlink *wl = sessions_session_winlink(s, idx);
        if (wl == nullptr) {
            continue;
        }
        if (!k->bell && (wl->flags & k->wl_flag) != 0) {
            continue;
        }
        if (!s->has_current || s->current != idx || s->attached == 0) {
            // Only a new flag changes the bar: a program that rings without end costs the windows nothing.
            if ((wl->flags & k->wl_flag) == 0) {
                wl->flags |= k->wl_flag;
                sessions_server_status_all(core);
                if (k->bell) {
                    // Which tab asked to be looked at, so a mark on the bar can be explained after it is gone.
                    const struct sessions_log_field f[] = {
                        {.key = STR("tab"), .value = buf_str(&w->name)},
                        {.key = STR("session"), .value = buf_str(&s->name)},
                    };
                    sessions_log_event(STR("a tab was marked on the bar"), f, 2);
                }
            }
        }
        if (!alerts_action_applies(core, session, idx, k->action)) {
            continue;
        }
        sessions_notify_winlink(core, k->hook, session, idx);

        s = sessions_core_session(core, session);
        if (s == nullptr || (s->flags & SESSIONS_SESSION_ALERTED) != 0) {
            continue;
        }
        s->flags |= SESSIONS_SESSION_ALERTED;
        alerts_set_message(core, session, idx, k->word, k->visual);
    }
    if (links != nullptr) {
        ALLOC_DROP(core->a, links, n);
    }
    return k->tab_flag;
}

static const struct alerts_kind alerts_bell = {
    .bell = true,
    .tab_flag = SESSIONS_TAB_BELL,
    .wl_flag = SESSIONS_WINLINK_BELL,
    .monitor = STR("monitor-bell"),
    .action = STR("bell-action"),
    .hook = "alert-bell",
    .word = "Bell",
    .visual = STR("visual-bell"),
};

static const struct alerts_kind alerts_activity = {
    .tab_flag = SESSIONS_TAB_ACTIVITY,
    .wl_flag = SESSIONS_WINLINK_ACTIVITY,
    .monitor = STR("monitor-activity"),
    .action = STR("activity-action"),
    .hook = "alert-activity",
    .word = "Activity",
    .visual = STR("visual-activity"),
};

static const struct alerts_kind alerts_silence = {
    .tab_flag = SESSIONS_TAB_SILENCE,
    .wl_flag = SESSIONS_WINLINK_SILENCE,
    .monitor = STR("monitor-silence"),
    .action = STR("silence-action"),
    .hook = "alert-silence",
    .word = "Silence",
    .visual = STR("visual-silence"),
};

static uint32_t alerts_check_all(struct sessions_core *core, uint32_t tab) {
    return alerts_check(core, tab, &alerts_bell) | alerts_check(core, tab, &alerts_activity) |
           alerts_check(core, tab, &alerts_silence);
}

void sessions_alerts_check_session(struct sessions_core *core, uint32_t session) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    struct sessions_id_list tabs = {0};
    for (size_t i = 0; i < vt_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = vt_map_at(&s->tabs, i);
        sessions_id_list_push(core->a, &tabs, wl->tab);
    }
    for (size_t i = 0; i < tabs.len; i++) {
        alerts_check_all(core, tabs.items[i]);
    }
    sessions_id_list_drop(core->a, &tabs);
}
