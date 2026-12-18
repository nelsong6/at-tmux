// window-shot's calls on the core (calls_window.h): the typed commands' work, with no item and nothing printed. Each
// runs on the core's thread and returns; the asker waits on its line.
#include "sessions/calls_window.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/ids.h"
#include "sessions/proto.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"

struct calls_window_call {
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
    str name;
    uint32_t group;
    bool hidden;
    uint32_t index;
    uint32_t session;
};

static void calls_window_fail(struct calls_window_call *c, enum sessions_call_failure kind, str why) {
    c->failed = true;
    c->kind = kind;
    error_set(&c->error, "%.*s", (int)why.len, why.ptr);
}

STATUS static enum status calls_window_run(struct sessions_door_line *line, void (*work)(struct sessions_core *, void *),
                                     struct calls_window_call *c, struct sessions_call_error *err) {
    if (line == nullptr || !sessions_door_line_run(line, work, c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (c->failed) {
        err->kind = c->kind;
        err->error = c->error;
        return status_failed;
    }
    return status_ok;
}

static void calls_window_grouped_work(struct sessions_core *core, void *data) {
    struct calls_window_call *c = data;
    struct sessions_session_new_how how = {
        .name = c->name, .detached = true, .group_with = &c->group, .hidden = c->hidden};
    struct error why;
    if (sessions_session_new(core, &how, &c->session, &why) != status_ok) {
        calls_window_fail(c, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_session_grouped(struct sessions_door_line *line, str name, uint32_t group, bool hidden,
                                          uint32_t *session, struct sessions_call_error *err) {
    struct calls_window_call c = {.name = name, .group = group, .hidden = hidden};
    enum status s = calls_window_run(line, calls_window_grouped_work, &c, err);
    if (s == status_ok) {
        *session = c.session;
    }
    return s;
}

static void calls_window_tab_select_work(struct sessions_core *core, void *data) {
    struct calls_window_call *c = data;
    uint32_t s;
    if (!sessions_session_find(core, c->name, &s)) {
        calls_window_fail(c, sessions_call_not_found, STR("no such session"));
        return;
    }
    struct error why;
    if (sessions_tab_go(core, s, SESSIONS_TAB_GO_INDEX, c->index, false, nullptr, &why) != status_ok) {
        calls_window_fail(c, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_tab_select(struct sessions_door_line *line, str session, uint32_t index,
                                     struct sessions_call_error *err) {
    struct calls_window_call c = {.name = session, .index = index};
    return calls_window_run(line, calls_window_tab_select_work, &c, err);
}

static void calls_window_detach_work(struct sessions_core *core, void *data) {
    struct calls_window_call *c = data;
    uint32_t s;
    if (!sessions_session_find(core, c->name, &s)) {
        return;
    }
    struct sessions_id_list on = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_session && e->client->session == s) {
            sessions_id_list_push(core->a, &on, e->id);
        }
    }
    for (size_t i = 0; i < on.len; i++) {
        sessions_client_detach(core, on.items[i], SESSIONS_MSG_DETACH);
    }
    sessions_id_list_drop(core->a, &on);
}

enum status sessions_call_detach_session(struct sessions_door_line *line, str session,
                                         struct sessions_call_error *err) {
    struct calls_window_call c = {.name = session};
    return calls_window_run(line, calls_window_detach_work, &c, err);
}
