// house: counter
// What the person does while a move holds the apps (held.h).
#include "sessions/held.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/log.h"
#include "sessions/native.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "vt/wire.h"

#include <stdckdint.h>

static struct sessions_held *held_of(const struct sessions_core *core) {
    return &core->restore->held;
}

static void held_push(struct allocator *a, struct sessions_held_list *l, uint32_t client, str record) {
    if (l->len == l->cap) {
        size_t cap = 8;
        if (l->cap != 0 && ckd_mul(&cap, l->cap, (size_t)2)) {
            fault("sessions: too much is typed while a move holds the apps");
        }
        l->items = l->cap == 0 ? ALLOC(a, struct sessions_held_record, cap) : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    struct sessions_held_record *r = &l->items[l->len++];
    r->client = client;
    buf_init(&r->record, a);
    buf_put(&r->record, record);
}

static void held_clear(struct allocator *a, struct sessions_held_list *l) {
    for (size_t i = 0; i < l->len; i++) {
        buf_drop(&l->items[i].record);
    }
    if (l->cap != 0) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    *l = (struct sessions_held_list){0};
}

void sessions_held_drop(struct allocator *a, struct sessions_held *h) {
    held_clear(a, &h->typed);
    held_clear(a, &h->carried);
}

void sessions_held_begin(struct sessions_core *core) {
    held_of(core)->on = true;
}

bool sessions_held_on(const struct sessions_core *core) {
    return held_of(core)->on;
}

void sessions_held_keep(struct sessions_core *core, uint32_t client, str record) {
    held_push(core->a, &held_of(core)->typed, client, record);
}

// The list, taken, each acted on as client's (its own when nullptr).
static void held_give(struct sessions_core *core, struct sessions_held_list *from, const uint32_t *client) {
    struct sessions_held_list l = *from;
    *from = (struct sessions_held_list){0};
    for (size_t i = 0; i < l.len && core->registry->held_input != nullptr; i++) {
        core->registry->held_input(core, client != nullptr ? *client : l.items[i].client, buf_str(&l.items[i].record));
    }
    held_clear(core->a, &l);
}

void sessions_held_attached(struct sessions_core *core, uint32_t client) {
    if (!sessions_held_on(core) && held_of(core)->carried.len != 0) {
        held_give(core, &held_of(core)->carried, &client);
    }
}

void sessions_held_end(struct sessions_core *core) {
    struct sessions_held *h = held_of(core);
    if (!h->on) {
        return;
    }
    h->on = false;
    sessions_native_give_typed(core);
    for (size_t i = 0; i < vt_map_count(&core->clients) && h->carried.len != 0; i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (sessions_client_is_window(core, e->id)) {
            sessions_held_attached(core, e->id);
            break; // the clients may have changed
        }
    }
    held_give(core, &h->typed, nullptr);
}

void sessions_held_last(struct sessions_core *core, struct buf *w) {
    if (core->registry->window_leave != nullptr) {
        core->registry->window_leave();
    }
    sessions_door_run_records(core, lang_channel_window);
    struct sessions_held_list *l = &held_of(core)->typed;
    for (size_t i = 0; i < l->len; i++) {
        vt_wire_put_data(w, buf_str(&l->items[i].record));
    }
    held_clear(core->a, l);
}

void sessions_held_carried(struct sessions_core *core, str said) {
    struct vt_wire_reader r = vt_wire_reader_init(said);
    size_t n = 0;
    while (vt_wire_left(&r) != 0) {
        str record = vt_wire_get_data(&r);
        if (r.error) {
            break; // the old build died as it said it
        }
        held_push(core->a, &held_of(core)->carried, 0, record);
        n++;
    }
    if (n != 0) {
        sessions_log_debug("upgrade: %zu of the old build's window's keys and clicks come to this one's", n);
    }
}
