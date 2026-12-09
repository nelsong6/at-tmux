// Requests that wait, in one shape: the piece that knows when a wait is done registers a waiter,
// and calls sessions_waits_waited when it ends.
#include "sessions/waits.h"

#include "sessions/core.h"
#include "sessions/registry.h"

bool sessions_wait_on_eq(const struct sessions_wait_on *a, const struct sessions_wait_on *b) {
    if (a->kind != b->kind) {
        return false;
    }
    switch (a->kind) {
    case SESSIONS_WAIT_CHANNEL:
        return str_eq(a->channel, b->channel) && a->lock == b->lock;
    case SESSIONS_WAIT_MOVE:
        return a->move == b->move;
    case SESSIONS_WAIT_ROLE:
        return a->instance == b->instance && a->whole == b->whole;
    case SESSIONS_WAIT_SHOWN:
        return a->window == b->window && a->shown == b->shown;
    }
    return false;
}

struct sessions_wait_result sessions_wait_result_error(struct allocator *a, str why) {
    struct sessions_wait_result r = {.ok = false};
    buf_init(&r.error, a);
    buf_put(&r.error, why);
    return r;
}

void sessions_wait_result_drop(struct allocator *a, struct sessions_wait_result *r) {
    if (r->ok) {
        lang_free(a, &lang_answer_desc, r->answer);
    } else {
        buf_drop(&r->error);
    }
    *r = (struct sessions_wait_result){0};
}

void sessions_waits_wait(struct sessions_core *core, uint64_t ticket, const struct sessions_wait_on *on,
                         struct sessions_waited *out) {
    struct sessions_registry *r = core->registry;
    typeof(r->waiters) waiters = r->waiters;
    r->waiters.items = nullptr;
    r->waiters.len = 0;
    r->waiters.cap = 0;
    const struct sessions_waiter *found = nullptr;
    for (size_t i = 0; i < waiters.len; i++) {
        if (waiters.items[i].ops->handles(waiters.items[i].data, on)) {
            found = &waiters.items[i];
            break;
        }
    }
    if (found != nullptr) {
        found->ops->wait(found->data, core, ticket, on, out);
    } else {
        out->now = true;
        out->result = sessions_wait_result_error(core->a, STR("nothing waits on that here"));
    }
    typeof(r->waiters) added = r->waiters;
    r->waiters = waiters;
    for (size_t i = 0; i < added.len; i++) {
        sessions_registry_waiter(r, added.items[i]);
    }
    if (added.cap != 0) {
        ALLOC_DROP(r->a, added.items, added.cap);
    }
}

void sessions_waits_waited(struct sessions_core *core, uint64_t ticket, struct sessions_wait_result *result) {
    if (core->registry->wait_answered != nullptr) {
        core->registry->wait_answered(core, ticket, result);
    } else {
        sessions_wait_result_drop(core->a, result);
    }
}
