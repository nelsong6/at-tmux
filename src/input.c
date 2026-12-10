// house: counter
// A pane's output: input.c's parser of what programs write (VT, OSC, DCS, APC, sixel and kitty
// images, the at-protocol in band). It reads what a program sends, so this file is counter code
// (kb c-world-zones-and-rules).
//
// The parts: the transition tables and the per-byte handlers; C0 controls, ESC and CSI sequences
// (input_c0_dispatch, input_esc_dispatch, input_csi_dispatch and its helpers for modes, window
// operations and SGR); the strings (DCS sixel, DECRQSS and passthrough, OSC titles, path,
// colours, hyperlinks, the clipboard and prompts, APC kitty images, the at-protocol and titles, and
// screen's ESC k naming the tab); questions sent on to a client's terminal (OSC 4 ?, OSC 52 ?)
// with the replies queued behind them, so the program gets its answers in the order it asked; and
// the parser carried by the move (input_upgrade_save, input_upgrade_restore).
//
// From tmux's input.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include "sessions/image_sixel.h"
#include "sessions/pane.h"
#include "sessions/screen.h"

#include <stdckdint.h>

// The screen half's op and the rest's, called with their own pointer.
#define INPUT_S(t, op, ...) ((t)->screen_ops->op((t)->screen __VA_OPT__(, ) __VA_ARGS__))
#define INPUT_T(t, op, ...) ((t)->ops->op((t)->self __VA_OPT__(, ) __VA_ARGS__))

// INPUT_BUF_START: the string buffer's first size, and the size it returns to at ground.
#define INPUT_BUF_START 32u
// How long a string (DCS, OSC, APC, ESC k) may wait for its end.
#define INPUT_GROUND_TIMEOUT_MS 5000u
// INPUT_DISCARD and INPUT_LAST.
#define INPUT_DISCARD 0x1u
#define INPUT_LAST 0x2u
// INPUT_REQUEST_TIMEOUT: how long a request waits for its client, in milliseconds.
#define INPUT_REQUEST_TIMEOUT_MS 500u
// How often waiting requests are checked.
#define INPUT_REQUEST_TICK_MS 100u
// The prefix of a DCS passed through to the terminals.
#define INPUT_PASSTHROUGH_PREFIX "tmux;"

static size_t input_add(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("input: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t input_sub(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("input: %zu - %zu overflows", a, b);
    }
    return r;
}

// A cell's attributes with some set or cleared.
static void input_attr_set(struct sessions_grid_cell *gc, uint32_t attr) {
    gc->attr = (uint16_t)((uint32_t)gc->attr | attr);
}

static void input_attr_clear(struct sessions_grid_cell *gc, uint32_t attr) {
    gc->attr = (uint16_t)((uint32_t)gc->attr & ~attr);
}

// Every underline style (ATTR_ALL_UNDERSCORE), unsigned.
#define INPUT_ALL_UNDERSCORE                                                                                           \
    ((uint32_t)SESSIONS_ATTR_UNDERSCORE | (uint32_t)SESSIONS_ATTR_UNDERSCORE_2 | (uint32_t)SESSIONS_ATTR_UNDERSCORE_3 | \
     (uint32_t)SESSIONS_ATTR_UNDERSCORE_4 | (uint32_t)SESSIONS_ATTR_UNDERSCORE_5)

// A 256-colour index as a colour.
static int32_t input_colour_256(int32_t c) {
    return (int32_t)((uint32_t)c | (uint32_t)SESSIONS_COLOUR_FLAG_256);
}

static size_t input_mul(size_t a, size_t b) {
    size_t r;
    if (ckd_mul(&r, a, b)) {
        fault("input: %zu * %zu overflows", a, b);
    }
    return r;
}

// --- States and transitions ---------------------------------------------------------------------

static const char *const input_state_names[SESSIONS_INPUT_NSTATES] = {
    "ground",           "esc_enter",       "esc_intermediate", "csi_enter",        "csi_parameter",
    "csi_intermediate", "csi_ignore",      "dcs_enter",        "dcs_parameter",    "dcs_intermediate",
    "dcs_handler",      "dcs_escape",      "dcs_ignore",       "osc_string",       "apc_string",
    "rename_string",    "consume_st",
};

str sessions_input_state_name(enum sessions_input_state state) {
    return str_from(input_state_names[state]);
}

bool sessions_input_state_from_name(str name, enum sessions_input_state *out) {
    for (uint8_t i = 0; i < SESSIONS_INPUT_NSTATES; i++) {
        if (str_eq(str_from(input_state_names[i]), name)) {
            *out = (enum sessions_input_state)i;
            return true;
        }
    }
    return false;
}

// What a byte runs (the transition tables' handlers).
enum input_handler : uint8_t {
    INPUT_HANDLER_NONE,
    INPUT_HANDLER_C0,
    INPUT_HANDLER_PRINT,
    INPUT_HANDLER_INTERMEDIATE,
    INPUT_HANDLER_PARAMETER,
    INPUT_HANDLER_INPUT,
    INPUT_HANDLER_ESC_DISPATCH,
    INPUT_HANDLER_CSI_DISPATCH,
    INPUT_HANDLER_DCS_DISPATCH,
    INPUT_HANDLER_TOP_BIT_SET,
    INPUT_HANDLER_END_BEL,
};

struct input_transition {
    enum input_handler handler;
    bool has_next;
    enum sessions_input_state next;
};

static struct input_transition input_stay(enum input_handler h) {
    return (struct input_transition){.handler = h};
}

static struct input_transition input_go(enum input_handler h, enum sessions_input_state next) {
    return (struct input_transition){.handler = h, .has_next = true, .next = next};
}

static bool input_in(uint8_t ch, uint8_t lo, uint8_t hi) {
    return ch >= lo && ch <= hi;
}

// The transition a byte takes from a state (input.c's tables, INPUT_STATE_ANYWHERE first).
static struct input_transition input_transition(enum sessions_input_state state, uint8_t ch) {
    // INPUT_STATE_ANYWHERE: every state but dcs_handler and dcs_escape.
    if (state != SESSIONS_INPUT_DCS_HANDLER && state != SESSIONS_INPUT_DCS_ESCAPE) {
        if (ch == 0x18 || ch == 0x1a) {
            return input_go(INPUT_HANDLER_C0, SESSIONS_INPUT_GROUND);
        }
        if (ch == 0x1b) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_ESC_ENTER);
        }
    }
    bool c0 = ch <= 0x17 || ch == 0x19 || input_in(ch, 0x1c, 0x1f);
    switch (state) {
    case SESSIONS_INPUT_GROUND:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x7e)) {
            return input_stay(INPUT_HANDLER_PRINT);
        }
        if (ch == 0x7f) {
            return input_stay(INPUT_HANDLER_NONE);
        }
        return input_stay(INPUT_HANDLER_TOP_BIT_SET);
    case SESSIONS_INPUT_ESC_ENTER:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_ESC_INTERMEDIATE);
        }
        if (ch == 0x50) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_DCS_ENTER);
        }
        if (ch == 0x58 || ch == 0x5e) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_CONSUME_ST);
        }
        if (ch == 0x5b) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_CSI_ENTER);
        }
        if (ch == 0x5d) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_OSC_STRING);
        }
        if (ch == 0x5f) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_APC_STRING);
        }
        if (ch == 0x6b) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_RENAME_STRING);
        }
        if (input_in(ch, 0x30, 0x7e)) {
            return input_go(INPUT_HANDLER_ESC_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_ESC_INTERMEDIATE:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_stay(INPUT_HANDLER_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x7e)) {
            return input_go(INPUT_HANDLER_ESC_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_CSI_ENTER:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_CSI_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x3b)) {
            return input_go(INPUT_HANDLER_PARAMETER, SESSIONS_INPUT_CSI_PARAMETER);
        }
        if (input_in(ch, 0x3c, 0x3f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_CSI_PARAMETER);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_CSI_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_CSI_PARAMETER:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_CSI_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x3b)) {
            return input_stay(INPUT_HANDLER_PARAMETER);
        }
        if (input_in(ch, 0x3c, 0x3f)) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_CSI_IGNORE);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_CSI_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_CSI_INTERMEDIATE:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_stay(INPUT_HANDLER_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x3f)) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_CSI_IGNORE);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_CSI_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_CSI_IGNORE:
        if (c0) {
            return input_stay(INPUT_HANDLER_C0);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_GROUND);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_DCS_ENTER:
        if (c0) {
            return input_stay(INPUT_HANDLER_NONE);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_DCS_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x39) || ch == 0x3b) {
            return input_go(INPUT_HANDLER_PARAMETER, SESSIONS_INPUT_DCS_PARAMETER);
        }
        if (ch == 0x3a) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_DCS_IGNORE);
        }
        if (input_in(ch, 0x3c, 0x3f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_DCS_PARAMETER);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_INPUT, SESSIONS_INPUT_DCS_HANDLER);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_DCS_PARAMETER:
        if (c0) {
            return input_stay(INPUT_HANDLER_NONE);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_go(INPUT_HANDLER_INTERMEDIATE, SESSIONS_INPUT_DCS_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x39) || ch == 0x3b) {
            return input_stay(INPUT_HANDLER_PARAMETER);
        }
        if (ch == 0x3a || input_in(ch, 0x3c, 0x3f)) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_DCS_IGNORE);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_INPUT, SESSIONS_INPUT_DCS_HANDLER);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_DCS_INTERMEDIATE:
        if (c0) {
            return input_stay(INPUT_HANDLER_NONE);
        }
        if (input_in(ch, 0x20, 0x2f)) {
            return input_stay(INPUT_HANDLER_INTERMEDIATE);
        }
        if (input_in(ch, 0x30, 0x3f)) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_DCS_IGNORE);
        }
        if (input_in(ch, 0x40, 0x7e)) {
            return input_go(INPUT_HANDLER_INPUT, SESSIONS_INPUT_DCS_HANDLER);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_DCS_HANDLER:
        if (ch == 0x1b) {
            return input_go(INPUT_HANDLER_NONE, SESSIONS_INPUT_DCS_ESCAPE);
        }
        return input_stay(INPUT_HANDLER_INPUT);
    case SESSIONS_INPUT_DCS_ESCAPE:
        if (ch == 0x5c) {
            return input_go(INPUT_HANDLER_DCS_DISPATCH, SESSIONS_INPUT_GROUND);
        }
        return input_go(INPUT_HANDLER_INPUT, SESSIONS_INPUT_DCS_HANDLER);
    case SESSIONS_INPUT_DCS_IGNORE:
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_OSC_STRING:
        if (ch == 0x07) {
            return input_go(INPUT_HANDLER_END_BEL, SESSIONS_INPUT_GROUND);
        }
        if (ch >= 0x20) {
            return input_stay(INPUT_HANDLER_INPUT);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_APC_STRING:
    case SESSIONS_INPUT_RENAME_STRING:
        if (ch >= 0x20) {
            return input_stay(INPUT_HANDLER_INPUT);
        }
        return input_stay(INPUT_HANDLER_NONE);
    case SESSIONS_INPUT_CONSUME_ST:
        return input_stay(INPUT_HANDLER_NONE);
    }
    return input_stay(INPUT_HANDLER_NONE);
}

// --- The parser's own state ---------------------------------------------------------------------

static void input_reset_cell(struct sessions_input_parser *p) {
    p->cell = (struct sessions_input_cell){.cell = sessions_grid_default_cell};
    p->old_cell = p->cell;
    p->old_cx = 0;
    p->old_cy = 0;
}

// input_clear: forget the sequence read so far.
static void input_clear(struct sessions_input_parser *p) {
    p->has_ground_deadline = false;
    p->ninterm = 0;
    p->nparam = 0;
    buf_clear(&p->input);
    p->input_end = SESSIONS_INPUT_END_ST;
    p->flags &= ~INPUT_DISCARD;
}

void sessions_input_parser_init(struct sessions_input_parser *p, struct allocator *a) {
    *p = (struct sessions_input_parser){
        .a = a,
        .input_space = INPUT_BUF_START,
        .state = SESSIONS_INPUT_GROUND,
    };
    buf_init(&p->input, a);
    buf_init(&p->since_ground, a);
    input_reset_cell(p);
    input_clear(p);
}

void sessions_input_parser_drop(struct sessions_input_parser *p) {
    for (size_t i = 0; i < p->nrequests; i++) {
        buf_drop(&p->requests[i].data);
    }
    if (p->requests != nullptr) {
        ALLOC_DROP(p->a, p->requests, p->requests_cap);
    }
    buf_drop(&p->input);
    buf_drop(&p->since_ground);
    *p = (struct sessions_input_parser){0};
}

// input_ground: entering ground forgets what was read and shrinks the string buffer.
static void input_ground(struct sessions_input_parser *p) {
    p->has_ground_deadline = false;
    buf_clear(&p->since_ground);
    if (p->input_space > INPUT_BUF_START) {
        p->input_space = INPUT_BUF_START;
        buf_drop(&p->input);
        buf_init(&p->input, p->a);
    }
}

// input_enter_dcs, input_enter_osc, input_enter_apc, input_enter_rename (consume_st's too): a
// string starts, and has 5 s to end.
static void input_enter_string(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    input_clear(p);
    p->has_ground_deadline = true;
    p->ground_deadline = INPUT_T(t, now_ms) + INPUT_GROUND_TIMEOUT_MS;
    p->flags &= ~INPUT_LAST;
}

// input_save_state (DECSC, CSI s).
static void input_save_state(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    p->old_cell = p->cell;
    p->old_cx = INPUT_S(t, cx);
    p->old_cy = INPUT_S(t, cy);
    p->old_mode = INPUT_S(t, mode);
}

// input_restore_state (DECRC, CSI u).
static void input_restore_state(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    p->cell = p->old_cell;
    if ((p->old_mode & SESSIONS_MODE_ORIGIN) != 0) {
        INPUT_S(t, mode_set, SESSIONS_MODE_ORIGIN);
    } else {
        INPUT_S(t, mode_clear, SESSIONS_MODE_ORIGIN);
    }
    INPUT_S(t, cursor_move, (int32_t)p->old_cx, (int32_t)p->old_cy, false);
}

// input_stop_utf8: a character cut short is written as U+FFFD.
static void input_stop_utf8(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if (p->utf8started) {
        struct sessions_utf8_data rc = {.size = 3, .have = 3, .width = 1};
        rc.data[0] = 0xef;
        rc.data[1] = 0xbf;
        rc.data[2] = 0xbd;
        sessions_utf8_copy(&p->cell.cell.data, &rc);
        INPUT_S(t, collect_add, &p->cell.cell);
    }
    p->utf8started = false;
}

// The character set in use: 1 for the line-drawing one.
static void input_set_charset(struct sessions_input_parser *p) {
    uint32_t set = p->cell.set == 0 ? p->cell.g0set : p->cell.g1set;
    if (set == 1) {
        input_attr_set(&p->cell.cell, SESSIONS_ATTR_CHARSET);
    } else {
        input_attr_clear(&p->cell.cell, SESSIONS_ATTR_CHARSET);
    }
}

// input_print: a printable ASCII character, in the line-drawing set if the set in use is.
static void input_print(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    input_stop_utf8(p, t);
    input_set_charset(p);
    p->cell.cell.data = sessions_utf8_one(p->ch);
    INPUT_S(t, collect_add, &p->cell.cell);

    sessions_utf8_copy(&p->last, &p->cell.cell.data);
    p->flags |= INPUT_LAST;
    input_attr_clear(&p->cell.cell, SESSIONS_ATTR_CHARSET);
}

// input_intermediate.
static void input_intermediate(struct sessions_input_parser *p) {
    if (p->ninterm == SESSIONS_INPUT_INTERM_SIZE - 1) {
        p->flags |= INPUT_DISCARD;
    } else {
        p->interm[p->ninterm++] = p->ch;
    }
}

// input_parameter.
static void input_parameter(struct sessions_input_parser *p) {
    if (p->nparam == SESSIONS_INPUT_PARAM_SIZE - 1) {
        p->flags |= INPUT_DISCARD;
    } else {
        p->param[p->nparam++] = p->ch;
    }
}

// input_input: a string's byte, unless the string has outgrown input-buffer-size.
static void input_input(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    size_t available = p->input_space;
    if (input_add(p->input.len, 1) >= available) {
        int64_t option = INPUT_T(t, global_option, STR("input-buffer-size"));
        size_t limit = option < 0 ? (size_t)SESSIONS_INPUT_BUF_DEFAULT_SIZE : (size_t)option;
        while (input_add(p->input.len, 1) >= available) {
            available = input_mul(available, 2);
            if (available > limit) {
                p->flags |= INPUT_DISCARD;
                return;
            }
            p->input_space = available;
        }
    }
    buf_put_byte(&p->input, (char)p->ch);
}

// input_top_bit_set: a byte of a UTF-8 character.
static void input_top_bit_set(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    p->flags &= ~INPUT_LAST;

    if (!p->utf8started) {
        p->utf8started = true;
        if (sessions_utf8_open(&p->utf8data, p->ch) != SESSIONS_UTF8_MORE) {
            input_stop_utf8(p, t);
        }
        return;
    }
    switch (sessions_utf8_append(&p->utf8data, p->ch)) {
    case SESSIONS_UTF8_MORE:
        return;
    case SESSIONS_UTF8_ERROR:
        input_stop_utf8(p, t);
        return;
    case SESSIONS_UTF8_DONE:
        break;
    }
    p->utf8started = false;

    sessions_utf8_copy(&p->cell.cell.data, &p->utf8data);
    INPUT_S(t, collect_add, &p->cell.cell);

    sessions_utf8_copy(&p->last, &p->cell.cell.data);
    p->flags |= INPUT_LAST;
}

// strtonum(s, 0, INT_MAX): digits only reach here; false for anything else or past INT_MAX.
static bool input_strtonum(str s, int32_t *out) {
    if (s.len == 0) {
        return false;
    }
    uint64_t n = 0;
    for (size_t i = 0; i < s.len; i++) {
        uint8_t c = (uint8_t)s.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        if (ckd_mul(&n, n, 10u) || ckd_add(&n, n, (uint64_t)(c - '0'))) {
            return false;
        }
    }
    if (n > INT32_MAX) {
        return false;
    }
    *out = (int32_t)n;
    return true;
}

// The parameter text.
static str input_param_text(const struct sessions_input_parser *p) {
    return (str){(const char *)p->param, p->nparam};
}

// input_split: the parameter text as a list; false for a number past INT_MAX or more than 23
// parameters.
static bool input_split(struct sessions_input_parser *p) {
    p->nparams = 0;
    if (p->nparam == 0) {
        return true;
    }
    str text = input_param_text(p);
    size_t start = 0;
    for (;;) {
        size_t end = start;
        while (end < text.len && text.ptr[end] != ';') {
            end++;
        }
        str out = str_slice(text, start, input_sub(end, start));
        struct sessions_input_param ip = {.kind = SESSIONS_INPUT_PARAM_MISSING};
        if (out.len != 0) {
            if (str_find(out, STR(":")) != out.len) {
                ip = (struct sessions_input_param){
                    .kind = SESSIONS_INPUT_PARAM_STRING,
                    .start = (uint8_t)start,
                    .len = (uint8_t)out.len,
                };
            } else {
                ip.kind = SESSIONS_INPUT_PARAM_NUMBER;
                if (!input_strtonum(out, &ip.number)) {
                    return false;
                }
            }
        }
        p->params[p->nparams++] = ip;
        if (p->nparams == SESSIONS_INPUT_MAX_PARAMS) {
            return false;
        }
        if (end == text.len) {
            return true;
        }
        start = input_add(end, 1);
    }
}

// input_get: parameter index, def when missing, at least min, -1 for a string.
static int32_t input_get(const struct sessions_input_parser *p, uint32_t index, int32_t min, int32_t def) {
    if (index >= p->nparams) {
        return def;
    }
    const struct sessions_input_param *ip = &p->params[index];
    switch (ip->kind) {
    case SESSIONS_INPUT_PARAM_MISSING:
        return def;
    case SESSIONS_INPUT_PARAM_STRING:
        return -1;
    case SESSIONS_INPUT_PARAM_NUMBER:
        break;
    }
    return ip->number < min ? min : ip->number;
}

// --- Requests to clients ------------------------------------------------------------------------

// The order requests are made in, across every pane (the order of a client's list).
static struct platform_mutex input_request_lock = PLATFORM_MUTEX_INIT;
static uint64_t input_next_request = 1;

static uint64_t input_request_seq(void) {
    platform_mutex_lock(&input_request_lock);
    uint64_t seq = input_next_request++;
    platform_mutex_unlock(&input_request_lock);
    return seq;
}

// input_make_request: added at the end; the first starts the timer.
static struct sessions_input_request *input_make_request(struct sessions_input_parser *p,
                                                         const struct sessions_input_target *t,
                                                         enum sessions_input_request_kind kind) {
    uint64_t now = INPUT_T(t, now_ms);
    if (p->nrequests == 0) {
        p->has_request_deadline = true;
        p->request_deadline = now + INPUT_REQUEST_TICK_MS;
    }
    if (p->nrequests == p->requests_cap) {
        size_t cap = p->requests_cap == 0 ? 4 : input_mul(p->requests_cap, 2);
        p->requests = p->requests == nullptr ? ALLOC(p->a, struct sessions_input_request, cap)
                                             : ALLOC_RESIZE(p->a, p->requests, p->requests_cap, cap);
        p->requests_cap = cap;
    }
    struct sessions_input_request *ir = &p->requests[p->nrequests++];
    *ir = (struct sessions_input_request){
        .seq = input_request_seq(),
        .kind = kind,
        .t = now,
        .end = SESSIONS_INPUT_END_ST,
    };
    buf_init(&ir->data, p->a);
    return ir;
}

// Takes request i out, its data now the caller's.
static struct sessions_input_request input_take_request(struct sessions_input_parser *p, size_t i) {
    struct sessions_input_request ir = p->requests[i];
    for (size_t j = i; input_add(j, 1) < p->nrequests; j++) {
        p->requests[j] = p->requests[input_add(j, 1)];
    }
    p->nrequests--;
    return ir;
}

static void input_free_request(struct sessions_input_parser *p, uint64_t seq) {
    for (size_t i = 0; i < p->nrequests; i++) {
        if (p->requests[i].seq == seq) {
            struct sessions_input_request ir = input_take_request(p, i);
            buf_drop(&ir.data);
            return;
        }
    }
}

// input_reply: a reply to the program, queued behind requests waiting for clients when add (so
// replies keep the order the program asked in).
static void input_reply(struct sessions_input_parser *p, const struct sessions_input_target *t, bool add, str text) {
    if (add && p->nrequests != 0) {
        struct sessions_input_request *ir = input_make_request(p, t, SESSIONS_INPUT_REQUEST_QUEUE);
        buf_put(&ir->data, text);
    } else {
        INPUT_T(t, reply, text);
    }
}

// input_reply with formatted text (a macro, so the format is checked against its arguments).
#define INPUT_REPLY_FORMAT(p, t, add, ...)                                                                             \
    do {                                                                                                               \
        struct buf reply_;                                                                                             \
        buf_init(&reply_, (p)->a);                                                                                     \
        buf_format(&reply_, __VA_ARGS__);                                                                              \
        input_reply(p, t, add, buf_str(&reply_));                                                                      \
        buf_drop(&reply_);                                                                                             \
    } while (0)

static str input_end_text(enum sessions_input_end end) {
    switch (end) {
    case SESSIONS_INPUT_END_BEL:
        return STR("\x07");
    case SESSIONS_INPUT_END_ST:
        break;
    }
    return STR("\x1b\\");
}

// input_osc_colour_reply: OSC n ; [idx ;] rgb:rrrr/gggg/bbbb, ended as the query was.
static void input_osc_colour_reply(struct sessions_input_parser *p, const struct sessions_input_target *t, bool add,
                                   uint32_t n, int32_t idx, int32_t c, enum sessions_input_end end) {
    if (c != -1) {
        c = sessions_colour_force_rgb(c);
    }
    if (c == -1) {
        return;
    }
    uint8_t r;
    uint8_t g;
    uint8_t b;
    sessions_colour_split_rgb(c, &r, &g, &b);
    str e = input_end_text(end);
    if (n == 4) {
        INPUT_REPLY_FORMAT(p, t, add, "\x1b]%u;%d;rgb:%02x%02x/%02x%02x/%02x%02x%.*s", n, idx, r, r, g, g, b, b,
                           (int)e.len, e.ptr);
    } else {
        INPUT_REPLY_FORMAT(p, t, add, "\x1b]%u;rgb:%02x%02x/%02x%02x/%02x%02x%.*s", n, r, r, g, g, b, b, (int)e.len,
                           e.ptr);
    }
}

// input_reply_clipboard's bytes: OSC 52 ;; base64 and the query's end.
static void input_clipboard_reply(str data, enum sessions_input_end end, struct buf *out) {
    buf_put(out, STR("\x1b]52;;"));
    if (data.len != 0) {
        sessions_base64_encode(data, out);
    }
    buf_put(out, input_end_text(end));
}

bool sessions_input_has_client_requests(const struct sessions_input_parser *p, uint32_t client) {
    for (size_t i = 0; i < p->nrequests; i++) {
        if (p->requests[i].has_client && p->requests[i].client == client) {
            return true;
        }
    }
    return false;
}

bool sessions_input_request_reply(struct sessions_input_parser *const *parsers, size_t n, uint32_t client,
                                  const struct sessions_input_reply *reply, size_t *index, uint64_t *seq) {
    // The client's requests in the order they were made: each time the one with the least number
    // past the last (numbers start at 1).
    uint64_t last = 0;
    for (;;) {
        bool found = false;
        size_t fi = 0;
        const struct sessions_input_request *f = nullptr;
        for (size_t i = 0; i < n; i++) {
            const struct sessions_input_parser *p = parsers[i];
            for (size_t j = 0; j < p->nrequests; j++) {
                const struct sessions_input_request *ir = &p->requests[j];
                if (!ir->has_client || ir->client != client || ir->seq <= last) {
                    continue;
                }
                if (!found || ir->seq < f->seq) {
                    found = true;
                    fi = i;
                    f = ir;
                }
            }
        }
        if (!found) {
            return false;
        }
        last = f->seq;
        if (f->kind != reply->kind ||
            (reply->kind == SESSIONS_INPUT_REQUEST_PALETTE && reply->idx != f->idx)) {
            input_free_request(parsers[fi], last);
            continue;
        }
        *index = fi;
        *seq = last;
        return true;
    }
}

void sessions_input_request_cancel(struct sessions_input_parser *const *parsers, size_t n, uint32_t client) {
    for (size_t i = 0; i < n; i++) {
        struct sessions_input_parser *p = parsers[i];
        size_t j = 0;
        while (j < p->nrequests) {
            if (p->requests[j].has_client && p->requests[j].client == client) {
                struct sessions_input_request ir = input_take_request(p, j);
                buf_drop(&ir.data);
            } else {
                j++;
            }
        }
    }
}

// input_request_clipboard_reply: the client's clipboard to the program, kept as a paste buffer
// too when get-clipboard is buffer (3).
static void input_clipboard_answer(struct sessions_input_parser *p, const struct sessions_input_target *t,
                                   const struct sessions_input_request *ir, str data) {
    int64_t state = INPUT_T(t, global_option, STR("get-clipboard"));
    if (state == 0 || state == 1) {
        return;
    }
    if (state == 3) {
        INPUT_T(t, paste_add, data);
    }
    enum sessions_input_end end = ir->idx == (int32_t)SESSIONS_INPUT_END_BEL ? SESSIONS_INPUT_END_BEL
                                                                              : SESSIONS_INPUT_END_ST;
    struct buf b;
    buf_init(&b, p->a);
    input_clipboard_reply(data, end, &b);
    INPUT_T(t, reply, buf_str(&b));
    buf_drop(&b);
}

void sessions_input_answer(struct sessions_input_parser *p, const struct sessions_input_target *t, uint64_t found,
                           const struct sessions_input_reply *reply) {
    bool complete = false;
    while (p->nrequests != 0) {
        if (complete && p->requests[0].kind != SESSIONS_INPUT_REQUEST_QUEUE) {
            break;
        }
        struct sessions_input_request ir = input_take_request(p, 0);
        if (ir.kind == SESSIONS_INPUT_REQUEST_QUEUE) {
            INPUT_T(t, reply, buf_str(&ir.data));
        } else if (ir.seq == found) {
            switch (reply->kind) {
            case SESSIONS_INPUT_REQUEST_PALETTE:
                input_osc_colour_reply(p, t, false, 4, reply->idx, reply->colour, ir.end);
                break;
            case SESSIONS_INPUT_REQUEST_CLIPBOARD:
                input_clipboard_answer(p, t, &ir, reply->data);
                break;
            case SESSIONS_INPUT_REQUEST_QUEUE:
                break;
            }
            complete = true;
        }
        buf_drop(&ir.data);
    }
}

// input_add_request: asks the most recently active client showing the pane, or answers at once
// from a window client's palette. False when no client can be asked.
static bool input_add_request(struct sessions_input_parser *p, const struct sessions_input_target *t,
                              enum sessions_input_request_kind kind, int32_t idx) {
    if (!INPUT_T(t, is_pane)) {
        return false;
    }
    uint32_t client;
    if (!INPUT_T(t, request_client, &client)) {
        return false;
    }
    enum sessions_input_end end = p->input_end;
    struct sessions_input_request *ir = input_make_request(p, t, kind);
    ir->has_client = true;
    ir->client = client;
    ir->idx = idx;
    ir->end = end;

    // A window said its palette when it attached: answer from that, as its terminal's reply would
    // be (input_request_reply), among this pane's requests.
    int32_t colour;
    if (kind == SESSIONS_INPUT_REQUEST_PALETTE && INPUT_T(t, client_palette, client, idx, &colour)) {
        if (colour != -1) {
            struct sessions_input_reply reply = {.kind = SESSIONS_INPUT_REQUEST_PALETTE, .idx = idx, .colour = colour};
            struct sessions_input_parser *me[1] = {p};
            size_t i;
            uint64_t found;
            if (sessions_input_request_reply(me, 1, client, &reply, &i, &found)) {
                sessions_input_answer(p, t, found, &reply);
            }
        }
        return true;
    }

    switch (kind) {
    case SESSIONS_INPUT_REQUEST_PALETTE:
        INPUT_T(t, client_query_palette, client, idx);
        break;
    case SESSIONS_INPUT_REQUEST_CLIPBOARD:
        INPUT_T(t, client_query_clipboard, client);
        break;
    case SESSIONS_INPUT_REQUEST_QUEUE:
        break;
    }
    return true;
}

// input_request_timer_callback: requests older than 500 ms go, a queued reply sent as it goes; the
// timer runs on while any are left.
static void input_request_timer(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    uint64_t now = INPUT_T(t, now_ms);
    size_t i = 0;
    while (i < p->nrequests) {
        if (p->requests[i].t >= now - INPUT_REQUEST_TIMEOUT_MS) {
            i++;
            continue;
        }
        struct sessions_input_request ir = input_take_request(p, i);
        if (ir.kind == SESSIONS_INPUT_REQUEST_QUEUE) {
            INPUT_T(t, reply, buf_str(&ir.data));
        }
        buf_drop(&ir.data);
    }
    if (p->nrequests != 0) {
        p->has_request_deadline = true;
        p->request_deadline = now + INPUT_REQUEST_TICK_MS;
    }
}

// --- C0, ESC and CSI ----------------------------------------------------------------------------

// HT: to the next tab stop, or the last column if none, never past the end of the line. Over
// blanks alike it writes one tab cell, so a copy gets the tab back.
static void input_tab(const struct sessions_input_target *t) {
    uint32_t sx = INPUT_S(t, size_x);
    uint32_t cx = INPUT_S(t, cx);
    if (cx >= sx - 1u) {
        return;
    }
    uint32_t last = sx - 1u;
    uint32_t line = INPUT_S(t, cy) + INPUT_S(t, hsize);
    struct sessions_grid_cell first;
    INPUT_S(t, cell_at, cx, line, &first);
    bool has_content = false;
    for (;;) {
        if (!has_content) {
            struct sessions_grid_cell gc;
            INPUT_S(t, cell_at, cx, line, &gc);
            if (gc.data.size != 1 || gc.data.data[0] != ' ' || !sessions_grid_cells_look_equal(&gc, &first)) {
                has_content = true;
            }
        }
        cx++;
        if (INPUT_S(t, tab_is_set, cx)) {
            break;
        }
        if (cx >= last) {
            break;
        }
    }

    uint32_t width = cx - INPUT_S(t, cx);
    // A tab cell holds at most UTF8_SIZE columns of spaces.
    if (has_content || width > SESSIONS_UTF8_SIZE) {
        INPUT_S(t, set_cx, cx);
    } else {
        struct sessions_grid_cell gc;
        INPUT_S(t, cell_at, INPUT_S(t, cx), line, &gc);
        sessions_grid_set_tab(&gc, width);
        INPUT_S(t, collect_add, &gc);
    }
}

// input_c0_dispatch.
static void input_c0_dispatch(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    input_stop_utf8(p, t);

    switch (p->ch) {
    case 0x07:
        if (INPUT_T(t, is_pane)) {
            INPUT_T(t, bell);
        }
        break;
    case 0x08:
        INPUT_S(t, backspace);
        break;
    case 0x09:
        input_tab(t);
        break;
    case 0x0a:
    case 0x0b:
    case 0x0c:
        INPUT_S(t, linefeed, false, p->cell.cell.bg);
        if ((INPUT_S(t, mode) & SESSIONS_MODE_CRLF) != 0) {
            INPUT_S(t, carriage_return);
        }
        break;
    case 0x0d:
        INPUT_S(t, carriage_return);
        break;
    case 0x0e:
        p->cell.set = 1;
        break;
    case 0x0f:
        p->cell.set = 0;
        break;
    default:
        break;
    }
    p->flags &= ~INPUT_LAST;
}

// The ESC sequences tmux knows (input_esc_table), by final byte and intermediates.
enum input_esc : uint8_t {
    INPUT_ESC_DECALN,
    INPUT_ESC_DECDHL_BOTTOM,
    INPUT_ESC_DECDHL_TOP,
    INPUT_ESC_DECDWL,
    INPUT_ESC_DECKPAM,
    INPUT_ESC_DECKPNM,
    INPUT_ESC_DECRC,
    INPUT_ESC_DECSC,
    INPUT_ESC_DECSWL,
    INPUT_ESC_HTS,
    INPUT_ESC_IND,
    INPUT_ESC_NEL,
    INPUT_ESC_RI,
    INPUT_ESC_RIS,
    INPUT_ESC_SCSG0_OFF,
    INPUT_ESC_SCSG0_ON,
    INPUT_ESC_SCSG1_OFF,
    INPUT_ESC_SCSG1_ON,
    INPUT_ESC_ST,
};

struct input_esc_entry {
    const char *interm;
    char ch;
    enum input_esc type;
};

static const struct input_esc_entry input_esc_table[] = {
    {"(", '0', INPUT_ESC_SCSG0_ON},   {")", '0', INPUT_ESC_SCSG1_ON},    {"#", '3', INPUT_ESC_DECDHL_TOP},
    {"#", '4', INPUT_ESC_DECDHL_BOTTOM}, {"#", '5', INPUT_ESC_DECSWL},   {"#", '6', INPUT_ESC_DECDWL},
    {"", '7', INPUT_ESC_DECSC},       {"", '8', INPUT_ESC_DECRC},        {"#", '8', INPUT_ESC_DECALN},
    {"", '=', INPUT_ESC_DECKPAM},     {"", '>', INPUT_ESC_DECKPNM},      {"(", 'B', INPUT_ESC_SCSG0_OFF},
    {")", 'B', INPUT_ESC_SCSG1_OFF},  {"", 'D', INPUT_ESC_IND},          {"", 'E', INPUT_ESC_NEL},
    {"", 'H', INPUT_ESC_HTS},         {"", 'M', INPUT_ESC_RI},           {"", '\\', INPUT_ESC_ST},
    {"", 'c', INPUT_ESC_RIS},
};

static str input_interm_text(const struct sessions_input_parser *p) {
    return (str){(const char *)p->interm, p->ninterm};
}

// input_esc_dispatch.
static void input_esc_dispatch(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    const struct input_esc_entry *entry = nullptr;
    for (size_t i = 0; i < sizeof input_esc_table / sizeof input_esc_table[0]; i++) {
        if ((uint8_t)input_esc_table[i].ch == p->ch &&
            str_eq(str_from(input_esc_table[i].interm), input_interm_text(p))) {
            entry = &input_esc_table[i];
            break;
        }
    }
    if (entry == nullptr) {
        return;
    }

    switch (entry->type) {
    case INPUT_ESC_RIS:
        INPUT_T(t, palette_clear);
        input_reset_cell(p);
        INPUT_S(t, reset);
        INPUT_S(t, full_redraw);
        break;
    case INPUT_ESC_IND:
        INPUT_S(t, linefeed, false, p->cell.cell.bg);
        break;
    case INPUT_ESC_NEL:
        INPUT_S(t, carriage_return);
        INPUT_S(t, linefeed, false, p->cell.cell.bg);
        break;
    case INPUT_ESC_HTS:
        if (INPUT_S(t, cx) < INPUT_S(t, size_x)) {
            INPUT_S(t, tab_set, INPUT_S(t, cx));
        }
        break;
    case INPUT_ESC_RI:
        INPUT_S(t, reverse_index, p->cell.cell.bg);
        break;
    case INPUT_ESC_DECKPAM:
        INPUT_S(t, mode_set, SESSIONS_MODE_KKEYPAD);
        break;
    case INPUT_ESC_DECKPNM:
        INPUT_S(t, mode_clear, SESSIONS_MODE_KKEYPAD);
        break;
    case INPUT_ESC_DECSC:
        input_save_state(p, t);
        break;
    case INPUT_ESC_DECRC:
        input_restore_state(p, t);
        break;
    case INPUT_ESC_DECALN:
        INPUT_S(t, alignment_test);
        break;
    case INPUT_ESC_DECDHL_TOP:
        INPUT_S(t, line_size, SESSIONS_GRID_LINE_DOUBLE_TOP);
        break;
    case INPUT_ESC_DECDHL_BOTTOM:
        INPUT_S(t, line_size, SESSIONS_GRID_LINE_DOUBLE_BOTTOM);
        break;
    case INPUT_ESC_DECSWL:
        INPUT_S(t, line_size, 0);
        break;
    case INPUT_ESC_DECDWL:
        INPUT_S(t, line_size, SESSIONS_GRID_LINE_DOUBLE_WIDTH);
        break;
    case INPUT_ESC_SCSG0_ON:
        p->cell.g0set = 1;
        break;
    case INPUT_ESC_SCSG0_OFF:
        p->cell.g0set = 0;
        break;
    case INPUT_ESC_SCSG1_ON:
        p->cell.g1set = 1;
        break;
    case INPUT_ESC_SCSG1_OFF:
        p->cell.g1set = 0;
        break;
    case INPUT_ESC_ST:
        // ST ends an OSC, but the state change already did.
        break;
    }
    p->flags &= ~INPUT_LAST;
}

// The CSI sequences tmux knows (input_csi_table).
enum input_csi : uint8_t {
    INPUT_CSI_CBT,
    INPUT_CSI_CNL,
    INPUT_CSI_CPL,
    INPUT_CSI_CUB,
    INPUT_CSI_CUD,
    INPUT_CSI_CUF,
    INPUT_CSI_CUP,
    INPUT_CSI_CUU,
    INPUT_CSI_DA,
    INPUT_CSI_DA_TWO,
    INPUT_CSI_DCH,
    INPUT_CSI_DECSCUSR,
    INPUT_CSI_DECSTBM,
    INPUT_CSI_DL,
    INPUT_CSI_DSR,
    INPUT_CSI_DSR_PRIVATE,
    INPUT_CSI_ECH,
    INPUT_CSI_ED,
    INPUT_CSI_EL,
    INPUT_CSI_HPA,
    INPUT_CSI_ICH,
    INPUT_CSI_IL,
    INPUT_CSI_MODOFF,
    INPUT_CSI_MODSET,
    INPUT_CSI_QUERY_PRIVATE,
    INPUT_CSI_RCP,
    INPUT_CSI_REP,
    INPUT_CSI_RM,
    INPUT_CSI_RM_PRIVATE,
    INPUT_CSI_SCP,
    INPUT_CSI_SD,
    INPUT_CSI_SGR,
    INPUT_CSI_SM,
    INPUT_CSI_SM_GRAPHICS,
    INPUT_CSI_SM_PRIVATE,
    INPUT_CSI_SU,
    INPUT_CSI_TBC,
    INPUT_CSI_VPA,
    INPUT_CSI_WINOPS,
    INPUT_CSI_XDA,
};

struct input_csi_entry {
    const char *interm;
    char ch;
    enum input_csi type;
};

static const struct input_csi_entry input_csi_table[] = {
    {"", '@', INPUT_CSI_ICH},          {"", 'A', INPUT_CSI_CUU},        {"", 'B', INPUT_CSI_CUD},
    {"", 'C', INPUT_CSI_CUF},          {"", 'D', INPUT_CSI_CUB},        {"", 'E', INPUT_CSI_CNL},
    {"", 'F', INPUT_CSI_CPL},          {"", 'G', INPUT_CSI_HPA},        {"", 'H', INPUT_CSI_CUP},
    {"", 'J', INPUT_CSI_ED},           {"", 'K', INPUT_CSI_EL},         {"", 'L', INPUT_CSI_IL},
    {"", 'M', INPUT_CSI_DL},           {"", 'P', INPUT_CSI_DCH},        {"", 'S', INPUT_CSI_SU},
    {"?", 'S', INPUT_CSI_SM_GRAPHICS}, {"", 'T', INPUT_CSI_SD},         {"", 'X', INPUT_CSI_ECH},
    {"", 'Z', INPUT_CSI_CBT},          {"", '`', INPUT_CSI_HPA},        {"", 'b', INPUT_CSI_REP},
    {"", 'c', INPUT_CSI_DA},           {">", 'c', INPUT_CSI_DA_TWO},    {"", 'd', INPUT_CSI_VPA},
    {"", 'f', INPUT_CSI_CUP},          {"", 'g', INPUT_CSI_TBC},        {"", 'h', INPUT_CSI_SM},
    {"?", 'h', INPUT_CSI_SM_PRIVATE},  {"", 'l', INPUT_CSI_RM},         {"?", 'l', INPUT_CSI_RM_PRIVATE},
    {"", 'm', INPUT_CSI_SGR},          {">", 'm', INPUT_CSI_MODSET},    {"", 'n', INPUT_CSI_DSR},
    {">", 'n', INPUT_CSI_MODOFF},      {"?", 'n', INPUT_CSI_DSR_PRIVATE}, {"?$", 'p', INPUT_CSI_QUERY_PRIVATE},
    {" ", 'q', INPUT_CSI_DECSCUSR},    {">", 'q', INPUT_CSI_XDA},       {"", 'r', INPUT_CSI_DECSTBM},
    {"", 's', INPUT_CSI_SCP},          {"", 't', INPUT_CSI_WINOPS},     {"", 'u', INPUT_CSI_RCP},
};

// The count most CSI sequences take: the first parameter, 1 when missing, at least 1; false (and
// nothing done) for a sub-parameter string.
static bool input_count(const struct sessions_input_parser *p, uint32_t *n) {
    int32_t v = input_get(p, 0, 1, 1);
    if (v == -1) {
        return false;
    }
    *n = (uint32_t)v;
    return true;
}

// 1 for a mode set, 2 for one not (DECRQM's answer).
static int input_on_off(uint32_t bit) {
    return bit != 0 ? 1 : 2;
}

// input_report_current_theme: CSI ? 997 ; 1 (dark) or 2 (light) n.
static void input_report_current_theme(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if (!INPUT_T(t, is_pane)) {
        return;
    }
    enum sessions_theme theme = INPUT_T(t, theme);
    INPUT_T(t, set_last_theme, theme);
    INPUT_T(t, pane_flags_clear, SESSIONS_PANE_THEMECHANGED);
    switch (theme) {
    case SESSIONS_THEME_DARK:
        input_reply(p, t, false, STR("\x1b[?997;1n"));
        break;
    case SESSIONS_THEME_LIGHT:
        input_reply(p, t, false, STR("\x1b[?997;2n"));
        break;
    case SESSIONS_THEME_UNKNOWN:
        break;
    }
}

// REP: the last character again, n times, to the end of the line at most.
static void input_csi_rep(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    int32_t n = input_get(p, 0, 1, 1);
    if (n == -1) {
        return;
    }
    int64_t m = (int64_t)INPUT_S(t, size_x) - (int64_t)INPUT_S(t, cx);
    if ((int64_t)n > m) {
        n = (int32_t)m;
    }
    if ((p->flags & INPUT_LAST) == 0) {
        return;
    }
    input_set_charset(p);
    sessions_utf8_copy(&p->cell.cell.data, &p->last);
    for (int32_t i = 0; i < n; i++) {
        INPUT_S(t, collect_add, &p->cell.cell);
    }
}

// DECRQM for the private modes tmux answers.
static void input_csi_query_private(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    uint32_t mode = INPUT_S(t, mode);
    switch (input_get(p, 0, 0, 0)) {
    case 12: {
        // Cursor blink: 1 blinking, 2 steady.
        int n;
        if (INPUT_S(t, cursor_style) != SESSIONS_SCREEN_CURSOR_DEFAULT ||
            (mode & SESSIONS_MODE_CURSOR_BLINKING_SET) != 0) {
            n = (mode & SESSIONS_MODE_CURSOR_BLINKING) != 0 ? 1 : 2;
        } else {
            int64_t o = INPUT_T(t, is_pane) ? INPUT_T(t, pane_option, STR("cursor-style"))
                                            : INPUT_T(t, global_option, STR("cursor-style"));
            // Blinking for 1, 3 and 5; steady for 0, 2, 4 and 6.
            n = o == 1 || o == 3 || o == 5 ? 1 : 2;
        }
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?12;%d$y", n);
        break;
    }
    case 2004:
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?2004;%d$y", input_on_off(mode & SESSIONS_MODE_BRACKETPASTE));
        break;
    case 1004:
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?1004;%d$y", input_on_off(mode & SESSIONS_MODE_FOCUSON));
        break;
    case 1006:
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?1006;%d$y", input_on_off(mode & SESSIONS_MODE_MOUSE_SGR));
        break;
    case 2031:
        input_reply(p, t, true, STR("\x1b[?2031;2$y"));
        break;
    default:
        break;
    }
}

// input_csi_dispatch_rm.
static void input_csi_rm(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    for (uint32_t i = 0; i < p->nparams; i++) {
        switch (input_get(p, i, 0, -1)) {
        case 4:
            INPUT_S(t, mode_clear, SESSIONS_MODE_INSERT);
            break;
        case 34:
            INPUT_S(t, mode_set, SESSIONS_MODE_CURSOR_VERY_VISIBLE);
            break;
        default:
            break;
        }
    }
}

// input_csi_dispatch_rm_private.
static void input_csi_rm_private(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    for (uint32_t i = 0; i < p->nparams; i++) {
        switch (input_get(p, i, 0, -1)) {
        case 1:
            INPUT_S(t, mode_clear, SESSIONS_MODE_KCURSOR);
            break;
        case 3:
            INPUT_S(t, cursor_move, 0, 0, true);
            INPUT_S(t, clear_screen, p->cell.cell.bg);
            break;
        case 6:
            INPUT_S(t, mode_clear, SESSIONS_MODE_ORIGIN);
            INPUT_S(t, cursor_move, 0, 0, true);
            break;
        case 7:
            INPUT_S(t, mode_clear, SESSIONS_MODE_WRAP);
            break;
        case 12:
            INPUT_S(t, mode_clear, SESSIONS_MODE_CURSOR_BLINKING);
            INPUT_S(t, mode_set, SESSIONS_MODE_CURSOR_BLINKING_SET);
            break;
        case 25:
            INPUT_S(t, mode_clear, SESSIONS_MODE_CURSOR);
            break;
        case 1000:
        case 1001:
        case 1002:
        case 1003:
            INPUT_S(t, mode_clear, SESSIONS_ALL_MOUSE_MODES);
            break;
        case 1004:
            INPUT_S(t, mode_clear, SESSIONS_MODE_FOCUSON);
            break;
        case 1005:
            INPUT_S(t, mode_clear, SESSIONS_MODE_MOUSE_UTF8);
            break;
        case 1006:
            INPUT_S(t, mode_clear, SESSIONS_MODE_MOUSE_SGR);
            break;
        case 47:
        case 1047:
            INPUT_S(t, alternate_off, &p->cell.cell, false);
            break;
        case 1049:
            INPUT_S(t, alternate_off, &p->cell.cell, true);
            break;
        case 2004:
            INPUT_S(t, mode_clear, SESSIONS_MODE_BRACKETPASTE);
            break;
        case 2031:
            INPUT_S(t, mode_clear, SESSIONS_MODE_THEME_UPDATES);
            if (INPUT_T(t, is_pane)) {
                INPUT_T(t, pane_flags_clear, SESSIONS_PANE_THEMECHANGED);
            }
            break;
        case 2026:
            INPUT_S(t, stop_sync);
            if (INPUT_T(t, is_pane)) {
                INPUT_T(t, pane_flags_set, SESSIONS_PANE_REDRAW);
            }
            break;
        default:
            break;
        }
    }
}

// input_csi_dispatch_sm.
static void input_csi_sm(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    for (uint32_t i = 0; i < p->nparams; i++) {
        switch (input_get(p, i, 0, -1)) {
        case 4:
            INPUT_S(t, mode_set, SESSIONS_MODE_INSERT);
            break;
        case 34:
            INPUT_S(t, mode_clear, SESSIONS_MODE_CURSOR_VERY_VISIBLE);
            break;
        default:
            break;
        }
    }
}

// input_csi_dispatch_sm_private.
static void input_csi_sm_private(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    struct sessions_grid_cell gc = p->cell.cell;
    for (uint32_t i = 0; i < p->nparams; i++) {
        switch (input_get(p, i, 0, -1)) {
        case 1:
            INPUT_S(t, mode_set, SESSIONS_MODE_KCURSOR);
            break;
        case 3:
            INPUT_S(t, cursor_move, 0, 0, true);
            INPUT_S(t, clear_screen, p->cell.cell.bg);
            break;
        case 6:
            INPUT_S(t, mode_set, SESSIONS_MODE_ORIGIN);
            INPUT_S(t, cursor_move, 0, 0, true);
            break;
        case 7:
            INPUT_S(t, mode_set, SESSIONS_MODE_WRAP);
            break;
        case 12:
            INPUT_S(t, mode_set, SESSIONS_MODE_CURSOR_BLINKING);
            INPUT_S(t, mode_set, SESSIONS_MODE_CURSOR_BLINKING_SET);
            break;
        case 25:
            INPUT_S(t, mode_set, SESSIONS_MODE_CURSOR);
            break;
        case 1000:
            INPUT_S(t, mode_clear, SESSIONS_ALL_MOUSE_MODES);
            INPUT_S(t, mode_set, SESSIONS_MODE_MOUSE_STANDARD);
            break;
        case 1002:
            INPUT_S(t, mode_clear, SESSIONS_ALL_MOUSE_MODES);
            INPUT_S(t, mode_set, SESSIONS_MODE_MOUSE_BUTTON);
            break;
        case 1003:
            INPUT_S(t, mode_clear, SESSIONS_ALL_MOUSE_MODES);
            INPUT_S(t, mode_set, SESSIONS_MODE_MOUSE_ALL);
            break;
        case 1004:
            INPUT_S(t, mode_set, SESSIONS_MODE_FOCUSON);
            break;
        case 1005:
            INPUT_S(t, mode_set, SESSIONS_MODE_MOUSE_UTF8);
            break;
        case 1006:
            INPUT_S(t, mode_set, SESSIONS_MODE_MOUSE_SGR);
            break;
        case 47:
        case 1047:
            INPUT_S(t, alternate_on, &gc, false);
            break;
        case 1049:
            INPUT_S(t, alternate_on, &gc, true);
            break;
        case 2004:
            INPUT_S(t, mode_set, SESSIONS_MODE_BRACKETPASTE);
            break;
        case 2031:
            INPUT_S(t, mode_set, SESSIONS_MODE_THEME_UPDATES);
            if (INPUT_T(t, is_pane)) {
                enum sessions_theme theme = INPUT_T(t, theme);
                INPUT_T(t, set_last_theme, theme);
                INPUT_T(t, pane_flags_clear, SESSIONS_PANE_THEMECHANGED);
            }
            break;
        case 2026:
            INPUT_S(t, start_sync);
            break;
        default:
            break;
        }
    }
}

// XTSMGRAPHICS: the sixel colour registers, or "failure" for anything else asked.
static void input_csi_sm_graphics(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if (p->nparams > 3) {
        return;
    }
    int32_t n = input_get(p, 0, 0, 0);
    int32_t m = input_get(p, 1, 0, 0);
    int32_t o = input_get(p, 2, 0, 0);
    if (n == 1 && (m == 1 || m == 2 || m == 4)) {
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?%d;0;%uS", n, SESSIONS_SIXEL_COLOUR_REGISTERS);
    } else {
        INPUT_REPLY_FORMAT(p, t, true, "\x1b[?%d;3;%dS", n, o);
    }
}

// input_csi_dispatch_winops: sizes answered, titles pushed and popped, the rest read past.
static void input_csi_winops(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    uint32_t x = INPUT_S(t, size_x);
    uint32_t y = INPUT_S(t, size_y);
    bool pane = INPUT_T(t, is_pane);
    uint32_t xpixel = 0;
    uint32_t ypixel = 0;
    if (pane) {
        INPUT_T(t, pixel_size, &xpixel, &ypixel);
    }

    uint32_t m = 0;
    for (;;) {
        int32_t n = input_get(p, m, 0, -1);
        if (n == -1) {
            break;
        }
        switch (n) {
        case 1:
        case 2:
        case 5:
        case 6:
        case 7:
        case 11:
        case 13:
        case 20:
        case 21:
        case 24:
            break;
        case 3:
        case 4:
        case 8:
            m++;
            if (input_get(p, m, 0, -1) == -1) {
                return;
            }
            m++;
            if (input_get(p, m, 0, -1) == -1) {
                return;
            }
            break;
        case 9:
        case 10:
            m++;
            if (input_get(p, m, 0, -1) == -1) {
                return;
            }
            break;
        case 14:
            if (pane) {
                INPUT_REPLY_FORMAT(p, t, true, "\x1b[4;%u;%ut", y * ypixel, x * xpixel);
            }
            break;
        case 15:
            if (pane) {
                INPUT_REPLY_FORMAT(p, t, true, "\x1b[5;%u;%ut", y * ypixel, x * xpixel);
            }
            break;
        case 16:
            if (pane) {
                INPUT_REPLY_FORMAT(p, t, true, "\x1b[6;%u;%ut", ypixel, xpixel);
            }
            break;
        case 18:
            INPUT_REPLY_FORMAT(p, t, true, "\x1b[8;%u;%ut", y, x);
            break;
        case 19:
            INPUT_REPLY_FORMAT(p, t, true, "\x1b[9;%u;%ut", y, x);
            break;
        case 22:
            m++;
            switch (input_get(p, m, 0, -1)) {
            case -1:
                return;
            case 0:
            case 2:
                INPUT_S(t, push_title);
                break;
            default:
                break;
            }
            break;
        case 23:
            m++;
            switch (input_get(p, m, 0, -1)) {
            case -1:
                return;
            case 0:
            case 2:
                INPUT_S(t, pop_title);
                if (pane) {
                    INPUT_T(t, title_changed);
                }
                break;
            default:
                break;
            }
            break;
        default:
            break;
        }
        m++;
    }
}

// input_csi_dispatch_sgr_256_do: always takes the colour's parameter.
static void input_sgr_256(struct sessions_input_parser *p, int32_t fgbg, int32_t c) {
    struct sessions_grid_cell *gc = &p->cell.cell;
    if (c == -1 || c > 255) {
        if (fgbg == 38) {
            gc->fg = 8;
        } else if (fgbg == 48) {
            gc->bg = 8;
        }
    } else if (fgbg == 38) {
        gc->fg = input_colour_256(c);
    } else if (fgbg == 48) {
        gc->bg = input_colour_256(c);
    } else if (fgbg == 58) {
        gc->us = input_colour_256(c);
    }
}

static bool input_byte_value(int32_t v) {
    return v >= 0 && v <= 255;
}

// input_csi_dispatch_sgr_rgb_do: false, and nothing set, unless all three are 0-255.
static bool input_sgr_rgb(struct sessions_input_parser *p, int32_t fgbg, int32_t r, int32_t g, int32_t b) {
    if (!input_byte_value(r) || !input_byte_value(g) || !input_byte_value(b)) {
        return false;
    }
    int32_t c = sessions_colour_join_rgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
    struct sessions_grid_cell *gc = &p->cell.cell;
    if (fgbg == 38) {
        gc->fg = c;
    } else if (fgbg == 48) {
        gc->bg = c;
    } else if (fgbg == 58) {
        gc->us = c;
    }
    return true;
}

// input_csi_dispatch_sgr_colon: an SGR parameter with sub-parameters (4:3, 38:2::r:g:b).
static void input_sgr_colon(struct sessions_input_parser *p, str s) {
    int32_t v[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int n = 0;
    size_t start = 0;
    for (;;) {
        size_t end = start;
        while (end < s.len && s.ptr[end] != ':') {
            end++;
        }
        str out = str_slice(s, start, input_sub(end, start));
        if (out.len != 0) {
            int32_t value = 0;
            bool ok = input_strtonum(out, &value);
            v[n] = ok ? value : 0;
            n++;
            if (!ok || n == 8) {
                return;
            }
        } else {
            n++;
            if (n == 8) {
                return;
            }
        }
        if (end == s.len) {
            break;
        }
        start = input_add(end, 1);
    }

    if (n == 0) {
        return;
    }
    struct sessions_grid_cell *gc = &p->cell.cell;
    if (v[0] == 4) {
        if (n != 2) {
            return;
        }
        uint32_t style;
        switch (v[1]) {
        case 0:
            style = 0;
            break;
        case 1:
            style = SESSIONS_ATTR_UNDERSCORE;
            break;
        case 2:
            style = SESSIONS_ATTR_UNDERSCORE_2;
            break;
        case 3:
            style = SESSIONS_ATTR_UNDERSCORE_3;
            break;
        case 4:
            style = SESSIONS_ATTR_UNDERSCORE_4;
            break;
        case 5:
            style = SESSIONS_ATTR_UNDERSCORE_5;
            break;
        default:
            return;
        }
        input_attr_clear(gc, INPUT_ALL_UNDERSCORE);
        input_attr_set(gc, style);
        return;
    }
    if (n < 2 || (v[0] != 38 && v[0] != 48 && v[0] != 58)) {
        return;
    }
    switch (v[1]) {
    case 2: {
        if (n < 3) {
            return;
        }
        int i = n == 5 ? 2 : 3;
        if (n < i + 3) {
            return;
        }
        (void)input_sgr_rgb(p, v[0], v[i], v[i + 1], v[i + 2]);
        break;
    }
    case 5:
        if (n < 3) {
            return;
        }
        input_sgr_256(p, v[0], v[2]);
        break;
    default:
        break;
    }
}

// input_csi_dispatch_sgr.
static void input_csi_sgr(struct sessions_input_parser *p) {
    if (p->nparams == 0) {
        p->cell.cell = sessions_grid_default_cell;
        return;
    }

    uint32_t i = 0;
    while (i < p->nparams) {
        const struct sessions_input_param *ip = &p->params[i];
        if (ip->kind == SESSIONS_INPUT_PARAM_STRING) {
            input_sgr_colon(p, str_slice(input_param_text(p), ip->start, ip->len));
            i++;
            continue;
        }
        int32_t n = input_get(p, i, 0, 0);
        if (n == -1) {
            i++;
            continue;
        }

        if (n == 38 || n == 48 || n == 58) {
            i++;
            switch (input_get(p, i, 0, -1)) {
            case 2: {
                int32_t r = input_get(p, i + 1, 0, -1);
                int32_t g = input_get(p, i + 2, 0, -1);
                int32_t b = input_get(p, i + 3, 0, -1);
                if (input_sgr_rgb(p, n, r, g, b)) {
                    i += 3;
                }
                break;
            }
            case 5: {
                int32_t c = input_get(p, i + 1, 0, -1);
                input_sgr_256(p, n, c);
                i++;
                break;
            }
            default:
                break;
            }
            i++;
            continue;
        }

        struct sessions_grid_cell *gc = &p->cell.cell;
        if (n >= 30 && n <= 37) {
            gc->fg = n - 30;
        } else if (n >= 40 && n <= 47) {
            gc->bg = n - 40;
        } else if (n >= 90 && n <= 97) {
            gc->fg = n;
        } else if (n >= 100 && n <= 107) {
            gc->bg = n - 10;
        } else {
            switch (n) {
            case 0: {
                uint32_t link = gc->link;
                *gc = sessions_grid_default_cell;
                gc->link = link;
                break;
            }
            case 1:
                input_attr_set(gc, SESSIONS_ATTR_BRIGHT);
                break;
            case 2:
                input_attr_set(gc, SESSIONS_ATTR_DIM);
                break;
            case 3:
                input_attr_set(gc, SESSIONS_ATTR_ITALICS);
                break;
            case 4:
                input_attr_clear(gc, INPUT_ALL_UNDERSCORE);
                input_attr_set(gc, SESSIONS_ATTR_UNDERSCORE);
                break;
            case 5:
            case 6:
                input_attr_set(gc, SESSIONS_ATTR_BLINK);
                break;
            case 7:
                input_attr_set(gc, SESSIONS_ATTR_REVERSE);
                break;
            case 8:
                input_attr_set(gc, SESSIONS_ATTR_HIDDEN);
                break;
            case 9:
                input_attr_set(gc, SESSIONS_ATTR_STRIKETHROUGH);
                break;
            case 21:
                input_attr_clear(gc, INPUT_ALL_UNDERSCORE);
                input_attr_set(gc, SESSIONS_ATTR_UNDERSCORE_2);
                break;
            case 22:
                input_attr_clear(gc, (uint32_t)SESSIONS_ATTR_BRIGHT | (uint32_t)SESSIONS_ATTR_DIM);
                break;
            case 23:
                input_attr_clear(gc, SESSIONS_ATTR_ITALICS);
                break;
            case 24:
                input_attr_clear(gc, INPUT_ALL_UNDERSCORE);
                break;
            case 25:
                input_attr_clear(gc, SESSIONS_ATTR_BLINK);
                break;
            case 27:
                input_attr_clear(gc, SESSIONS_ATTR_REVERSE);
                break;
            case 28:
                input_attr_clear(gc, SESSIONS_ATTR_HIDDEN);
                break;
            case 29:
                input_attr_clear(gc, SESSIONS_ATTR_STRIKETHROUGH);
                break;
            case 39:
                gc->fg = 8;
                break;
            case 49:
                gc->bg = 8;
                break;
            case 53:
                input_attr_set(gc, SESSIONS_ATTR_OVERLINE);
                break;
            case 55:
                input_attr_clear(gc, SESSIONS_ATTR_OVERLINE);
                break;
            case 59:
                gc->us = 8;
                break;
            default:
                break;
            }
        }
        i++;
    }
}

// input_csi_dispatch.
static void input_csi_dispatch(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    if (!input_split(p)) {
        return;
    }
    const struct input_csi_entry *entry = nullptr;
    for (size_t i = 0; i < sizeof input_csi_table / sizeof input_csi_table[0]; i++) {
        if ((uint8_t)input_csi_table[i].ch == p->ch &&
            str_eq(str_from(input_csi_table[i].interm), input_interm_text(p))) {
            entry = &input_csi_table[i];
            break;
        }
    }
    if (entry == nullptr) {
        return;
    }
    int32_t bg = p->cell.cell.bg;
    uint32_t count;

    switch (entry->type) {
    case INPUT_CSI_CBT: {
        // The previous tab stop, n times.
        uint32_t cx = INPUT_S(t, cx);
        uint32_t sx = INPUT_S(t, size_x);
        if (cx > sx - 1u) {
            cx = sx - 1u;
        }
        int32_t n = input_get(p, 0, 1, 1);
        if (n != -1) {
            while (cx > 0 && n > 0) {
                n--;
                do {
                    cx--;
                } while (cx != 0 && !INPUT_S(t, tab_is_set, cx));
            }
            INPUT_S(t, set_cx, cx);
        }
        break;
    }
    case INPUT_CSI_CUB:
        if (input_count(p, &count)) {
            INPUT_S(t, cursor_left, count);
        }
        break;
    case INPUT_CSI_CUD:
        if (input_count(p, &count)) {
            INPUT_S(t, cursor_down, count);
        }
        break;
    case INPUT_CSI_CUF:
        if (input_count(p, &count)) {
            INPUT_S(t, cursor_right, count);
        }
        break;
    case INPUT_CSI_CUP: {
        int32_t n = input_get(p, 0, 1, 1);
        int32_t m = input_get(p, 1, 1, 1);
        if (n != -1 && m != -1) {
            INPUT_S(t, cursor_move, m - 1, n - 1, true);
        }
        break;
    }
    case INPUT_CSI_MODSET:
        if (input_get(p, 0, 0, 0) == 4) {
            int32_t m = input_get(p, 1, 0, 0);
            // The program's extended key mode, unless extended-keys is off.
            int64_t ek = INPUT_T(t, global_option, STR("extended-keys"));
            if (ek != 0) {
                INPUT_S(t, mode_clear, SESSIONS_EXTENDED_KEY_MODES);
                if (m == 2) {
                    INPUT_S(t, mode_set, SESSIONS_MODE_KEYS_EXTENDED_2);
                } else if (m == 1 || ek == 2) {
                    INPUT_S(t, mode_set, SESSIONS_MODE_KEYS_EXTENDED);
                }
            }
        }
        break;
    case INPUT_CSI_MODOFF:
        if (input_get(p, 0, 0, 0) == 4) {
            // Off, unless extended-keys always holds mode 1.
            INPUT_S(t, mode_clear, SESSIONS_MODE_KEYS_EXTENDED | SESSIONS_MODE_KEYS_EXTENDED_2);
            if (INPUT_T(t, global_option, STR("extended-keys")) == 2) {
                INPUT_S(t, mode_set, SESSIONS_MODE_KEYS_EXTENDED);
            }
        }
        break;
    case INPUT_CSI_WINOPS:
        input_csi_winops(p, t);
        break;
    case INPUT_CSI_CUU:
        if (input_count(p, &count)) {
            INPUT_S(t, cursor_up, count);
        }
        break;
    case INPUT_CSI_CNL:
        if (input_count(p, &count)) {
            INPUT_S(t, carriage_return);
            INPUT_S(t, cursor_down, count);
        }
        break;
    case INPUT_CSI_CPL:
        if (input_count(p, &count)) {
            INPUT_S(t, carriage_return);
            INPUT_S(t, cursor_up, count);
        }
        break;
    case INPUT_CSI_DA:
        if (input_get(p, 0, 0, 0) == 0) {
            input_reply(p, t, true, STR("\x1b[?1;2;4c"));
        }
        break;
    case INPUT_CSI_DA_TWO:
        if (input_get(p, 0, 0, 0) == 0) {
            input_reply(p, t, true, STR("\x1b[>84;0;0c"));
        }
        break;
    case INPUT_CSI_ECH:
        if (input_count(p, &count)) {
            INPUT_S(t, clear_character, count, bg);
        }
        break;
    case INPUT_CSI_DCH:
        if (input_count(p, &count)) {
            INPUT_S(t, delete_character, count, bg);
        }
        break;
    case INPUT_CSI_DECSTBM: {
        int32_t n = input_get(p, 0, 1, 1);
        int32_t m = input_get(p, 1, 1, (int32_t)INPUT_S(t, size_y));
        if (n != -1 && m != -1) {
            INPUT_S(t, scroll_region, (uint32_t)(n - 1), (uint32_t)(m - 1));
        }
        break;
    }
    case INPUT_CSI_DL:
        if (input_count(p, &count)) {
            INPUT_S(t, delete_line, count, bg);
        }
        break;
    case INPUT_CSI_DSR_PRIVATE:
        if (input_get(p, 0, 0, 0) == 996) {
            input_report_current_theme(p, t);
        }
        break;
    case INPUT_CSI_QUERY_PRIVATE:
        input_csi_query_private(p, t);
        break;
    case INPUT_CSI_DSR:
        switch (input_get(p, 0, 0, 0)) {
        case 5:
            input_reply(p, t, true, STR("\x1b[0n"));
            break;
        case 6:
            INPUT_REPLY_FORMAT(p, t, true, "\x1b[%u;%uR", INPUT_S(t, cy) + 1, INPUT_S(t, cx) + 1);
            break;
        default:
            break;
        }
        break;
    case INPUT_CSI_ED:
        switch (input_get(p, 0, 0, 0)) {
        case 0:
            INPUT_S(t, clear_end_of_screen, bg);
            break;
        case 1:
            INPUT_S(t, clear_start_of_screen, bg);
            break;
        case 2:
            INPUT_S(t, clear_screen, bg);
            break;
        case 3:
            // The Linux console's clearing of history (before locking the screen).
            if (input_get(p, 1, 0, 0) == 0) {
                INPUT_S(t, clear_history);
            }
            break;
        default:
            break;
        }
        break;
    case INPUT_CSI_EL:
        switch (input_get(p, 0, 0, 0)) {
        case 0:
            INPUT_S(t, clear_end_of_line, bg);
            break;
        case 1:
            INPUT_S(t, clear_start_of_line, bg);
            break;
        case 2:
            INPUT_S(t, clear_line, bg);
            break;
        default:
            break;
        }
        break;
    case INPUT_CSI_HPA: {
        int32_t n = input_get(p, 0, 1, 1);
        if (n != -1) {
            INPUT_S(t, cursor_move, n - 1, -1, true);
        }
        break;
    }
    case INPUT_CSI_ICH:
        if (input_count(p, &count)) {
            INPUT_S(t, insert_character, count, bg);
        }
        break;
    case INPUT_CSI_IL:
        if (input_count(p, &count)) {
            INPUT_S(t, insert_line, count, bg);
        }
        break;
    case INPUT_CSI_REP:
        input_csi_rep(p, t);
        break;
    case INPUT_CSI_RCP:
        input_restore_state(p, t);
        break;
    case INPUT_CSI_RM:
        input_csi_rm(p, t);
        break;
    case INPUT_CSI_RM_PRIVATE:
        input_csi_rm_private(p, t);
        break;
    case INPUT_CSI_SCP:
        input_save_state(p, t);
        break;
    case INPUT_CSI_SGR:
        input_csi_sgr(p);
        break;
    case INPUT_CSI_SM:
        input_csi_sm(p, t);
        break;
    case INPUT_CSI_SM_PRIVATE:
        input_csi_sm_private(p, t);
        break;
    case INPUT_CSI_SM_GRAPHICS:
        input_csi_sm_graphics(p, t);
        break;
    case INPUT_CSI_SU:
        if (input_count(p, &count)) {
            INPUT_S(t, scroll_up, count, bg);
        }
        break;
    case INPUT_CSI_SD:
        if (input_count(p, &count)) {
            INPUT_S(t, scroll_down, count, bg);
        }
        break;
    case INPUT_CSI_TBC:
        switch (input_get(p, 0, 0, 0)) {
        case 0:
            if (INPUT_S(t, cx) < INPUT_S(t, size_x)) {
                INPUT_S(t, tab_clear, INPUT_S(t, cx));
            }
            break;
        case 3:
            INPUT_S(t, tab_clear_all);
            break;
        default:
            break;
        }
        break;
    case INPUT_CSI_VPA: {
        int32_t n = input_get(p, 0, 1, 1);
        if (n != -1) {
            INPUT_S(t, cursor_move, -1, n - 1, true);
        }
        break;
    }
    case INPUT_CSI_DECSCUSR: {
        int32_t n = input_get(p, 0, 0, 0);
        if (n != -1) {
            INPUT_S(t, set_cursor_style, n);
            if (n == 0) {
                // Back to the default blinking.
                INPUT_S(t, mode_clear, SESSIONS_MODE_CURSOR_BLINKING_SET);
            }
        }
        break;
    }
    case INPUT_CSI_XDA:
        if (input_get(p, 0, 0, 0) == 0) {
            str version = INPUT_T(t, version);
            INPUT_REPLY_FORMAT(p, t, true, "\x1bP>|ix %.*s\x1b\\", (int)version.len, version.ptr);
        }
        break;
    }
    p->flags &= ~INPUT_LAST;
}

// --- Strings ------------------------------------------------------------------------------------

// The string read so far.
static str input_string(const struct sessions_input_parser *p) {
    return buf_str(&p->input);
}

// input_handle_decrqss: only the cursor style (DCS $ q SP q) is answered; anything else is "not
// recognized".
static void input_decrqss(struct sessions_input_parser *p, const struct sessions_input_target *t, str buf) {
    if (buf.len < 3 || buf.ptr[1] != ' ' || buf.ptr[2] != 'q') {
        input_reply(p, t, true, STR("\x1bP0$r\x1b\\"));
        return;
    }

    int32_t cstyle = INPUT_S(t, cursor_style);
    int64_t ps;
    if (cstyle == SESSIONS_SCREEN_CURSOR_BLOCK || cstyle == SESSIONS_SCREEN_CURSOR_UNDERLINE ||
        cstyle == SESSIONS_SCREEN_CURSOR_BAR) {
        bool blinking = (INPUT_S(t, mode) & SESSIONS_MODE_CURSOR_BLINKING) != 0;
        if (cstyle == SESSIONS_SCREEN_CURSOR_BLOCK) {
            ps = blinking ? 1 : 2;
        } else if (cstyle == SESSIONS_SCREEN_CURSOR_UNDERLINE) {
            ps = blinking ? 3 : 4;
        } else {
            ps = blinking ? 5 : 6;
        }
    } else {
        // No style set by the program: the cursor-style option's (0 to 6).
        int64_t o = INPUT_T(t, pane_option, STR("cursor-style"));
        ps = o >= 0 && o <= 6 ? o : 0;
    }
    INPUT_REPLY_FORMAT(p, t, true, "\x1bP1$r q%lld q\x1b\\", (long long)ps);
}

// input_dcs_dispatch: a DCS ended by ST.
static void input_dcs_dispatch(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if (!INPUT_T(t, is_pane)) {
        return;
    }
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    str buf = input_string(p);

    if (buf.len != 0 && buf.ptr[0] == 'q' && p->ninterm == 0) {
        if (!input_split(p)) {
            return;
        }
        int32_t p2 = input_get(p, 1, 0, 0);
        INPUT_T(t, sixel, buf, p2 < 0 ? 0 : (uint32_t)p2, p->cell.cell.bg);
    }

    // DCS with the intermediate '$': DECRQSS is DCS $ q Pt ST.
    if (str_eq(input_interm_text(p), STR("$")) && buf.len != 0 && buf.ptr[0] == 'q') {
        input_decrqss(p, t, buf);
        return;
    }

    int64_t allow = INPUT_T(t, pane_option, STR("allow-passthrough"));
    str prefix = STR(INPUT_PASSTHROUGH_PREFIX);
    if (allow != 0 && str_starts_with(buf, prefix)) {
        INPUT_S(t, raw_string, str_slice(buf, prefix.len, buf.len), allow == 2);
    }
}

// strtol(s, &end, 10) as OSC 4 and 104 use it: leading spaces and a sign allowed, no digits read as
// 0 with nothing consumed; the value saturates. *rest is what follows.
static int64_t input_strtol(str s, str *rest) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t' || s.ptr[i] == '\n' || s.ptr[i] == 0x0b ||
                         s.ptr[i] == 0x0c || s.ptr[i] == '\r')) {
        i++;
    }
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {
        neg = s.ptr[i] == '-';
        i++;
    }
    size_t digits = i;
    int64_t v = 0;
    while (i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9') {
        if (ckd_mul(&v, v, (int64_t)10) || ckd_add(&v, v, (int64_t)(s.ptr[i] - '0'))) {
            v = INT64_MAX;
        }
        i++;
    }
    if (i == digits) {
        *rest = s;
        return 0;
    }
    *rest = str_slice(s, i, s.len);
    return neg ? -v : v;
}

// input_osc_4: set or query palette entries, `idx;colour` pairs.
static void input_osc_4(struct sessions_input_parser *p, const struct sessions_input_target *t, str s) {
    bool redraw = false;
    bool more = true;
    while (more && s.len != 0) {
        str rest;
        int64_t idx = input_strtol(s, &rest);
        if (rest.len == 0 || rest.ptr[0] != ';') {
            break;
        }
        rest = str_slice(rest, 1, rest.len);
        if (idx < 0 || idx >= 256) {
            break;
        }
        size_t semi = str_find(rest, STR(";"));
        str value = str_slice(rest, 0, semi);
        if (semi == rest.len) {
            more = false;
        } else {
            s = str_slice(rest, input_add(semi, 1), rest.len);
        }
        if (str_eq(value, STR("?"))) {
            int32_t c = INPUT_T(t, palette_get, input_colour_256((int32_t)idx));
            if (c != -1) {
                input_osc_colour_reply(p, t, true, 4, (int32_t)idx, c, p->input_end);
            } else {
                (void)input_add_request(p, t, SESSIONS_INPUT_REQUEST_PALETTE, (int32_t)idx);
            }
            continue;
        }
        int32_t c = sessions_colour_parse_x11(value);
        if (c == -1) {
            continue;
        }
        if (INPUT_T(t, palette_set, (int32_t)idx, c)) {
            redraw = true;
        }
    }
    if (redraw) {
        INPUT_S(t, full_redraw);
    }
}

// input_osc_8: a hyperlink starts (params;uri) or ends (empty uri).
static void input_osc_8(struct sessions_input_parser *p, const struct sessions_input_target *t, str text) {
    bool has_id = false;
    str id = {0};
    size_t start = 0;
    bool found = false;
    size_t end = 0;
    for (;;) {
        size_t e = start;
        while (e < text.len && text.ptr[e] != ':' && text.ptr[e] != ';') {
            e++;
        }
        if (e == text.len) {
            break;
        }
        str param = str_slice(text, start, input_sub(e, start));
        if (param.len >= 4 && str_starts_with(param, STR("id="))) {
            if (has_id) {
                return;
            }
            has_id = true;
            id = str_slice(param, 3, param.len);
        }
        // The first ; ends the parameters and starts the URI.
        if (text.ptr[e] == ';') {
            found = true;
            end = e;
            break;
        }
        start = input_add(e, 1);
    }
    if (!found) {
        return;
    }
    str uri = str_slice(text, input_add(end, 1), text.len);
    if (uri.len == 0) {
        p->cell.cell.link = 0;
        return;
    }
    p->cell.cell.link = INPUT_S(t, hyperlink, uri, has_id ? &id : nullptr);
}

// input_osc_10: set or query the foreground.
static void input_osc_10(struct sessions_input_parser *p, const struct sessions_input_target *t, str s) {
    if (str_eq(s, STR("?"))) {
        if (!INPUT_T(t, is_pane)) {
            return;
        }
        int32_t c = INPUT_T(t, fg_control_client);
        if (c == -1) {
            int32_t d = INPUT_T(t, default_fg);
            c = SESSIONS_COLOUR_DEFAULT(d) ? INPUT_T(t, pane_fg) : d;
        }
        input_osc_colour_reply(p, t, true, 10, 0, c, p->input_end);
        return;
    }
    int32_t c = sessions_colour_parse_x11(s);
    if (c == -1) {
        return;
    }
    if (INPUT_T(t, has_palette)) {
        INPUT_T(t, palette_set_fg, c);
        if (INPUT_T(t, is_pane)) {
            INPUT_T(t, pane_flags_set, SESSIONS_PANE_STYLECHANGED);
        }
        INPUT_S(t, full_redraw);
    }
}

// input_osc_11: set or query the background.
static void input_osc_11(struct sessions_input_parser *p, const struct sessions_input_target *t, str s) {
    if (str_eq(s, STR("?"))) {
        if (!INPUT_T(t, is_pane)) {
            return;
        }
        int32_t c = INPUT_T(t, pane_bg);
        input_osc_colour_reply(p, t, true, 11, 0, c, p->input_end);
        return;
    }
    int32_t c = sessions_colour_parse_x11(s);
    if (c == -1) {
        return;
    }
    if (INPUT_T(t, has_palette)) {
        INPUT_T(t, palette_set_bg, c);
        if (INPUT_T(t, is_pane)) {
            INPUT_T(t, pane_flags_set, SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED);
        }
        INPUT_S(t, full_redraw);
    }
}

// input_osc_110 and input_osc_111: the foreground or background back to default.
static void input_osc_reset_fg_bg(const struct sessions_input_target *t, str s, bool bg) {
    if (s.len != 0) {
        return;
    }
    if (INPUT_T(t, has_palette)) {
        if (bg) {
            INPUT_T(t, palette_set_bg, 8);
        } else {
            INPUT_T(t, palette_set_fg, 8);
        }
        if (INPUT_T(t, is_pane)) {
            INPUT_T(t, pane_flags_set,
                    bg ? SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED : SESSIONS_PANE_STYLECHANGED);
        }
        INPUT_S(t, full_redraw);
    }
}

// input_osc_12: set or query the cursor colour.
static void input_osc_12(struct sessions_input_parser *p, const struct sessions_input_target *t, str s) {
    if (str_eq(s, STR("?"))) {
        if (INPUT_T(t, is_pane)) {
            int32_t c = INPUT_S(t, cursor_colour);
            if (c == -1) {
                c = INPUT_S(t, default_cursor_colour);
            }
            input_osc_colour_reply(p, t, true, 12, 0, c, p->input_end);
        }
        return;
    }
    int32_t c = sessions_colour_parse_x11(s);
    if (c == -1) {
        return;
    }
    INPUT_S(t, set_cursor_colour, c);
}

// input_osc_133: shell integration marks a prompt (A) or output (C) starting.
static void input_osc_133(const struct sessions_input_target *t, str s) {
    uint32_t hsize = INPUT_S(t, hsize);
    uint32_t line = INPUT_S(t, cy) + hsize;
    if (line > hsize + INPUT_S(t, size_y) - 1u) {
        return;
    }
    if (s.len == 0) {
        return;
    }
    if (s.ptr[0] == 'A') {
        INPUT_S(t, line_flags_add, line, SESSIONS_GRID_LINE_START_PROMPT);
    } else if (s.ptr[0] == 'C') {
        INPUT_S(t, line_flags_add, line, SESSIONS_GRID_LINE_START_OUTPUT);
    }
}

// input_osc_52_reply: a program asked for the clipboard (get-clipboard).
static void input_osc_52_reply(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    int64_t state = INPUT_T(t, global_option, STR("get-clipboard"));
    if (state == 0) {
        return;
    }
    if (state == 1) {
        struct buf top;
        buf_init(&top, p->a);
        if (INPUT_T(t, paste_top, &top)) {
            struct buf reply;
            buf_init(&reply, p->a);
            input_clipboard_reply(buf_str(&top), p->input_end, &reply);
            INPUT_T(t, reply, buf_str(&reply));
            buf_drop(&reply);
        }
        buf_drop(&top);
        return;
    }
    (void)input_add_request(p, t, SESSIONS_INPUT_REQUEST_CLIPBOARD, (int32_t)p->input_end);
}

// input_osc_52: set the clipboard (set-clipboard on), or ask for it.
static void input_osc_52(struct sessions_input_parser *p, const struct sessions_input_target *t, str s) {
    if (INPUT_T(t, global_option, STR("set-clipboard")) != 2) {
        return;
    }
    size_t semi = str_find(s, STR(";"));
    if (semi == s.len) {
        return;
    }
    str end = str_slice(s, input_add(semi, 1), s.len);
    if (end.len == 0) {
        return;
    }

    str allow = STR("cpqs01234567");
    char flags[16];
    size_t nflags = 0;
    for (size_t i = 0; i < semi; i++) {
        str c = str_slice(s, i, 1);
        if (str_find(allow, c) != allow.len && str_find((str){flags, nflags}, c) == nflags) {
            flags[nflags++] = c.ptr[0];
        }
    }

    if (str_eq(end, STR("?"))) {
        input_osc_52_reply(p, t);
        return;
    }

    // A C string: the text stops at a NUL (none reaches an OSC).
    size_t size = input_mul(end.len / 4, 3);
    if (size == 0) {
        return;
    }
    struct buf out;
    buf_init(&out, p->a);
    if (sessions_base64_decode(end, size, &out)) {
        if (INPUT_T(t, set_selection, (str){flags, nflags}, buf_str(&out))) {
            INPUT_T(t, paste_add, buf_str(&out));
        }
    }
    buf_drop(&out);
}

// input_osc_104: palette entries (or all) back to default.
static void input_osc_104(const struct sessions_input_target *t, str s) {
    if (s.len == 0) {
        INPUT_T(t, palette_clear);
        INPUT_S(t, full_redraw);
        return;
    }
    bool redraw = false;
    while (s.len != 0) {
        str rest;
        int64_t idx = input_strtol(s, &rest);
        if (rest.len != 0 && rest.ptr[0] != ';') {
            break;
        }
        if (idx < 0 || idx >= 256) {
            break;
        }
        if (INPUT_T(t, palette_set, (int32_t)idx, -1)) {
            redraw = true;
        }
        s = rest.len != 0 ? str_slice(rest, 1, rest.len) : rest;
    }
    if (redraw) {
        INPUT_S(t, full_redraw);
    }
}

// The OSC's number and what follows its ;, as input_exit_osc reads them.
static void input_osc(struct sessions_input_parser *p, const struct sessions_input_target *t, str buf) {
    if (buf.len == 0 || buf.ptr[0] < '0' || buf.ptr[0] > '9') {
        return;
    }
    size_t at = 0;
    uint32_t option = 0;
    while (at < buf.len && buf.ptr[at] >= '0' && buf.ptr[at] <= '9') {
        option = option * 10u + (uint32_t)(buf.ptr[at] - '0');
        at++;
    }
    if (at < buf.len) {
        if (buf.ptr[at] != ';') {
            return;
        }
        at++;
    }
    str s = str_slice(buf, at, buf.len);

    switch (option) {
    case 0:
    case 2:
        if (INPUT_T(t, is_pane) && INPUT_T(t, pane_option, STR("allow-set-title")) != 0 &&
            INPUT_S(t, set_title, s)) {
            INPUT_T(t, title_changed);
        }
        break;
    case 4:
        input_osc_4(p, t, s);
        break;
    case 7:
        if (sessions_utf8_isvalid(s)) {
            str old;
            bool changed = !INPUT_S(t, path, &old) || !str_eq(old, s);
            INPUT_S(t, set_path, s);
            INPUT_T(t, path_changed, changed);
        }
        break;
    case 8:
        input_osc_8(p, t, s);
        break;
    case 10:
        input_osc_10(p, t, s);
        break;
    case 11:
        input_osc_11(p, t, s);
        break;
    case 12:
        input_osc_12(p, t, s);
        break;
    case 52:
        input_osc_52(p, t, s);
        break;
    case 104:
        input_osc_104(t, s);
        break;
    case 110:
        input_osc_reset_fg_bg(t, s, false);
        break;
    case 111:
        input_osc_reset_fg_bg(t, s, true);
        break;
    case 112:
        // No arguments allowed.
        if (s.len == 0) {
            INPUT_S(t, set_cursor_colour, -1);
        }
        break;
    case 133:
        input_osc_133(t, s);
        break;
    default:
        break;
    }
}

// input_exit_osc: an OSC ended by ST or BEL.
static void input_exit_osc(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    input_osc(p, t, input_string(p));
}

// input_exit_apc: an APC ended by ST.
static void input_exit_apc(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    str buf = input_string(p);

    // APC G is the kitty graphics protocol, not a title.
    if (INPUT_T(t, is_pane) && buf.len != 0 && buf.ptr[0] == 'G') {
        struct buf reply;
        buf_init(&reply, p->a);
        if (INPUT_T(t, kitty, str_slice(buf, 1, buf.len), &reply)) {
            input_reply(p, t, false, buf_str(&reply));
        }
        buf_drop(&reply);
        return;
    }

    // An at-protocol request (spare-space) is the pane's, not a title.
    if (INPUT_T(t, is_pane) && INPUT_T(t, pane_message, buf)) {
        return;
    }

    if (INPUT_T(t, is_pane) && INPUT_T(t, pane_option, STR("allow-set-title")) != 0 && INPUT_S(t, set_title, buf)) {
        INPUT_T(t, title_changed);
    }
}

// input_exit_rename: ESC k name ST names the tab (allow-rename); an empty name gives it back to
// automatic-rename.
static void input_exit_rename(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    if (!INPUT_T(t, is_pane)) {
        return;
    }
    if ((p->flags & INPUT_DISCARD) != 0) {
        return;
    }
    if (INPUT_T(t, pane_option, STR("allow-rename")) == 0) {
        return;
    }
    str name = input_string(p);
    if (!sessions_utf8_isvalid(name)) {
        return;
    }
    INPUT_T(t, rename_tab, name.len == 0 ? nullptr : &name);
}

// --- Parsing ------------------------------------------------------------------------------------

// input_set_state: the old state's exit, then the new one's entry.
static void input_set_state(struct sessions_input_parser *p, const struct sessions_input_target *t,
                            enum sessions_input_state state) {
    switch (p->state) {
    case SESSIONS_INPUT_OSC_STRING:
        input_exit_osc(p, t);
        break;
    case SESSIONS_INPUT_APC_STRING:
        input_exit_apc(p, t);
        break;
    case SESSIONS_INPUT_RENAME_STRING:
        input_exit_rename(p, t);
        break;
    case SESSIONS_INPUT_GROUND:
    case SESSIONS_INPUT_ESC_ENTER:
    case SESSIONS_INPUT_ESC_INTERMEDIATE:
    case SESSIONS_INPUT_CSI_ENTER:
    case SESSIONS_INPUT_CSI_PARAMETER:
    case SESSIONS_INPUT_CSI_INTERMEDIATE:
    case SESSIONS_INPUT_CSI_IGNORE:
    case SESSIONS_INPUT_DCS_ENTER:
    case SESSIONS_INPUT_DCS_PARAMETER:
    case SESSIONS_INPUT_DCS_INTERMEDIATE:
    case SESSIONS_INPUT_DCS_HANDLER:
    case SESSIONS_INPUT_DCS_ESCAPE:
    case SESSIONS_INPUT_DCS_IGNORE:
    case SESSIONS_INPUT_CONSUME_ST:
        break;
    }
    p->state = state;
    switch (state) {
    case SESSIONS_INPUT_GROUND:
        input_ground(p);
        break;
    case SESSIONS_INPUT_ESC_ENTER:
    case SESSIONS_INPUT_CSI_ENTER:
        input_clear(p);
        break;
    case SESSIONS_INPUT_DCS_ENTER:
    case SESSIONS_INPUT_OSC_STRING:
    case SESSIONS_INPUT_APC_STRING:
    case SESSIONS_INPUT_RENAME_STRING:
    case SESSIONS_INPUT_CONSUME_ST:
        input_enter_string(p, t);
        break;
    case SESSIONS_INPUT_ESC_INTERMEDIATE:
    case SESSIONS_INPUT_CSI_PARAMETER:
    case SESSIONS_INPUT_CSI_INTERMEDIATE:
    case SESSIONS_INPUT_CSI_IGNORE:
    case SESSIONS_INPUT_DCS_PARAMETER:
    case SESSIONS_INPUT_DCS_INTERMEDIATE:
    case SESSIONS_INPUT_DCS_HANDLER:
    case SESSIONS_INPUT_DCS_ESCAPE:
    case SESSIONS_INPUT_DCS_IGNORE:
        break;
    }
}

static void input_run(struct sessions_input_parser *p, const struct sessions_input_target *t,
                      enum input_handler handler) {
    switch (handler) {
    case INPUT_HANDLER_NONE:
        break;
    case INPUT_HANDLER_C0:
        input_c0_dispatch(p, t);
        break;
    case INPUT_HANDLER_PRINT:
        input_print(p, t);
        break;
    case INPUT_HANDLER_INTERMEDIATE:
        input_intermediate(p);
        break;
    case INPUT_HANDLER_PARAMETER:
        input_parameter(p);
        break;
    case INPUT_HANDLER_INPUT:
        input_input(p, t);
        break;
    case INPUT_HANDLER_ESC_DISPATCH:
        input_esc_dispatch(p, t);
        break;
    case INPUT_HANDLER_CSI_DISPATCH:
        input_csi_dispatch(p, t);
        break;
    case INPUT_HANDLER_DCS_DISPATCH:
        input_dcs_dispatch(p, t);
        break;
    case INPUT_HANDLER_TOP_BIT_SET:
        input_top_bit_set(p, t);
        break;
    case INPUT_HANDLER_END_BEL:
        p->input_end = SESSIONS_INPUT_END_BEL;
        break;
    }
}

void sessions_input_parse_into(struct sessions_input_parser *p, const struct sessions_input_target *t, str buf) {
    for (size_t i = 0; i < buf.len; i++) {
        uint8_t ch = (uint8_t)buf.ptr[i];
        p->ch = ch;
        struct input_transition tr = input_transition(p->state, ch);

        // Any state but print stops the current collection: checking whether the attributes
        // changed for every character would cost more.
        if (tr.handler != INPUT_HANDLER_PRINT) {
            INPUT_S(t, collect_end);
        }

        input_run(p, t, tr.handler);
        if (tr.has_next) {
            input_set_state(p, t, tr.next);
        }
        if (p->state != SESSIONS_INPUT_GROUND) {
            buf_put_byte(&p->since_ground, (char)ch);
        }
    }
}

void sessions_input_reset(struct sessions_input_parser *p, const struct sessions_input_target *t, bool clear) {
    input_reset_cell(p);
    if (clear && INPUT_T(t, is_pane)) {
        INPUT_S(t, reset);
    }
    input_clear(p);
    p->state = SESSIONS_INPUT_GROUND;
    p->flags = 0;
}

void sessions_input_end_sync(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    (void)p;
    INPUT_S(t, stop_sync);
}

bool sessions_input_is_sync_end(str bytes) {
    return str_eq(bytes, STR("[?2026l"));
}

str sessions_input_pending(const struct sessions_input_parser *p) {
    return buf_str(&p->since_ground);
}

enum sessions_input_state sessions_input_state(const struct sessions_input_parser *p) {
    return p->state;
}

bool sessions_input_deadline(const struct sessions_input_parser *p, uint64_t *out) {
    if (p->has_ground_deadline && p->has_request_deadline) {
        *out = p->ground_deadline < p->request_deadline ? p->ground_deadline : p->request_deadline;
        return true;
    }
    if (p->has_ground_deadline) {
        *out = p->ground_deadline;
        return true;
    }
    if (p->has_request_deadline) {
        *out = p->request_deadline;
        return true;
    }
    return false;
}

void sessions_input_timer(struct sessions_input_parser *p, const struct sessions_input_target *t) {
    uint64_t now = INPUT_T(t, now_ms);
    if (p->has_ground_deadline && now >= p->ground_deadline) {
        p->has_ground_deadline = false;
        sessions_input_reset(p, t, false);
    }
    if (p->has_request_deadline && now >= p->request_deadline) {
        p->has_request_deadline = false;
        input_request_timer(p, t);
    }
}

// --- The move -----------------------------------------------------------------------------------

// input_upgrade_save_cell.
static void input_put_cell(struct buf *w, const struct sessions_hyperlinks *hl, const struct sessions_input_cell *ic) {
    sessions_wire_put_cell(w, hl, &ic->cell);
    sessions_wire_put_u32(w, ic->set);
    sessions_wire_put_u32(w, ic->g0set);
    sessions_wire_put_u32(w, ic->g1set);
}

// input_upgrade_restore_cell.
static void input_get_cell(struct sessions_wire_reader *r, struct sessions_hyperlinks *hl,
                           struct sessions_input_cell *ic) {
    sessions_wire_get_cell(r, hl, &ic->cell);
    ic->set = sessions_wire_get_u32(r);
    ic->g0set = sessions_wire_get_u32(r);
    ic->g1set = sessions_wire_get_u32(r);
}

void sessions_input_handover_save(const struct sessions_input_parser *p, struct buf *w,
                                  const struct sessions_hyperlinks *hl) {
    struct buf o;
    buf_init(&o, w->a);
    input_put_cell(&o, hl, &p->cell);
    input_put_cell(&o, hl, &p->old_cell);
    sessions_wire_put_u32(&o, p->old_cx);
    sessions_wire_put_u32(&o, p->old_cy);
    sessions_wire_put_u32(&o, p->old_mode);
    sessions_wire_put_data(&o, input_interm_text(p));
    sessions_wire_put_data(&o, input_param_text(p));
    sessions_wire_put_data(&o, buf_str(&p->input));
    sessions_wire_put_u32(&o, (uint32_t)p->input_end);
    sessions_wire_put_utf8(&o, &p->utf8data);
    sessions_wire_put_u32(&o, p->utf8started ? 1 : 0);
    sessions_wire_put_u32(&o, p->ch);
    sessions_wire_put_utf8(&o, &p->last);
    str name = sessions_input_state_name(p->state);
    sessions_wire_put_str(&o, &name);
    sessions_wire_put_u32(&o, p->flags);
    sessions_wire_put_obj(w, &o);
    buf_drop(&o);
}

void sessions_input_handover_restore(struct sessions_input_parser *p, struct sessions_wire_reader *r,
                                     struct sessions_hyperlinks *hl) {
    struct sessions_wire_reader o = sessions_wire_get_obj(r);
    input_get_cell(&o, hl, &p->cell);
    input_get_cell(&o, hl, &p->old_cell);
    p->old_cx = sessions_wire_get_u32(&o);
    p->old_cy = sessions_wire_get_u32(&o);
    p->old_mode = sessions_wire_get_u32(&o);

    str interm = sessions_wire_get_data(&o);
    if (interm.len > SESSIONS_INPUT_INTERM_SIZE) {
        o.error = true;
    } else {
        for (size_t i = 0; i < interm.len; i++) {
            p->interm[i] = (uint8_t)interm.ptr[i];
        }
        p->ninterm = interm.len;
    }
    str param = sessions_wire_get_data(&o);
    if (param.len > SESSIONS_INPUT_PARAM_SIZE) {
        o.error = true;
    } else {
        for (size_t i = 0; i < param.len; i++) {
            p->param[i] = (uint8_t)param.ptr[i];
        }
        p->nparam = param.len;
    }
    str input = sessions_wire_get_data(&o);
    if (input_add(input.len, 1) > p->input_space) {
        p->input_space = input_add(input.len, 1);
    }
    buf_clear(&p->input);
    buf_put(&p->input, input);
    p->input_end = sessions_wire_get_u32(&o) == (uint32_t)SESSIONS_INPUT_END_BEL ? SESSIONS_INPUT_END_BEL
                                                                                  : SESSIONS_INPUT_END_ST;

    p->utf8data = sessions_wire_get_utf8(&o);
    // A character part way through has the bytes that aren't zero (a continuation never is);
    // input.c restored it as complete and ended the server on its next byte.
    str bytes = sessions_utf8_bytes(&p->utf8data);
    uint8_t have = 0;
    while (have < bytes.len && bytes.ptr[have] != 0) {
        have++;
    }
    p->utf8data.have = have;
    p->utf8started = sessions_wire_get_u32(&o) != 0;
    p->ch = (uint8_t)sessions_wire_get_u32(&o);
    p->last = sessions_wire_get_utf8(&o);

    str name;
    enum sessions_input_state state;
    if (sessions_wire_get_str(&o, &name) && sessions_input_state_from_name(name, &state)) {
        p->state = state;
    } else {
        p->state = SESSIONS_INPUT_GROUND;
    }
    p->flags = sessions_wire_get_u32(&o);
    if (o.error) {
        r->error = true;
    }
}
