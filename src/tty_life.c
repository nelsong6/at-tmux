// A client's terminal from open to close (tty.h; the Rust's tty/life.rs; tty.c's other half):
// describing it, starting and stopping it, what it is asked at start (device attributes, XTVERSION,
// colours, its cell size, its theme) and asked again, features and options as they change, its
// output sent and dropped while it can't keep up, the tab's offset when it is bigger than the
// terminal, a pane's default colours, and its timers.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/format.h"
#include "sessions/format_time.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/proto.h"
#include "sessions/registry.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/ui.h"

// How long between repeats of the start requests (s).
#define TTY_LIFE_REQUEST_LIMIT 30

static struct sessions_tty *tty_life_of(const struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    return c == nullptr ? nullptr : c->tty;
}

static bool tty_life_vt100(const struct sessions_tty *t) {
    return t->has_term && (t->term.flags & SESSIONS_TERM_VT100LIKE) != 0;
}

static int64_t tty_life_global_number(const struct sessions_core *core, str name) {
    return sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0}, name);
}

// A server array option's strings, in order (a string option is one).
static void tty_life_global_strings(const struct sessions_core *core, str name, struct platform_buf_list *out) {
    const struct sessions_option_item *item = sessions_options_get_only(core->global_options, name);
    if (item == nullptr) {
        return;
    }
    if (item->value.kind == SESSIONS_VALUE_ARRAY) {
        size_t n = sessions_map_count(&item->value.array);
        for (size_t i = 0; i < n; i++) {
            const struct sessions_option_array_item *ai = sessions_map_at(&item->value.array, i);
            if (ai->value.kind == SESSIONS_VALUE_STRING) {
                platform_buf_list_push(out, buf_str(&ai->value.string));
            }
        }
    } else if (item->value.kind == SESSIONS_VALUE_STRING) {
        platform_buf_list_push(out, buf_str(&item->value.string));
    }
}

// The terminal's keys built again with user-keys.
static void tty_life_build_keys(struct sessions_core *core, struct sessions_client *c) {
    const struct sessions_option_item *item = sessions_options_get_only(core->global_options, STR("user-keys"));
    size_t n = 0;
    if (item != nullptr && item->value.kind == SESSIONS_VALUE_ARRAY) {
        n = sessions_map_count(&item->value.array);
    }
    struct sessions_tty_user_key *keys = n == 0 ? nullptr : ALLOC(core->a, struct sessions_tty_user_key, n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_array_item *ai = sessions_map_at(&item->value.array, i);
        if (ai->value.kind == SESSIONS_VALUE_STRING) {
            keys[count] = (struct sessions_tty_user_key){.idx = ai->idx, .key = buf_str(&ai->value.string)};
            count++;
        }
    }
    sessions_tty_keys_build(c, keys, count);
    if (keys != nullptr) {
        ALLOC_DROP(core->a, keys, n);
    }
}

// The client's terminal described from its TERM, the capabilities it sent (the built-in table's
// when none), its features and the server's options.
STATUS static enum status tty_life_describe(struct sessions_core *core, struct sessions_client *c,
                                            struct sessions_term *term, struct error *err) {
    struct platform_buf_list features;
    struct platform_buf_list overrides;
    struct platform_buf_list caps;
    platform_buf_list_init(&features, core->a);
    platform_buf_list_init(&overrides, core->a);
    platform_buf_list_init(&caps, core->a);
    tty_life_global_strings(core, STR("terminal-features"), &features);
    tty_life_global_strings(core, STR("terminal-overrides"), &overrides);
    const struct platform_buf_list *use = &c->term_caps;
    if (c->term_caps.len == 0) {
        sessions_term_read_list(buf_str(&c->term_name), &caps);
        use = &caps;
    }
    struct sessions_term_options opts = {.features = &features, .overrides = &overrides};
    const struct sessions_environment_entry *e =
        c->environment == nullptr ? nullptr : sessions_environment_find(c->environment, STR("COLORTERM"));
    if (e != nullptr && e->has_value) {
        opts.colorterm = buf_str(&e->value);
        opts.has_colorterm = true;
    }
    enum status r = sessions_term_create(term, core->a, buf_str(&c->term_name), use, &c->term_features, &opts,
                                         buf_str(&c->name), err);
    platform_buf_list_drop(&caps);
    platform_buf_list_drop(&overrides);
    platform_buf_list_drop(&features);
    return r;
}

// Every client's input rides its connection, so there is no descriptor to check (tty_init).
enum status sessions_tty_init(struct sessions_core *core, uint32_t client, struct error *err) {
    (void)err;
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr) {
        sessions_tty_clear(t);
    }
    return status_ok;
}

enum status sessions_tty_open(struct sessions_core *core, uint32_t client, struct error *err) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        error_set(err, "no client");
        return status_failed;
    }
    bool cells = (c->tty->flags & SESSIONS_TTYF_CELLS) != 0;
    struct sessions_term term;
    if (cells) {
        sessions_term_create_cells(&term, core->a);
    } else if (tty_life_describe(core, c, &term, err) != status_ok) {
        sessions_tty_close(core, client);
        return status_failed;
    }
    struct sessions_tty *t = c->tty;
    if (t->has_term) {
        sessions_term_free(&t->term);
    }
    t->term = term;
    t->has_term = true;
    t->flags |= SESSIONS_TTYF_OPENED;
    t->flags &= ~(SESSIONS_TTYF_NOCURSOR | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_TIMER);
    buf_clear(&t->input);
    buf_clear(&t->output);

    sessions_tty_start_tty(core, client);
    c = sessions_core_client(core, client);
    if (!cells && c != nullptr) {
        tty_life_build_keys(core, c);
    }
    return status_ok;
}

// The start timer ran out (tty_start_timer_callback): what wasn't answered won't be.
static void tty_life_start_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    sessions_log_debug("%.*s: start timer fired", (int)c->name.len, c->name.ptr);
    if ((c->tty->flags & (SESSIONS_TTYF_HAVEDA | SESSIONS_TTYF_HAVEDA2 | SESSIONS_TTYF_HAVEXDA)) == 0) {
        sessions_tty_update_features(core, client);
    }
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr) {
        t->flags |= SESSIONS_TTYF_ALL_REQUEST_FLAGS;
        t->flags &= ~(SESSIONS_TTYF_WAITBG | SESSIONS_TTYF_WAITFG);
    }
    sessions_tty_cell_size_known(core, client);
    sessions_tty_ask_theme(core, client, true);
}

void sessions_tty_ask_theme(struct sessions_core *core, uint32_t client, bool force) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    if ((t->flags & SESSIONS_TTYF_STARTED) == 0 || (t->flags & SESSIONS_TTYF_THEMEASKED) != 0 ||
        !tty_life_vt100(t)) {
        return;
    }
    if (!force && ((t->flags & SESSIONS_TTYF_ALL_REQUEST_FLAGS) != SESSIONS_TTYF_ALL_REQUEST_FLAGS ||
                   (t->flags & SESSIONS_TTYF_WINSIZEQUERY) != 0)) {
        return;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_puts(&w, STR("\x1b[?996n"));
    }
    t->flags |= SESSIONS_TTYF_THEMEASKED;
    sessions_tty_exchanged(t);
}

static void tty_life_start_start_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        sessions_log_debug("%.*s: start timer started", (int)c->name.len, c->name.ptr);
    }
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_START);
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_START, (uint64_t)SESSIONS_TTY_QUERY_TIMEOUT * 1000);
}

// Starts the terminal (tty_start_tty): the alternate screen, keypad, cleared, mouse and paste modes,
// the theme subscription, and on Windows its cell size asked first.
void sessions_tty_start_tty(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    c->mouse.drag_flag = 0;
    c->mouse.drag_update = nullptr;
    c->mouse.drag_release = nullptr;

    struct sessions_ttyw w;
    if ((c->tty->flags & SESSIONS_TTYF_CELLS) != 0) {
        // The core begins the terminal (draw_terminal_begin: started, its model invalidated), then
        // the window's backend starts on it (tty_cells_start).
        c->tty->flags |= SESSIONS_TTYF_STARTED;
        sessions_tty_invalidate(core, client);
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
            w.tty->backend.ops->start(w.tty->backend.data, &dt);
            sessions_ttyw_draw_end(&w, &dt);
        }
        return;
    }
    // Raw mode is the client's own (it reads its console); the server only writes.

    if (!sessions_ttyw_get(core, client, &w)) {
        return;
    }
    // A terminal taken over by a move is on its alternate screen; Windows Terminal makes a new one
    // at its main screen's size, so leave first.
    if ((w.tty->flags & SESSIONS_TTYF_INHERITED) != 0) {
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_RMCUP);
        w.tty->flags &= ~SESSIONS_TTYF_INHERITED;
    }
    sessions_ttyw_putcode(&w, SESSIONS_TTYC_SMCUP);
    sessions_ttyw_putcode(&w, SESSIONS_TTYC_SMKX);
    sessions_ttyw_putcode(&w, SESSIONS_TTYC_CLEAR);
    if (w.tty->line_sizes != nullptr) {
        for (size_t i = 0; i < w.tty->line_sizes_len; i++) {
            w.tty->line_sizes[i] = -1;
        }
    }

    bool utf8 = (w.c->flags & SESSIONS_CLIENT_UTF8) != 0;
    if (sessions_acs_needed(w.tty->has_term ? &w.tty->term : nullptr, utf8)) {
        sessions_log_debug("%.*s: using capabilities for ACS", (int)w.c->name.len, w.c->name.ptr);
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_ENACS);
    } else {
        sessions_log_debug("%.*s: using UTF-8 for ACS", (int)w.c->name.len, w.c->name.ptr);
    }

    sessions_ttyw_putcode(&w, SESSIONS_TTYC_CNORM);
    if (sessions_ttyw_has(&w, SESSIONS_TTYC_KMOUS)) {
        sessions_ttyw_puts(&w, STR("\x1b[?1000l\x1b[?1002l\x1b[?1003l"));
        sessions_ttyw_puts(&w, STR("\x1b[?1006l\x1b[?1005l"));
    }
    if (sessions_ttyw_has(&w, SESSIONS_TTYC_ENBP)) {
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_ENBP);
    }
    if (tty_life_vt100(w.tty)) {
        // Theme changes subscribed now; the theme is asked once the rest is answered.
        sessions_ttyw_puts(&w, STR("\x1b[?2031h"));
    }
    w.tty->flags &= ~SESSIONS_TTYF_THEMEASKED;

    tty_life_start_start_timer(core, client);

    struct sessions_tty *t = tty_life_of(core, client);
    t->flags |= SESSIONS_TTYF_STARTED;
    sessions_tty_invalidate(core, client);

    // On Windows a window sized before the cell size is known keeps tmux's default cell, and a
    // program that asked hears of no change: a new client sizes no window until its terminal
    // answers. Primary DA is asked after this, so its answer first means this one never comes.
#ifdef _WIN32
    sessions_tty_query_cell_size(core, client);
    if ((t->flags & SESSIONS_TTYF_WINSIZEQUERY) != 0 && (t->flags & SESSIONS_TTYF_HAVEDA) == 0 && t->xpixel == 0) {
        t->flags |= SESSIONS_TTYF_CELLWAIT;
    }
#endif

    if (t->ccolour != -1 && sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_force_cursor_colour(&w, -1);
    }
}

// Asks what a terminal says of itself (tty_send_requests).
void sessions_tty_send_requests(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0 || (t->flags & SESSIONS_TTYF_CELLS) != 0) {
        return;
    }
    if (tty_life_vt100(t)) {
        int32_t f = t->flags;
        struct sessions_ttyw w;
        if (sessions_ttyw_get(core, client, &w)) {
            if ((f & SESSIONS_TTYF_HAVEDA) == 0) {
                sessions_ttyw_puts(&w, STR("\x1b[c"));
            }
            if ((f & SESSIONS_TTYF_HAVEDA2) == 0) {
                sessions_ttyw_puts(&w, STR("\x1b[>c"));
            }
            if ((f & SESSIONS_TTYF_HAVEXDA) == 0) {
                sessions_ttyw_puts(&w, STR("\x1b[>q"));
            }
            sessions_ttyw_puts(&w, STR("\x1b]10;?\x1b\\\x1b]11;?\x1b\\"));
            t->flags |= SESSIONS_TTYF_WAITBG | SESSIONS_TTYF_WAITFG;
        }
        const struct sessions_terminal_dialect *d = core->registry->dialect;
        if (d != nullptr) {
            d->hello(core, client);
        }
        t = tty_life_of(core, client);
        if (t == nullptr) {
            return;
        }
        sessions_tty_exchanged(t);
    } else {
        t->flags |= SESSIONS_TTYF_ALL_REQUEST_FLAGS;
    }
    t->last_requests = sessions_time_now();
}

// Asks the colours again, at most every REQUEST_LIMIT seconds unless forced (tty_repeat_requests).
void sessions_tty_repeat_requests(struct sessions_core *core, uint32_t client, bool force) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    struct sessions_tty *t = c->tty;
    if ((t->flags & SESSIONS_TTYF_STARTED) == 0 || (t->flags & SESSIONS_TTYF_CELLS) != 0) {
        return;
    }
    int64_t now = sessions_time_now();
    int64_t n = now - t->last_requests;
    if (!force && n <= TTY_LIFE_REQUEST_LIMIT) {
        sessions_log_debug("%.*s: not repeating requests (%lld seconds)", (int)c->name.len, c->name.ptr,
                           (long long)n);
        return;
    }
    sessions_log_debug("%.*s: %srepeating requests (%lld seconds)", (int)c->name.len, c->name.ptr,
                       force ? "(force) " : "", (long long)n);
    t->last_requests = now;
    struct sessions_ttyw w;
    if (tty_life_vt100(t) && sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_puts(&w, STR("\x1b]10;?\x1b\\\x1b]11;?\x1b\\"));
        t->flags |= SESSIONS_TTYF_WAITBG | SESSIONS_TTYF_WAITFG;
        sessions_tty_exchanged(t);
    }
    tty_life_start_start_timer(core, client);
}

// Asks the terminal its size in pixels, which the key reader divides into a cell's size; on Windows
// the console reports none, so this is the only source (tty_query_cell_size).
void sessions_tty_query_cell_size(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    struct sessions_ttyw w;
    if (t != nullptr && (t->flags & SESSIONS_TTYF_STARTED) != 0 && (t->flags & SESSIONS_TTYF_WINSIZEQUERY) == 0 &&
        tty_life_vt100(t) && sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_puts(&w, STR("\x1b[14t"));
        t->flags |= SESSIONS_TTYF_WINSIZEQUERY;
        sessions_tty_exchanged(t);
    }
}

// The client sends its size (MSG_TTY_RESIZE, the identify), which the server applies with set_size:
// there is no descriptor here to ask (tty_resize).
void sessions_tty_resize(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
}

// Writes straight to the terminal, past the output buffer (tty_raw): a stop, a lock.
static void tty_life_raw(struct sessions_core *core, uint32_t client, str s) {
    if (s.len == 0) {
        return;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        (void)sessions_client_send(c, SESSIONS_MSG_TTY_OUTPUT, s);
    }
}

static void tty_life_put(const struct sessions_term *term, enum sessions_term_code code, struct buf *s) {
    buf_put(s, sessions_term_string(term, code));
}

// Stops the terminal (tty_stop_tty): what start set undone, written straight out.
void sessions_tty_stop_tty(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0) {
        return;
    }
    bool cells = (t->flags & SESSIONS_TTYF_CELLS) != 0;
    t->flags &= ~(SESSIONS_TTYF_STARTED | SESSIONS_TTYF_BLOCK);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_START);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_CLIPBOARD);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_BLOCK);

    if (cells) {
        // The model as it was while started: STARTED is off now, as the C's.
        struct sessions_ttyw w;
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
            w.tty->backend.ops->stop(w.tty->backend.data, &dt);
            sessions_ttyw_draw_end(&w, &dt);
        }
        return;
    }

    // Whatever was queued goes first, then the stop, unbuffered (tty_raw).
    sessions_tty_write_out(core, client);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || !c->tty->has_term) {
        return;
    }
    t = c->tty;
    const struct sessions_term *term = &t->term;
    bool utf8 = (c->flags & SESSIONS_CLIENT_UTF8) != 0;
    struct buf s;
    buf_init(&s, core->a);
    sessions_term_string_ii(term, SESSIONS_TTYC_CSR, 0, (int32_t)t->sy - 1, &s);
    if (sessions_acs_needed(term, utf8)) {
        tty_life_put(term, SESSIONS_TTYC_RMACS, &s);
    }
    tty_life_put(term, SESSIONS_TTYC_SGR0, &s);
    tty_life_put(term, SESSIONS_TTYC_RMKX, &s);
    tty_life_put(term, SESSIONS_TTYC_CLEAR, &s);
    if (t->cstyle != SESSIONS_SCREEN_CURSOR_DEFAULT) {
        if (sessions_term_has(term, SESSIONS_TTYC_SE)) {
            tty_life_put(term, SESSIONS_TTYC_SE, &s);
        } else if (sessions_term_has(term, SESSIONS_TTYC_SS)) {
            sessions_term_string_i(term, SESSIONS_TTYC_SS, 0, &s);
        }
    }
    if (t->ccolour != -1) {
        tty_life_put(term, SESSIONS_TTYC_CR, &s);
    }
    tty_life_put(term, SESSIONS_TTYC_CNORM, &s);
    if (sessions_term_has(term, SESSIONS_TTYC_KMOUS)) {
        buf_put(&s, STR("\x1b[?1000l\x1b[?1002l\x1b[?1003l"));
        buf_put(&s, STR("\x1b[?1006l\x1b[?1005l"));
    }
    if (sessions_term_has(term, SESSIONS_TTYC_DSBP)) {
        tty_life_put(term, SESSIONS_TTYC_DSBP, &s);
    }
    bool vt100 = (term->flags & SESSIONS_TERM_VT100LIKE) != 0;
    if (vt100) {
        buf_put(&s, STR("\x1b[?7727l"));
    }
    tty_life_put(term, SESSIONS_TTYC_DSFCS, &s);
    tty_life_put(term, SESSIONS_TTYC_DSEKS, &s);
    if (sessions_tty_use_margin(t)) {
        tty_life_put(term, SESSIONS_TTYC_DSMG, &s);
    }
    tty_life_put(term, SESSIONS_TTYC_RMCUP, &s);
    if (vt100) {
        buf_put(&s, STR("\x1b[?2031l"));
    }
    t->flags &= ~SESSIONS_TTYF_EXTKEYS;
    tty_life_raw(core, client, buf_str(&s));
    buf_drop(&s);
}

// Closes the terminal (tty_close): stopped, its description and keys freed, the dialect told.
void sessions_tty_close(struct sessions_core *core, uint32_t client) {
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_KEY);
    sessions_tty_stop_tty(core, client);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_OPENED) == 0) {
        return;
    }
    buf_clear(&t->input);
    buf_clear(&t->output);
    if (t->has_term) {
        sessions_term_free(&t->term);
        t->has_term = false;
    }
    sessions_tty_keys_free(t);
    t->flags &= ~SESSIONS_TTYF_OPENED;
    const struct sessions_terminal_dialect *d = core->registry->dialect;
    if (d != nullptr) {
        d->reset(core, client);
    }
}

// Frees it (tty_free): closed, its backend dropped.
void sessions_tty_free(struct sessions_core *core, uint32_t client) {
    sessions_tty_close(core, client);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    if (t->backend.ops != nullptr && t->backend.ops->free != nullptr) {
        t->backend.ops->free(t->backend.data);
    }
    t->backend = (struct sessions_draw_backend){0};
    if (t->line_sizes != nullptr) {
        ALLOC_DROP(t->a, t->line_sizes, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
        t->line_sizes = nullptr;
        t->line_sizes_len = 0;
    }
}

// Asks for extended keys once, or ends them: the terminal keeps a stack of the kitty protocol's
// modes, so a repeat isn't harmless (tty_update_extended_keys).
void sessions_tty_update_extended_keys(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0) {
        return;
    }
    bool on = tty_life_global_number(core, STR("extended-keys")) != 0;
    struct sessions_ttyw w;
    if (!sessions_ttyw_get(core, client, &w)) {
        return;
    }
    if (on) {
        if ((t->flags & SESSIONS_TTYF_EXTKEYS) == 0 && sessions_ttyw_has(&w, SESSIONS_TTYC_ENEKS)) {
            sessions_ttyw_puts(&w, sessions_term_string(&t->term, SESSIONS_TTYC_ENEKS));
            t->flags |= SESSIONS_TTYF_EXTKEYS;
        }
    } else if ((t->flags & SESSIONS_TTYF_EXTKEYS) != 0) {
        sessions_ttyw_puts(&w, t->has_term ? sessions_term_string(&t->term, SESSIONS_TTYC_DSEKS) : STR(""));
        t->flags &= ~SESSIONS_TTYF_EXTKEYS;
    }
}

// Describes an open terminal again after terminal-features or terminal-overrides change; what it
// said of itself stays in the client's features (tty_update_term).
void sessions_tty_update_term(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || (c->tty->flags & SESSIONS_TTYF_CELLS) != 0) {
        return;
    }
    struct sessions_term new_term;
    struct error err;
    if (tty_life_describe(core, c, &new_term, &err) != status_ok) {
        str why = error_text(&err);
        sessions_log_debug("%.*s: %.*s", (int)c->name.len, c->name.ptr, (int)why.len, why.ptr);
        return;
    }
    struct sessions_tty *t = c->tty;
    if (t->has_term && (t->flags & SESSIONS_TTYF_EXTKEYS) != 0 &&
        !str_eq(sessions_term_string(&t->term, SESSIONS_TTYC_ENEKS),
                sessions_term_string(&new_term, SESSIONS_TTYC_ENEKS))) {
        struct sessions_ttyw w;
        if (sessions_ttyw_get(core, client, &w)) {
            sessions_ttyw_puts(&w, sessions_term_string(&t->term, SESSIONS_TTYC_DSEKS));
            t->flags &= ~SESSIONS_TTYF_EXTKEYS;
        }
    }
    if (t->has_term) {
        sessions_term_free(&t->term);
    }
    t->term = new_term;
    t->has_term = true;
    tty_life_build_keys(core, c);
    if ((t->flags & SESSIONS_TTYF_STARTED) != 0) {
        sessions_tty_update_features(core, client);
    }
}

// Applies the client's features to its terminal and what follows: margins, extended keys, focus
// events, the private mode 7727, a redraw (tty_update_features).
void sessions_tty_update_features(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    if (c->tty->has_term && sessions_term_features_apply(&c->tty->term, c->term_features)) {
        struct platform_buf_list overrides;
        platform_buf_list_init(&overrides, core->a);
        tty_life_global_strings(core, STR("terminal-overrides"), &overrides);
        sessions_term_apply_overrides(&c->tty->term, &overrides);
        platform_buf_list_drop(&overrides);
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w) && sessions_tty_use_margin(w.tty)) {
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_ENMG);
    }
    sessions_tty_update_extended_keys(core, client);
    bool focus = tty_life_global_number(core, STR("focus-events")) != 0;
    if (sessions_ttyw_get(core, client, &w)) {
        if (focus) {
            sessions_ttyw_puts(&w,
                               w.tty->has_term ? sessions_term_string(&w.tty->term, SESSIONS_TTYC_ENFCS) : STR(""));
        }
        if (tty_life_vt100(w.tty)) {
            sessions_ttyw_puts(&w, STR("\x1b[?7727h"));
        }
    }
    // Features may have changed since attach's first draw (DA replies).
    sessions_server_redraw_client(core, client);
    sessions_tty_invalidate(core, client);
}

// What the terminal sent (MSG_TTY_INPUT): kept and read as keys and replies (tty_read_callback).
void sessions_tty_input(struct sessions_core *core, uint32_t client, str bytes) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0) {
        return;
    }
    size_t had = c->tty->input.len;
    buf_put(&c->tty->input, bytes);
    sessions_log_debug("%.*s: read %zu bytes (already %zu)", (int)c->name.len, c->name.ptr, bytes.len, had);
    while (sessions_tty_keys_next(core, client)) {
    }
}

static void tty_life_taps_discarded(struct sessions_core *core, uint32_t client, size_t n) {
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; i < r->draw_taps.len; i++) {
        if (r->draw_taps.items[i].discarded != nullptr) {
            r->draw_taps.items[i].discarded(core, client, n);
        }
    }
}

static size_t tty_life_queued(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    return c != nullptr && c->has_peer ? platform_connection_queued(c->peer.conn) : 0;
}

// Starts a block if what hasn't gone is more than the terminal can catch up with (tty_block_maybe):
// it is dropped, and drawn again whole after BLOCK_INTERVAL.
static bool tty_life_block_maybe(struct sessions_core *core, uint32_t client) {
    size_t size = tty_life_queued(core, client);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return false;
    }
    struct sessions_tty *t = c->tty;
    if (size == 0) {
        t->flags &= ~SESSIONS_TTYF_NOBLOCK;
    } else if ((t->flags & SESSIONS_TTYF_NOBLOCK) != 0) {
        return false;
    }
    if (size < 1 + ((size_t)t->sx * t->sy * 8)) {
        return false;
    }
    if ((t->flags & SESSIONS_TTYF_BLOCK) != 0) {
        return true;
    }
    t->flags |= SESSIONS_TTYF_BLOCK;
    sessions_log_debug("%.*s: can't keep up, %zu discarded", (int)c->name.len, c->name.ptr, size);
    tty_life_taps_discarded(core, client, size);
    t = tty_life_of(core, client);
    if (t != nullptr) {
        t->client_discarded += size;
        t->discarded = 0;
    }
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_BLOCK, SESSIONS_TTY_BLOCK_INTERVAL / 1000);
    return true;
}

// The bytes waiting for one client, sent (tty_write_callback): a redraw's bytes counted down, else a
// block if the connection can't keep up.
void sessions_tty_write_out(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || c->tty->output.len == 0) {
        return;
    }
    struct buf data = c->tty->output;
    buf_init(&c->tty->output, core->a);
    size_t size = data.len;
    if (!sessions_client_send(c, SESSIONS_MSG_TTY_OUTPUT, buf_str(&data))) {
        buf_drop(&data);
        return;
    }
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; i < r->draw_taps.len; i++) {
        if (r->draw_taps.items[i].sent != nullptr) {
            r->draw_taps.items[i].sent(core, client, buf_str(&data));
        }
    }
    buf_drop(&data);
    c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    sessions_log_debug("%.*s: wrote %zu bytes (of %zu)", (int)c->name.len, c->name.ptr, size, size);
    if (c->redraw > 0) {
        c->redraw = c->redraw > size ? c->redraw - size : 0;
        sessions_log_debug("%.*s: waiting for redraw, %zu bytes left", (int)c->name.len, c->name.ptr, c->redraw);
    } else {
        (void)tty_life_block_maybe(core, client);
    }
}

// The clients as they are now: a callback may change the map. Freed by the caller from core->a.
static uint32_t *tty_life_client_ids(const struct sessions_core *core, size_t *n) {
    *n = core->clients.len;
    if (*n == 0) {
        return nullptr;
    }
    uint32_t *ids = ALLOC(core->a, uint32_t, *n);
    for (size_t k = 0; k < *n; k++) {
        ids[k] = ((const struct sessions_core_client_entry *)sessions_map_at(&core->clients, k))->id;
    }
    return ids;
}

void sessions_tty_write_all(struct sessions_core *core) {
    size_t n;
    uint32_t *ids = tty_life_client_ids(core, &n);
    for (size_t k = 0; k < n; k++) {
        sessions_tty_write_out(core, ids[k]);
    }
    if (ids != nullptr) {
        ALLOC_DROP(core->a, ids, n);
    }
}

// The block timer (tty_timer_callback): the client is drawn again whole; the block ends once little
// enough was dropped meanwhile.
static void tty_life_block_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    size_t discarded = c->tty->discarded;
    sessions_log_debug("%.*s: %zu discarded", (int)c->name.len, c->name.ptr, discarded);
    c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
    c->tty->client_discarded += discarded;
    size_t stop = 1 + ((size_t)c->tty->sx * c->tty->sy / 8);
    tty_life_taps_discarded(core, client, discarded);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    if (discarded < stop) {
        t->flags &= ~SESSIONS_TTYF_BLOCK;
        sessions_tty_invalidate(core, client);
        return;
    }
    t->discarded = 0;
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_BLOCK, SESSIONS_TTY_BLOCK_INTERVAL / 1000);
}

// The clipboard query's wait ran out (tty_clipboard_query_callback).
static void tty_life_clipboard_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr) {
        t->flags &= ~SESSIONS_TTYF_OSC52QUERY;
    }
}

void sessions_tty_clipboard_query(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0 || (t->flags & SESSIONS_TTYF_OSC52QUERY) != 0) {
        return;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode_ss(&w, SESSIONS_TTYC_MS, STR(""), STR("?"));
        t->flags |= SESSIONS_TTYF_OSC52QUERY;
        sessions_tty_exchanged(t);
    }
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_CLIPBOARD, (uint64_t)SESSIONS_TTY_QUERY_TIMEOUT * 1000);
}

// One of the terminal's timers fired (kinds 0x70 to 0x7f); n is the client.
void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    if (kind == SESSIONS_TIMER_TTY_KEY) {
        sessions_tty_keys_timer(core, n);
    } else if (kind == SESSIONS_TIMER_TTY_START) {
        tty_life_start_timer(core, n);
    } else if (kind == SESSIONS_TIMER_TTY_CLIPBOARD) {
        tty_life_clipboard_timer(core, n);
    } else if (kind == SESSIONS_TIMER_TTY_BLOCK) {
        tty_life_block_timer(core, n);
    }
}

// --- The tab's offset in a terminal smaller than it -------------------------------------------------

static bool tty_life_current_tab(const struct sessions_core *core, const struct sessions_client *c, uint32_t *tab) {
    if (!c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    return s != nullptr && sessions_session_current_tab(s, tab);
}

// The offset and size the tab is drawn at, and whether it is bigger (tty_window_offset).
bool sessions_tty_window_offset(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                                uint32_t *sx, uint32_t *sy) {
    const struct sessions_tty *t = tty_life_of(core, client);
    *ox = t == nullptr ? 0 : t->oox;
    *oy = t == nullptr ? 0 : t->ooy;
    *sx = t == nullptr ? 0 : t->osx;
    *sy = t == nullptr ? 0 : t->osy;
    return t != nullptr && t->oflag;
}

struct tty_life_offset {
    bool oflag;
    uint32_t ox;
    uint32_t oy;
    uint32_t sx;
    uint32_t sy;
};

// Where the view goes around a cursor at cx,cy in a tab wsx wide, the view vx wide.
static uint32_t tty_life_around(uint32_t cx, uint32_t vx, uint32_t wsx) {
    if (cx < vx) {
        return 0;
    }
    if (cx > wsx - vx) {
        return wsx - vx;
    }
    return cx - (vx / 2);
}

// Works the offset out (tty_window_offset1): panned where the client panned, else around the active
// pane's cursor. False when there is none to work out.
static bool tty_life_offset1(struct sessions_core *core, uint32_t client, struct tty_life_offset *out) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint32_t wid;
    if (c == nullptr || c->tty == nullptr || !tty_life_current_tab(core, c, &wid)) {
        return false;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, wid);
    if (tab == nullptr) {
        return false;
    }
    uint32_t wsx = tab->sx;
    uint32_t wsy = tab->sy;
    uint32_t lines = sessions_status_line_size(core, client);
    uint32_t wp;
    bool has_wp = sessions_client_get_pane(core, client, &wp);
    struct sessions_tty *t = c->tty;

    if (t->sx >= wsx && t->sy - lines >= wsy) {
        t->has_pan_tab = false;
        *out = (struct tty_life_offset){.sx = wsx, .sy = wsy};
        return true;
    }
    uint32_t vx = t->sx;
    uint32_t vy = t->sy - lines;

    if (t->has_pan_tab && t->pan_tab == wid) {
        if (vx >= wsx) {
            t->pan_ox = 0;
        } else if (t->pan_ox + vx > wsx) {
            t->pan_ox = wsx - vx;
        }
        if (vy >= wsy) {
            t->pan_oy = 0;
        } else if (t->pan_oy + vy > wsy) {
            t->pan_oy = wsy - vy;
        }
        *out = (struct tty_life_offset){.oflag = true, .ox = t->pan_ox, .oy = t->pan_oy, .sx = vx, .sy = vy};
        return true;
    }

    *out = (struct tty_life_offset){.oflag = true, .sx = vx, .sy = vy};
    const struct sessions_pane *p = has_wp ? sessions_core_pane(core, wp) : nullptr;
    const struct sessions_screen *s =
        p == nullptr ? nullptr : sessions_tty_src_get(core, (struct sessions_tty_src){.pane = wp});
    if (s != nullptr && (s->mode & SESSIONS_MODE_CURSOR) != 0) {
        out->ox = tty_life_around(p->xoff + s->cx, vx, wsx);
        out->oy = tty_life_around(p->yoff + s->cy, vy, wsy);
    }
    t->has_pan_tab = false;
    return true;
}

// Keeps a client's tab offset, redrawing it when it changes (tty_update_client_offset).
void sessions_tty_update_client_offset(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & SESSIONS_CLIENT_TERMINAL) == 0) {
        return;
    }
    struct tty_life_offset o;
    if (!tty_life_offset1(core, client, &o)) {
        return;
    }
    struct sessions_tty *t = c->tty;
    t->oflag = o.oflag;
    if (o.ox == t->oox && o.oy == t->ooy && o.sx == t->osx && o.sy == t->osy) {
        return;
    }
    sessions_log_debug("tty_update_client_offset: %.*s offset has changed (%u,%u %ux%u -> %u,%u %ux%u)",
                       (int)c->name.len, c->name.ptr, t->oox, t->ooy, t->osx, t->osy, o.ox, o.oy, o.sx, o.sy);
    t->oox = o.ox;
    t->ooy = o.oy;
    t->osx = o.sx;
    t->osy = o.sy;
    c->flags |= SESSIONS_CLIENT_REDRAWWINDOW | SESSIONS_CLIENT_REDRAWSTATUS;
}

// Every client showing a tab keeps its offset (tty_update_window_offset).
void sessions_tty_update_window_offset(struct sessions_core *core, uint32_t tab) {
    size_t n;
    uint32_t *ids = tty_life_client_ids(core, &n);
    for (size_t k = 0; k < n; k++) {
        const struct sessions_client *c = sessions_core_client(core, ids[k]);
        uint32_t wid;
        if (c != nullptr && tty_life_current_tab(core, c, &wid) && wid == tab) {
            sessions_tty_update_client_offset(core, ids[k]);
        }
    }
    if (ids != nullptr) {
        ALLOC_DROP(core->a, ids, n);
    }
}

// --- A pane's default colours ------------------------------------------------------------------------

// A pane's tab-style and tab-active-style as cells, expanded as formats of the pane
// (tty_window_pane_styles: style_add of each over its palette's colours).
void sessions_tty_pane_styles(const struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *normal,
                              struct sessions_grid_cell *active) {
    *normal = sessions_grid_default_cell;
    *active = sessions_grid_default_cell;
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, core, nullptr, nullptr, SESSIONS_FORMAT_TAG_PANE | pane,
                              SESSIONS_FORMAT_TREE_NOJOBS);
    sessions_format_defaults(&ft, nullptr, nullptr, nullptr, &pane);
    // tty_window_default_style: the default cell in the pane's palette's colours.
    struct sessions_grid_cell base = sessions_grid_default_cell;
    base.fg = p->palette.fg;
    base.bg = p->palette.bg;
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    struct sessions_style sy;
    *active = base;
    if (sessions_options_string_to_style(core, place, STR("tab-active-style"), &ft, &sy)) {
        sessions_style_add(active, &sy);
    }
    *normal = base;
    if (sessions_options_string_to_style(core, place, STR("tab-style"), &ft, &sy)) {
        sessions_style_add(normal, &sy);
    }
    sessions_format_tree_drop(&ft);
}

static bool tty_life_pane_active(const struct sessions_core *core, const struct sessions_pane *p, uint32_t pane) {
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    return t != nullptr && t->has_active && t->active == pane;
}

static void tty_life_pick_colours(struct sessions_grid_cell *gc, bool active, const struct sessions_grid_cell *normal,
                                  const struct sessions_grid_cell *act) {
    if (gc->fg == 8) {
        gc->fg = active && act->fg != 8 ? act->fg : normal->fg;
    }
    if (gc->bg == 8) {
        gc->bg = active && act->bg != 8 ? act->bg : normal->bg;
    }
}

// A pane's default colours (tty_default_colours): its tab-style, or tab-active-style while it is
// its tab's active pane, worked out again after a style change.
void sessions_tty_default_colours(struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *gc) {
    *gc = sessions_grid_default_cell;
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        sessions_log_debug("%%%u: style changed", pane);
        struct sessions_grid_cell normal;
        struct sessions_grid_cell active;
        sessions_tty_pane_styles(core, pane, &normal, &active);
        p->flags &= ~SESSIONS_PANE_STYLECHANGED;
        p->cached_cell = normal;
        p->cached_active_cell = active;
    }
    tty_life_pick_colours(gc, tty_life_pane_active(core, p, pane), &p->cached_cell, &p->cached_active_cell);
}

// default_colours read without keeping the worked-out styles.
void sessions_tty_default_colours_now(const struct sessions_core *core, uint32_t pane,
                                      struct sessions_grid_cell *gc) {
    *gc = sessions_grid_default_cell;
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    struct sessions_grid_cell normal = p->cached_cell;
    struct sessions_grid_cell active = p->cached_active_cell;
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        sessions_tty_pane_styles(core, pane, &normal, &active);
    }
    tty_life_pick_colours(gc, tty_life_pane_active(core, p, pane), &normal, &active);
}

// Works a pane's colours out again after an option a format reads changed: whether they differ
// from what it was drawn with (tty_window_pane_styles_changed).
bool sessions_tty_window_pane_styles_changed(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    if (!sessions_options_is_format(core, place, STR("tab-style")) &&
        !sessions_options_is_format(core, place, STR("tab-active-style"))) {
        return false;
    }
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        return true;
    }
    struct sessions_grid_cell normal;
    struct sessions_grid_cell active;
    sessions_tty_pane_styles(core, pane, &normal, &active);
    if (sessions_grid_cells_equal(&normal, &p->cached_cell) && sessions_grid_cells_equal(&active, &p->cached_active_cell)) {
        return false;
    }
    p->cached_cell = normal;
    p->cached_active_cell = active;
    return true;
}

// --- What the server's redraw, lock and window answer ask of the terminal -------------------------

void sessions_tty_update_mode(struct sessions_core *core, uint32_t client, uint32_t mode,
                              enum sessions_tty_cursor_screen screen, uint32_t pane) {
    // The cursor's style and colour come from the screen the mode is (a pane's, its mode's while it
    // has one). An overlay's screen is the overlay's own, out of reach here, so its cursor keeps the
    // style it has; so, until the status line is ported (chunk 12), does the prompt's.
    struct sessions_tty_screen_cursor cursor;
    bool has_cursor = false;
    switch (screen) {
    case SESSIONS_TTY_CURSOR_PANE: {
        const struct sessions_screen *s = sessions_tty_src_get(core, (struct sessions_tty_src){.pane = pane});
        if (s != nullptr) {
            cursor = sessions_tty_screen_cursor(s);
            has_cursor = true;
        }
        break;
    }
    case SESSIONS_TTY_CURSOR_PROMPT:
    case SESSIONS_TTY_CURSOR_NONE:
    case SESSIONS_TTY_CURSOR_OVERLAY:
        break;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_update_mode(&w, mode, has_cursor ? &cursor : nullptr);
    }
}

void sessions_tty_cursor(struct sessions_core *core, uint32_t client, uint32_t cx, uint32_t cy) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_cursor(&w, cx, cy);
    }
}

void sessions_tty_region_off(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_region_off(&w);
    }
}

void sessions_tty_margin_off(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_margin_off(&w);
    }
}

void sessions_tty_reset(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_reset(&w);
    }
}

void sessions_tty_sync_end(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_sync_end(&w);
    }
}

void sessions_tty_set_title(struct sessions_core *core, uint32_t client, str title) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_set_title(&w, title);
    }
}

void sessions_tty_set_path(struct sessions_core *core, uint32_t client, str path) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_set_path(&w, path);
    }
}

// How much output hasn't gone to the terminal (EVBUFFER_LENGTH(tty->out)).
size_t sessions_tty_output_left(const struct sessions_core *core, uint32_t client) {
    const struct sessions_tty *t = tty_life_of(core, client);
    return (t == nullptr ? 0 : t->output.len) + tty_life_queued(core, client);
}

// Locks the terminal before the lock command runs (server_lock_client's tty part): stopped, then
// the alternate screen, cleared, its scrollback too.
void sessions_tty_lock_screen(struct sessions_core *core, uint32_t client) {
    sessions_tty_stop_tty(core, client);
    const struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || !t->has_term) {
        return;
    }
    struct buf s;
    buf_init(&s, core->a);
    tty_life_put(&t->term, SESSIONS_TTYC_SMCUP, &s);
    tty_life_put(&t->term, SESSIONS_TTYC_CLEAR, &s);
    tty_life_put(&t->term, SESSIONS_TTYC_E3, &s);
    tty_life_raw(core, client, buf_str(&s));
    buf_drop(&s);
}

// TTY_BLOCK taken off for a reset and whether it was on (server_client_reset_state).
bool sessions_tty_take_block(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return false;
    }
    bool was = (t->flags & SESSIONS_TTYF_BLOCK) != 0;
    t->flags &= ~SESSIONS_TTYF_BLOCK;
    return was;
}

void sessions_tty_restore_block(struct sessions_core *core, uint32_t client, bool block) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr && block) {
        t->flags |= SESSIONS_TTYF_BLOCK;
    }
}

// A redraw starts (server_client_check_redraw): not blocked or frozen, no cursor; the flags to put
// back.
uint32_t sessions_tty_begin_redraw(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return 0;
    }
    int32_t saved = t->flags & (SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_NOCURSOR);
    t->flags = (t->flags & ~(SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE)) | SESSIONS_TTYF_NOCURSOR;
    return (uint32_t)saved;
}

// The redraw ends: the cursor as it was, the mode set again, the flags put back.
void sessions_tty_end_redraw(struct sessions_core *core, uint32_t client, uint32_t saved) {
    int32_t s = (int32_t)saved;
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    t->flags = (t->flags & ~SESSIONS_TTYF_NOCURSOR) | (s & SESSIONS_TTYF_NOCURSOR);
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_update_mode(&w, t->mode, nullptr);
    }
    t->flags = (t->flags & ~(SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_NOCURSOR)) | s;
}

// A window answered the clipboard query: a paste buffer, and the query over
// (client_clipboard_answer's tty part).
void sessions_tty_clipboard_answered(struct sessions_core *core, uint32_t client, str data) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_OSC52QUERY) == 0) {
        return;
    }
    sessions_paste_add(core, nullptr, data);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_CLIPBOARD);
    t = tty_life_of(core, client);
    if (t != nullptr) {
        t->flags &= ~SESSIONS_TTYF_OSC52QUERY;
    }
}

// What was drawn for a client drawn through a backend, flushed to it whole (the redraw's flush).
void sessions_tty_flush(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
        w.tty->backend.ops->flush(w.tty->backend.data, &dt);
        sessions_ttyw_draw_end(&w, &dt);
    }
}

// A window's terminal made blank (client_window_tty's terminal part): 80 by 24, no cell size, its
// colours unknown.
void sessions_tty_window_blank(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    t->sx = 80;
    t->sy = 24;
    t->xpixel = 0;
    t->ypixel = 0;
    t->fg = -1;
    t->bg = -1;
}

// A bell to a client's terminal (tty_putcode(TTYC_BEL)).
void sessions_client_bell(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_BEL);
    }
}

// A pane's OSC 4 ? asked of a client's terminal, then tty_exchanged.
void sessions_tty_query_palette(struct sessions_core *core, uint32_t client, int32_t index) {
    struct sessions_ttyw w;
    if (!sessions_ttyw_get(core, client, &w)) {
        return;
    }
    struct buf s;
    buf_init(&s, core->a);
    buf_format(&s, "\x1b]4;%d;?\x1b\\", (int)index);
    sessions_ttyw_puts(&w, buf_str(&s));
    buf_drop(&s);
    sessions_tty_exchanged(w.tty);
}

// A pane's OSC 52 ? asked of a client's terminal, then tty_exchanged.
void sessions_tty_query_clipboard(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode_ss(&w, SESSIONS_TTYC_MS, STR(""), STR("?"));
        sessions_tty_exchanged(w.tty);
    }
}
