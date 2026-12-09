// Every client's terminal model (tty.h; the Rust's tty/mod.rs): size, cursor, scroll region,
// margins, pen, modes, the terminal's description and what it answered; its life is tty_life.c.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/ids.h"
#include "sessions/resize.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "platform/core.h"

// --- The terminal's state (tty_init's) -----------------------------------------------------------

// tty_init's state: zeroed, the default cursor, no cursor colour, default colours.
static void tty_fresh(struct sessions_tty *t, struct allocator *a, uint32_t client) {
    *t = (struct sessions_tty){
        .a = a,
        .client = client,
        .cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT,
        .ccolour = -1,
        .fg = -1,
        .bg = -1,
        .cell = sessions_grid_default_cell,
        .last_cell = sessions_grid_default_cell,
        .verase = 0x7f,
    };
    buf_init(&t->input, a);
    buf_init(&t->output, a);
    buf_init(&t->term_type, a);
    t->keys = sessions_tty_keys_create(a);
}

struct sessions_tty *sessions_tty_create(struct allocator *a, uint32_t client) {
    struct sessions_tty *t = ALLOC(a, struct sessions_tty, 1);
    tty_fresh(t, a, client);
    return t;
}

// Everything the terminal holds but its backend.
static void tty_drop_state(struct sessions_tty *t) {
    buf_drop(&t->input);
    buf_drop(&t->output);
    buf_drop(&t->term_type);
    if (t->line_sizes != nullptr) {
        ALLOC_DROP(t->a, t->line_sizes, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
        t->line_sizes = nullptr;
    }
    if (t->has_term) {
        sessions_term_free(&t->term);
        t->has_term = false;
    }
    sessions_tty_keys_destroy(t->a, t->keys);
    t->keys = nullptr;
}

void sessions_tty_destroy(struct sessions_tty *t) {
    if (t == nullptr) {
        return;
    }
    struct allocator *a = t->a;
    tty_drop_state(t);
    if (t->backend.ops != nullptr && t->backend.ops->free != nullptr) {
        t->backend.ops->free(t->backend.data);
    }
    ALLOC_DROP(a, t, 1);
}

void sessions_tty_clear(struct sessions_tty *t) {
    uint32_t sx = t->sx;
    uint32_t sy = t->sy;
    struct sessions_draw_backend backend = t->backend;
    struct allocator *a = t->a;
    uint32_t client = t->client;
    tty_drop_state(t);
    tty_fresh(t, a, client);
    t->sx = sx;
    t->sy = sy;
    t->backend = backend;
}

// --- Timers --------------------------------------------------------------------------------------

static uint64_t tty_timer_id(uint32_t client, uint8_t kind) {
    return sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, kind, client});
}

void sessions_tty_timer_add(struct sessions_core *core, uint32_t client, uint8_t kind, uint64_t ms) {
    uint64_t id = tty_timer_id(client, kind);
    platform_reactor_cancel_timer(core->reactor, id);
    platform_reactor_timer(core->reactor, id, ms);
}

void sessions_tty_timer_del(struct sessions_core *core, uint32_t client, uint8_t kind) {
    platform_reactor_cancel_timer(core->reactor, tty_timer_id(client, kind));
}

bool sessions_tty_timer_pending(const struct sessions_core *core, uint32_t client, uint8_t kind) {
    return platform_reactor_timer_pending(core->reactor, tty_timer_id(client, kind));
}

// --- What the rest of the module asks of the model ------------------------------------------------

void sessions_tty_exchanged(struct sessions_tty *tty) {
    uint64_t now = platform_timer_ms();
    tty->last_exchange = now == 0 ? 1 : now;
}

bool sessions_tty_exchange_recent(const struct sessions_tty *tty) {
    if (tty->last_exchange == 0) {
        return false;
    }
    uint64_t now = platform_timer_ms();
    uint64_t since = now > tty->last_exchange ? now - tty->last_exchange : 0;
    return since < (uint64_t)SESSIONS_TTY_QUERY_TIMEOUT * 1000;
}

bool sessions_tty_use_margin(const struct sessions_tty *tty) {
    return tty->has_term && (tty->term.flags & SESSIONS_TERM_DECSLRM) != 0 &&
           (tty->flags & SESSIONS_TTYF_LINESIZED) == 0;
}

// Forgets the size of every row; the next full draw of each sets it (tty_reset_line_sizes).
static void tty_reset_line_sizes(struct sessions_tty *t) {
    if (t->line_sizes == nullptr) {
        return;
    }
    ALLOC_DROP(t->a, t->line_sizes, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
    t->line_sizes_len = t->sy;
    t->line_sizes = ALLOC(t->a, int32_t, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
    for (size_t i = 0; i < t->line_sizes_len; i++) {
        t->line_sizes[i] = -1;
    }
}

int32_t sessions_tty_get_line_size(const struct sessions_tty *tty, uint32_t py) {
    if (tty->line_sizes == nullptr) {
        return 0;
    }
    return py < tty->line_sizes_len ? tty->line_sizes[py] : -1;
}

void sessions_tty_set_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                           uint32_t ypixel) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    struct sessions_tty *t = c->tty;
    t->sx = sx;
    t->sy = sy;
    t->xpixel = xpixel;
    t->ypixel = ypixel;
    tty_reset_line_sizes(t);
}

void sessions_tty_cell_size_known(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || (c->tty->flags & SESSIONS_TTYF_CELLWAIT) == 0) {
        return;
    }
    c->tty->flags &= ~SESSIONS_TTYF_CELLWAIT;
    sessions_resize_recalculate_sizes(core);
}

void sessions_tty_block_for(struct sessions_core *core, uint32_t client, size_t discarded, uint32_t usec) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    c->tty->client_discarded += discarded;
    c->tty->flags |= SESSIONS_TTYF_BLOCK;
    c->tty->discarded = 0;
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_BLOCK, usec / 1000);
}

void sessions_tty_backend_exit(struct sessions_core *core, uint32_t client,
                               const struct sessions_draw_leaving *leaving) {
    struct sessions_ttyw w;
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
        w.tty->backend.ops->exit(w.tty->backend.data, &dt, leaving);
        sessions_ttyw_draw_end(&w, &dt);
    }
}

void sessions_tty_invalidate(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_invalidate(&w);
    }
}

// --- A client's terminal's fields, as the rest of the server reads them -------------------------

bool sessions_client_tty_opened(const struct sessions_client *c) {
    return c->tty != nullptr && (c->tty->flags & SESSIONS_TTYF_OPENED) != 0;
}

bool sessions_client_tty_started(const struct sessions_client *c) {
    return c->tty != nullptr && (c->tty->flags & SESSIONS_TTYF_STARTED) != 0;
}

int32_t sessions_client_tty_bg(const struct sessions_client *c) {
    return c->tty == nullptr ? -1 : c->tty->bg;
}

int32_t sessions_client_tty_fg(const struct sessions_client *c) {
    return c->tty == nullptr ? -1 : c->tty->fg;
}

bool sessions_client_cell_wait(const struct sessions_client *c) {
    return c->tty != nullptr && (c->tty->flags & SESSIONS_TTYF_CELLWAIT) != 0;
}

void sessions_client_tty_size(const struct sessions_client *c, uint32_t *sx, uint32_t *sy, uint32_t *xpixel,
                              uint32_t *ypixel) {
    *sx = c->tty == nullptr ? 0 : c->tty->sx;
    *sy = c->tty == nullptr ? 0 : c->tty->sy;
    *xpixel = c->tty == nullptr ? 0 : c->tty->xpixel;
    *ypixel = c->tty == nullptr ? 0 : c->tty->ypixel;
}

void sessions_client_tty_facts(const struct sessions_client *c, struct sessions_client_facts *out) {
    sessions_term_features_names(c->term_features, &out->term_features);
    if (c->tty == nullptr) {
        return;
    }
    out->started = (c->tty->flags & SESSIONS_TTYF_STARTED) != 0;
    out->discarded = c->tty->discarded;
    out->written = c->tty->written;
    out->has_term_type = c->tty->has_term_type;
    buf_put(&out->term_type, buf_str(&c->tty->term_type));
}
