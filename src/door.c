// The core's door (ORD-565): what each app's World in the one process posts its requests
// through, its requests and its channels' records alike, and the calls an app's thread posts on its
// line. Posting runs on the app's thread and touches only the inbox and the loop's queue, both made
// for any thread and counted; everything else happens on the loop.
#include "sessions/door.h"

#include "sessions/core.h"
#include "sessions/registry.h"

#include "platform/heap.h"
#include "platform/reactor.h"
#include "platform/thread.h"

// What the inbox holds: an envelope, or a call a line posted.
struct door_item {
    struct lang_envelope *envelope;
    void (*call)(struct sessions_core *core, void *data);
    void *data;
};

struct sessions_door_state {
    struct lang_door *door;
    // What was posted and not yet run (struct door_item).
    struct platform_queue *inbox;
    // The loop's queue, to wake it.
    struct platform_queue *to_loop;
};

struct sessions_door_line {
    struct allocator *a;
    // Its own references to the door's two queues.
    struct platform_queue *inbox;
    struct platform_queue *to_loop;
};

// On the app's thread: the envelope goes on the inbox and the loop wakes. Never waits.
static void door_post(void *ctx, struct lang_envelope *e) {
    struct sessions_door_state *d = ctx;
    struct door_item item = {.envelope = e};
    if (!platform_queue_send(d->inbox, &item)) {
        // The inbox closes only after the door has (sessions_door_finish), so nothing is posted to
        // a closed one.
        fault("sessions: an envelope posted after the door closed");
    }
    (void)platform_send(d->to_loop, platform_input_of_wake());
}

struct sessions_door_line *sessions_door_line(struct sessions_core *core, struct allocator *a) {
    (void)sessions_door(core);
    struct sessions_door_line *line = ALLOC(a, struct sessions_door_line, 1);
    line->a = a;
    line->inbox = platform_queue_ref(core->door->inbox);
    line->to_loop = platform_queue_ref(core->door->to_loop);
    return line;
}

bool sessions_door_line_call(struct sessions_door_line *line, void (*call)(struct sessions_core *core, void *data),
                             void *data) {
    struct door_item item = {.call = call, .data = data};
    if (!platform_queue_send(line->inbox, &item)) {
        return false;
    }
    (void)platform_send(line->to_loop, platform_input_of_wake());
    return true;
}

// A call an app waits for: what to run, and where to say it has.
struct door_waited {
    void (*call)(struct sessions_core *core, void *data);
    void *data;
    str app; // whose thread waits, empty for ix's own
    struct platform_queue *done; // a byte once call has run
};

// On the loop: the call, then the app told.
static void door_run_waited(struct sessions_core *core, void *data) {
    struct door_waited *w = data;
    const struct sessions_by was =
        sessions_by_set(core, w->app.len == 0 ? SESSIONS_BY_NOBODY : SESSIONS_BY_APP, PLATFORM_KEYC_NONE, w->app);
    w->call(core, w->data);
    core->by = was;
    uint8_t ran = 1;
    (void)platform_queue_send(w->done, &ran);
}

bool sessions_door_line_run(struct sessions_door_line *line, void (*call)(struct sessions_core *core, void *data),
                            void *data) {
    const struct platform_app *app = platform_app_current();
    struct door_waited w = {.call = call,
                            .data = data,
                            .app = app != nullptr ? str_from(platform_app_name(app)) : STR(""),
                            .done = platform_queue_new(line->a, 1)};
    bool posted = sessions_door_line_call(line, door_run_waited, &w);
    if (posted) {
        // Posted, it is run: on a pass of the loop, or as the door closes (sessions_door_finish).
        uint8_t ran;
        (void)platform_queue_recv(w.done, &ran);
    }
    platform_queue_unref(w.done);
    return posted;
}

static thread_local struct sessions_door_line *door_current_line;

void sessions_core_line_set_current(struct sessions_door_line *line) {
    door_current_line = line;
}

struct sessions_door_line *sessions_core_line_current(void) {
    return door_current_line;
}

bool sessions_core_run(void (*call)(struct sessions_core *core, void *data), void *data) {
    return door_current_line != nullptr && sessions_door_line_run(door_current_line, call, data);
}

void sessions_door_line_free(struct sessions_door_line *line) {
    if (line == nullptr) {
        return;
    }
    platform_queue_unref(line->inbox);
    platform_queue_unref(line->to_loop);
    ALLOC_DROP(line->a, line, 1);
}

struct lang_door *sessions_door(struct sessions_core *core) {
    if (core->door == nullptr) {
        struct sessions_door_state *d = ALLOC(core->a, struct sessions_door_state, 1);
        d->inbox = platform_queue_new(core->a, sizeof(struct door_item));
        d->to_loop = platform_reactor_sender(core->reactor);
        d->door = lang_door_new(core->a, door_post, d);
        core->door = d;
    }
    return core->door->door;
}

// A channel's envelope, to its kind's handler. With none, a channel opened is ended at once, so the
// app's recv ends instead of waiting on a core that will never send.
static void door_channel(struct sessions_core *core, struct lang_envelope *e) {
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; i < r->channels.len; i++) {
        if ((uint32_t)r->channels.items[i].kind == lang_envelope_channel(e)) {
            r->channels.items[i].envelope(core, e);
            return;
        }
    }
    if (lang_envelope_step(e) == lang_channel_opened) {
        struct lang_outlet *o = lang_envelope_outlet(e);
        lang_outlet_end(o);
        lang_outlet_free(o);
    }
    lang_envelope_free(e);
}

void sessions_door_run(struct sessions_core *core) {
    struct sessions_door_state *d = core->door;
    if (d == nullptr) {
        return;
    }
    // Only what came before this pass: an envelope posted meanwhile waits for the next, so an app
    // that keeps posting never holds the loop.
    size_t n = platform_queue_len(d->inbox);
    for (size_t i = 0; i < n; i++) {
        struct door_item item;
        if (!platform_queue_try_recv(d->inbox, &item)) {
            break;
        }
        if (item.call != nullptr) {
            item.call(core, item.data);
            continue;
        }
        struct lang_envelope *e = item.envelope;
        if (lang_envelope_channel(e) != 0) {
            door_channel(core, e);
        } else if (core->registry->envelope != nullptr) {
            core->registry->envelope(core, e);
        } else {
            lang_envelope_free(e);
        }
    }
}

void sessions_door_run_records(struct sessions_core *core, enum lang_channel_kind kind) {
    struct door_item item;
    while (core->door != nullptr && platform_queue_try_recv(core->door->inbox, &item)) {
        if (item.call == nullptr && lang_envelope_channel(item.envelope) == (uint32_t)kind &&
            lang_envelope_step(item.envelope) == lang_channel_record) {
            door_channel(core, item.envelope);
        }
    }
}

void sessions_door_finish(struct sessions_core *core) {
    struct sessions_door_state *d = core->door;
    if (d == nullptr) {
        return;
    }
    lang_door_free(d->door); // closed: no post comes after
    platform_queue_close(d->inbox); // nor a line's call
    struct door_item item;
    while (platform_queue_try_recv(d->inbox, &item)) {
        if (item.call != nullptr) {
            item.call(core, item.data); // its data is freed by it
        } else {
            lang_envelope_free(item.envelope);
        }
    }
    platform_queue_unref(d->inbox);
    platform_queue_unref(d->to_loop);
    ALLOC_DROP(core->a, d, 1);
    core->door = nullptr;
}
