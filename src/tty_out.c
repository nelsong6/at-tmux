// What a client's terminal is sent (tty.h; the Rust's tty/out.rs): the bytes and terminal codes,
// the cursor, scroll region and margins moved as cheaply as the terminal allows, the modes, and a
// cell's attributes and colours. A client with a backend (the window's cells) is handed each code
// instead of its bytes.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/image_placeholder.h"
#include "sessions/input.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/thread.h"

// Every byte sent to any client's terminal when the server runs at -vv (tty_log_fd):
// tmux-out-<pid>.log in the folder the server runs in.
static struct platform_mutex tty_out_log_lock = PLATFORM_MUTEX_INIT;
static struct platform_file tty_out_log = {-1};

void sessions_tty_out_create_log(void) {
    struct buf name;
    buf_init(&name, alloc_heap());
    buf_format(&name, "tmux-out-%u.log", platform_process_id());
    struct platform_file f;
    struct error err;
    if (platform_file_open(buf_str(&name), platform_open_create, &f, &err) == status_ok) {
        platform_mutex_lock(&tty_out_log_lock);
        if (tty_out_log.handle != -1) {
            platform_file_close(&tty_out_log);
        }
        tty_out_log = f;
        platform_mutex_unlock(&tty_out_log_lock);
    }
    buf_drop(&name);
}

void sessions_tty_out_close_log(void) {
    platform_mutex_lock(&tty_out_log_lock);
    if (tty_out_log.handle != -1) {
        platform_file_close(&tty_out_log);
        tty_out_log.handle = -1;
    }
    platform_mutex_unlock(&tty_out_log_lock);
}

static void tty_out_write_log(str bytes) {
    platform_mutex_lock(&tty_out_log_lock);
    if (tty_out_log.handle != -1) {
        struct error err;
        (void)platform_file_write_all(tty_out_log, bytes, &err);
    }
    platform_mutex_unlock(&tty_out_log_lock);
}

bool sessions_ttyw_get(struct sessions_core *core, uint32_t client, struct sessions_ttyw *w) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return false;
    }
    *w = (struct sessions_ttyw){.core = core, .c = c, .tty = c->tty, .id = client};
    return true;
}

bool sessions_ttyw_cells(const struct sessions_ttyw *w) {
    return (w->tty->flags & SESSIONS_TTYF_CELLS) != 0;
}

bool sessions_ttyw_has(const struct sessions_ttyw *w, enum sessions_term_code code) {
    return w->tty->has_term && sessions_term_has(&w->tty->term, code);
}

static int32_t tty_out_term_flags(const struct sessions_ttyw *w) {
    return w->tty->has_term ? w->tty->term.flags : 0;
}

bool sessions_ttyw_has_overlay_check(const struct sessions_ttyw *w) {
    return w->c->overlay != nullptr && w->c->overlay->ops->check != nullptr;
}

static bool tty_out_client_utf8(const struct sessions_ttyw *w) {
    return (w->c->flags & SESSIONS_CLIENT_UTF8) != 0;
}

static const struct sessions_term *tty_out_term(const struct sessions_ttyw *w) {
    return w->tty->has_term ? &w->tty->term : nullptr;
}

// --- Drawing through a backend ------------------------------------------------------------------

bool sessions_ttyw_draw_begin(struct sessions_ttyw *w, struct sessions_draw_terminal *dt) {
    const struct sessions_tty *t = w->tty;
    if (t->backend.ops == nullptr) {
        return false;
    }
    *dt = (struct sessions_draw_terminal){
        .queued = w->c->has_peer ? platform_connection_queued(w->c->peer.conn) : 0,
        .sx = t->sx,
        .sy = t->sy,
        .xpixel = t->xpixel,
        .ypixel = t->ypixel,
        .cx = t->cx,
        .cy = t->cy,
        .rupper = t->rupper,
        .rlower = t->rlower,
        .rleft = t->rleft,
        .rright = t->rright,
        .mode = t->mode,
        .cstyle = t->cstyle,
        .ccolour = t->ccolour,
        .margins = sessions_tty_use_margin(t),
        .started = (t->flags & SESSIONS_TTYF_STARTED) != 0,
        .blocked = (t->flags & SESSIONS_TTYF_BLOCK) != 0,
        .inherited = (t->flags & SESSIONS_TTYF_INHERITED) != 0,
    };
    return true;
}

void sessions_ttyw_draw_end(struct sessions_ttyw *w, struct sessions_draw_terminal *dt) {
    struct sessions_tty *t = w->tty;
    bool was_started = (t->flags & SESSIONS_TTYF_STARTED) != 0;
    t->cx = dt->cx;
    t->cy = dt->cy;
    t->discarded += dt->discarding;
    if (dt->blocked) {
        t->flags |= SESSIONS_TTYF_BLOCK;
    }
    if (!dt->inherited) {
        t->flags &= ~SESSIONS_TTYF_INHERITED;
    }
    struct platform_buf_list frames;
    platform_buf_list_init(&frames, t->a);
    t->backend.ops->outgoing(t->backend.data, &frames);
    for (size_t i = 0; i < frames.len; i++) {
        (void)sessions_client_send(w->c, SESSIONS_MSG_WINDOW, buf_str(&frames.items[i]));
    }
    const struct sessions_registry *r = w->core->registry;
    for (size_t i = 0; i < frames.len; i++) {
        for (size_t j = 0; j < r->draw_taps.len; j++) {
            if (r->draw_taps.items[j].sent_window != nullptr) {
                r->draw_taps.items[j].sent_window(w->core, w->id, buf_str(&frames.items[i]));
            }
        }
    }
    platform_buf_list_drop(&frames);
    if (dt->started && !was_started) {
        // draw_terminal_begin: started, and nothing known of what it shows.
        t->flags |= SESSIONS_TTYF_STARTED;
        sessions_ttyw_invalidate(w);
    }
    if (dt->has_block) {
        sessions_tty_block_for(w->core, w->id, dt->block_cells, dt->block_us);
    }
}

// Backend calls that may move the cursor (tty_backend_code, put, putn, control).
static void tty_out_backend_code(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b,
                                 int32_t c, const str *s1, const str *s2) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->code(w->tty->backend.data, &dt, code, a, b, c, s1, s2);
        sessions_ttyw_draw_end(w, &dt);
    }
}

static void tty_out_backend_put(struct sessions_ttyw *w, str bytes, uint32_t width, bool n) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        if (n) {
            w->tty->backend.ops->putn(w->tty->backend.data, &dt, bytes, width);
        } else {
            w->tty->backend.ops->put(w->tty->backend.data, &dt, bytes, width);
        }
        sessions_ttyw_draw_end(w, &dt);
    }
}

static void tty_out_backend_control(struct sessions_ttyw *w, uint8_t ch) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->control(w->tty->backend.data, &dt, ch);
        sessions_ttyw_draw_end(w, &dt);
    }
}

// --- Terminal codes (tty_putcode and its forms) ---------------------------------------------------

void sessions_ttyw_putcode(struct sessions_ttyw *w, enum sessions_term_code code) {
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, -1, -1, -1, nullptr, nullptr);
        return;
    }
    if (w->tty->has_term) {
        sessions_ttyw_puts(w, sessions_term_string(&w->tty->term, code));
    }
}

// A code expanded into a buffer, then sent.
static void tty_out_send_expanded(struct sessions_ttyw *w, struct buf *b) {
    sessions_ttyw_puts(w, buf_str(b));
    buf_drop(b);
}

void sessions_ttyw_putcode_i(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a) {
    if (a < 0) {
        return;
    }
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, a, -1, -1, nullptr, nullptr);
        return;
    }
    if (w->tty->has_term) {
        struct buf b;
        buf_init(&b, w->tty->a);
        sessions_term_string_i(&w->tty->term, code, a, &b);
        tty_out_send_expanded(w, &b);
    }
}

void sessions_ttyw_putcode_ii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b) {
    if (a < 0 || b < 0) {
        return;
    }
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, a, b, -1, nullptr, nullptr);
        return;
    }
    if (w->tty->has_term) {
        struct buf out;
        buf_init(&out, w->tty->a);
        sessions_term_string_ii(&w->tty->term, code, a, b, &out);
        tty_out_send_expanded(w, &out);
    }
}

// The C handed a backend only a and b of three (tty_putcode_iii); so does this.
void sessions_ttyw_putcode_iii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b,
                               int32_t c) {
    if (a < 0 || b < 0 || c < 0) {
        return;
    }
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, a, b, -1, nullptr, nullptr);
        return;
    }
    if (w->tty->has_term) {
        struct buf out;
        buf_init(&out, w->tty->a);
        sessions_term_string_iii(&w->tty->term, code, a, b, c, &out);
        tty_out_send_expanded(w, &out);
    }
}

void sessions_ttyw_putcode_s(struct sessions_ttyw *w, enum sessions_term_code code, str a) {
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, -1, -1, -1, &a, nullptr);
        return;
    }
    if (w->tty->has_term) {
        struct buf out;
        buf_init(&out, w->tty->a);
        sessions_term_string_s(&w->tty->term, code, a, &out);
        tty_out_send_expanded(w, &out);
    }
}

void sessions_ttyw_putcode_ss(struct sessions_ttyw *w, enum sessions_term_code code, str a, str b) {
    if (sessions_ttyw_cells(w)) {
        tty_out_backend_code(w, code, -1, -1, -1, &a, &b);
        return;
    }
    if (w->tty->has_term) {
        struct buf out;
        buf_init(&out, w->tty->a);
        sessions_term_string_ss(&w->tty->term, code, a, b, &out);
        tty_out_send_expanded(w, &out);
    }
}

// Adds bytes to what the terminal is sent (tty_add); none reach a window, and none are kept while
// it is blocked, only counted.
void sessions_ttyw_add(struct sessions_ttyw *w, str bytes) {
    if (sessions_ttyw_cells(w)) {
        sessions_log_debug("%.*s: untyped output dropped: %.*s", (int)w->c->name.len, w->c->name.ptr, (int)bytes.len,
                           bytes.ptr);
        return;
    }
    struct sessions_tty *t = w->tty;
    if ((t->flags & SESSIONS_TTYF_BLOCK) != 0) {
        t->discarded += bytes.len;
        return;
    }
    buf_put(&t->output, bytes);
    t->written += bytes.len;
    sessions_log_debug("%.*s: %.*s", (int)w->c->name.len, w->c->name.ptr, (int)bytes.len, bytes.ptr);
    tty_out_write_log(bytes);
}

void sessions_ttyw_puts(struct sessions_ttyw *w, str bytes) {
    if (bytes.len != 0) {
        sessions_ttyw_add(w, bytes);
    }
}

// One character (tty_putc): line drawing through ACS or UTF-8, the cursor moved as the terminal
// moves it, and on a terminal without am the bottom-right cell never written.
void sessions_ttyw_putc(struct sessions_ttyw *w, uint8_t ch) {
    struct sessions_tty *t = w->tty;
    bool charset = (t->cell.attr & SESSIONS_ATTR_CHARSET) != 0;
    str acs;
    if (sessions_ttyw_cells(w)) {
        if (ch < 0x20 || ch == 0x7f) {
            tty_out_backend_control(w, ch);
        } else if (charset && sessions_acs_get(tty_out_term(w), tty_out_client_utf8(w), ch, &acs)) {
            tty_out_backend_put(w, acs, 1, false);
        } else {
            tty_out_backend_put(w, (str){(const char *)&ch, 1}, 1, false);
        }
        return;
    }

    bool noam = (tty_out_term_flags(w) & SESSIONS_TERM_NOAM) != 0;
    if (noam && ch >= 0x20 && ch != 0x7f && t->cy == t->sy - 1 && t->cx + 1 >= t->sx) {
        return;
    }

    if (charset && sessions_acs_get(tty_out_term(w), tty_out_client_utf8(w), ch, &acs)) {
        sessions_ttyw_add(w, acs);
    } else {
        sessions_ttyw_add(w, (str){(const char *)&ch, 1});
    }

    if (ch >= 0x20 && ch != 0x7f) {
        if (t->cx >= t->sx) {
            t->cx = 1;
            if (t->cy != t->rlower) {
                t->cy++;
            }
            // A terminal without am: force the cursor where it should be after a wrap.
            if (noam) {
                sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CUP, (int32_t)t->cy, (int32_t)t->cx);
            }
        } else {
            t->cx++;
        }
    }
}

// Bytes that make width cells (tty_putn).
void sessions_ttyw_putn(struct sessions_ttyw *w, str bytes, uint32_t width) {
    struct sessions_tty *t = w->tty;
    if (sessions_ttyw_cells(w)) {
        // A line-drawing character goes as the one it draws.
        str acs;
        if (bytes.len == 1 && (t->cell.attr & SESSIONS_ATTR_CHARSET) != 0 &&
            sessions_acs_get(tty_out_term(w), tty_out_client_utf8(w), (uint8_t)bytes.ptr[0], &acs)) {
            tty_out_backend_put(w, acs, 1, false);
            return;
        }
        tty_out_backend_put(w, bytes, width, true);
        return;
    }
    size_t len = bytes.len;
    bool noam = (tty_out_term_flags(w) & SESSIONS_TERM_NOAM) != 0;
    if (noam && t->cy == t->sy - 1 && (size_t)t->cx + len >= t->sx) {
        len = t->sx > (size_t)t->cx + 1 ? t->sx - ((size_t)t->cx + 1) : 0;
    }
    sessions_ttyw_add(w, str_slice(bytes, 0, len));
    if (t->cx + width > t->sx) {
        t->cx = t->cx + width - t->sx;
        if (t->cx <= t->sx) {
            t->cy++;
        } else {
            t->cx = SESSIONS_TTY_UNKNOWN;
            t->cy = SESSIONS_TTY_UNKNOWN;
        }
    } else {
        t->cx += width;
    }
}

// Italics, or standout where the default terminal is screen's (tty_set_italics).
static void tty_out_set_italics(struct sessions_ttyw *w) {
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SITM)) {
        str s = sessions_options_get_string(w->core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                            STR("default-terminal"));
        if (!str_eq(s, STR("screen")) && !str_starts_with(s, STR("screen-"))) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_SITM);
            return;
        }
    }
    sessions_ttyw_putcode(w, SESSIONS_TTYC_SMSO);
}

void sessions_ttyw_set_title(struct sessions_ttyw *w, str title) {
    if (sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->title(w->tty->backend.data, &dt, title);
            sessions_ttyw_draw_end(w, &dt);
        }
        return;
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_TSL) || !sessions_ttyw_has(w, SESSIONS_TTYC_FSL)) {
        return;
    }
    sessions_ttyw_putcode(w, SESSIONS_TTYC_TSL);
    sessions_ttyw_puts(w, title);
    sessions_ttyw_putcode(w, SESSIONS_TTYC_FSL);
}

void sessions_ttyw_set_path(struct sessions_ttyw *w, str path) {
    if (sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->path(w->tty->backend.data, &dt, path);
            sessions_ttyw_draw_end(w, &dt);
        }
        return;
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_SWD) || !sessions_ttyw_has(w, SESSIONS_TTYC_FSL)) {
        return;
    }
    sessions_ttyw_putcode(w, SESSIONS_TTYC_SWD);
    sessions_ttyw_puts(w, path);
    sessions_ttyw_putcode(w, SESSIONS_TTYC_FSL);
}

// The cursor's colour, -1 the default (tty_force_cursor_colour).
void sessions_ttyw_force_cursor_colour(struct sessions_ttyw *w, int32_t c) {
    if (c != -1) {
        c = sessions_colour_force_rgb(c);
    }
    if (c == w->tty->ccolour) {
        return;
    }
    if (c == -1) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CR);
    } else {
        struct buf s;
        buf_init(&s, w->tty->a);
        buf_format(&s, "rgb:%02x/%02x/%02x", (unsigned)((c >> 16) & 0xff), (unsigned)((c >> 8) & 0xff),
                   (unsigned)(c & 0xff));
        sessions_ttyw_putcode_s(w, SESSIONS_TTYC_CS, buf_str(&s));
        buf_drop(&s);
    }
    w->tty->ccolour = c;
}

// Each of a cursor style's DECSCUSR numbers, blinking and steady, where the terminal has Ss;
// else cvvis for blinking.
static void tty_out_styled(struct sessions_ttyw *w, bool blinking, int32_t on, int32_t off) {
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SS)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SS, blinking ? on : off);
    } else if (blinking) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CVVIS);
    }
}

// The cursor's colour and style (tty_update_cursor); the mode with the blinking the screen's
// style gives it.
static uint32_t tty_out_update_cursor(struct sessions_ttyw *w, uint32_t m,
                                      const struct sessions_tty_screen_cursor *s) {
    uint32_t cmode = m;
    if (s != nullptr) {
        sessions_ttyw_force_cursor_colour(w, s->ccolour == -1 ? s->default_ccolour : s->ccolour);
    }

    // Cursor off: invisible.
    if ((cmode & SESSIONS_MODE_CURSOR) == 0) {
        if ((w->tty->mode & SESSIONS_MODE_CURSOR) != 0) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CIVIS);
        }
        return cmode;
    }

    // Blinking, very visible or style changed?
    int32_t cstyle = w->tty->cstyle;
    if (s != nullptr) {
        cstyle = s->cstyle;
        if (cstyle == SESSIONS_SCREEN_CURSOR_DEFAULT) {
            if ((cmode & SESSIONS_MODE_CURSOR_BLINKING_SET) == 0) {
                if ((s->default_mode & SESSIONS_MODE_CURSOR_BLINKING) != 0) {
                    cmode |= SESSIONS_MODE_CURSOR_BLINKING;
                } else {
                    cmode &= ~SESSIONS_MODE_CURSOR_BLINKING;
                }
            }
            cstyle = s->default_cstyle;
        }
    }

    uint32_t changed = cmode ^ w->tty->mode;
    if ((changed & SESSIONS_CURSOR_MODES) == 0 && cstyle == w->tty->cstyle) {
        return cmode;
    }

    // An explicit style by DECSCUSR where supported, else cvvis for blinking; with no style, cvvis
    // if blinking or very visible.
    sessions_ttyw_putcode(w, SESSIONS_TTYC_CNORM);
    bool blinking = (cmode & SESSIONS_MODE_CURSOR_BLINKING) != 0;
    if (cstyle == SESSIONS_SCREEN_CURSOR_BLOCK) {
        tty_out_styled(w, blinking, 1, 2);
    } else if (cstyle == SESSIONS_SCREEN_CURSOR_UNDERLINE) {
        tty_out_styled(w, blinking, 3, 4);
    } else if (cstyle == SESSIONS_SCREEN_CURSOR_BAR) {
        tty_out_styled(w, blinking, 5, 6);
    } else {
        cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT;
        if (w->tty->cstyle != SESSIONS_SCREEN_CURSOR_DEFAULT) {
            if (sessions_ttyw_has(w, SESSIONS_TTYC_SE)) {
                sessions_ttyw_putcode(w, SESSIONS_TTYC_SE);
            } else {
                sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SS, 0);
            }
        }
        if ((cmode & (SESSIONS_MODE_CURSOR_BLINKING | SESSIONS_MODE_CURSOR_VERY_VISIBLE)) != 0) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CVVIS);
        }
    }
    w->tty->cstyle = cstyle;
    return cmode;
}

// Sets the terminal's modes (tty_update_mode): the cursor, and the mouse modes, cleared then
// applied again since terminals track the bits differently.
void sessions_ttyw_update_mode(struct sessions_ttyw *w, uint32_t m, const struct sessions_tty_screen_cursor *s) {
    if ((w->tty->flags & SESSIONS_TTYF_NOCURSOR) != 0) {
        m &= ~SESSIONS_MODE_CURSOR;
    }
    if ((tty_out_update_cursor(w, m, s) & SESSIONS_MODE_CURSOR_BLINKING) != 0) {
        m |= SESSIONS_MODE_CURSOR_BLINKING;
    } else {
        m &= ~SESSIONS_MODE_CURSOR_BLINKING;
    }

    uint32_t changed = m ^ w->tty->mode;
    if (sessions_log_enabled() && changed != 0) {
        sessions_log_debug("%.*s: current mode %#x", (int)w->c->name.len, w->c->name.ptr, w->tty->mode);
        sessions_log_debug("%.*s: setting mode %#x", (int)w->c->name.len, w->c->name.ptr, m);
    }

    if ((changed & SESSIONS_ALL_MOUSE_MODES) != 0 && sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->mouse_mode(w->tty->backend.data, &dt, m);
            sessions_ttyw_draw_end(w, &dt);
        }
    } else if ((changed & SESSIONS_ALL_MOUSE_MODES) != 0 && sessions_ttyw_has(w, SESSIONS_TTYC_KMOUS)) {
        sessions_ttyw_puts(w, STR("\x1b[?1006l\x1b[?1000l\x1b[?1002l\x1b[?1003l"));
        if ((m & SESSIONS_ALL_MOUSE_MODES) != 0) {
            sessions_ttyw_puts(w, STR("\x1b[?1006h"));
        }
        if ((m & SESSIONS_MODE_MOUSE_ALL) != 0) {
            sessions_ttyw_puts(w, STR("\x1b[?1000h\x1b[?1002h\x1b[?1003h"));
        } else if ((m & SESSIONS_MODE_MOUSE_BUTTON) != 0) {
            sessions_ttyw_puts(w, STR("\x1b[?1000h\x1b[?1002h"));
        } else if ((m & SESSIONS_MODE_MOUSE_STANDARD) != 0) {
            sessions_ttyw_puts(w, STR("\x1b[?1000h"));
        }
    }
    w->tty->mode = m;
}

// A code with a count where the terminal has it, else the one-step code n times
// (tty_emulate_repeat).
void sessions_ttyw_emulate_repeat(struct sessions_ttyw *w, enum sessions_term_code code,
                                  enum sessions_term_code code1, uint32_t n) {
    if (sessions_ttyw_has(w, code)) {
        sessions_ttyw_putcode_i(w, code, (int32_t)n);
    } else {
        for (uint32_t i = 0; i < n; i++) {
            sessions_ttyw_putcode(w, code1);
        }
    }
}

// n spaces, in pieces of at most 500 (tty_repeat_space).
void sessions_ttyw_repeat_space(struct sessions_ttyw *w, uint32_t n) {
    char spaces[500];
    for (size_t i = 0; i < sizeof spaces; i++) {
        spaces[i] = ' ';
    }
    while (n > 500) {
        sessions_ttyw_putn(w, (str){spaces, 500}, 500);
        n -= 500;
    }
    if (n != 0) {
        sessions_ttyw_putn(w, (str){spaces, n}, n);
    }
}

// Whether BCE is needed but the terminal hasn't it, so it must be emulated (tty_fake_bce).
bool sessions_ttyw_fake_bce(const struct sessions_ttyw *w, const struct sessions_grid_cell *gc, uint32_t bg) {
    if (w->tty->has_term && sessions_term_flag(&w->tty->term, SESSIONS_TTYC_BCE)) {
        return false;
    }
    return !SESSIONS_COLOUR_DEFAULT((int32_t)bg) || !SESSIONS_COLOUR_DEFAULT(gc->bg);
}

void sessions_ttyw_sync_start(struct sessions_ttyw *w) {
    int32_t f = w->tty->flags;
    if ((f & SESSIONS_TTYF_BLOCK) != 0 || (f & SESSIONS_TTYF_SYNCING) != 0) {
        return;
    }
    w->tty->flags |= SESSIONS_TTYF_SYNCING;
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SYNC)) {
        sessions_log_debug("%.*s sync start", (int)w->c->name.len, w->c->name.ptr);
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SYNC, 1);
    }
}

void sessions_ttyw_sync_end(struct sessions_ttyw *w) {
    int32_t f = w->tty->flags;
    if ((f & SESSIONS_TTYF_BLOCK) != 0 || (f & SESSIONS_TTYF_SYNCING) == 0) {
        return;
    }
    w->tty->flags &= ~SESSIONS_TTYF_SYNCING;
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SYNC)) {
        sessions_log_debug("%.*s sync end", (int)w->c->name.len, w->c->name.ptr);
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SYNC, 2);
    }
}

// Gives a terminal row a line size: DECDWL, DECDHL or DECSWL. A terminal draws every row normal
// size while left and right margins are on, so margins go while any row is double size
// (tty_set_line_size).
void sessions_ttyw_set_line_size(struct sessions_ttyw *w, uint32_t py, int32_t size) {
    struct sessions_tty *t = w->tty;
    if (t->line_sizes == nullptr) {
        if (size == 0) {
            return;
        }
        t->line_sizes_len = t->sy;
        t->line_sizes = ALLOC_ZEROED(t->a, int32_t, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
    }
    if (py >= t->line_sizes_len || t->line_sizes[py] == size) {
        return;
    }

    if (size > 0 && (t->flags & SESSIONS_TTYF_LINESIZED) == 0) {
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_margin_off(w);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_DSMG);
        }
        t->flags |= SESSIONS_TTYF_LINESIZED;
    }

    str s = STR("\x1b#5");
    if (size == SESSIONS_GRID_LINE_DOUBLE_WIDTH) {
        s = STR("\x1b#6");
    } else if (size == SESSIONS_GRID_LINE_DOUBLE_TOP) {
        s = STR("\x1b#3");
    } else if (size == SESSIONS_GRID_LINE_DOUBLE_BOTTOM) {
        s = STR("\x1b#4");
    }
    sessions_ttyw_cursor(w, 0, py);
    if (sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            t->backend.ops->line_size(t->backend.data, &dt, py, size);
            sessions_ttyw_draw_end(w, &dt);
        }
    } else {
        sessions_ttyw_puts(w, s);
    }
    if (t->line_sizes != nullptr && py < t->line_sizes_len) {
        t->line_sizes[py] = size;
    }

    if (size <= 0 && (t->flags & SESSIONS_TTYF_LINESIZED) != 0) {
        for (size_t i = 0; t->line_sizes != nullptr && i < t->line_sizes_len; i++) {
            if (t->line_sizes[i] > 0) {
                return;
            }
        }
        t->flags &= ~SESSIONS_TTYF_LINESIZED;
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_ENMG);
            t->rleft = SESSIONS_TTY_UNKNOWN;
            t->rright = SESSIONS_TTY_UNKNOWN;
        }
    }
}

// --- Region, margins and cursor -----------------------------------------------------------------

void sessions_ttyw_region_off(struct sessions_ttyw *w) {
    sessions_ttyw_region(w, 0, w->tty->sy - 1);
}

// Sets the scroll region (tty_region).
void sessions_ttyw_region(struct sessions_ttyw *w, uint32_t rupper, uint32_t rlower) {
    struct sessions_tty *t = w->tty;
    if (t->rlower == rlower && t->rupper == rupper) {
        return;
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_CSR)) {
        return;
    }
    t->rupper = rupper;
    t->rlower = rlower;
    // Some terminals (PuTTY) don't reset the cursor to 0,0 beyond the last column (their wrap
    // flag stays, so more output feeds a line): move to 0 first.
    if (t->cx >= t->sx) {
        sessions_ttyw_cursor(w, 0, t->cy == SESSIONS_TTY_UNKNOWN ? 0 : t->cy);
    }
    sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CSR, (int32_t)rupper, (int32_t)rlower);
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
}

void sessions_ttyw_margin_off(struct sessions_ttyw *w) {
    sessions_ttyw_margin(w, 0, w->tty->sx - 1);
}

// Sets the left and right margins (tty_margin).
void sessions_ttyw_margin(struct sessions_ttyw *w, uint32_t rleft, uint32_t rright) {
    struct sessions_tty *t = w->tty;
    if (!sessions_tty_use_margin(t)) {
        return;
    }
    if (t->rleft == rleft && t->rright == rright) {
        return;
    }
    sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CSR, (int32_t)t->rupper, (int32_t)t->rlower);
    t->rleft = rleft;
    t->rright = rright;
    if (rleft == 0 && rright == t->sx - 1) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CLMG);
    } else {
        sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CMG, (int32_t)rleft, (int32_t)rright);
    }
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
}

// A move on one row, column only; false when none of the short forms fits.
static bool tty_out_cursor_column(struct sessions_ttyw *w, uint32_t cx, uint32_t thisx, bool use_margin) {
    const struct sessions_tty *t = w->tty;
    if (cx == 0 && (!use_margin || t->rleft == 0)) {
        sessions_ttyw_putc(w, '\r');
        return true;
    }
    if (cx == thisx - 1 && sessions_ttyw_has(w, SESSIONS_TTYC_CUB1)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CUB1);
        return true;
    }
    if (cx == thisx + 1 && sessions_ttyw_has(w, SESSIONS_TTYC_CUF1)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CUF1);
        return true;
    }
    int64_t change = (int64_t)thisx - (int64_t)cx; // +ve left, -ve right
    uint64_t magnitude = change < 0 ? (uint64_t)(-change) : (uint64_t)change;
    if (magnitude > cx && sessions_ttyw_has(w, SESSIONS_TTYC_HPA)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_HPA, (int32_t)cx);
        return true;
    }
    if (change > 0 && sessions_ttyw_has(w, SESSIONS_TTYC_CUB) && !use_margin) {
        if (change == 2 && sessions_ttyw_has(w, SESSIONS_TTYC_CUB1)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CUB1);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CUB1);
            return true;
        }
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_CUB, (int32_t)change);
        return true;
    }
    if (change < 0 && sessions_ttyw_has(w, SESSIONS_TTYC_CUF) && !use_margin) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_CUF, (int32_t)(-change));
        return true;
    }
    return false;
}

// A move in one column, row only; false when none of the short forms fits.
static bool tty_out_cursor_row(struct sessions_ttyw *w, uint32_t cy, uint32_t thisy) {
    const struct sessions_tty *t = w->tty;
    if (thisy != t->rupper && cy == thisy - 1 && sessions_ttyw_has(w, SESSIONS_TTYC_CUU1)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CUU1);
        return true;
    }
    if (thisy != t->rlower && cy == thisy + 1 && sessions_ttyw_has(w, SESSIONS_TTYC_CUD1)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CUD1);
        return true;
    }
    int64_t change = (int64_t)thisy - (int64_t)cy; // +ve up, -ve down
    uint64_t magnitude = change < 0 ? (uint64_t)(-change) : (uint64_t)change;
    // VPA if the change is larger than absolute or would cross the region.
    if (magnitude > cy || (change < 0 && (int64_t)cy - change > (int64_t)t->rlower) ||
        (change > 0 && (int64_t)cy - change < (int64_t)t->rupper)) {
        if (sessions_ttyw_has(w, SESSIONS_TTYC_VPA)) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_VPA, (int32_t)cy);
            return true;
        }
    } else if (change > 0 && sessions_ttyw_has(w, SESSIONS_TTYC_CUU)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_CUU, (int32_t)change);
        return true;
    } else if (change < 0 && sessions_ttyw_has(w, SESSIONS_TTYC_CUD)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_CUD, (int32_t)(-change));
        return true;
    }
    return false;
}

// Moves the cursor as cheaply as the terminal allows (tty_cursor).
void sessions_ttyw_cursor(struct sessions_ttyw *w, uint32_t cx, uint32_t cy) {
    struct sessions_tty *t = w->tty;
    if ((t->flags & SESSIONS_TTYF_BLOCK) != 0) {
        return;
    }

    // A window's cells are placed where they go: only the model moves.
    if (sessions_ttyw_cells(w)) {
        if (cx > t->sx - 1 && !(cx == t->cx && cy == t->cy)) {
            cx = t->sx - 1;
        }
        t->cx = cx;
        t->cy = cy;
        return;
    }

    uint32_t thisx = t->cx;
    uint32_t thisy = t->cy;
    uint32_t sx = t->sx;

    // In the automargin space and wanting to be there: stay. Else force it in range.
    if (cx == thisx && cy == thisy && cx == sx) {
        return;
    }
    if (cx > sx - 1) {
        sessions_log_debug("tty_cursor: x too big %u > %u", cx, sx - 1);
        cx = sx - 1;
    }
    if (cx == thisx && cy == thisy) {
        return;
    }

    bool use_margin = sessions_tty_use_margin(t);
    bool moved = false;
    // At the very end of the line: absolute movement.
    if (thisx <= sx - 1) {
        if (cx == 0 && cy == 0 && sessions_ttyw_has(w, SESSIONS_TTYC_HOME)) {
            // Home.
            sessions_ttyw_putcode(w, SESSIONS_TTYC_HOME);
            moved = true;
        } else if (cx == 0 && cy == thisy + 1 && thisy != t->rlower && (!use_margin || t->rleft == 0)) {
            // Zero on the next line.
            sessions_ttyw_putc(w, '\r');
            sessions_ttyw_putc(w, '\n');
            moved = true;
        } else if (cy == thisy) {
            moved = tty_out_cursor_column(w, cx, thisx, use_margin);
        } else if (cx == thisx) {
            moved = tty_out_cursor_row(w, cy, thisy);
        }
    }
    if (!moved) {
        // Absolute movement.
        sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CUP, (int32_t)cy, (int32_t)cx);
    }
    t->cx = cx;
    t->cy = cy;
}

// --- Attributes and colours ---------------------------------------------------------------------

// The hyperlink of a cell (tty_hyperlink).
static void tty_out_hyperlink(struct sessions_ttyw *w, const struct sessions_grid_cell *gc,
                              const struct sessions_hyperlinks *hl) {
    if (gc->link == w->tty->cell.link) {
        return;
    }
    w->tty->cell.link = gc->link;
    if (hl == nullptr) {
        return;
    }
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, w->tty->a);
    if (gc->link != 0 && sessions_hyperlinks_get(hl, gc->link, &h)) {
        sessions_ttyw_putcode_ss(w, SESSIONS_TTYC_HLS, buf_str(&h.external_id), buf_str(&h.uri));
    } else {
        sessions_ttyw_putcode_ss(w, SESSIONS_TTYC_HLS, STR(""), STR(""));
    }
    sessions_hyperlink_drop(&h);
}

// Resets the terminal's attributes (tty_reset).
void sessions_ttyw_reset(struct sessions_ttyw *w) {
    struct sessions_grid_cell gc = w->tty->cell;
    if (!sessions_grid_cells_equal(&gc, &sessions_grid_default_cell)) {
        if (gc.link != 0) {
            sessions_ttyw_putcode_ss(w, SESSIONS_TTYC_HLS, STR(""), STR(""));
        }
        if ((gc.attr & SESSIONS_ATTR_CHARSET) != 0 && sessions_acs_needed(tty_out_term(w), tty_out_client_utf8(w))) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_RMACS);
        }
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SGR0);
        w->tty->cell = sessions_grid_default_cell;
    }
    w->tty->last_cell = sessions_grid_default_cell;
}

static uint32_t tty_out_colour_count(const struct sessions_ttyw *w) {
    if (!w->tty->has_term) {
        return 0;
    }
    if ((w->tty->term.flags & SESSIONS_TERM_COLOURS256) != 0) {
        return 256;
    }
    return (uint32_t)sessions_term_number(&w->tty->term, SESSIONS_TTYC_COLORS);
}

static int32_t tty_out_palette(const struct sessions_colour_palette *palette, int32_t c) {
    return palette == nullptr ? -1 : sessions_colour_palette_get(palette, c);
}

static int32_t tty_out_find_rgb(int32_t c) {
    return sessions_colour_find_rgb((uint8_t)((c >> 16) & 0xff), (uint8_t)((c >> 8) & 0xff), (uint8_t)(c & 0xff));
}

// The foreground through the palette and down to what the terminal has (tty_check_fg).
static void tty_out_check_fg(const struct sessions_ttyw *w, const struct sessions_colour_palette *palette,
                             struct sessions_grid_cell *gc) {
    // The palette; bright without Nobr uses the bright entry (aixterm colour).
    if ((gc->flags & SESSIONS_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = gc->fg;
        if (c < 8 && (gc->attr & SESSIONS_ATTR_BRIGHT) != 0 && !sessions_ttyw_has(w, SESSIONS_TTYC_NOBR)) {
            c += 90;
        }
        c = tty_out_palette(palette, c);
        if (c != -1) {
            gc->fg = c;
        }
    }

    if ((gc->fg & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        if ((tty_out_term_flags(w) & SESSIONS_TERM_RGBCOLOURS) != 0) {
            return;
        }
        gc->fg = tty_out_find_rgb(gc->fg);
    }

    uint32_t colours = tty_out_colour_count(w);
    if ((gc->fg & SESSIONS_COLOUR_FLAG_256) != 0) {
        if (colours >= 256) {
            return;
        }
        gc->fg = sessions_colour_to_16_of_256(gc->fg);
        if ((gc->fg & 8) == 0) {
            return;
        }
        gc->fg &= 7;
        if (colours >= 16) {
            gc->fg += 90;
        } else if (gc->fg == 0 && gc->bg == 0) {
            // Black on black or white on white is no use: change the foreground.
            gc->fg = 7;
        } else if (gc->fg == 7 && gc->bg == 7) {
            gc->fg = 0;
        }
        return;
    }

    if (gc->fg >= 90 && gc->fg <= 97 && colours < 16) {
        gc->fg -= 90;
        gc->attr |= SESSIONS_ATTR_BRIGHT;
    }
}

// The background likewise (tty_check_bg); bold backgrounds don't exist portably.
static void tty_out_check_bg(const struct sessions_ttyw *w, const struct sessions_colour_palette *palette,
                             struct sessions_grid_cell *gc) {
    if ((gc->flags & SESSIONS_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = tty_out_palette(palette, gc->bg);
        if (c != -1) {
            gc->bg = c;
        }
    }

    if ((gc->bg & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        if ((tty_out_term_flags(w) & SESSIONS_TERM_RGBCOLOURS) != 0) {
            return;
        }
        gc->bg = tty_out_find_rgb(gc->bg);
    }

    uint32_t colours = tty_out_colour_count(w);
    if ((gc->bg & SESSIONS_COLOUR_FLAG_256) != 0) {
        if (colours >= 256) {
            return;
        }
        gc->bg = sessions_colour_to_16_of_256(gc->bg);
        if ((gc->bg & 8) == 0) {
            return;
        }
        gc->bg &= 7;
        if (colours >= 16) {
            gc->bg += 90;
        }
        return;
    }

    if (gc->bg >= 90 && gc->bg <= 97 && colours < 16) {
        gc->bg -= 90;
    }
}

// The underline colour (tty_check_us): RGB only where the terminal has no Setulc1.
static void tty_out_check_us(const struct sessions_ttyw *w, const struct sessions_colour_palette *palette,
                             struct sessions_grid_cell *gc) {
    if ((gc->flags & SESSIONS_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = tty_out_palette(palette, gc->us);
        if (c != -1) {
            gc->us = c;
        }
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_SETULC1)) {
        int32_t c = sessions_colour_force_rgb(gc->us);
        gc->us = c == -1 ? 8 : c;
    }
}

// A 256-colour or RGB colour; false for neither (tty_try_colour).
static bool tty_out_try_colour(struct sessions_ttyw *w, int32_t colour, bool fg) {
    if ((colour & SESSIONS_COLOUR_FLAG_256) != 0) {
        if (fg && sessions_ttyw_has(w, SESSIONS_TTYC_SETAF)) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAF, colour & 0xff);
        } else if (sessions_ttyw_has(w, SESSIONS_TTYC_SETAB)) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAB, colour & 0xff);
        }
        return true;
    }
    if ((colour & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        int32_t r = (colour >> 16) & 0xff;
        int32_t g = (colour >> 8) & 0xff;
        int32_t b = colour & 0xff;
        if (fg && sessions_ttyw_has(w, SESSIONS_TTYC_SETRGBF)) {
            sessions_ttyw_putcode_iii(w, SESSIONS_TTYC_SETRGBF, r, g, b);
        } else if (sessions_ttyw_has(w, SESSIONS_TTYC_SETRGBB)) {
            sessions_ttyw_putcode_iii(w, SESSIONS_TTYC_SETRGBB, r, g, b);
        }
        return true;
    }
    return false;
}

// An SGR of one number.
static void tty_out_sgr(struct sessions_ttyw *w, int32_t n) {
    struct buf b;
    buf_init(&b, w->tty->a);
    buf_format(&b, "\x1b[%dm", n);
    sessions_ttyw_puts(w, buf_str(&b));
    buf_drop(&b);
}

static void tty_out_colours_fg(struct sessions_ttyw *w, const struct sessions_grid_cell *gc) {
    // From an aixterm bright colour to another: reset, as some terminals don't clear it.
    const struct sessions_grid_cell *tc = &w->tty->cell;
    if (tc->fg >= 90 && tc->bg <= 97 && (gc->fg < 90 || gc->fg > 97)) {
        sessions_ttyw_reset(w);
    }
    if ((gc->fg & SESSIONS_COLOUR_FLAG_RGB) != 0 || (gc->fg & SESSIONS_COLOUR_FLAG_256) != 0) {
        if (tty_out_try_colour(w, gc->fg, true)) {
            w->tty->cell.fg = gc->fg;
        }
        return;
    }
    if (gc->fg >= 90 && gc->fg <= 97) {
        if ((tty_out_term_flags(w) & SESSIONS_TERM_COLOURS256) != 0) {
            tty_out_sgr(w, gc->fg);
        } else {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAF, gc->fg - 90 + 8);
        }
    } else {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAF, gc->fg);
    }
    w->tty->cell.fg = gc->fg;
}

static void tty_out_colours_bg(struct sessions_ttyw *w, const struct sessions_grid_cell *gc) {
    if ((gc->bg & SESSIONS_COLOUR_FLAG_RGB) != 0 || (gc->bg & SESSIONS_COLOUR_FLAG_256) != 0) {
        if (tty_out_try_colour(w, gc->bg, false)) {
            w->tty->cell.bg = gc->bg;
        }
        return;
    }
    if (gc->bg >= 90 && gc->bg <= 97) {
        if ((tty_out_term_flags(w) & SESSIONS_TERM_COLOURS256) != 0) {
            tty_out_sgr(w, gc->bg + 10);
        } else {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAB, gc->bg - 90 + 8);
        }
    } else {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAB, gc->bg);
    }
    w->tty->cell.bg = gc->bg;
}

static void tty_out_colours_us(struct sessions_ttyw *w, const struct sessions_grid_cell *gc) {
    if (SESSIONS_COLOUR_DEFAULT(gc->us)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_OL);
        w->tty->cell.us = gc->us;
        return;
    }
    // Not RGB: Setulc1, converting aixterm colours.
    if ((gc->us & SESSIONS_COLOUR_FLAG_RGB) == 0) {
        int32_t c = gc->us;
        if ((c & SESSIONS_COLOUR_FLAG_256) == 0 && c >= 90 && c <= 97) {
            c -= 82;
        }
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETULC1, c & ~SESSIONS_COLOUR_FLAG_256);
        return;
    }
    // Setulc and setal take ncurses' one-argument direct colour.
    int32_t c = 65536 * ((gc->us >> 16) & 0xff) + 256 * ((gc->us >> 8) & 0xff) + (gc->us & 0xff);
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SETULC)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETULC, c);
    } else if (sessions_ttyw_has(w, SESSIONS_TTYC_SETAL) && sessions_ttyw_has(w, SESSIONS_TTYC_RGB)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SETAL, c);
    }
    w->tty->cell.us = gc->us;
}

// The colours of an already checked cell (tty_colours).
static void tty_out_colours(struct sessions_ttyw *w, const struct sessions_grid_cell *gc) {
    struct sessions_grid_cell *tc = &w->tty->cell;
    if (gc->fg == tc->fg && gc->bg == tc->bg && gc->us == tc->us) {
        return;
    }

    // A default colour: without AX sgr0 (both to default), else each as needed.
    if (SESSIONS_COLOUR_DEFAULT(gc->fg) || SESSIONS_COLOUR_DEFAULT(gc->bg)) {
        bool ax = w->tty->has_term && sessions_term_flag(&w->tty->term, SESSIONS_TTYC_AX);
        if (!ax) {
            sessions_ttyw_reset(w);
        } else {
            if (SESSIONS_COLOUR_DEFAULT(gc->fg) && !SESSIONS_COLOUR_DEFAULT(tc->fg)) {
                sessions_ttyw_puts(w, STR("\x1b[39m"));
                tc->fg = gc->fg;
            }
            if (SESSIONS_COLOUR_DEFAULT(gc->bg) && !SESSIONS_COLOUR_DEFAULT(tc->bg)) {
                sessions_ttyw_puts(w, STR("\x1b[49m"));
                tc->bg = gc->bg;
            }
        }
    }

    if (!SESSIONS_COLOUR_DEFAULT(gc->fg) && gc->fg != tc->fg) {
        tty_out_colours_fg(w, gc);
    }
    // After the foreground, which can reset.
    if (!SESSIONS_COLOUR_DEFAULT(gc->bg) && gc->bg != tc->bg) {
        tty_out_colours_bg(w, gc);
    }
    if (gc->us != tc->us) {
        tty_out_colours_us(w, gc);
    }
}

// A window takes the resolved look with each run of cells.
static void tty_out_attributes_cells(struct sessions_ttyw *w, struct sessions_grid_cell *gc2,
                                     const struct sessions_colour_palette *palette,
                                     const struct sessions_hyperlinks *hl) {
    tty_out_check_fg(w, palette, gc2);
    tty_out_check_bg(w, palette, gc2);
    tty_out_check_us(w, palette, gc2);
    struct sessions_hyperlink link;
    sessions_hyperlink_init(&link, w->tty->a);
    bool has_link = gc2->link != 0 && hl != nullptr && sessions_hyperlinks_get(hl, gc2->link, &link);
    struct sessions_draw_pen pen = {
        .attr = gc2->attr,
        .fg = gc2->fg,
        .bg = gc2->bg,
        .us = gc2->us,
        .has_link = has_link,
        .link_uri = buf_str(&link.uri),
        .link_id = buf_str(&link.external_id),
    };
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->attributes(w->tty->backend.data, &dt, &pen);
        sessions_ttyw_draw_end(w, &dt);
    }
    sessions_hyperlink_drop(&link);
    w->tty->cell = *gc2;
    w->tty->last_cell = *gc2;
}

// A cell's attributes and colours (tty_attributes), after its defaults and the palette.
void sessions_ttyw_attributes(struct sessions_ttyw *w, const struct sessions_grid_cell *gc,
                              const struct sessions_grid_cell *defaults, const struct sessions_colour_palette *palette,
                              const struct sessions_hyperlinks *hl) {
    struct sessions_grid_cell gc2 = *gc;
    if ((gc->flags & SESSIONS_GRID_FLAG_NOPALETTE) == 0) {
        if (gc2.fg == 8) {
            gc2.fg = defaults->fg;
        }
        if (gc2.bg == 8) {
            gc2.bg = defaults->bg;
        }
    }

    if (sessions_ttyw_cells(w)) {
        tty_out_attributes_cells(w, &gc2, palette, hl);
        return;
    }

    // The same as the last: nothing.
    const struct sessions_grid_cell *l = &w->tty->last_cell;
    if (gc2.attr == l->attr && gc2.fg == l->fg && gc2.bg == l->bg && gc2.us == l->us && gc2.link == l->link) {
        return;
    }

    // No setab: reverse as a best effort for a non-default background.
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_SETAB)) {
        if ((gc2.attr & SESSIONS_ATTR_REVERSE) != 0) {
            if (gc2.fg != 7 && !SESSIONS_COLOUR_DEFAULT(gc2.fg)) {
                gc2.attr &= (uint16_t)~SESSIONS_ATTR_REVERSE;
            }
        } else if (gc2.bg != 0 && !SESSIONS_COLOUR_DEFAULT(gc2.bg)) {
            gc2.attr |= SESSIONS_ATTR_REVERSE;
        }
    }

    tty_out_check_fg(w, palette, &gc2);
    tty_out_check_bg(w, palette, &gc2);
    tty_out_check_us(w, palette, &gc2);

    // Bits cleared, or the underline colour now default: reset everything.
    const struct sessions_grid_cell *tc = &w->tty->cell;
    if ((tc->attr & ~gc2.attr) != 0 || (tc->us != gc2.us && gc2.us == 0)) {
        sessions_ttyw_reset(w);
    }

    // The colours: may reset (so they come next) and may add attributes.
    tty_out_colours(w, &gc2);

    uint32_t changed = gc2.attr & ~w->tty->cell.attr;
    w->tty->cell.attr = gc2.attr;

    if ((changed & SESSIONS_ATTR_BRIGHT) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_BOLD);
    }
    if ((changed & SESSIONS_ATTR_DIM) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_DIM);
    }
    if ((changed & SESSIONS_ATTR_ITALICS) != 0) {
        tty_out_set_italics(w);
    }
    if ((changed & SESSIONS_ATTR_ALL_UNDERSCORE) != 0) {
        if ((changed & SESSIONS_ATTR_UNDERSCORE) != 0) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_SMUL);
        } else if ((changed & SESSIONS_ATTR_UNDERSCORE_2) != 0) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SMULX, 2);
        } else if ((changed & SESSIONS_ATTR_UNDERSCORE_3) != 0) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SMULX, 3);
        } else if ((changed & SESSIONS_ATTR_UNDERSCORE_4) != 0) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SMULX, 4);
        } else if ((changed & SESSIONS_ATTR_UNDERSCORE_5) != 0) {
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SMULX, 5);
        }
    }
    if ((changed & SESSIONS_ATTR_BLINK) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_BLINK);
    }
    if ((changed & SESSIONS_ATTR_REVERSE) != 0) {
        if (sessions_ttyw_has(w, SESSIONS_TTYC_REV)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_REV);
        } else if (sessions_ttyw_has(w, SESSIONS_TTYC_SMSO)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_SMSO);
        }
    }
    if ((changed & SESSIONS_ATTR_HIDDEN) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_INVIS);
    }
    if ((changed & SESSIONS_ATTR_STRIKETHROUGH) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SMXX);
    }
    if ((changed & SESSIONS_ATTR_OVERLINE) != 0) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SMOL);
    }
    if ((changed & SESSIONS_ATTR_CHARSET) != 0 && sessions_acs_needed(tty_out_term(w), tty_out_client_utf8(w))) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SMACS);
    }

    tty_out_hyperlink(w, gc, hl);
    w->tty->last_cell = gc2;
}

// The default attributes with background bg (tty_default_attributes).
void sessions_ttyw_default_attributes(struct sessions_ttyw *w, const struct sessions_grid_cell *defaults,
                                      const struct sessions_colour_palette *palette, uint32_t bg,
                                      const struct sessions_hyperlinks *hl) {
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.bg = (int32_t)bg;
    sessions_ttyw_attributes(w, &gc, defaults, palette, hl);
}

// A cell as this terminal can show it (tty_check_codeset): a non-UTF-8 client gets line drawing as
// ACS and anything else wide as underscores.
struct sessions_grid_cell sessions_ttyw_check_codeset(const struct sessions_ttyw *w,
                                                      const struct sessions_grid_cell *gc) {
    if (gc->data.size == 1 && gc->data.data[0] < 0x7f) {
        return *gc;
    }
    if ((gc->flags & SESSIONS_GRID_FLAG_TAB) != 0) {
        return *gc;
    }
    if (tty_out_client_utf8(w)) {
        return *gc;
    }
    struct sessions_grid_cell out = *gc;
    uint8_t key;
    if (sessions_acs_reverse_get(sessions_utf8_bytes(&gc->data), &key)) {
        out.data = sessions_utf8_one(key);
        out.attr |= SESSIONS_ATTR_CHARSET;
        return out;
    }
    size_t size = gc->data.width < SESSIONS_UTF8_SIZE ? gc->data.width : SESSIONS_UTF8_SIZE;
    out.data.size = (uint8_t)size;
    for (size_t i = 0; i < size; i++) {
        out.data.data[i] = '_';
    }
    return out;
}

// The parts of nx cells at px,py an overlay leaves visible (tty_check_overlay_range).
void sessions_ttyw_check_overlay_range(struct sessions_ttyw *w, uint32_t px, uint32_t py, uint32_t nx,
                                       struct sessions_visible_ranges *out) {
    out->count = 0;
    struct sessions_overlay *o = w->c->overlay;
    if (o == nullptr || o->ops->check == nullptr) {
        sessions_visible_ranges_push(out, px, nx);
        return;
    }
    w->c->overlay = nullptr;
    o->ops->check(w->core, w->id, o->data, px, py, nx, out);
    w->c->overlay = o;
}

// Whether one cell is visible past an overlay (tty_check_overlay).
bool sessions_ttyw_check_overlay(struct sessions_ttyw *w, uint32_t px, uint32_t py) {
    struct sessions_visible_ranges r;
    sessions_ttyw_check_overlay_range(w, px, py, 1, &r);
    for (size_t i = 0; i < r.count; i++) {
        if (r.ranges[i].nx != 0) {
            return true;
        }
    }
    return false;
}

// Writes one cell (tty_cell).
void sessions_ttyw_cell(struct sessions_ttyw *w, const struct sessions_grid_cell *gc,
                        const struct sessions_grid_cell *defaults, const struct sessions_colour_palette *palette,
                        const struct sessions_hyperlinks *hl) {
    const struct sessions_tty *t = w->tty;
    // Skip the last character if the terminal is stupid.
    if ((tty_out_term_flags(w) & SESSIONS_TERM_NOAM) != 0 && t->cy == t->sy - 1 && t->cx == t->sx - 1) {
        return;
    }
    if ((gc->flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        return;
    }
    // A placeholder is blank to the terminal; its image cell goes over it.
    struct sessions_grid_cell blank;
    struct sessions_image_placeholder ph;
    if (sessions_image_placeholder_cell(gc, &ph)) {
        blank = sessions_image_placeholder_blank(gc);
        gc = &blank;
    }

    struct sessions_grid_cell gcp = sessions_ttyw_check_codeset(w, gc);
    sessions_ttyw_attributes(w, &gcp, defaults, palette, hl);

    // One byte goes through putc for ACS.
    if (gcp.data.size == 1) {
        uint8_t ch = gcp.data.data[0];
        if (ch < 0x20 || ch == 0x7f) {
            return;
        }
        sessions_ttyw_putc(w, ch);
        return;
    }
    sessions_ttyw_putn(w, sessions_utf8_bytes(&gcp.data), gcp.data.width);
}

// Resets the model: nothing is known of the terminal, and a started one is put in a known state
// (tty_invalidate).
void sessions_ttyw_invalidate(struct sessions_ttyw *w) {
    struct sessions_tty *t = w->tty;
    t->cell = sessions_grid_default_cell;
    t->last_cell = sessions_grid_default_cell;
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
    t->rupper = SESSIONS_TTY_UNKNOWN;
    t->rleft = SESSIONS_TTY_UNKNOWN;
    t->rlower = SESSIONS_TTY_UNKNOWN;
    t->rright = SESSIONS_TTY_UNKNOWN;
    if ((t->flags & SESSIONS_TTYF_STARTED) != 0) {
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_ENMG);
        }
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SGR0);
        t->mode = SESSIONS_ALL_MODES;
        sessions_ttyw_update_mode(w, SESSIONS_MODE_CURSOR, nullptr);
        sessions_ttyw_cursor(w, 0, 0);
        sessions_ttyw_region_off(w);
        sessions_ttyw_margin_off(w);
    } else {
        t->mode = SESSIONS_MODE_CURSOR;
    }
}

// Sends a selection to the terminal's clipboard (tty_set_selection).
void sessions_ttyw_set_selection(struct sessions_ttyw *w, str flags, str bytes) {
    if ((w->tty->flags & SESSIONS_TTYF_STARTED) == 0) {
        return;
    }
    if (sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->selection(w->tty->backend.data, &dt, flags, bytes);
            sessions_ttyw_draw_end(w, &dt);
        }
        return;
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_MS)) {
        return;
    }
    struct buf encoded;
    buf_init(&encoded, w->tty->a);
    sessions_base64_encode(bytes, &encoded);
    w->tty->flags |= SESSIONS_TTYF_NOBLOCK;
    sessions_ttyw_putcode_ss(w, SESSIONS_TTYC_MS, flags, buf_str(&encoded));
    buf_drop(&encoded);
}

struct sessions_tty_screen_cursor sessions_tty_screen_cursor(const struct sessions_screen *s) {
    return (struct sessions_tty_screen_cursor){
        .ccolour = s->ccolour,
        .default_ccolour = s->default_ccolour,
        .cstyle = s->cstyle,
        .default_cstyle = s->default_cstyle,
        .default_mode = s->default_mode,
    };
}
