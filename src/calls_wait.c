// A wait on an app's run its asker can end (calls_wait.h). The core's side only registers the watch with the app
// table and returns; it tells through a queue, which the asker's end closes, so neither side waits on the other.
#include "sessions/calls_wait.h"

#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/registry.h"

#include "platform/thread.h"

#include <inttypes.h>

// What the watch tells: from the C runtime's heap, as the queue may outlive the asker.
struct waiting_told {
    bool up, ended, gone;
    int64_t exit;
    struct buf how;
};

struct sessions_call_app_waiting {
    struct platform_queue *told; // one struct waiting_told; closed by the end
};

struct waiting_call {
    bool failed;
    bool none;
    uint64_t instance;
    bool whole;
    struct platform_queue *told;
};

// On the core's thread: told once, never waiting. A closed queue (the asker ended its wait) takes nothing.
static void waiting_tell(void *data, const struct sessions_app_told *state) {
    struct platform_queue *q = data;
    struct waiting_told item = {.up = state->up, .ended = state->ended, .gone = state->gone, .exit = state->exit};
    buf_init(&item.how, alloc_heap_runtime());
    buf_put(&item.how, state->how);
    if (!platform_queue_send(q, &item)) {
        buf_drop(&item.how);
    }
    platform_queue_unref(q);
}

static void waiting_work(struct sessions_core *core, void *data) {
    struct waiting_call *c = data;
    const struct sessions_app_starter *t = &core->registry->app_starter;
    if (t->watch == nullptr) {
        c->failed = true;
        return;
    }
    // The watch holds its own reference, let go once told.
    struct platform_queue *q = platform_queue_ref(c->told);
    if (!t->watch(core, t->ctx, c->instance, c->whole, waiting_tell, q)) {
        platform_queue_unref(q);
        c->none = true;
    }
}

enum status sessions_call_app_waiting_new(struct sessions_door_line *line, uint64_t instance, bool whole,
                                          struct sessions_call_app_waiting **out, struct sessions_call_error *err) {
    *out = nullptr;
    struct waiting_call c = {.instance = instance,
                             .whole = whole,
                             .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct waiting_told))};
    if (line == nullptr || !sessions_door_line_run(line, waiting_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
    } else if (c.failed) {
        err->kind = sessions_call_failed;
        error_set(&err->error, "this world has no app table");
    } else if (c.none) {
        err->kind = sessions_call_not_found;
        error_set(&err->error, "no app %" PRIu64 " in this world", instance);
    } else {
        struct sessions_call_app_waiting *w = ALLOC(alloc_heap_runtime(), struct sessions_call_app_waiting, 1);
        w->told = c.told;
        *out = w;
        return status_ok;
    }
    platform_queue_unref(c.told);
    return status_failed;
}

enum status sessions_call_app_waiting_wait(struct sessions_call_app_waiting *w, struct sessions_call_app_state *out,
                                           struct sessions_call_error *err) {
    struct waiting_told item;
    if (!platform_queue_recv(w->told, &item)) {
        err->kind = sessions_call_failed;
        error_set(&err->error, "the wait was ended");
        return status_failed;
    }
    enum status s = status_ok;
    if (item.gone) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "ix's core ended first");
        s = status_failed;
    } else {
        out->up = item.up;
        out->ended = item.ended;
        out->exit = item.exit;
        buf_put(&out->how, buf_str(&item.how));
    }
    buf_drop(&item.how);
    return s;
}

void sessions_call_app_waiting_end(struct sessions_call_app_waiting *w) {
    platform_queue_close(w->told);
}

void sessions_call_app_waiting_free(struct sessions_call_app_waiting *w) {
    if (w == nullptr) {
        return;
    }
    // Anything told and not taken goes with the queue's last reference; an item's text is dropped here.
    struct waiting_told item;
    while (platform_queue_try_recv(w->told, &item)) {
        buf_drop(&item.how);
    }
    platform_queue_unref(w->told);
    ALLOC_DROP(alloc_heap_runtime(), w, 1);
}
