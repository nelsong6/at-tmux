// pane: capture, clear-history, send-keys, send-prefix, pipe, copy-mode, clock, display, adopt,
// export. The rest of the pane commands are commands_pane.c's.
//
// Stated differences from the C (nothing reads them):
// - `pane pipe` is not ported: it fails, saying so. It has no caller outside sessions, and -O
//   has been broken in at-tmux since TMUX-13 with nobody needing it (ORD-385, ORD-253).
// - display-panes' template is a typed action: `handler <name>` runs a compiled handler, anything
//   else `pane select` (a built-in never sends command text).
// - display-panes clips a pane whose end is out of view to what is left of the view (the C took
//   it from the pane's size, which wrapped round), and counts the space before a letter even with
//   none ("1 ").
// - display-panes reads its keys with the platform's modifier mask.
//
// From tmux's cmd-capture-pane.c:
// Copyright (c) 2009 Jonathan Alvarado <radobobo@users.sourceforge.net>
// From tmux's cmd-send-keys.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-pipe-pane.c and cmd-display-panes.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-copy-mode.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/client_input.h"
#include "vt/colour.h"
#include "sessions/copy.h"
#include "sessions/core.h"
#include "sessions/file.h"
#include "vt/grid.h"
#include "sessions/ids.h"
#include "sessions/input.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/utf8.h"

#include "platform/file.h"
#include "platform/pty.h"

static struct sessions_place pane_io_place(enum sessions_place_kind kind, uint32_t id) {
    return (struct sessions_place){.kind = kind, .id = id};
}

// --- pane capture -------------------------------------------------------------------------------------

// capture-pane's arguments.
struct pane_io_capture {
    struct sessions_capture_lines lines;
    bool alternate;
    bool quiet;
    bool mode_screen;
    bool join;
    bool sequences;
    bool escape;
    bool trim_trailing;
    bool keep_spaces;
    bool pending;
    bool has_buffer;
    str buffer;
    bool print;
};

void sessions_capture_pending(str pending, bool escape, struct buf *out) {
    if (!escape) {
        buf_put(out, pending);
        return;
    }
    for (size_t i = 0; i < pending.len; i++) {
        uint8_t b = (uint8_t)pending.ptr[i];
        // The C compared a (signed) char: bytes from 0x80 are below ' ' there.
        if (b >= ' ' && b < 0x80 && b != '\\') {
            buf_put_byte(out, pending.ptr[i]);
        } else {
            static const char octal_digits[] = "01234567";
            buf_put_byte(out, '\\');
            buf_put_byte(out, octal_digits[(b >> 6) & 7]);
            buf_put_byte(out, octal_digits[(b >> 3) & 7]);
            buf_put_byte(out, octal_digits[b & 7]);
        }
    }
}

// One end of the range: all of it, else the line (from the history's end, negative counting back
// into it), never past the last line.
static uint32_t pane_io_capture_line(bool has, int32_t n, bool all, uint32_t all_at, uint32_t fallback,
                                     uint32_t hsize, uint32_t last) {
    if (all) {
        return all_at;
    }
    uint32_t v;
    if (!has) {
        v = fallback;
    } else if (n < 0 && (uint32_t)(-(int64_t)n) > hsize) {
        v = 0;
    } else {
        v = (uint32_t)((int64_t)hsize + n);
    }
    return v < last ? v : last;
}

void sessions_capture_range(const struct sessions_capture_lines *l, uint32_t hsize, uint32_t sy, uint32_t *top,
                            uint32_t *bottom) {
    uint32_t last = hsize + sy - 1;
    uint32_t t = pane_io_capture_line(l->has_start, l->start, l->start_all, 0, hsize, hsize, last);
    uint32_t b = pane_io_capture_line(l->has_end, l->end, l->end_all, last, last, hsize, last);
    if (b < t) {
        *top = b;
        *bottom = t;
    } else {
        *top = t;
        *bottom = b;
    }
}

// cmd_capture_pane_history: the lines, each ending in a newline unless -J joins it to the next;
// false after an error (the item told).
static bool pane_io_capture_history(const struct sessions_core *core, struct sessions_item *item,
                                    const struct pane_io_capture *a, uint32_t wp, struct buf *out) {
    const struct sessions_pane *pane = sessions_core_pane(core, wp);
    if (pane == nullptr) {
        return false;
    }
    uint32_t sx = pane->base.grid.sx;
    const struct vt_screen *s = &pane->base;
    const struct vt_grid *gd = &pane->base.grid;
    if (a->alternate) {
        if (pane->base.saved_grid == nullptr) {
            if (!a->quiet) {
                sessions_item_error(item, STR("no alternate screen"));
                return false;
            }
            return true;
        }
        gd = pane->base.saved_grid;
    } else if (a->mode_screen && pane->nmodes != 0) {
        const struct vt_screen *ms = sessions_mode_screen(pane->modes[0]);
        if (ms != nullptr) {
            s = ms;
            gd = &ms->grid;
        }
    }

    uint32_t top;
    uint32_t bottom;
    sessions_capture_range(&a->lines, gd->hsize, gd->sy, &top, &bottom);

    int flags = 0;
    if (a->sequences) {
        flags |= VT_GRID_STRING_WITH_SEQUENCES;
    }
    if (a->escape) {
        flags |= VT_GRID_STRING_ESCAPE_SEQUENCES;
    }
    if (!a->join && !a->trim_trailing) {
        flags |= VT_GRID_STRING_EMPTY_CELLS;
    }
    if (!a->join && !a->keep_spaces) {
        flags |= VT_GRID_STRING_TRIM_SPACES;
    }

    struct vt_grid_last_cell last = {0};
    for (uint32_t i = top; i <= bottom; i++) {
        vt_grid_string_cells(gd, 0, i, sx, &last, flags, s->hyperlinks, out);
        const struct vt_grid_line *gl = vt_grid_peek_line(gd, i);
        bool wrapped = gl != nullptr && (gl->flags & VT_GRID_LINE_WRAPPED) != 0;
        if (!a->join || !wrapped) {
            buf_put_byte(out, '\n');
        }
    }
    return true;
}

// Where the captured lines go: a tool's answer (unless they go to a buffer), the client's output,
// or a paste buffer.
static enum sessions_cmd_result pane_io_capture_out(struct sessions_core *core, struct sessions_item *item,
                                                    const struct pane_io_capture *a, struct buf *buf) {
    if (!a->has_buffer && sessions_item_answer_wanted(item)) {
        sessions_item_answer(item, sessions_answer_captured(core->a, buf_str(buf)));
        return SESSIONS_CMD_NORMAL;
    }
    if (!a->has_buffer && a->print) {
        if (buf->len != 0 && buf->ptr[buf->len - 1] == '\n') {
            buf->len--;
        }
        if (sessions_item_printed_wanted(item)) {
            sessions_item_print(item, buf_str(buf));
            return SESSIONS_CMD_NORMAL;
        }
        buf_put_byte(buf, '\n');
        const uint32_t *c = item->has_client ? &item->client : nullptr;
        if (!sessions_file_can_print(core, c)) {
            sessions_item_error(item, STR("can't write to client"));
            return SESSIONS_CMD_ERROR;
        }
        sessions_file_print(core, c, buf_str(buf));
        return SESSIONS_CMD_NORMAL;
    }
    struct error err;
    if (sessions_paste_set(core, buf_str(buf), a->has_buffer ? &a->buffer : nullptr, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_io_capture(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_capture *r = lang_request_get_pane_capture(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneCapture request"));
        return SESSIONS_CMD_ERROR;
    }
    struct pane_io_capture a = {
        .lines = {.has_start = r->has_start_line,
                  .start = r->start_line,
                  .has_end = r->has_end_line,
                  .end = r->end_line},
        .alternate = r->alternate,
        .quiet = r->quiet,
        .mode_screen = r->mode_screen,
        .join = r->join,
        .sequences = r->form == lang_capture_cells,
        .escape = r->escape_nonprintable,
        .trim_trailing = r->trim_trailing,
        .keep_spaces = r->keep_trailing_spaces,
        .pending = r->pending_only,
        .has_buffer = r->has_buffer,
        .buffer = r->buffer,
        // A tool's capture is answered; a person's -p is printed by the command role from that
        // answer.
        .print = true,
    };
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf buf;
    buf_init(&buf, core->a);
    if (a.pending) {
        const struct sessions_pane *pane = sessions_core_pane(core, at.p);
        if (pane != nullptr && pane->input != nullptr) {
            sessions_capture_pending(vt_input_pending(pane->input), a.escape, &buf);
        }
    } else if (!pane_io_capture_history(core, item, &a, at.p, &buf)) {
        buf_drop(&buf);
        return SESSIONS_CMD_ERROR;
    }
    enum sessions_cmd_result result = pane_io_capture_out(core, item, &a, &buf);
    buf_drop(&buf);
    return result;
}

static enum sessions_cmd_result pane_io_clear_history(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_clear_history *r = lang_request_get_pane_clear_history(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneClearHistory request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    sessions_pane_reset_mode_all(core, at.p);
    struct sessions_pane *pane = sessions_core_pane(core, at.p);
    if (pane != nullptr) {
        vt_grid_clear_history(&pane->base.grid);
        if (r->hyperlinks) {
            vt_screen_reset_hyperlinks(&pane->base);
        }
    }
    return SESSIONS_CMD_NORMAL;
}

// --- pane send-keys, send-prefix ----------------------------------------------------------------------

// send-keys' arguments.
struct pane_io_send {
    bool hex;
    bool as_client_key;
    bool literal;
};

// The bindings a mode's keys ran, in the order sent: the C dispatched each after the one before
// (its `after`), so they run in that order once the command ends. Copies, since a binding is good
// only until its table changes.
struct pane_io_bound {
    struct sessions_binding *items;
    size_t len;
    size_t cap;
};

static void pane_io_bound_push(struct allocator *a, struct pane_io_bound *l, const struct sessions_binding *b) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 4 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC_ZEROED(a, struct sessions_binding, cap)
                               : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    struct sessions_binding *to = &l->items[l->len++];
    *to = (struct sessions_binding){.key = b->key, .repeat = b->repeat};
    sessions_action_clone(a, &to->action, &b->action);
}

// Runs the collected bindings after the item, in the order sent (key_bindings_dispatch with the
// target; each inserted right after the item, so the last goes in first), then drops them.
static void pane_io_dispatch_bound(struct sessions_core *core, const struct sessions_item *item, const uint32_t *tc,
                                   struct pane_io_bound *bound) {
    struct sessions_found target = item->target;
    for (size_t i = bound->len; i > 0; i--) {
        sessions_key_bindings_dispatch(core, &bound->items[i - 1], item, tc, nullptr, &target, false);
    }
    for (size_t i = 0; i < bound->len; i++) {
        sessions_action_drop(core->a, &bound->items[i].action);
    }
    if (bound->cap != 0) {
        ALLOC_DROP(core->a, bound->items, bound->cap);
    }
    *bound = (struct pane_io_bound){0};
}

// cmd_send_keys_inject_key: false when the key went nowhere (the C's NULL). A key a mode's table
// binds is kept to run after the command.
static bool pane_io_inject_key(struct sessions_core *core, struct pane_io_bound *bound, const struct pane_io_send *a,
                               const struct sessions_at *at, const uint32_t *tc, platform_key_code key) {
    if (a->as_client_key) {
        if (tc != nullptr) {
            struct sessions_client_key event = {.key = key | PLATFORM_KEYC_SENT};
            buf_init(&event.buf, core->a);
            (void)sessions_input_handle_key(core, *tc, &event);
        }
        return true;
    }
    struct buf table;
    buf_init(&table, core->a);
    if (!sessions_pane_mode_key_table(core, at->p, &table)) {
        buf_drop(&table);
        return sessions_pane_key(core, at->p, tc, &at->s, &at->idx, key, nullptr) == status_ok;
    }
    const struct sessions_binding *b =
        sessions_key_bindings_get(core, buf_str(&table), key & ~PLATFORM_KEYC_MASK_FLAGS);
    if (b != nullptr) {
        pane_io_bound_push(core->a, bound, b);
    }
    buf_drop(&table);
    return true;
}

// strtol base 16 as send-keys -H read it: an optional sign and 0x, hex digits and nothing after;
// false past 0xff.
static bool pane_io_hex_byte(str s, uint32_t *out) {
    size_t i = 0;
    if (i < s.len && s.ptr[i] == '+') {
        i++;
    }
    if (i + 1 < s.len && s.ptr[i] == '0' && (s.ptr[i + 1] == 'x' || s.ptr[i + 1] == 'X')) {
        i += 2;
    }
    if (i == s.len) {
        return false;
    }
    uint32_t n = 0;
    for (; i < s.len; i++) {
        char ch = s.ptr[i];
        uint32_t d;
        if (ch >= '0' && ch <= '9') {
            d = (uint32_t)(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            d = (uint32_t)(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            d = (uint32_t)(ch - 'A' + 10);
        } else {
            return false;
        }
        n = n * 16 + d;
        if (n > 0xff) {
            return false;
        }
    }
    *out = n;
    return true;
}

// cmd_send_keys_inject_string: a key by its name, or the text as keys, one per character (itself
// up to 0x7f, else its Unicode key).
static void pane_io_inject_string(struct sessions_core *core, struct pane_io_bound *bound,
                                  const struct pane_io_send *a, const struct sessions_at *at, const uint32_t *tc,
                                  str s) {
    if (a->hex) {
        uint32_t n;
        if (pane_io_hex_byte(s, &n)) {
            (void)pane_io_inject_key(core, bound, a, at, tc, PLATFORM_KEYC_LITERAL | n);
        }
        return;
    }
    if (!a->literal) {
        platform_key_code key = sessions_key_lookup_string(s);
        if (key != PLATFORM_KEYC_NONE && key != PLATFORM_KEYC_UNKNOWN &&
            pane_io_inject_key(core, bound, a, at, tc, key)) {
            return;
        }
    }
    struct vt_utf8_data ud;
    bool more = false;
    for (size_t i = 0; i < s.len; i++) {
        uint8_t b = (uint8_t)s.ptr[i];
        if (more) {
            enum vt_utf8_state st = vt_utf8_append(&ud, b);
            if (st == VT_UTF8_MORE) {
                continue;
            }
            more = false;
            uint32_t cp;
            if (st == VT_UTF8_DONE && vt_utf8_codepoint(&ud, &cp)) {
                (void)pane_io_inject_key(core, bound, a, at, tc, sessions_key_unicode(cp));
            }
            continue;
        }
        if (b <= 0x7f) {
            (void)pane_io_inject_key(core, bound, a, at, tc, b);
        } else if (vt_utf8_open(&ud, b) == VT_UTF8_MORE) {
            more = true;
        }
    }
}

// A command run in the pane's mode (send-keys -X), the mode in place while it runs; one that
// leaves is reset (window_pane_reset_mode). NOT_IN_MODE if the pane has no mode or its mode takes
// none.
static enum sessions_mode_action pane_io_mode_command(struct sessions_core *core, uint32_t pane,
                                                      const struct sessions_mode_command *cmd) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0 || p->modes[0]->ops->command == nullptr) {
        return SESSIONS_MODE_NOT_IN_MODE;
    }
    struct sessions_mode *mode = p->modes[0];
    enum sessions_mode_action action = mode->ops->command(core, mode, cmd);
    if (action == SESSIONS_MODE_LEAVE) {
        sessions_pane_reset_mode(core, pane);
    }
    return action;
}

// -X, -M and -R, which send no keys of their own; DONE when the command has finished, else the
// keys are sent.
enum pane_io_send_step : uint8_t {
    PANE_IO_SEND_ON,
    PANE_IO_SEND_DONE,
    PANE_IO_SEND_ERROR,
};

static enum pane_io_send_step pane_io_send_special(struct sessions_core *core, struct sessions_item *item,
                                                   const struct lang_pane_send_keys *r, const struct sessions_at *at,
                                                   const uint32_t *tc) {
    const struct sessions_mouse *mouse = item->has_event && item->event.has_mouse ? &item->event.mouse : nullptr;
    const struct sessions_pane *pane = sessions_core_pane(core, at->p);
    bool has_mode = pane != nullptr && pane->nmodes != 0;
    if (r->copy_mode_command) {
        struct sessions_mode_command cmd = {
            .words = r->keys.items,
            .nwords = r->keys.len,
            .has_count = r->has_repeat,
            .count = r->repeat,
            .client = tc,
            .session = &at->s,
            .mouse = mouse != nullptr && mouse->valid ? mouse : nullptr,
        };
        if (!has_mode || pane_io_mode_command(core, at->p, &cmd) == SESSIONS_MODE_NOT_IN_MODE) {
            sessions_item_error(item, STR("not in a mode"));
            return PANE_IO_SEND_ERROR;
        }
        return PANE_IO_SEND_DONE;
    }
    if (r->mouse) {
        platform_key_code key = item->has_event ? item->event.key : PLATFORM_KEYC_NONE;
        if (mouse == nullptr || !sessions_pane_pass_mouse(core, tc, key, mouse)) {
            sessions_item_error(item, STR("no mouse target"));
            return PANE_IO_SEND_ERROR;
        }
        return PANE_IO_SEND_DONE;
    }
    if (r->reset) {
        struct sessions_pane *p = sessions_core_pane(core, at->p);
        if (p != nullptr) {
            vt_colour_palette_clear(&p->palette);
        }
        sessions_input_reset_pane(core, at->p, true);
        sessions_commands_pane_flags(
            core, at->p, SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED | SESSIONS_PANE_REDRAW, 0);
    }
    return PANE_IO_SEND_ON;
}

static enum sessions_cmd_result pane_io_send_keys_with(struct sessions_core *core, struct sessions_item *item,
                                                       const struct lang_pane_send_keys *r,
                                                       const struct sessions_at *at) {
    // -c names the client (CMD_CLIENT_CFLAG); none found is no error (CMD_CLIENT_CANFAIL).
    if (r->client != nullptr) {
        uint32_t c;
        item->has_target_client = sessions_find_client(core, item, r->client, true, &c);
        item->target_client = item->has_target_client ? c : 0;
    }
    uint32_t tc_id = item->target_client;
    const uint32_t *tc = item->has_target_client ? &tc_id : nullptr;
    const struct sessions_pane *pane = sessions_core_pane(core, at->p);
    bool has_mode = pane != nullptr && pane->nmodes != 0;

    uint32_t np = 1;
    if (r->has_repeat) {
        if (r->repeat == 0) {
            sessions_item_error(item, STR("repeat count too small"));
            return SESSIONS_CMD_ERROR;
        }
        np = r->repeat;
        // The count for the mode's next command: with -X it goes with the command.
        if (has_mode && !r->copy_mode_command && r->keys.len == 0 && !sessions_copy_set_prefix(core, at->p, np)) {
            sessions_item_error(item, STR("not in a mode"));
            return SESSIONS_CMD_ERROR;
        }
    }

    switch (pane_io_send_special(core, item, r, at, tc)) {
    case PANE_IO_SEND_ON:
        break;
    case PANE_IO_SEND_DONE:
        return SESSIONS_CMD_NORMAL;
    case PANE_IO_SEND_ERROR:
        return SESSIONS_CMD_ERROR;
    }

    struct pane_io_send a = {.hex = r->hex, .as_client_key = r->as_client_key, .literal = r->literal};
    struct pane_io_bound bound = {0};
    if (r->keys.len == 0) {
        if (r->has_repeat || r->reset) {
            return SESSIONS_CMD_NORMAL;
        }
        platform_key_code key = item->has_event ? item->event.key : PLATFORM_KEYC_NONE;
        for (uint32_t i = 0; i < np; i++) {
            (void)pane_io_inject_key(core, &bound, &a, at, tc, key);
        }
    } else {
        for (uint32_t i = 0; i < np; i++) {
            for (size_t k = 0; k < r->keys.len; k++) {
                pane_io_inject_string(core, &bound, &a, at, tc, r->keys.items[k]);
            }
        }
    }
    pane_io_dispatch_bound(core, item, tc, &bound);
    return SESSIONS_CMD_NORMAL;
}

bool sessions_pane_pass_mouse(struct sessions_core *core, const uint32_t *client, platform_key_code key,
                              const struct sessions_mouse *mouse) {
    uint32_t s;
    uint32_t idx;
    uint32_t wp;
    if (mouse == nullptr || !sessions_mouse_pane(core, mouse, &s, &idx, &wp)) {
        return false;
    }
    (void)sessions_pane_key(core, wp, client, &s, &idx, key, mouse);
    return true;
}

// The bindings a mode's keys ran, run for the pane f found, in the order the keys came, then dropped.
static void pane_io_dispatch_found(struct sessions_core *core, const uint32_t *client, const struct sessions_found *f,
                                   struct pane_io_bound *bound) {
    for (size_t i = bound->len; i > 0; i--) {
        sessions_key_bindings_dispatch(core, &bound->items[i - 1], nullptr, client, nullptr, f, false);
    }
    for (size_t i = 0; i < bound->len; i++) {
        sessions_action_drop(core->a, &bound->items[i].action);
    }
    if (bound->cap != 0) {
        ALLOC_DROP(core->a, bound->items, bound->cap);
    }
    *bound = (struct pane_io_bound){0};
}

void sessions_pane_press(struct sessions_core *core, const uint32_t *client, uint32_t pane, platform_key_code key,
                         uint32_t count) {
    struct sessions_found f;
    sessions_find_from_pane(core, pane, &f);
    if (!f.has_session || !f.has_tab_index || !f.has_tab) {
        return;
    }
    struct sessions_at at = {.s = f.session, .idx = f.tab_index, .t = f.tab, .p = pane};
    struct pane_io_send a = {0};
    struct pane_io_bound bound = {0};
    for (uint32_t i = 0; i < count; i++) {
        (void)pane_io_inject_key(core, &bound, &a, &at, client, key);
    }
    pane_io_dispatch_found(core, client, &f, &bound);
}

void sessions_pane_type(struct sessions_core *core, const uint32_t *client, uint32_t pane, str text) {
    struct sessions_found f;
    sessions_find_from_pane(core, pane, &f);
    if (!f.has_session || !f.has_tab_index || !f.has_tab) {
        return;
    }
    struct sessions_at at = {.s = f.session, .idx = f.tab_index, .t = f.tab, .p = pane};
    struct pane_io_send a = {.literal = true};
    struct pane_io_bound bound = {0};
    pane_io_inject_string(core, &bound, &a, &at, client, text);
    // A mode's keys bound to something: run for the pane, as the keys were.
    pane_io_dispatch_found(core, client, &f, &bound);
}

static enum sessions_cmd_result pane_io_send_prefix(struct sessions_core *core, struct sessions_item *item,
                                                    const struct lang_pane_send_prefix *r) {
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t tc_id = item->target_client;
    const uint32_t *tc = item->has_target_client ? &tc_id : nullptr;
    str name = r->second_prefix ? STR("prefix2") : STR("prefix");
    platform_key_code key =
        (platform_key_code)sessions_options_get_number(core, pane_io_place(SESSIONS_PLACE_SESSION, at.s), name);
    struct pane_io_send a = {0};
    struct pane_io_bound bound = {0};
    (void)pane_io_inject_key(core, &bound, &a, &at, tc, key);
    pane_io_dispatch_bound(core, item, tc, &bound);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_io_send_keys(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_send_prefix *prefix = lang_request_get_pane_send_prefix(item->request);
    if (prefix != nullptr) {
        return pane_io_send_prefix(core, item, prefix);
    }
    const struct lang_pane_send_keys *r = lang_request_get_pane_send_keys(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneSendKeys request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    return pane_io_send_keys_with(core, item, r, &at);
}

// --- pane pipe --------------------------------------------------------------------------------------------

static enum sessions_cmd_result pane_io_pipe(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_pipe *r = lang_request_get_pane_pipe(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PanePipe request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    sessions_item_error(item, STR("pane pipe isn't ported"));
    return SESSIONS_CMD_ERROR;
}

// --- pane copy-mode, clock ----------------------------------------------------------------------------

static enum sessions_cmd_result pane_io_clock(struct sessions_core *core, struct sessions_item *item,
                                              const struct lang_pane_clock *r) {
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    (void)sessions_clock_mode_start(core, at.p);
    return SESSIONS_CMD_NORMAL;
}

bool sessions_pane_copy_mode_enter(struct sessions_core *core, uint32_t pane, uint32_t source, bool exit_at_bottom,
                                   bool hide_position) {
    if (sessions_core_pane(core, pane) == nullptr) {
        return false;
    }
    struct sessions_mode *mode = sessions_copy_mode_new(core, pane, source, exit_at_bottom, hide_position);
    // set_mode is true when the mode was set (window_pane_set_mode's 0).
    bool set = sessions_pane_set_mode(core, pane, mode);
    if (set && source == pane) {
        sessions_copy_ask_lines(core, pane);
    }
    return set;
}

static enum sessions_cmd_result pane_io_copy_mode(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_clock *clock = lang_request_get_pane_clock(item->request);
    if (clock != nullptr) {
        return pane_io_clock(core, item, clock);
    }
    const struct lang_pane_copy_mode *r = lang_request_get_pane_copy_mode(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneCopyMode request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_pane_copy_how how = {
        .source = at.p,
        .cancel = r->cancel,
        .mouse_drag = r->mouse_drag,
        .exit_at_bottom = r->exit_at_bottom,
        .hide_position = r->hide_position,
        .page_up = r->page_up,
        .page_down = r->page_down,
        .scroll_to_mouse = r->scroll_to_mouse,
        .mouse = item->has_event && item->event.has_mouse ? &item->event.mouse : nullptr,
    };
    if (r->source != nullptr) {
        struct sessions_at src;
        if (!sessions_commands_source(core, item, r->source, SESSIONS_TARGET_PANE, false, &src)) {
            return SESSIONS_CMD_ERROR;
        }
        how.source = src.p;
    }
    sessions_pane_copy_mode(core, item->has_client ? &item->client : nullptr, at.p, &how);
    return SESSIONS_CMD_NORMAL;
}

void sessions_pane_copy_mode(struct sessions_core *core, const uint32_t *client, uint32_t pane,
                             const struct sessions_pane_copy_how *how) {
    uint32_t wp = pane;
    uint32_t swp = how->source;
    const struct sessions_mouse *mouse = how->mouse;
    if (how->cancel) {
        sessions_pane_reset_mode_all(core, wp);
        return;
    }
    if (how->mouse_drag) {
        uint32_t s;
        uint32_t idx;
        uint32_t mwp;
        if (mouse == nullptr || !sessions_mouse_pane(core, mouse, &s, &idx, &mwp)) {
            return;
        }
        const struct sessions_client *cl = client != nullptr ? sessions_core_client(core, *client) : nullptr;
        if (cl == nullptr || !cl->has_session || cl->session != s) {
            return;
        }
        if (swp == wp) {
            swp = mwp;
        }
        wp = mwp;
    }
    bool set = sessions_pane_copy_mode_enter(core, wp, swp, how->exit_at_bottom, how->hide_position);
    if (set && how->mouse_drag && mouse != nullptr) {
        sessions_copy_start_drag(core, client, mouse);
    }
    if (how->page_up) {
        sessions_copy_pageup(core, wp, false);
    }
    if (how->page_down) {
        sessions_copy_pagedown(core, wp, false, how->exit_at_bottom);
    }
    if (how->scroll_to_mouse && client != nullptr && mouse != nullptr) {
        const struct sessions_client *cl = sessions_core_client(core, *client);
        int32_t mpos = cl != nullptr ? cl->mouse.slider_mpos : -1;
        sessions_copy_scroll(core, wp, mpos, mouse->y, how->exit_at_bottom);
    }
}

// --- pane display ------------------------------------------------------------------------------------------

bool sessions_visible_part(uint32_t off, uint32_t size, uint32_t view_off, uint32_t view_size, uint32_t *o,
                           uint32_t *n) {
    if (off + size <= view_off || off >= view_off + view_size) {
        return false;
    }
    if (off >= view_off && off + size <= view_off + view_size) {
        // All visible.
        *o = off - view_off;
        *n = size;
    } else if (off < view_off && off + size > view_off + view_size) {
        // Both sides not visible.
        *o = 0;
        *n = view_size;
    } else if (off < view_off) {
        // Start not visible.
        *o = 0;
        *n = size - (view_off - off);
    } else {
        // End not visible: what is left of the view.
        *o = off - view_off;
        *n = view_off + view_size - off;
    }
    return true;
}

static void pane_io_numbers_push(struct allocator *a, struct sessions_pane_numbers *l, bool block, uint32_t x,
                                 uint32_t y, str text) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 32 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC_ZEROED(a, struct sessions_pane_number, cap)
                               : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    struct sessions_pane_number *n = &l->items[l->len++];
    *n = (struct sessions_pane_number){.block = block, .x = x, .y = y};
    size_t len = text.len < sizeof n->text ? text.len : sizeof n->text;
    for (size_t i = 0; i < len; i++) {
        n->text[i] = text.ptr[i];
    }
    n->len = (uint8_t)len;
}

void sessions_pane_numbers_drop(struct allocator *a, struct sessions_pane_numbers *l) {
    if (l->cap != 0) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    *l = (struct sessions_pane_numbers){0};
}

// The big digits of the number in buf, each 5 by 5, from px,py.
static void pane_io_number_blocks(struct allocator *a, str buf, uint32_t xoff, uint32_t yoff, uint32_t px,
                                  uint32_t py, bool (*digit)(uint32_t, uint32_t, uint32_t),
                                  struct sessions_pane_numbers *out) {
    for (size_t k = 0; k < buf.len; k++) {
        uint32_t idx = (uint32_t)(buf.ptr[k] - '0');
        for (uint32_t j = 0; j < 5; j++) {
            for (uint32_t i = px; i < px + 5; i++) {
                if (digit(idx, j, i - px)) {
                    pane_io_numbers_push(a, out, true, xoff + i, yoff + py + j, STR(""));
                }
            }
        }
        px += 6;
    }
}

void sessions_pane_number_cells(struct allocator *a, uint32_t pane, uint32_t xoff_p, uint32_t yoff_p, uint32_t psx,
                                uint32_t psy, const struct sessions_pane_view *view,
                                bool (*digit)(uint32_t digit, uint32_t row, uint32_t col),
                                struct sessions_pane_numbers *out) {
    uint32_t xoff;
    uint32_t sx;
    uint32_t yoff;
    uint32_t sy;
    if (!sessions_visible_part(xoff_p, psx, view->ox, view->sx, &xoff, &sx) ||
        !sessions_visible_part(yoff_p, psy, view->oy, view->sy, &yoff, &sy)) {
        return;
    }
    if (view->statustop) {
        yoff += view->statuslines;
    }
    uint32_t px = sx / 2;
    uint32_t py = sy / 2;

    char nbuf[16];
    str buf = (str){nbuf, (size_t)snprintf(nbuf, sizeof nbuf, "%" PRIu32, pane)};
    uint32_t len = (uint32_t)buf.len;
    if (sx < len) {
        return;
    }
    char rbuf_[32];
    str rbuf = (str){rbuf_, (size_t)snprintf(rbuf_, sizeof rbuf_, "%" PRIu32 "x%" PRIu32, psx, psy)};
    char lbuf_[1];
    uint32_t llen = 0;
    if (pane > 9 && pane < 35) {
        lbuf_[0] = (char)('a' + (pane - 10));
        llen = 1;
    }
    str lbuf = (str){lbuf_, llen};

    if (sx < len * 6 || sy < 5) {
        if (sx >= len + llen + 1) {
            len += llen + 1;
            char text[24];
            int n = snprintf(text, sizeof text, "%.*s %.*s", (int)buf.len, buf.ptr, (int)lbuf.len, lbuf.ptr);
            pane_io_numbers_push(a, out, false, xoff + px - len / 2, yoff + py, (str){text, (size_t)n});
        } else {
            pane_io_numbers_push(a, out, false, xoff + px - len / 2, yoff + py, buf);
        }
        return;
    }

    px -= len * 3;
    py -= 2;
    pane_io_number_blocks(a, buf, xoff, yoff, px, py, digit, out);

    if (sy <= 6) {
        return;
    }
    uint32_t rlen = (uint32_t)rbuf.len;
    if (rlen != 0 && sx >= rlen) {
        pane_io_numbers_push(a, out, false, xoff + sx - rlen, yoff, rbuf);
    }
    if (llen != 0) {
        pane_io_numbers_push(a, out, false, xoff + sx / 2 + len * 3 - llen - 1, yoff + py + 5, lbuf);
    }
}

bool sessions_display_key_index(platform_key_code key, uint32_t *index) {
    if (key >= '0' && key <= '9') {
        *index = (uint32_t)(key - '0');
        return true;
    }
    if ((key & PLATFORM_KEYC_MASK_MODIFIERS) != 0) {
        return false;
    }
    platform_key_code k = key & PLATFORM_KEYC_MASK_KEY;
    if (k >= 'a' && k <= 'z') {
        *index = 10 + (uint32_t)(k - 'a');
        return true;
    }
    return false;
}

static bool pane_io_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
}

static str pane_io_trim(str s) {
    size_t start = 0;
    size_t end = s.len;
    while (start < end && pane_io_space(s.ptr[start])) {
        start++;
    }
    while (end > start && pane_io_space(s.ptr[end - 1])) {
        end--;
    }
    return str_slice(s, start, end - start);
}

bool sessions_display_handler(str template, str *name) {
    str t = pane_io_trim(template);
    str prefix = STR("handler ");
    if (t.len < prefix.len || !str_eq(str_slice(t, 0, prefix.len), prefix)) {
        return false;
    }
    *name = pane_io_trim(str_slice(t, prefix.len, t.len - prefix.len));
    return true;
}

void sessions_adopt_screen_bytes(str in, struct buf *out) {
    for (size_t i = 0; i < in.len; i++) {
        if (in.ptr[i] == '\n') {
            buf_put_byte(out, '\r');
        }
        buf_put_byte(out, in.ptr[i]);
    }
}

// A display-panes overlay (cmd_display_panes_data): the item waiting on it, if one does, what a
// pick runs (pane select, or the handler named), and whether it takes keys (-N doesn't).
struct pane_io_display {
    bool has_item;
    uint64_t item;
    bool has_handler;
    struct buf handler;
    bool keys;
};

// Text at a cell of the client's terminal in a foreground colour, or a blank in it as the
// background (tty_attributes, tty_cursor, tty_putn or tty_putc).
static void pane_io_draw(struct sessions_core *core, uint32_t c, const struct sessions_pane_number *n,
                         int32_t colour) {
    struct sessions_ttyw w;
    if (!sessions_ttyw_get(core, c, &w)) {
        return;
    }
    struct vt_grid_cell gc = vt_grid_default_cell;
    if (n->block) {
        gc.bg = colour;
    } else {
        gc.fg = colour;
    }
    sessions_ttyw_attributes(&w, &gc, &vt_grid_default_cell, nullptr, nullptr);
    sessions_ttyw_cursor(&w, n->x, n->y);
    if (n->block) {
        sessions_ttyw_putc(&w, ' ');
    } else {
        sessions_ttyw_putn(&w, (str){n->text, n->len}, n->len);
    }
}

// The client's view of its tab and its status line's place.
static struct sessions_pane_view pane_io_view(const struct sessions_core *core, uint32_t c) {
    struct sessions_pane_view view = {0};
    (void)sessions_tty_window_offset(core, c, &view.ox, &view.oy, &view.sx, &view.sy);
    view.statuslines = sessions_status_line_size(core, c);
    view.statustop = sessions_status_at_line(core, c) == 0 && view.statuslines != 0;
    return view;
}

// cmd_display_panes_draw: each visible pane of the client's current tab.
static void pane_io_display_draw(struct sessions_core *core, uint32_t c, void *data) {
    (void)data;
    const struct sessions_client *cl = sessions_core_client(core, c);
    if (cl == nullptr || !cl->has_session) {
        return;
    }
    uint32_t s = cl->session;
    const struct sessions_session *ss = sessions_core_session(core, s);
    uint32_t w;
    if (ss == nullptr || !sessions_session_current_tab(ss, &w)) {
        return;
    }
    sessions_log_debug("cmd_display_panes_draw: %u @%u", c, w);
    struct sessions_pane_view view = pane_io_view(core, c);
    struct sessions_place place = pane_io_place(SESSIONS_PLACE_SESSION, s);
    int32_t colour = (int32_t)sessions_options_get_number(core, place, STR("display-panes-colour"));
    int32_t active_colour = (int32_t)sessions_options_get_number(core, place, STR("display-panes-active-colour"));
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    if (tab == nullptr) {
        return;
    }
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &tab->panes);
    bool has_active = tab->has_active;
    uint32_t active = tab->active;
    for (size_t i = 0; i < panes.len; i++) {
        uint32_t p = panes.items[i];
        if (!sessions_pane_visible(core, p)) {
            continue;
        }
        uint32_t index;
        if (!sessions_tab_pane_index(core, p, &index)) {
            sessions_log_debug("display-panes: index not found");
            continue;
        }
        const struct sessions_pane *wp = sessions_core_pane(core, p);
        if (wp == nullptr) {
            continue;
        }
        struct sessions_pane_numbers ops = {0};
        sessions_pane_number_cells(core->a, index, wp->xoff, wp->yoff, wp->sx, wp->sy, &view, sessions_clock_digit,
                                   &ops);
        int32_t use = has_active && active == p ? active_colour : colour;
        for (size_t k = 0; k < ops.len; k++) {
            pane_io_draw(core, c, &ops.items[k], use);
        }
        sessions_pane_numbers_drop(core->a, &ops);
        sessions_tty_cursor(core, c, 0, 0);
    }
    sessions_id_list_drop(core->a, &panes);
}

// A pane picked by its number: it becomes active (pane select's work); data is the pane.
static void pane_io_display_picked(struct sessions_core *core, const struct sessions_key_press *press,
                                   const void *data) {
    sessions_pane_select(core, press->has_client ? &press->client : nullptr, *(const uint32_t *)data);
}

// The pick's action: the pane selected, or the handler named; false (an error item on the
// client's queue) for a handler there is none of.
static bool pane_io_display_action(struct sessions_core *core, uint32_t c, const struct pane_io_display *d,
                                   uint32_t wp, struct sessions_actions *out) {
    if (d->has_handler) {
        const struct sessions_handler *h = sessions_registry_find_handler(core->registry, buf_str(&d->handler));
        if (h == nullptr) {
            struct buf error;
            buf_init(&error, core->a);
            buf_put(&error, STR("unknown handler: "));
            buf_put(&error, buf_str(&d->handler));
            sessions_queue_append(core, &c, sessions_item_error_item(core, buf_str(&error)));
            buf_drop(&error);
            return false;
        }
        sessions_actions_push(core->a, out, sessions_action_handler(h->name));
        return true;
    }
    sessions_actions_push(core->a, out, sessions_action_call(core->a, "pane-select", pane_io_display_picked, &wp,
                                                             sizeof wp));
    return true;
}

// cmd_display_panes_key: a digit or letter picks a pane and closes it; another key passes on.
static int pane_io_display_key(struct sessions_core *core, uint32_t c, void *data,
                               const struct sessions_client_key *event) {
    const struct pane_io_display *d = data;
    uint32_t index;
    if (!d->keys || !sessions_display_key_index(event->key, &index)) {
        return -1;
    }
    const struct sessions_client *cl = sessions_core_client(core, c);
    if (cl == nullptr || !cl->has_session) {
        return 1;
    }
    uint32_t s = cl->session;
    const struct sessions_session *ss = sessions_core_session(core, s);
    uint32_t w;
    if (ss == nullptr || !ss->has_current || !sessions_session_current_tab(ss, &w)) {
        return 1;
    }
    uint32_t idx = ss->current;
    uint32_t wp;
    if (!sessions_tab_pane_at_index(core, w, index, &wp)) {
        return 1;
    }
    (void)sessions_tab_unzoom(core, w, true);

    struct sessions_actions actions;
    sessions_actions_init(&actions);
    if (!pane_io_display_action(core, c, d, wp, &actions)) {
        sessions_actions_drop(core->a, &actions);
        return 1;
    }
    // The waiting item holds the client's queue: what is appended there runs right after it goes
    // on (cmdq_insert_after).
    struct sessions_origin origin = {0};
    if (!sessions_find_from_winlink_pane(core, s, idx, wp, &origin.current)) {
        origin.current = (struct sessions_found){0};
    }
    sessions_queue_run_actions(core, &c, &origin, &actions);
    return 1;
}

// cmd_display_panes_free: the waiting item goes on.
static void pane_io_display_free(struct sessions_core *core, uint32_t c, void *data) {
    (void)c;
    struct pane_io_display *d = data;
    if (d->has_item) {
        d->has_item = false;
        sessions_queue_continue(core, d->item);
    }
}

static void pane_io_display_drop(struct allocator *a, void *data) {
    struct pane_io_display *d = data;
    buf_drop(&d->handler);
    ALLOC_DROP(a, d, 1);
}

static const struct sessions_overlay_ops pane_io_display_ops = {
    .draw = pane_io_display_draw,
    .key = pane_io_display_key,
    .free = pane_io_display_free,
    .drop = pane_io_display_drop,
};

static enum sessions_cmd_result pane_io_display(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_display *r = lang_request_get_pane_display(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneDisplay request"));
        return SESSIONS_CMD_ERROR;
    }
    // -t is the client (CMD_CLIENT_TFLAG).
    uint32_t tc;
    if (!sessions_find_client(core, item, r->target, false, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    item->target_client = tc;
    item->has_target_client = true;
    const struct sessions_client *cl = sessions_core_client(core, tc);
    if (cl == nullptr || !cl->has_session) {
        sessions_item_error(item, STR("no current session"));
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = cl->session;
    bool wait = !r->background;
    if (cl->overlay != nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t delay = r->has_duration_ms ? r->duration_ms
                                        : (uint32_t)sessions_options_get_number(
                                              core, pane_io_place(SESSIONS_PLACE_SESSION, s), STR("display-panes-time"));

    struct pane_io_display *d = ALLOC_ZEROED(core->a, struct pane_io_display, 1);
    d->has_item = wait;
    d->item = item->id;
    d->keys = !r->no_keys;
    buf_init(&d->handler, core->a);
    str name;
    if (r->has_template && sessions_display_handler(r->template, &name)) {
        d->has_handler = true;
        buf_put(&d->handler, name);
    }
    struct sessions_overlay overlay = {.ops = &pane_io_display_ops, .data = d};
    sessions_client_set_overlay(core, tc, delay, &overlay);
    return wait ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

// --- pane adopt --------------------------------------------------------------------------------------------

#ifdef __linux__
// The pane lets go of its own terminal (its program gets a hangup and its exit matches no pane
// once the pid is the adopted one) and takes the adopted one: its parser, screen and flags as a
// new program's (screen_reinit, window_pane_set_event's input_init).
static void pane_io_take_terminal(struct sessions_core *core, uint32_t wp, struct platform_pty_adopted *term,
                                  uint32_t pid) {
    struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p->pty != nullptr) {
        platform_pty_close(p->pty);
        platform_pty_free(p->pty);
        p->pty = nullptr;
    }
    if (p->input != nullptr) {
        sessions_input_parser_free(p->a, p->input);
        p->input = nullptr;
    }
    platform_pty_set_pid(term->pty, pid);
    p->pty = term->pty;
    p->has_pid = true;
    p->pid = pid;
    buf_clear(&p->tty);
    buf_put(&p->tty, buf_str(&term->tty));
    p->flags &= ~(SESSIONS_PANE_EXITED | SESSIONS_PANE_STATUSREADY | SESSIONS_PANE_STATUSDRAWN | SESSIONS_PANE_DREW);
    vt_screen_reinit(&p->base);
    p->input = sessions_input_parser_new(core, wp);
}

// The other server's terminal taken, the screen file drawn into the pane, and its program nudged
// to draw again at the pane's size.
static enum sessions_cmd_result pane_io_adopt_linux(struct sessions_core *core, struct sessions_item *item,
                                                    const struct lang_pane_adopt *r, const struct sessions_at *at) {
    uint32_t wp = at->p;
    uint64_t source = sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_PANE, .n = wp});
    struct platform_pty_adopted term;
    struct error err;
    if (platform_pty_adopt(source, r->server_pid, r->fd, core->reactor->queue, &term, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    bool has_size = term.has_size;
    uint32_t cols = term.cols;
    uint32_t rows = term.rows;
    pane_io_take_terminal(core, wp, &term, r->pane_pid);
    buf_drop(&term.tty);

    if (r->has_screen_file) {
        struct buf file;
        buf_init(&file, core->a);
        if (platform_file_read(r->screen_file, &file, &err) == status_ok) {
            struct buf bytes;
            buf_init(&bytes, core->a);
            sessions_adopt_screen_bytes(buf_str(&file), &bytes);
            sessions_input_parse(core, wp, buf_str(&bytes));
            buf_drop(&bytes);
        } else {
            str why = error_text(&err);
            sessions_item_errorf(item, "%.*s: %.*s", (int)r->screen_file.len, r->screen_file.ptr, (int)why.len,
                                 why.ptr);
        }
        buf_drop(&file);
    }

    // The program draws again at this pane's size. A terminal already at that size sends no
    // SIGWINCH, so it is nudged off it first.
    const struct sessions_pane *p = sessions_core_pane(core, wp);
    uint32_t sx = p->sx;
    uint32_t sy = p->sy;
    if (has_size && cols == sx && rows == sy && sy > 1) {
        sessions_pane_send_resize(core, wp, sx, sy - 1);
    }
    sessions_pane_send_resize(core, wp, sx, sy);
    sessions_commands_pane_flags(core, wp, SESSIONS_PANE_REDRAW, 0);
    sessions_server_redraw_window(core, p->tab);
    return SESSIONS_CMD_NORMAL;
}
#endif

static enum sessions_cmd_result pane_io_adopt(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_adopt *r = lang_request_get_pane_adopt(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneAdopt request"));
        return SESSIONS_CMD_ERROR;
    }
#ifndef __linux__
    (void)core;
    sessions_item_error(item, STR("pane adopt is only on Linux"));
    return SESSIONS_CMD_ERROR;
#else
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (!r->has_server_pid || !r->has_fd || !r->has_pane_pid) {
        sessions_item_error(item, STR("-p, -f and -P are needed"));
        return SESSIONS_CMD_ERROR;
    }
    const uint32_t values[3] = {r->server_pid, r->fd, r->pane_pid};
    const uint32_t mins[3] = {1, 0, 1};
    for (size_t i = 0; i < 3; i++) {
        if (values[i] < mins[i]) {
            sessions_item_error(item, STR("too small"));
            return SESSIONS_CMD_ERROR;
        }
        if (values[i] > INT32_MAX) {
            sessions_item_error(item, STR("too large"));
            return SESSIONS_CMD_ERROR;
        }
    }
    return pane_io_adopt_linux(core, item, r, &at);
#endif
}

// --- pane export -------------------------------------------------------------------------------------------

static enum sessions_cmd_result pane_io_export(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_export *r = lang_request_get_pane_export(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a PaneExport request"));
        return SESSIONS_CMD_ERROR;
    }
#ifndef _WIN32
    (void)core;
    sessions_item_error(item, STR("pane export is only on Windows"));
    return SESSIONS_CMD_ERROR;
#else
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->server_pid == 0) {
        sessions_item_error(item, STR("-p names the server to hand the pane to"));
        return SESSIONS_CMD_ERROR;
    }
    if (r->server_pid > INT32_MAX) {
        sessions_item_error(item, STR("server pid too large"));
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    if (sessions_restore_export_pane(core, at.p, r->server_pid, r->file, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
#endif
}

// --- The entries -------------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_pane_capture = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "capture",
    .old_name = "capture-pane",
    .alias = "capturep",
    .usage = "[-aCeJMNpPqT] [-b buffer-name] [-E end-line] [-S start-line] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_capture,
};

const struct sessions_command_entry sessions_cmd_pane_clear_history = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "clear-history",
    .old_name = "clear-history",
    .alias = "clearhist",
    .usage = "[-H] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_clear_history,
};

const struct sessions_command_entry sessions_cmd_pane_send_keys = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "send-keys",
    .old_name = "send-keys",
    .alias = "send",
    .usage = "[-FHKlMRX] [-c target-client] [-N repeat-count] [-t target-pane] [key ...]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK | SESSIONS_COMMAND_CLIENT_CFLAG | SESSIONS_COMMAND_CLIENT_CANFAIL,
    .exec = pane_io_send_keys,
};

const struct sessions_command_entry sessions_cmd_pane_send_prefix = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "send-prefix",
    .old_name = "send-prefix",
    .usage = "[-2] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_send_keys,
};

const struct sessions_command_entry sessions_cmd_pane_pipe = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "pipe",
    .old_name = "pipe-pane",
    .alias = "pipep",
    .usage = "[-IOo] [-t target-pane] [shell-command]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_pipe,
};

const struct sessions_command_entry sessions_cmd_pane_copy_mode = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "copy-mode",
    .old_name = "copy-mode",
    .usage = "[-deHMqSu] [-s src-pane] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_copy_mode,
};

const struct sessions_command_entry sessions_cmd_pane_clock = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "clock",
    .old_name = "clock-mode",
    .usage = "[-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = pane_io_copy_mode,
};

const struct sessions_command_entry sessions_cmd_pane_display = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "display",
    .old_name = "display-panes",
    .alias = "displayp",
    .usage = "[-bN] [-d duration] [-t target-client] [template]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_AFTER_HOOK | SESSIONS_COMMAND_CLIENT_TFLAG,
    .exec = pane_io_display,
};

const struct sessions_command_entry sessions_cmd_pane_adopt = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "adopt",
    .old_name = "adopt-pane",
    .usage = "-p server-pid -f fd -P pane-pid [-s screen-file] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .exec = pane_io_adopt,
};

const struct sessions_command_entry sessions_cmd_pane_export = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "export",
    .old_name = "export-pane",
    .usage = "-p server-pid [-t target-pane] pane-file",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .exec = pane_io_export,
};
