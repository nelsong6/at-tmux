// house: counter
// What the person does while a move holds the apps (held.h).
#include "sessions/held.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/key_bindings.h"
#include "sessions/log.h"
#include "sessions/native.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/ui.h"
#include "vt/wire.h"

#include <stdckdint.h>
#include <string.h>

// What waits for a window once the apps run goes after this long: a password may be among it.
#define HELD_WAITS_MS 5000U

static struct sessions_held *held_of(const struct sessions_core *core) {
    return &core->restore->held;
}

static void held_push(struct allocator *a, struct sessions_held *h, struct sessions_held_record r) {
    if (h->len == h->cap) {
        size_t cap = 8;
        if (h->cap != 0 && ckd_mul(&cap, h->cap, (size_t)2)) {
            fault("sessions: too much is typed while a move holds the apps");
        }
        h->items = h->cap == 0 ? ALLOC(a, struct sessions_held_record, cap) : ALLOC_RESIZE(a, h->items, h->cap, cap);
        h->cap = cap;
    }
    h->items[h->len++] = r;
}

// All that is kept, forgotten; whether it is on stays.
static void held_clear(struct allocator *a, struct sessions_held *h) {
    for (size_t i = h->given; i < h->len; i++) {
        buf_drop(&h->items[i].record);
    }
    if (h->cap != 0) {
        ALLOC_DROP(a, h->items, h->cap);
    }
    h->items = nullptr;
    h->given = h->len = h->cap = 0;
}

void sessions_held_drop(struct allocator *a, struct sessions_held *h) {
    held_clear(a, h);
}

void sessions_held_begin(struct sessions_core *core) {
    held_of(core)->on = true;
    held_of(core)->begun++;
}

bool sessions_held_on(const struct sessions_core *core) {
    return held_of(core)->on;
}

// What of client's has the keys.
static struct sessions_held_front held_front(const struct sessions_core *core, uint32_t client) {
    struct sessions_held_front f = {0};
    const struct sessions_client *c = sessions_core_client(core, client);
    const struct sessions_session *s = c != nullptr && c->has_session ? sessions_core_session(core, c->session) : nullptr;
    uint32_t tab;
    const struct sessions_tab *t =
        s != nullptr && sessions_session_current_tab(s, &tab) ? sessions_core_tab(core, tab) : nullptr;
    f.has_pane = t != nullptr && sessions_tab_active_pane(t, &f.pane);
    const struct sessions_pane *p = f.has_pane ? sessions_core_pane(core, f.pane) : nullptr;
    f.over = (p != nullptr && p->nmodes != 0) ||
             (c != nullptr && (sessions_client_has_overlay(c) || sessions_status_prompt_active(core, client)));
    return f;
}

static bool held_same(const struct sessions_held_front *a, const struct sessions_held_front *b) {
    return a->has_pane == b->has_pane && (!a->has_pane || a->pane == b->pane) && a->over == b->over;
}

// The first window that shows a session and that the person types in: window-shot's only looks.
static bool held_window(const struct sessions_core *core, uint32_t *client) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (sessions_client_is_window(core, e->id) && e->client->has_session &&
            !sessions_client_has(e->client, SESSIONS_CLIENT_READONLY)) {
            *client = e->id;
            return true;
        }
    }
    return false;
}

void sessions_held_keep(struct sessions_core *core, uint32_t client, str record) {
    struct sessions_held_record r = {.has_client = true, .client = client, .front = held_front(core, client)};
    buf_init(&r.record, core->a);
    buf_put(&r.record, record);
    held_push(core->a, held_of(core), r);
}

bool sessions_held_desktop(struct sessions_core *core, platform_key_code key, bool has_foreground, uint32_t foreground) {
    if (!sessions_held_on(core)) {
        return false;
    }
    struct sessions_held_record r = {
        .desktop = true, .key = key, .has_foreground = has_foreground, .foreground = foreground};
    buf_init(&r.record, core->a);
    uint32_t client;
    if (held_window(core, &client)) {
        r.front = held_front(core, client);
    }
    held_push(core->a, held_of(core), r);
    return true;
}

// Where what was typed at from goes now, as what the person typed before it changed what is in front.
struct held_follow {
    bool on;
    struct sessions_held_front from, to;
};

// r acted on, client its window (has_client: whether there is one).
static void held_act(struct sessions_core *core, const struct sessions_held_record *r, bool has_client, uint32_t client,
                     struct held_follow *f) {
    const struct sessions_held_front now = has_client ? held_front(core, client) : (struct sessions_held_front){0};
    const struct sessions_held_front meant = f->on && held_same(&r->front, &f->from) ? f->to : r->front;
    const struct sessions_pane *pane = meant.has_pane ? sessions_core_pane(core, meant.pane) : nullptr;
    if (r->desktop) {
        sessions_key_bindings_desktop_pressed(core, r->key, r->has_foreground, r->foreground);
    } else if (core->registry->held_input == nullptr) {
        return;
    } else if (held_same(&meant, &now)) {
        core->registry->held_input(core, client, buf_str(&r->record), nullptr);
    } else if (!meant.over && pane != nullptr && pane->nmodes == 0) { // a mode over it since isn't what he typed at
        core->registry->held_input(core, client, buf_str(&r->record), &meant.pane);
    }
    const struct sessions_held_front after = has_client ? held_front(core, client) : now;
    if (!held_same(&now, &after)) {
        *f = (struct held_follow){.on = true, .from = r->front, .to = after};
    }
}

// All that is kept, acted on in order, until one is for a window and there is none.
static void held_give(struct sessions_core *core) {
    struct sessions_held *h = held_of(core);
    if (h->on || h->giving) {
        return;
    }
    h->giving = true;
    struct held_follow follow = {0};
    while (!h->on && h->given < h->len) {
        const struct sessions_held_record *next = &h->items[h->given];
        uint32_t client = next->client;
        const bool has_client = next->has_client || held_window(core, &client);
        if (!has_client && !next->desktop) {
            break;
        }
        struct sessions_held_record r = *next;
        h->given++;
        held_act(core, &r, has_client, client, &follow);
        buf_drop(&r.record);
    }
    h->giving = false;
    if (h->given == h->len) {
        held_clear(core->a, h);
    }
}

void sessions_held_attached(struct sessions_core *core) {
    held_give(core);
}

void sessions_held_end(struct sessions_core *core) {
    struct sessions_held *h = held_of(core);
    if (!h->on) {
        return;
    }
    h->on = false;
    sessions_native_give_typed(core);
    held_give(core);
    if (h->len != 0) {
        platform_reactor_timer(
            core->reactor,
            sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_HELD, 0}), HELD_WAITS_MS);
    }
}

struct held_ending {
    uint32_t begun;
    struct buf said;
};

static void held_end_posted(struct sessions_core *core, void *data) {
    struct held_ending *e = data;
    sessions_held_carried(core, buf_str(&e->said), false);
    if (e->begun == held_of(core)->begun) {
        sessions_held_end(core);
    }
    buf_drop(&e->said);
    ALLOC_DROP(core->a, e, 1);
}

void sessions_held_end_after(struct sessions_core *core, str said) {
    struct held_ending *e = ALLOC(core->a, struct held_ending, 1);
    e->begun = held_of(core)->begun;
    buf_init(&e->said, core->a);
    buf_put(&e->said, said);
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    if (!sessions_door_line_call(line, held_end_posted, e)) {
        held_end_posted(core, e); // the door has closed: nothing waits there
    }
    sessions_door_line_free(line);
}

void sessions_held_late(struct sessions_core *core) {
    struct sessions_held *h = held_of(core);
    if (h->on || h->len == 0) {
        return;
    }
    sessions_log_debug("upgrade: what was typed in a move had no window in %u s: dropped", HELD_WAITS_MS / 1000U);
    held_clear(core->a, h);
}

#define HELD_DESKTOP 1U
#define HELD_FOREGROUND 2U
#define HELD_PANE 4U
#define HELD_OVER 8U

void sessions_held_last(struct sessions_core *core, struct buf *w) {
    if (core->registry->window_leave != nullptr) {
        core->registry->window_leave();
    }
    sessions_door_run_records(core, lang_channel_window);
    struct sessions_held *h = held_of(core);
    for (size_t i = h->given; i < h->len; i++) {
        const struct sessions_held_record *r = &h->items[i];
        vt_wire_put_u32(w, (r->desktop ? HELD_DESKTOP : 0) | (r->has_foreground ? HELD_FOREGROUND : 0) |
                               (r->front.has_pane ? HELD_PANE : 0) | (r->front.over ? HELD_OVER : 0));
        vt_wire_put_u32(w, r->front.pane);
        vt_wire_put_u32(w, r->foreground);
        const uint64_t key = r->key;
        vt_wire_put_u32(w, (uint32_t)key);
        vt_wire_put_u32(w, (uint32_t)(key >> 32U));
        vt_wire_put_data(w, buf_str(&r->record));
    }
    held_clear(core->a, h);
}

void sessions_held_carried(struct sessions_core *core, str said, bool before) {
    struct sessions_held *h = held_of(core);
    struct sessions_held own = *h;
    if (before) {
        h->items = nullptr;
        h->given = h->len = h->cap = 0;
    }
    struct vt_wire_reader w = vt_wire_reader_init(said);
    size_t n = 0;
    while (vt_wire_left(&w) != 0) {
        const uint32_t flags = vt_wire_get_u32(&w);
        struct sessions_held_record r = {.desktop = (flags & HELD_DESKTOP) != 0,
                                         .has_foreground = (flags & HELD_FOREGROUND) != 0,
                                         .front = {.has_pane = (flags & HELD_PANE) != 0, .over = (flags & HELD_OVER) != 0}};
        r.front.pane = vt_wire_get_u32(&w);
        r.foreground = vt_wire_get_u32(&w);
        const uint64_t low = vt_wire_get_u32(&w);
        const uint64_t high = vt_wire_get_u32(&w);
        r.key = low | (high << 32U);
        const str record = vt_wire_get_data(&w);
        if (w.error) {
            break; // the other build died as it said it
        }
        buf_init(&r.record, core->a);
        buf_put(&r.record, record);
        held_push(core->a, h, r);
        n++;
    }
    if (before) {
        for (size_t i = own.given; i < own.len; i++) {
            held_push(core->a, h, own.items[i]);
        }
        if (own.cap != 0) {
            ALLOC_DROP(core->a, own.items, own.cap);
        }
    }
    if (n != 0) {
        sessions_log_debug("upgrade: %zu of the other build's window's keys and clicks come to this one's", n);
    }
}
