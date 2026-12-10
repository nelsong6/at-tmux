// The core's door (ORD-565): what each app's World in the one process posts its requests
// through, its requests and its channels' records alike. Posting runs on the app's thread and
// touches only the inbox and the loop's queue, both made for any thread; everything else happens
// on the loop.
#include "sessions/door.h"

#include "sessions/core.h"
#include "sessions/registry.h"

#include "platform.h"

struct sessions_door_state {
    struct lang_door *door;
    // Envelopes posted and not yet run, each a struct lang_envelope *.
    struct platform_queue *inbox;
    // The loop's queue, to wake it.
    struct platform_queue *to_loop;
};

// On the app's thread: the envelope goes on the inbox and the loop wakes. Never waits.
static void door_post(void *ctx, struct lang_envelope *e) {
    struct sessions_door_state *d = ctx;
    if (!platform_queue_send(d->inbox, (const void *)&e)) {
        // The inbox closes only after the door has (sessions_door_finish), so nothing is posted to
        // a closed one.
        fault("sessions: an envelope posted after the door closed");
    }
    (void)platform_send(d->to_loop, platform_input_of_wake());
}

struct lang_door *sessions_door(struct sessions_core *core) {
    if (core->door == nullptr) {
        struct sessions_door_state *d = ALLOC(core->a, struct sessions_door_state, 1);
        d->inbox = platform_queue_new(core->a, sizeof(struct lang_envelope *));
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
        struct lang_envelope *e = nullptr;
        if (!platform_queue_try_recv(d->inbox, (void *)&e)) {
            break;
        }
        if (lang_envelope_channel(e) != 0) {
            door_channel(core, e);
        } else if (core->registry->envelope != nullptr) {
            core->registry->envelope(core, e);
        } else {
            lang_envelope_free(e);
        }
    }
}

void sessions_door_finish(struct sessions_core *core) {
    struct sessions_door_state *d = core->door;
    if (d == nullptr) {
        return;
    }
    lang_door_free(d->door); // closed: no post comes after
    platform_queue_close(d->inbox);
    struct lang_envelope *e = nullptr;
    while (platform_queue_try_recv(d->inbox, (void *)&e)) {
        lang_envelope_free(e);
    }
    platform_queue_unref(d->inbox);
    platform_queue_unref(d->to_loop);
    ALLOC_DROP(core->a, d, 1);
    core->door = nullptr;
}
