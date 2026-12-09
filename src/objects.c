// What tmux kept for the objects in globals (session groups, the next session order and active
// point, the alerts queue), the objects' timers, id parsing, and their option reads.
//
// From tmux's session.c, window.c and alerts.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2015 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/objects.h"

#include "sessions/core.h"
#include "sessions/job.h"
#include "sessions/spawn.h"

#include "platform.h"

struct sessions_objects_state *sessions_objects_state_new(struct allocator *a) {
    struct sessions_objects_state *st = ALLOC_ZEROED(a, struct sessions_objects_state, 1);
    st->a = a;
    SESSIONS_MAP_INIT(&st->groups, a, struct sessions_session_group, sessions_map_compare_str);
    st->jobs = sessions_jobs_new(a);
    return st;
}

void sessions_objects_state_drop(struct allocator *a, struct sessions_objects_state *st) {
    for (size_t i = 0; i < sessions_map_count(&st->groups); i++) {
        struct sessions_session_group *g = sessions_map_at(&st->groups, i);
        buf_drop(&g->owned);
        sessions_id_list_drop(a, &g->members);
    }
    sessions_map_drop(&st->groups);
    sessions_id_list_drop(a, &st->alerts);
    sessions_jobs_drop(st->jobs);
    if (st->process_owners_cap != 0) {
        ALLOC_DROP(a, st->process_owners, st->process_owners_cap);
    }
    ALLOC_DROP(a, st, 1);
}

uint64_t sessions_objects_environment_number(const struct sessions_core *core) {
    sessions_environment_number_fn *f = core->objects->environment_number;
    return f == nullptr ? 0 : f(core);
}

static uint64_t objects_timer_id(uint8_t kind, uint32_t n) {
    return sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_TIMER, .timer_kind = kind, .n = n});
}

void sessions_objects_arm(struct sessions_core *core, uint8_t kind, uint32_t n, uint64_t after_ms) {
    platform_reactor_timer(core->reactor, objects_timer_id(kind, n), after_ms);
}

void sessions_objects_disarm(struct sessions_core *core, uint8_t kind, uint32_t n) {
    platform_reactor_cancel_timer(core->reactor, objects_timer_id(kind, n));
}

void sessions_objects_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    switch (kind) {
    case SESSIONS_TIMER_ALERTS_SILENCE:
        sessions_alerts_silence_timer(core, n);
        break;
    case SESSIONS_TIMER_ALERTS_CHECK:
        sessions_alerts_callback(core);
        break;
    case SESSIONS_TIMER_NAME:
        // The loop checks names on its way out of every pass (server_loop); the timer only wakes
        // it.
        break;
    case SESSIONS_TIMER_SESSION_LOCK:
        sessions_session_lock_timer(core, n);
        break;
    case SESSIONS_TIMER_PANE_DIED:
        sessions_spawn_pane_died(core, n);
        break;
    case SESSIONS_TIMER_JOB_FLUSH:
        sessions_job_resident_flush(core, n);
        break;
    default:
        break;
    }
}

bool sessions_parse_id(str s, char sigil, uint32_t *out) {
    if (s.len < 2 || s.ptr[0] != sigil) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 1; i < s.len; i++) {
        char c = s.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (uint64_t)(c - '0');
        if (v > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)v;
    return true;
}

// --- Option reads ------------------------------------------------------------------------------

static struct sessions_place opts_session_place(const uint32_t *session) {
    if (session == nullptr) {
        return (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    }
    return (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = *session};
}

int64_t sessions_opts_server_number(const struct sessions_core *core, str name) {
    return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, name);
}

str sessions_opts_server_string(const struct sessions_core *core, str name) {
    return sessions_options_get_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, name);
}

int64_t sessions_opts_session_number(const struct sessions_core *core, const uint32_t *session, str name) {
    return sessions_options_get_number(core, opts_session_place(session), name);
}

str sessions_opts_session_string(const struct sessions_core *core, const uint32_t *session, str name) {
    return sessions_options_get_string(core, opts_session_place(session), name);
}

int64_t sessions_opts_tab_number(const struct sessions_core *core, uint32_t tab, str name) {
    return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = tab}, name);
}

str sessions_opts_tab_string(const struct sessions_core *core, uint32_t tab, str name) {
    return sessions_options_get_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = tab}, name);
}

int64_t sessions_opts_global_tab_number(const struct sessions_core *core, str name) {
    return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, name);
}

int64_t sessions_opts_pane_number(const struct sessions_core *core, uint32_t pane, str name) {
    return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = pane}, name);
}

str sessions_opts_pane_string(const struct sessions_core *core, uint32_t pane, str name) {
    return sessions_options_get_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = pane}, name);
}

void sessions_opts_session_array(const struct sessions_core *core, const uint32_t *session, str name, str **out,
                                 size_t *count) {
    *out = nullptr;
    *count = 0;
    const struct sessions_option_item *item =
        sessions_options_get_item(core, opts_session_place(session), name, nullptr);
    if (item == nullptr || item->value.kind != SESSIONS_VALUE_ARRAY) {
        return;
    }
    const struct sessions_map *array = &item->value.array;
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(array); i++) {
        const struct sessions_option_array_item *ai = sessions_map_at(array, i);
        if (ai->value.kind == SESSIONS_VALUE_STRING) {
            n++;
        }
    }
    if (n == 0) {
        return;
    }
    str *v = ALLOC(core->a, str, n);
    size_t j = 0;
    for (size_t i = 0; i < sessions_map_count(array); i++) {
        const struct sessions_option_array_item *ai = sessions_map_at(array, i);
        if (ai->value.kind == SESSIONS_VALUE_STRING) {
            v[j] = buf_str(&ai->value.string);
            j++;
        }
    }
    *out = v;
    *count = n;
}

void sessions_opts_set_tab_number(struct sessions_core *core, uint32_t tab, str name, int64_t value) {
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = tab}, name, value);
}

bool sessions_opts_has_own(const struct sessions_core *core, struct sessions_place place, str name) {
    const struct sessions_options *oo = sessions_options_at(core, place);
    return oo != nullptr && sessions_options_get_only(oo, name) != nullptr;
}
