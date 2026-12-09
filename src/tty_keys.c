// The keys and replies a client's terminal sends (tty.h; the Rust's tty/keys.rs): the key tree
// built from the built-in tables, terminfo and user-keys; mouse, extended (CSI u) and UTF-8 keys;
// and the terminal's replies (device attributes, XTVERSION, colours, palette, clipboard, size, the
// in-band dialect), which are read and never typed into a pane, whole, in pieces, late or with
// their start lost (TMUX-258).
//
// From tmux's tty-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/client.h"
#include "sessions/client_input.h"
#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/input.h"
#include "sessions/keys.h"
#include "sessions/log.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/term.h"
#include "sessions/utf8.h"

#include <inttypes.h>
#include <string.h>

#define TTY_KEYS_MOUSE_PARAM_BTN_OFF 0x20u
#define TTY_KEYS_MOUSE_PARAM_POS_OFF 0x21u
#define TTY_KEYS_MOUSE_MASK_BUTTONS 195u
#define TTY_KEYS_MOUSE_WHEEL_UP 64u
#define TTY_KEYS_MOUSE_WHEEL_DOWN 65u

// No node: an empty link.
#define TTY_KEYS_NONE UINT32_MAX
#define TTY_KEYS_M (PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META)

static bool tty_keys_mouse_wheel(uint32_t b) {
    b &= TTY_KEYS_MOUSE_MASK_BUTTONS;
    return b == TTY_KEYS_MOUSE_WHEEL_UP || b == TTY_KEYS_MOUSE_WHEEL_DOWN;
}

static uint8_t tty_keys_at(str s, size_t i) {
    return (uint8_t)s.ptr[i];
}

static bool tty_keys_digit(uint8_t ch) {
    return ch >= '0' && ch <= '9';
}

static struct sessions_tty *tty_keys_tty(const struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    return c == nullptr ? nullptr : c->tty;
}

// --- The key tree (struct tty_key): a ternary search tree, one node a byte, kept by index ---------

struct tty_keys_node {
    platform_key_code key;
    uint32_t left;
    uint32_t right;
    uint32_t next;
    uint8_t ch;
};

struct sessions_tty_keys {
    struct allocator *a;
    struct tty_keys_node *nodes;
    size_t len;
    size_t cap;
    uint32_t root;
};

enum tty_keys_link {
    TTY_KEYS_LINK_ROOT,
    TTY_KEYS_LINK_LEFT,
    TTY_KEYS_LINK_RIGHT,
    TTY_KEYS_LINK_NEXT,
};

struct sessions_tty_keys *sessions_tty_keys_create(struct allocator *a) {
    struct sessions_tty_keys *k = ALLOC_ZEROED(a, struct sessions_tty_keys, 1);
    k->a = a;
    k->root = TTY_KEYS_NONE;
    return k;
}

static void tty_keys_empty(struct sessions_tty_keys *k) {
    if (k->nodes != nullptr) {
        ALLOC_DROP(k->a, k->nodes, k->cap);
        k->nodes = nullptr;
    }
    k->len = 0;
    k->cap = 0;
    k->root = TTY_KEYS_NONE;
}

void sessions_tty_keys_destroy(struct allocator *a, struct sessions_tty_keys *keys) {
    if (keys == nullptr) {
        return;
    }
    tty_keys_empty(keys);
    ALLOC_DROP(a, keys, 1);
}

static uint32_t tty_keys_get(const struct sessions_tty_keys *k, enum tty_keys_link link, uint32_t at) {
    switch (link) {
    case TTY_KEYS_LINK_ROOT:
        return k->root;
    case TTY_KEYS_LINK_LEFT:
        return k->nodes[at].left;
    case TTY_KEYS_LINK_RIGHT:
        return k->nodes[at].right;
    case TTY_KEYS_LINK_NEXT:
        return k->nodes[at].next;
    }
    return TTY_KEYS_NONE;
}

static void tty_keys_set(struct sessions_tty_keys *k, enum tty_keys_link link, uint32_t at, uint32_t to) {
    switch (link) {
    case TTY_KEYS_LINK_ROOT:
        k->root = to;
        break;
    case TTY_KEYS_LINK_LEFT:
        k->nodes[at].left = to;
        break;
    case TTY_KEYS_LINK_RIGHT:
        k->nodes[at].right = to;
        break;
    case TTY_KEYS_LINK_NEXT:
        k->nodes[at].next = to;
        break;
    }
}

static uint32_t tty_keys_push(struct sessions_tty_keys *k, uint8_t ch) {
    if (k->len == k->cap) {
        size_t cap = k->cap == 0 ? 64 : k->cap * 2;
        k->nodes = k->nodes == nullptr ? ALLOC(k->a, struct tty_keys_node, cap)
                                       : ALLOC_RESIZE(k->a, k->nodes, k->cap, cap);
        k->cap = cap;
    }
    k->nodes[k->len] = (struct tty_keys_node){
        .key = PLATFORM_KEYC_UNKNOWN,
        .left = TTY_KEYS_NONE,
        .right = TTY_KEYS_NONE,
        .next = TTY_KEYS_NONE,
        .ch = ch,
    };
    k->len++;
    return (uint32_t)(k->len - 1);
}

// Adds the nodes for s (tty_keys_add1).
static void tty_keys_add1(struct sessions_tty_keys *k, str s, platform_key_code key) {
    enum tty_keys_link link = TTY_KEYS_LINK_ROOT;
    uint32_t at = TTY_KEYS_NONE;
    size_t i = 0;
    for (;;) {
        uint32_t idx = tty_keys_get(k, link, at);
        if (idx == TTY_KEYS_NONE) {
            idx = tty_keys_push(k, tty_keys_at(s, i));
            tty_keys_set(k, link, at, idx);
        }
        uint8_t ch = k->nodes[idx].ch;
        uint8_t want = tty_keys_at(s, i);
        if (want == ch) {
            i++;
            if (i == s.len) {
                k->nodes[idx].key = key;
                return;
            }
            link = TTY_KEYS_LINK_NEXT;
        } else if (want < ch) {
            link = TTY_KEYS_LINK_LEFT;
        } else {
            link = TTY_KEYS_LINK_RIGHT;
        }
        at = idx;
    }
}

// The node buf reaches and how many of its bytes that took (tty_keys_find): the node at its end,
// or one before it that ends a key and has nothing after.
static uint32_t tty_keys_find(const struct sessions_tty_keys *k, str buf, size_t *size) {
    *size = 0;
    uint32_t cur = k->root;
    size_t i = 0;
    for (;;) {
        if (i == buf.len || cur == TTY_KEYS_NONE) {
            return TTY_KEYS_NONE;
        }
        const struct tty_keys_node *n = &k->nodes[cur];
        uint8_t b = tty_keys_at(buf, i);
        if (n->ch == b) {
            i++;
            (*size)++;
            if (i == buf.len || (n->next == TTY_KEYS_NONE && n->key != PLATFORM_KEYC_UNKNOWN)) {
                return cur;
            }
            cur = n->next;
        } else if (b < n->ch) {
            cur = n->left;
        } else {
            cur = n->right;
        }
    }
}

bool sessions_tty_keys_find(const struct sessions_tty_keys *keys, str buf, platform_key_code *key, size_t *size) {
    uint32_t idx = tty_keys_find(keys, buf, size);
    if (idx == TTY_KEYS_NONE) {
        return false;
    }
    *key = keys->nodes[idx].key;
    return true;
}

void sessions_tty_keys_add(struct sessions_tty_keys *keys, str s, platform_key_code key) {
    if (s.len == 0) {
        return;
    }
    struct buf name;
    buf_init(&name, keys->a);
    if (sessions_log_level() != 0) {
        sessions_key_name(&name, key);
    }
    size_t size;
    uint32_t idx = tty_keys_find(keys, s, &size);
    if (idx == TTY_KEYS_NONE) {
        sessions_log_debug("new key %.*s: %#" PRIx64 " (%.*s)", (int)s.len, s.ptr, (uint64_t)key, (int)name.len,
                           name.ptr);
        tty_keys_add1(keys, s, key);
    } else {
        sessions_log_debug("replacing key %.*s: %#" PRIx64 " (%.*s)", (int)s.len, s.ptr, (uint64_t)key,
                           (int)name.len, name.ptr);
        keys->nodes[idx].key = key;
    }
    buf_drop(&name);
}

// --- The built-in tables ---------------------------------------------------------------------------

struct tty_keys_default {
    const char *data;
    platform_key_code key;
};

// Default raw keys (tty_default_raw_keys).
static const struct tty_keys_default tty_keys_raw[] = {
    // Application escape.
    {"\x1bO[", 0x1b},
    // Numeric keypad: the vt100 sequences, the terminal always in keypad_xmit mode;
    // input-keys.c translates numbers and application mode.
    {"\x1bOo", PLATFORM_KEYC_KP_SLASH | PLATFORM_KEYC_KEYPAD},
    {"\x1bOj", PLATFORM_KEYC_KP_STAR | PLATFORM_KEYC_KEYPAD},
    {"\x1bOm", PLATFORM_KEYC_KP_MINUS | PLATFORM_KEYC_KEYPAD},
    {"\x1bOw", PLATFORM_KEYC_KP_SEVEN | PLATFORM_KEYC_KEYPAD},
    {"\x1bOx", PLATFORM_KEYC_KP_EIGHT | PLATFORM_KEYC_KEYPAD},
    {"\x1bOy", PLATFORM_KEYC_KP_NINE | PLATFORM_KEYC_KEYPAD},
    {"\x1bOk", PLATFORM_KEYC_KP_PLUS | PLATFORM_KEYC_KEYPAD},
    {"\x1bOt", PLATFORM_KEYC_KP_FOUR | PLATFORM_KEYC_KEYPAD},
    {"\x1bOu", PLATFORM_KEYC_KP_FIVE | PLATFORM_KEYC_KEYPAD},
    {"\x1bOv", PLATFORM_KEYC_KP_SIX | PLATFORM_KEYC_KEYPAD},
    {"\x1bOq", PLATFORM_KEYC_KP_ONE | PLATFORM_KEYC_KEYPAD},
    {"\x1bOr", PLATFORM_KEYC_KP_TWO | PLATFORM_KEYC_KEYPAD},
    {"\x1bOs", PLATFORM_KEYC_KP_THREE | PLATFORM_KEYC_KEYPAD},
    {"\x1bOM", PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD},
    {"\x1bOp", PLATFORM_KEYC_KP_ZERO | PLATFORM_KEYC_KEYPAD},
    {"\x1bOn", PLATFORM_KEYC_KP_PERIOD | PLATFORM_KEYC_KEYPAD},
    // Arrow keys.
    {"\x1bOA", PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR},
    {"\x1bOB", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR},
    {"\x1bOC", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR},
    {"\x1bOD", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR},
    {"\x1b[A", PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR},
    {"\x1b[B", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR},
    {"\x1b[C", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR},
    {"\x1b[D", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR},
    // Meta arrow keys, without IMPLIED_META so Escape+Up stays Escape+Up, not M-Up.
    {"\x1b\x1bOA", PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1bOB", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1bOC", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1bOD", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1b[A", PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1b[B", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1b[C", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    {"\x1b\x1b[D", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR | PLATFORM_KEYC_META},
    // Other xterm keys.
    {"\x1bOH", PLATFORM_KEYC_HOME},
    {"\x1bOF", PLATFORM_KEYC_END},
    {"\x1b\x1bOH", PLATFORM_KEYC_HOME | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META},
    {"\x1b\x1bOF", PLATFORM_KEYC_END | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META},
    {"\x1b[H", PLATFORM_KEYC_HOME},
    {"\x1b[F", PLATFORM_KEYC_END},
    {"\x1b\x1b[H", PLATFORM_KEYC_HOME | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META},
    {"\x1b\x1b[F", PLATFORM_KEYC_END | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META},
    // rxvt arrow keys.
    {"\x1bOa", PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL},
    {"\x1bOb", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CTRL},
    {"\x1bOc", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CTRL},
    {"\x1bOd", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CTRL},
    {"\x1b[a", PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT},
    {"\x1b[b", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_SHIFT},
    {"\x1b[c", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_SHIFT},
    {"\x1b[d", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_SHIFT},
    // rxvt function keys.
    {"\x1b[11~", PLATFORM_KEYC_F1},
    {"\x1b[12~", PLATFORM_KEYC_F2},
    {"\x1b[13~", PLATFORM_KEYC_F3},
    {"\x1b[14~", PLATFORM_KEYC_F4},
    {"\x1b[15~", PLATFORM_KEYC_F5},
    {"\x1b[17~", PLATFORM_KEYC_F6},
    {"\x1b[18~", PLATFORM_KEYC_F7},
    {"\x1b[19~", PLATFORM_KEYC_F8},
    {"\x1b[20~", PLATFORM_KEYC_F9},
    {"\x1b[21~", PLATFORM_KEYC_F10},
    {"\x1b[23~", PLATFORM_KEYC_F1 | PLATFORM_KEYC_SHIFT},
    {"\x1b[24~", PLATFORM_KEYC_F2 | PLATFORM_KEYC_SHIFT},
    {"\x1b[25~", PLATFORM_KEYC_F3 | PLATFORM_KEYC_SHIFT},
    {"\x1b[26~", PLATFORM_KEYC_F4 | PLATFORM_KEYC_SHIFT},
    {"\x1b[28~", PLATFORM_KEYC_F5 | PLATFORM_KEYC_SHIFT},
    {"\x1b[29~", PLATFORM_KEYC_F6 | PLATFORM_KEYC_SHIFT},
    {"\x1b[31~", PLATFORM_KEYC_F7 | PLATFORM_KEYC_SHIFT},
    {"\x1b[32~", PLATFORM_KEYC_F8 | PLATFORM_KEYC_SHIFT},
    {"\x1b[33~", PLATFORM_KEYC_F9 | PLATFORM_KEYC_SHIFT},
    {"\x1b[34~", PLATFORM_KEYC_F10 | PLATFORM_KEYC_SHIFT},
    {"\x1b[23$", PLATFORM_KEYC_F11 | PLATFORM_KEYC_SHIFT},
    {"\x1b[24$", PLATFORM_KEYC_F12 | PLATFORM_KEYC_SHIFT},
    {"\x1b[11^", PLATFORM_KEYC_F1 | PLATFORM_KEYC_CTRL},
    {"\x1b[12^", PLATFORM_KEYC_F2 | PLATFORM_KEYC_CTRL},
    {"\x1b[13^", PLATFORM_KEYC_F3 | PLATFORM_KEYC_CTRL},
    {"\x1b[14^", PLATFORM_KEYC_F4 | PLATFORM_KEYC_CTRL},
    {"\x1b[15^", PLATFORM_KEYC_F5 | PLATFORM_KEYC_CTRL},
    {"\x1b[17^", PLATFORM_KEYC_F6 | PLATFORM_KEYC_CTRL},
    {"\x1b[18^", PLATFORM_KEYC_F7 | PLATFORM_KEYC_CTRL},
    {"\x1b[19^", PLATFORM_KEYC_F8 | PLATFORM_KEYC_CTRL},
    {"\x1b[20^", PLATFORM_KEYC_F9 | PLATFORM_KEYC_CTRL},
    {"\x1b[21^", PLATFORM_KEYC_F10 | PLATFORM_KEYC_CTRL},
    {"\x1b[23^", PLATFORM_KEYC_F11 | PLATFORM_KEYC_CTRL},
    {"\x1b[24^", PLATFORM_KEYC_F12 | PLATFORM_KEYC_CTRL},
    {"\x1b[11@", PLATFORM_KEYC_F1 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[12@", PLATFORM_KEYC_F2 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[13@", PLATFORM_KEYC_F3 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[14@", PLATFORM_KEYC_F4 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[15@", PLATFORM_KEYC_F5 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[17@", PLATFORM_KEYC_F6 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[18@", PLATFORM_KEYC_F7 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[19@", PLATFORM_KEYC_F8 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[20@", PLATFORM_KEYC_F9 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[21@", PLATFORM_KEYC_F10 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[23@", PLATFORM_KEYC_F11 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    {"\x1b[24@", PLATFORM_KEYC_F12 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    // Focus tracking.
    {"\x1b[I", PLATFORM_KEYC_FOCUS_IN},
    {"\x1b[O", PLATFORM_KEYC_FOCUS_OUT},
    // Paste keys.
    {"\x1b[200~", PLATFORM_KEYC_PASTE_START | PLATFORM_KEYC_IMPLIED_META},
    {"\x1b[201~", PLATFORM_KEYC_PASTE_END | PLATFORM_KEYC_IMPLIED_META},
    // Extended keys.
    {"\x1b[1;5Z", 0x09 | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_SHIFT},
    // Theme reporting.
    {"\x1b[?997;1n", PLATFORM_KEYC_REPORT_DARK_THEME},
    {"\x1b[?997;2n", PLATFORM_KEYC_REPORT_LIGHT_THEME},
};

// The kitty keyboard protocol's private use keys from 57399 (KP_0) to 57426 (DELETE): the keypad as
// the keys its vt100 sequences are, and a few others. One from 57358 to 57454 not here (F13 and
// up, media, lone modifiers) has no name in tmux and is dropped rather than typed into the pane.
#define TTY_KEYS_KITTY_FIRST 57358u
#define TTY_KEYS_KITTY_LAST 57454u
#define TTY_KEYS_KITTY_TABLE 57399u
static const platform_key_code tty_keys_kitty[] = {
    PLATFORM_KEYC_KP_ZERO | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_ONE | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_TWO | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_THREE | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_FOUR | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_FIVE | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_SIX | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_SEVEN | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_EIGHT | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_NINE | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_PERIOD | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_SLASH | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_STAR | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_MINUS | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_PLUS | PLATFORM_KEYC_KEYPAD,
    PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD,
    '=',
    ',',
    PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR,
    PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR,
    PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR,
    PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR,
    PLATFORM_KEYC_PPAGE,
    PLATFORM_KEYC_NPAGE,
    PLATFORM_KEYC_HOME,
    PLATFORM_KEYC_END,
    PLATFORM_KEYC_IC,
    PLATFORM_KEYC_DC,
};

static platform_key_code tty_keys_kitty_key(uint32_t number) {
    size_t n = sizeof tty_keys_kitty / sizeof tty_keys_kitty[0];
    if (number < TTY_KEYS_KITTY_TABLE || number - TTY_KEYS_KITTY_TABLE >= n) {
        return 0;
    }
    return tty_keys_kitty[number - TTY_KEYS_KITTY_TABLE];
}

// Default xterm keys, `_` the modifier number (tty_default_xterm_keys).
static const struct tty_keys_default tty_keys_xterm[] = {
    {"\x1b[1;_P", PLATFORM_KEYC_F1},
    {"\x1bO1;_P", PLATFORM_KEYC_F1},
    {"\x1bO_P", PLATFORM_KEYC_F1},
    {"\x1b[1;_Q", PLATFORM_KEYC_F2},
    {"\x1bO1;_Q", PLATFORM_KEYC_F2},
    {"\x1bO_Q", PLATFORM_KEYC_F2},
    {"\x1b[1;_R", PLATFORM_KEYC_F3},
    {"\x1bO1;_R", PLATFORM_KEYC_F3},
    {"\x1bO_R", PLATFORM_KEYC_F3},
    {"\x1b[1;_S", PLATFORM_KEYC_F4},
    {"\x1bO1;_S", PLATFORM_KEYC_F4},
    {"\x1bO_S", PLATFORM_KEYC_F4},
    {"\x1b[15;_~", PLATFORM_KEYC_F5},
    {"\x1b[17;_~", PLATFORM_KEYC_F6},
    {"\x1b[18;_~", PLATFORM_KEYC_F7},
    {"\x1b[19;_~", PLATFORM_KEYC_F8},
    {"\x1b[20;_~", PLATFORM_KEYC_F9},
    {"\x1b[21;_~", PLATFORM_KEYC_F10},
    {"\x1b[23;_~", PLATFORM_KEYC_F11},
    {"\x1b[24;_~", PLATFORM_KEYC_F12},
    {"\x1b[1;_A", PLATFORM_KEYC_UP},
    {"\x1b[1;_B", PLATFORM_KEYC_DOWN},
    {"\x1b[1;_C", PLATFORM_KEYC_RIGHT},
    {"\x1b[1;_D", PLATFORM_KEYC_LEFT},
    {"\x1b[1;_H", PLATFORM_KEYC_HOME},
    {"\x1b[1;_F", PLATFORM_KEYC_END},
    {"\x1b[5;_~", PLATFORM_KEYC_PPAGE},
    {"\x1b[6;_~", PLATFORM_KEYC_NPAGE},
    {"\x1b[2;_~", PLATFORM_KEYC_IC},
    {"\x1b[3;_~", PLATFORM_KEYC_DC},
};

static const platform_key_code tty_keys_xterm_modifiers[9] = {
    0,
    0,
    PLATFORM_KEYC_SHIFT,
    PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META,
    PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_CTRL,
};

struct tty_keys_code {
    enum sessions_term_code code;
    platform_key_code key;
};

// Default terminfo keys (tty_default_code_keys).
static const struct tty_keys_code tty_keys_codes[] = {
    // Function keys.
    {SESSIONS_TTYC_KF1, PLATFORM_KEYC_F1},
    {SESSIONS_TTYC_KF2, PLATFORM_KEYC_F2},
    {SESSIONS_TTYC_KF3, PLATFORM_KEYC_F3},
    {SESSIONS_TTYC_KF4, PLATFORM_KEYC_F4},
    {SESSIONS_TTYC_KF5, PLATFORM_KEYC_F5},
    {SESSIONS_TTYC_KF6, PLATFORM_KEYC_F6},
    {SESSIONS_TTYC_KF7, PLATFORM_KEYC_F7},
    {SESSIONS_TTYC_KF8, PLATFORM_KEYC_F8},
    {SESSIONS_TTYC_KF9, PLATFORM_KEYC_F9},
    {SESSIONS_TTYC_KF10, PLATFORM_KEYC_F10},
    {SESSIONS_TTYC_KF11, PLATFORM_KEYC_F11},
    {SESSIONS_TTYC_KF12, PLATFORM_KEYC_F12},
    {SESSIONS_TTYC_KF13, PLATFORM_KEYC_F1 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF14, PLATFORM_KEYC_F2 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF15, PLATFORM_KEYC_F3 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF16, PLATFORM_KEYC_F4 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF17, PLATFORM_KEYC_F5 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF18, PLATFORM_KEYC_F6 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF19, PLATFORM_KEYC_F7 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF20, PLATFORM_KEYC_F8 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF21, PLATFORM_KEYC_F9 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF22, PLATFORM_KEYC_F10 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF23, PLATFORM_KEYC_F11 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF24, PLATFORM_KEYC_F12 | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF25, PLATFORM_KEYC_F1 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF26, PLATFORM_KEYC_F2 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF27, PLATFORM_KEYC_F3 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF28, PLATFORM_KEYC_F4 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF29, PLATFORM_KEYC_F5 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF30, PLATFORM_KEYC_F6 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF31, PLATFORM_KEYC_F7 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF32, PLATFORM_KEYC_F8 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF33, PLATFORM_KEYC_F9 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF34, PLATFORM_KEYC_F10 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF35, PLATFORM_KEYC_F11 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF36, PLATFORM_KEYC_F12 | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF37, PLATFORM_KEYC_F1 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF38, PLATFORM_KEYC_F2 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF39, PLATFORM_KEYC_F3 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF40, PLATFORM_KEYC_F4 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF41, PLATFORM_KEYC_F5 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF42, PLATFORM_KEYC_F6 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF43, PLATFORM_KEYC_F7 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF44, PLATFORM_KEYC_F8 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF45, PLATFORM_KEYC_F9 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF46, PLATFORM_KEYC_F10 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF47, PLATFORM_KEYC_F11 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF48, PLATFORM_KEYC_F12 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KF49, PLATFORM_KEYC_F1 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF50, PLATFORM_KEYC_F2 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF51, PLATFORM_KEYC_F3 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF52, PLATFORM_KEYC_F4 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF53, PLATFORM_KEYC_F5 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF54, PLATFORM_KEYC_F6 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF55, PLATFORM_KEYC_F7 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF56, PLATFORM_KEYC_F8 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF57, PLATFORM_KEYC_F9 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF58, PLATFORM_KEYC_F10 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF59, PLATFORM_KEYC_F11 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF60, PLATFORM_KEYC_F12 | TTY_KEYS_M},
    {SESSIONS_TTYC_KF61, PLATFORM_KEYC_F1 | TTY_KEYS_M | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF62, PLATFORM_KEYC_F2 | TTY_KEYS_M | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KF63, PLATFORM_KEYC_F3 | TTY_KEYS_M | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KICH1, PLATFORM_KEYC_IC},
    {SESSIONS_TTYC_KDCH1, PLATFORM_KEYC_DC},
    {SESSIONS_TTYC_KHOME, PLATFORM_KEYC_HOME},
    {SESSIONS_TTYC_KEND, PLATFORM_KEYC_END},
    {SESSIONS_TTYC_KNP, PLATFORM_KEYC_NPAGE},
    {SESSIONS_TTYC_KPP, PLATFORM_KEYC_PPAGE},
    {SESSIONS_TTYC_KCBT, PLATFORM_KEYC_BTAB},
    // Arrow keys from terminfo.
    {SESSIONS_TTYC_KCUU1, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR},
    {SESSIONS_TTYC_KCUD1, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR},
    {SESSIONS_TTYC_KCUB1, PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR},
    {SESSIONS_TTYC_KCUF1, PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR},
    // Key and modifier capabilities.
    {SESSIONS_TTYC_KDC2, PLATFORM_KEYC_DC | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KDC3, PLATFORM_KEYC_DC | TTY_KEYS_M},
    {SESSIONS_TTYC_KDC4, PLATFORM_KEYC_DC | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KDC5, PLATFORM_KEYC_DC | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KDC6, PLATFORM_KEYC_DC | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KDC7, PLATFORM_KEYC_DC | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KIND, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KDN2, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KDN3, PLATFORM_KEYC_DOWN | TTY_KEYS_M},
    {SESSIONS_TTYC_KDN4, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KDN5, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KDN6, PLATFORM_KEYC_DOWN | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KDN7, PLATFORM_KEYC_DOWN | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KEND2, PLATFORM_KEYC_END | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KEND3, PLATFORM_KEYC_END | TTY_KEYS_M},
    {SESSIONS_TTYC_KEND4, PLATFORM_KEYC_END | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KEND5, PLATFORM_KEYC_END | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KEND6, PLATFORM_KEYC_END | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KEND7, PLATFORM_KEYC_END | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KHOM2, PLATFORM_KEYC_HOME | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KHOM3, PLATFORM_KEYC_HOME | TTY_KEYS_M},
    {SESSIONS_TTYC_KHOM4, PLATFORM_KEYC_HOME | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KHOM5, PLATFORM_KEYC_HOME | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KHOM6, PLATFORM_KEYC_HOME | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KHOM7, PLATFORM_KEYC_HOME | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KIC2, PLATFORM_KEYC_IC | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KIC3, PLATFORM_KEYC_IC | TTY_KEYS_M},
    {SESSIONS_TTYC_KIC4, PLATFORM_KEYC_IC | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KIC5, PLATFORM_KEYC_IC | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KIC6, PLATFORM_KEYC_IC | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KIC7, PLATFORM_KEYC_IC | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KLFT2, PLATFORM_KEYC_LEFT | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KLFT3, PLATFORM_KEYC_LEFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KLFT4, PLATFORM_KEYC_LEFT | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KLFT5, PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KLFT6, PLATFORM_KEYC_LEFT | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KLFT7, PLATFORM_KEYC_LEFT | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KNXT2, PLATFORM_KEYC_NPAGE | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KNXT3, PLATFORM_KEYC_NPAGE | TTY_KEYS_M},
    {SESSIONS_TTYC_KNXT4, PLATFORM_KEYC_NPAGE | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KNXT5, PLATFORM_KEYC_NPAGE | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KNXT6, PLATFORM_KEYC_NPAGE | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KNXT7, PLATFORM_KEYC_NPAGE | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KPRV2, PLATFORM_KEYC_PPAGE | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KPRV3, PLATFORM_KEYC_PPAGE | TTY_KEYS_M},
    {SESSIONS_TTYC_KPRV4, PLATFORM_KEYC_PPAGE | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KPRV5, PLATFORM_KEYC_PPAGE | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KPRV6, PLATFORM_KEYC_PPAGE | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KPRV7, PLATFORM_KEYC_PPAGE | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KRIT2, PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KRIT3, PLATFORM_KEYC_RIGHT | TTY_KEYS_M},
    {SESSIONS_TTYC_KRIT4, PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KRIT5, PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KRIT6, PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KRIT7, PLATFORM_KEYC_RIGHT | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KRI, PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KUP2, PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT},
    {SESSIONS_TTYC_KUP3, PLATFORM_KEYC_UP | TTY_KEYS_M},
    {SESSIONS_TTYC_KUP4, PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT | TTY_KEYS_M},
    {SESSIONS_TTYC_KUP5, PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KUP6, PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL},
    {SESSIONS_TTYC_KUP7, PLATFORM_KEYC_UP | TTY_KEYS_M | PLATFORM_KEYC_CTRL},
};

void sessions_tty_keys_build(struct sessions_client *c, const struct sessions_tty_user_key *keys, size_t count) {
    struct sessions_tty *t = c->tty;
    if (t == nullptr) {
        return;
    }
    if (t->keys == nullptr) {
        t->keys = sessions_tty_keys_create(t->a);
    }
    struct sessions_tty_keys *k = t->keys;
    tty_keys_empty(k);
    for (size_t i = 0; i < sizeof tty_keys_xterm / sizeof tty_keys_xterm[0]; i++) {
        str template = str_from(tty_keys_xterm[i].data);
        size_t under = str_find(template, STR("_"));
        char copy[16];
        if (template.len > sizeof copy || under == template.len) {
            fault("tty_keys_build: bad xterm key template");
        }
        memcpy(copy, template.ptr, template.len);
        for (uint32_t j = 2; j < 9; j++) {
            copy[under] = (char)('0' + j);
            sessions_tty_keys_add(k, (str){copy, template.len}, tty_keys_xterm[i].key | tty_keys_xterm_modifiers[j]);
        }
    }
    for (size_t i = 0; i < sizeof tty_keys_raw / sizeof tty_keys_raw[0]; i++) {
        sessions_tty_keys_add(k, str_from(tty_keys_raw[i].data), tty_keys_raw[i].key);
    }
    if (t->has_term) {
        for (size_t i = 0; i < sizeof tty_keys_codes / sizeof tty_keys_codes[0]; i++) {
            str s = sessions_term_string(&t->term, tty_keys_codes[i].code);
            if (s.len != 0) {
                sessions_tty_keys_add(k, s, tty_keys_codes[i].key);
            }
        }
    }
    for (size_t i = 0; i < count; i++) {
        sessions_tty_keys_add(k, keys[i].key, PLATFORM_KEYC_USER + keys[i].idx);
    }
}

void sessions_tty_keys_free(struct sessions_tty *tty) {
    if (tty->keys != nullptr) {
        tty_keys_empty(tty->keys);
    }
}

// --- Looking up keys ---------------------------------------------------------------------------

int32_t sessions_tty_keys_next1(const struct sessions_tty *tty, str name, str buf, bool expired,
                                platform_key_code *key, size_t *size) {
    sessions_log_debug("%.*s: next key is %zu (%.*s) (expired=%d)", (int)name.len, name.ptr, buf.len, (int)buf.len,
                       buf.ptr, expired ? 1 : 0);
    *key = 0;
    *size = 0;

    // Is this a known key?
    size_t found = 0;
    uint32_t idx = tty->keys == nullptr ? TTY_KEYS_NONE : tty_keys_find(tty->keys, buf, &found);
    *size = found;
    if (idx != TTY_KEYS_NONE && tty->keys->nodes[idx].key != PLATFORM_KEYC_UNKNOWN) {
        const struct tty_keys_node *node = &tty->keys->nodes[idx];
        for (uint32_t i = idx; i != TTY_KEYS_NONE; i = tty->keys->nodes[i].next) {
            sessions_log_debug("%.*s: keys in list: %#" PRIx64, (int)name.len, name.ptr,
                               (uint64_t)tty->keys->nodes[i].key);
        }
        if (node->next != TTY_KEYS_NONE && !expired) {
            return 1;
        }
        *key = node->key;
        return 0;
    }

    // Is this valid UTF-8?
    struct sessions_utf8_data ud = {};
    if (sessions_utf8_open(&ud, tty_keys_at(buf, 0)) == SESSIONS_UTF8_MORE) {
        *size = ud.size;
        if (buf.len < ud.size) {
            return expired ? -1 : 1;
        }
        enum sessions_utf8_state more = SESSIONS_UTF8_MORE;
        for (size_t i = 1; i < ud.size; i++) {
            more = sessions_utf8_append(&ud, tty_keys_at(buf, i));
        }
        if (more != SESSIONS_UTF8_DONE) {
            return -1;
        }
        sessions_utf8_char uc;
        if (!sessions_utf8_from_data(&ud, &uc)) {
            return -1;
        }
        sessions_log_debug("%.*s: UTF-8 key %.*s %#x", (int)name.len, name.ptr, (int)ud.size, (const char *)ud.data,
                           (unsigned)uc);
        *key = uc;
        return 0;
    }
    return -1;
}

// The unsigned number at the start of s and how many digits it took (strtoul in base 10; no sign
// or space is needed by these replies).
static uint64_t tty_keys_leading_number(str s, size_t *used) {
    uint64_t n = 0;
    size_t i = 0;
    while (i < s.len && tty_keys_digit(tty_keys_at(s, i))) {
        uint64_t d = tty_keys_at(s, i) - (uint64_t)'0';
        if (n > (UINT64_MAX - d) / 10) {
            n = UINT64_MAX;
        } else {
            n = n * 10 + d;
        }
        i++;
    }
    *used = i;
    return n;
}

// sscanf's `%u;%u` over s after prefix: how many numbers matched, and them.
static int32_t tty_keys_scan_two(str s, str prefix, uint32_t *a, uint32_t *b) {
    *a = 0;
    *b = 0;
    if (!str_starts_with(s, prefix)) {
        return 0;
    }
    str rest = str_slice(s, prefix.len, s.len - prefix.len);
    size_t n;
    uint64_t first = tty_keys_leading_number(rest, &n);
    if (n == 0) {
        return 0;
    }
    *a = (uint32_t)first;
    rest = str_slice(rest, n, rest.len - n);
    if (rest.len == 0 || tty_keys_at(rest, 0) != ';') {
        return 1;
    }
    rest = str_slice(rest, 1, rest.len - 1);
    size_t m;
    uint64_t second = tty_keys_leading_number(rest, &m);
    if (m == 0) {
        return 1;
    }
    *b = (uint32_t)second;
    return 2;
}

// Where the digits and semicolons after ESC [ stop: at stop, or anything else; buf.len for
// partial, 64 for too long.
static size_t tty_keys_csi_end(str buf, uint8_t stop) {
    size_t end = 2;
    while (end < buf.len && end != 64) {
        uint8_t ch = tty_keys_at(buf, end);
        if (ch == stop) {
            break;
        }
        if (!tty_keys_digit(ch) && ch != ';') {
            break;
        }
        end++;
    }
    return end;
}

// A window size report, `ESC [ 8 ; rows ; cols t` or `ESC [ 4 ; height ; width t` (tty_keys_winsz).
static enum sessions_tty_parse tty_keys_winsz(struct sessions_core *core, uint32_t client, str name, str buf,
                                              size_t *size) {
    if (tty_keys_at(buf, 0) != 0x1b) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 1) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (tty_keys_at(buf, 1) != '[') {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 2) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    size_t end = tty_keys_csi_end(buf, 't');
    if (end == buf.len) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (end == 64 || tty_keys_at(buf, end) != 't') {
        return SESSIONS_TTY_PARSE_NO;
    }
    str tmp = str_slice(buf, 2, end - 2);

    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t == nullptr) {
        return SESSIONS_TTY_PARSE_NO;
    }
    // No key ends in t, so one not asked for is a report all the same: a second answer to the one
    // query (TMUX-258), which goes unread.
    *size = end + 1;
    if ((t->flags & SESSIONS_TTYF_WINSIZEQUERY) == 0) {
        sessions_log_debug("%.*s: discarded window size report: %.*s", (int)name.len, name.ptr, (int)tmp.len,
                           tmp.ptr);
        return SESSIONS_TTY_PARSE_YES;
    }

    uint32_t a;
    uint32_t b;
    if (tty_keys_scan_two(tmp, STR("8;"), &a, &b) == 2) {
        sessions_tty_set_size(core, client, b, a, t->xpixel, t->ypixel);
        return SESSIONS_TTY_PARSE_YES;
    }
    if (tty_keys_scan_two(tmp, STR("4;"), &a, &b) == 2) {
        uint32_t ypixel = a;
        uint32_t xpixel = b;
        uint32_t tsx = t->sx;
        uint32_t tsy = t->sy;
        uint32_t char_x = xpixel != 0 && tsx != 0 ? xpixel / tsx : 0;
        uint32_t char_y = ypixel != 0 && tsy != 0 ? ypixel / tsy : 0;
        bool changed = char_x != t->xpixel || char_y != t->ypixel;
        sessions_tty_set_size(core, client, tsx, tsy, char_x, char_y);
        sessions_tty_invalidate(core, client);
        bool cellwait = false;
        t = tty_keys_tty(core, client);
        if (t != nullptr) {
            t->flags &= ~SESSIONS_TTYF_WINSIZEQUERY;
            cellwait = (t->flags & SESSIONS_TTYF_CELLWAIT) != 0;
        }
        if (cellwait) {
            sessions_tty_cell_size_known(core, client);
        } else if (changed) {
            sessions_resize_recalculate_sizes(core);
            sessions_server_redraw_client(core, client);
        }
        return SESSIONS_TTY_PARSE_YES;
    }

    sessions_log_debug("%.*s: unrecognized window size sequence: %.*s", (int)name.len, name.ptr, (int)tmp.len,
                       tmp.ptr);
    return SESSIONS_TTY_PARSE_NO;
}

// --- Replies -------------------------------------------------------------------------------------

bool sessions_tty_keys_reply_start(str buf) {
    static const char *const starts[] = {
        "\x1b[?", "\x1b[>", "\x1bP>|", "\x1b]4;", "\x1b]10;", "\x1b]11;", "\x1b]52;", "\x1b_at;",
    };
    for (size_t i = 0; i < sizeof starts / sizeof starts[0]; i++) {
        if (str_starts_with(buf, str_from(starts[i]))) {
            return true;
        }
    }
    if (buf.len > 4 && tty_keys_at(buf, 0) == 0x1b && tty_keys_at(buf, 1) == '[' &&
        (tty_keys_at(buf, 2) == '4' || tty_keys_at(buf, 2) == '8') && tty_keys_at(buf, 3) == ';') {
        size_t end = 4;
        while (end < buf.len && tty_keys_digit(tty_keys_at(buf, end))) {
            end++;
        }
        if (end > 4 && end < buf.len && tty_keys_at(buf, end) == ';') {
            return true;
        }
    }
    return false;
}

// Whether a partial sequence waits SESSIONS_TTY_REPLY_WAIT for its rest, not escape-time: one only
// a reply starts with, or any other shortly after a query; never a lone Escape
// (tty_keys_wait_reply).
static bool tty_keys_wait_reply(const struct sessions_tty *tty, str buf) {
    if (buf.len < 2 || tty_keys_at(buf, 0) != 0x1b) {
        return false;
    }
    return sessions_tty_keys_reply_start(buf) || sessions_tty_exchange_recent(tty);
}

size_t sessions_tty_keys_reply_tail(const struct sessions_tty *tty, str buf) {
    if (!sessions_tty_exchange_recent(tty)) {
        return 0;
    }
    size_t i = 0;
    while (i < buf.len && i < 128 && (tty_keys_digit(tty_keys_at(buf, i)) || tty_keys_at(buf, i) == ';')) {
        i++;
    }
    if (i != 0 && i < buf.len) {
        uint8_t ch = tty_keys_at(buf, i);
        if (ch == 't' || ch == 'c' || ch == 'R' || ch == 'n') {
            return i + 1;
        }
    }
    i = 0;
    while (i < buf.len && i < 128 && tty_keys_at(buf, i) >= 0x20 && tty_keys_at(buf, i) <= 0x7e) {
        i++;
    }
    if (i == 0 || i + 1 >= buf.len || tty_keys_at(buf, i) != 0x1b || tty_keys_at(buf, i + 1) != '\\') {
        return 0;
    }
    return i + 2;
}

// Checks buf starts as start does: no, partial, or yes.
static enum sessions_tty_parse tty_keys_start(str buf, str start) {
    for (size_t i = 0; i < start.len; i++) {
        if (tty_keys_at(buf, i) != tty_keys_at(start, i)) {
            return SESSIONS_TTY_PARSE_NO;
        }
        if (buf.len == i + 1) {
            return SESSIONS_TTY_PARSE_PARTIAL;
        }
    }
    return SESSIONS_TTY_PARSE_YES;
}

// OSC 52 from the terminal: its clipboard, to the pane that asked and, when tmux asked, a new paste
// buffer (tty_keys_clipboard).
static enum sessions_tty_parse tty_keys_clipboard(struct sessions_core *core, uint32_t client, str buf,
                                                  size_t *size) {
    enum sessions_tty_parse r = tty_keys_start(buf, STR("\x1b]52;"));
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }

    // Find the terminator, if any.
    size_t terminator = 0;
    size_t end = 5;
    while (end < buf.len) {
        if (tty_keys_at(buf, end) == 0x07) {
            terminator = 1;
            break;
        }
        if (end > 5 && tty_keys_at(buf, end - 1) == 0x1b && tty_keys_at(buf, end) == '\\') {
            terminator = 2;
            break;
        }
        end++;
    }
    if (end == buf.len) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    *size = end + 1;

    // Skip the start, and end at the terminator's start.
    size_t b = 5;
    end -= 5;
    end -= terminator - 1;

    // The second argument.
    while (end != 0 && tty_keys_at(buf, b) != ';') {
        b++;
        end--;
    }
    if (end == 0 || end == 1) {
        return SESSIONS_TTY_PARSE_YES;
    }
    b++;
    end--;
    str copy = str_slice(buf, b, end);

    // From base64.
    size_t outlen = (end / 4) * 3;
    if (outlen == 0) {
        return SESSIONS_TTY_PARSE_YES;
    }
    struct buf out;
    buf_init(&out, core->a);
    if (!sessions_base64_decode(copy, outlen, &out)) {
        buf_drop(&out);
        return SESSIONS_TTY_PARSE_YES;
    }
    sessions_log_debug("tty_keys_clipboard: %.*s", (int)out.len, out.ptr);

    // The reply to a pane that asked, if any.
    sessions_input_pane_request_reply(
        core, client, &(struct sessions_input_reply){.kind = SESSIONS_INPUT_REQUEST_CLIPBOARD, .data = buf_str(&out)});

    // A buffer, if tmux asked.
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t != nullptr && (t->flags & SESSIONS_TTYF_OSC52QUERY) != 0) {
        sessions_paste_add(core, nullptr, buf_str(&out));
        sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_CLIPBOARD);
        t = tty_keys_tty(core, client);
        if (t != nullptr) {
            t->flags &= ~SESSIONS_TTYF_OSC52QUERY;
        }
    }
    buf_drop(&out);
    return SESSIONS_TTY_PARSE_YES;
}

// The numbers of a device attributes reply, as the C kept them: up to 32, each cut to a signed
// char, 0 for one that isn't a number.
static size_t tty_keys_da_numbers(str tmp, int32_t p[32]) {
    size_t n = 0;
    size_t start = 0;
    for (;;) {
        size_t stop = start;
        while (stop < tmp.len && tty_keys_at(tmp, stop) != ';') {
            stop++;
        }
        str next = str_slice(tmp, start, stop - start);
        size_t used;
        uint64_t v = tty_keys_leading_number(next, &used);
        p[n] = used != next.len ? 0 : (int32_t)(int8_t)(uint8_t)v;
        n++;
        if (n == 32 || stop == tmp.len) {
            return n;
        }
        start = stop + 1;
    }
}

// A device attributes reply's body: after start and up to a lower-case letter, which must be c.
static enum sessions_tty_parse tty_keys_da_body(str buf, str start, size_t *size, str *body) {
    enum sessions_tty_parse r = tty_keys_start(buf, start);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    size_t n = start.len;
    size_t i = 0;
    for (; i < 128; i++) {
        if (n + i == buf.len) {
            return SESSIONS_TTY_PARSE_PARTIAL;
        }
        uint8_t ch = tty_keys_at(buf, n + i);
        if (ch >= 'a' && ch <= 'z') {
            break;
        }
    }
    if (i == 128 || tty_keys_at(buf, n + i) != 'c') {
        return SESSIONS_TTY_PARSE_NO;
    }
    *size = n + 1 + i;
    *body = str_slice(buf, n, i);
    return SESSIONS_TTY_PARSE_YES;
}

// Primary device attributes (tty_keys_device_attributes). One after the one used is read and
// dropped, never typed (TMUX-258).
static enum sessions_tty_parse tty_keys_device_attributes(struct sessions_core *core, uint32_t client, str buf,
                                                          size_t *size) {
    str tmp;
    enum sessions_tty_parse r = tty_keys_da_body(buf, STR("\x1b[?"), size, &tmp);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if ((c->tty->flags & SESSIONS_TTYF_HAVEDA) != 0) {
        sessions_log_debug("%.*s: discarded primary DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);
        return SESSIONS_TTY_PARSE_YES;
    }

    int32_t p[32];
    size_t n = tty_keys_da_numbers(tmp, p);
    if (p[0] >= 61 && p[0] <= 65) {
        for (size_t i = 1; i < n; i++) {
            sessions_log_debug("%.*s: DA feature: %d", (int)c->name.len, c->name.ptr, p[i]);
            if (p[i] == 4) {
                sessions_term_features_add(&c->term_features, STR("sixel"), STR(","));
            } else if (p[i] == 21) {
                sessions_term_features_add(&c->term_features, STR("margins"), STR(","));
            } else if (p[i] == 28) {
                sessions_term_features_add(&c->term_features, STR("rectfill"), STR(","));
            } else if (p[i] == 52) {
                sessions_term_features_add(&c->term_features, STR("clipboard"), STR(","));
            }
        }
    }
    sessions_log_debug("%.*s: received primary DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);

    sessions_tty_update_features(core, client);
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t != nullptr) {
        t->flags |= SESSIONS_TTYF_HAVEDA;
    }
    sessions_tty_cell_size_known(core, client);
    return SESSIONS_TTY_PARSE_YES;
}

// Secondary device attributes (tty_keys_device_attributes2).
static enum sessions_tty_parse tty_keys_device_attributes2(struct sessions_core *core, uint32_t client, str buf,
                                                           size_t *size) {
    str tmp;
    enum sessions_tty_parse r = tty_keys_da_body(buf, STR("\x1b[>"), size, &tmp);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if ((c->tty->flags & SESSIONS_TTYF_HAVEDA2) != 0) {
        sessions_log_debug("%.*s: discarded secondary DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);
        return SESSIONS_TTY_PARSE_YES;
    }

    // DECSLRM and DECFRA for some identification codes (64 catches VT520, though level 5 from DA
    // can't be used because of VTE).
    int32_t p[32];
    (void)tty_keys_da_numbers(tmp, p);
    if (p[0] == 'M') {
        sessions_term_features_defaults(&c->term_features, STR("mintty"), 0);
    } else if (p[0] == 'T') {
        sessions_term_features_defaults(&c->term_features, STR("tmux"), 0);
    } else if (p[0] == 'U') {
        sessions_term_features_defaults(&c->term_features, STR("rxvt-unicode"), 0);
    }
    sessions_log_debug("%.*s: received secondary DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);

    sessions_tty_update_features(core, client);
    bool lost_primary = false;
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t != nullptr) {
        t->flags |= SESSIONS_TTYF_HAVEDA2;
        lost_primary = (t->flags & SESSIONS_TTYF_HAVEDA) == 0;
    }
    // A terminal answers in order, so the primary reply was lost: on Windows a process still
    // attached to the console can take it. Ask once more.
    if (lost_primary) {
        struct sessions_ttyw w;
        if (sessions_ttyw_get(core, client, &w)) {
            sessions_ttyw_puts(&w, STR("\x1b[c"));
        }
    }
    return SESSIONS_TTY_PARSE_YES;
}

// XTVERSION (tty_keys_extended_device_attributes).
static enum sessions_tty_parse tty_keys_extended_device_attributes(struct sessions_core *core, uint32_t client,
                                                                   str buf, size_t *size) {
    enum sessions_tty_parse r = tty_keys_start(buf, STR("\x1bP>|"));
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    // The rest up to ESC \.
    size_t i = 0;
    for (; i < 127; i++) {
        if (4 + i == buf.len) {
            return SESSIONS_TTY_PARSE_PARTIAL;
        }
        if (tty_keys_at(buf, 4 + i - 1) == 0x1b && tty_keys_at(buf, 4 + i) == '\\') {
            break;
        }
    }
    if (i == 127) {
        return SESSIONS_TTY_PARSE_NO;
    }
    *size = 5 + i;
    if (i == 0) {
        return SESSIONS_TTY_PARSE_YES;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if ((c->tty->flags & SESSIONS_TTYF_HAVEXDA) != 0) {
        sessions_log_debug("%.*s: discarded extended DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);
        return SESSIONS_TTY_PARSE_YES;
    }
    str tmp = str_slice(buf, 4, i - 1);

    static const struct {
        const char *start;
        const char *name;
    } known[] = {
        {"iTerm2 ", "iTerm2"}, {"tmux ", "tmux"},   {"ordos ", "ordos"}, {"XTerm(", "XTerm"},
        {"mintty ", "mintty"}, {"foot(", "foot"},   {"Rio ", "Rio"},     {"at-terminal ", "Rio"},
    };
    for (size_t j = 0; j < sizeof known / sizeof known[0]; j++) {
        if (str_starts_with(tmp, str_from(known[j].start))) {
            sessions_term_features_defaults(&c->term_features, str_from(known[j].name), 0);
            break;
        }
    }
    sessions_log_debug("%.*s: received extended DA %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);

    buf_clear(&c->tty->term_type);
    buf_put(&c->tty->term_type, tmp);
    c->tty->has_term_type = true;

    sessions_tty_update_features(core, client);
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t != nullptr) {
        t->flags |= SESSIONS_TTYF_HAVEXDA;
    }
    return SESSIONS_TTY_PARSE_YES;
}

// The body of an OSC reply after start, up to ESC \ or BEL: its size and text, the ESC left off.
static enum sessions_tty_parse tty_keys_osc_body(str buf, str start, size_t *size, str *body) {
    enum sessions_tty_parse r = tty_keys_start(buf, start);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    size_t n = start.len;
    size_t i = 0;
    for (; i < 127; i++) {
        if (n + i == buf.len) {
            return SESSIONS_TTY_PARSE_PARTIAL;
        }
        if (tty_keys_at(buf, n + i - 1) == 0x1b && tty_keys_at(buf, n + i) == '\\') {
            break;
        }
        if (tty_keys_at(buf, n + i) == 0x07) {
            break;
        }
    }
    if (i == 127) {
        return SESSIONS_TTY_PARSE_NO;
    }
    *size = n + 1 + i;
    *body = str_slice(buf, n, i);
    if (i != 0 && tty_keys_at(*body, i - 1) == 0x1b) {
        *body = str_slice(*body, 0, i - 1);
    }
    return SESSIONS_TTY_PARSE_YES;
}

enum sessions_tty_parse sessions_tty_keys_colours(struct sessions_tty *tty, str name, str buf, int32_t *fg,
                                                  int32_t *bg, size_t *size) {
    if (tty_keys_at(buf, 0) != 0x1b) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 1) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (tty_keys_at(buf, 1) != ']') {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 2) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (tty_keys_at(buf, 2) != '1') {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 3) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    uint8_t which = tty_keys_at(buf, 3);
    if (which != '0' && which != '1') {
        return SESSIONS_TTY_PARSE_NO;
    }
    str tmp;
    enum sessions_tty_parse r = tty_keys_osc_body(buf, str_slice(buf, 0, 5), size, &tmp);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    if (tmp.len == 0 && *size == 6) {
        return SESSIONS_TTY_PARSE_YES;
    }
    int32_t n = sessions_colour_parse_x11(tmp);
    if (n == -1) {
        return SESSIONS_TTY_PARSE_YES;
    }
    struct buf shown;
    buf_init(&shown, tty == nullptr ? nullptr : tty->a);
    if (tty != nullptr && sessions_log_level() != 0) {
        sessions_colour_tostring(&shown, n);
    }
    const char *space = name.len == 0 ? "" : " ";
    if (which == '0') {
        sessions_log_debug("%.*s%sfg is %.*s", (int)name.len, name.ptr, space, (int)shown.len, shown.ptr);
        *fg = n;
        if (tty != nullptr) {
            tty->flags &= ~SESSIONS_TTYF_WAITFG;
        }
    } else {
        sessions_log_debug("%.*s%sbg is %.*s", (int)name.len, name.ptr, space, (int)shown.len, shown.ptr);
        *bg = n;
        if (tty != nullptr) {
            tty->flags &= ~SESSIONS_TTYF_WAITBG;
        }
    }
    buf_drop(&shown);
    return SESSIONS_TTY_PARSE_YES;
}

// OSC 4, a palette colour (tty_keys_palette).
static enum sessions_tty_parse tty_keys_palette(struct sessions_core *core, uint32_t client, str buf, size_t *size) {
    str tmp;
    enum sessions_tty_parse r = tty_keys_osc_body(buf, STR("\x1b]4;"), size, &tmp);
    if (r != SESSIONS_TTY_PARSE_YES) {
        return r;
    }
    if (tmp.len == 0) {
        return SESSIONS_TTY_PARSE_YES;
    }
    // The index.
    size_t used;
    uint64_t idx = tty_keys_leading_number(tmp, &used);
    if (used == 0 || used == tmp.len || tty_keys_at(tmp, used) != ';') {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (idx > 255) {
        return SESSIONS_TTY_PARSE_NO;
    }
    int32_t colour = sessions_colour_parse_x11(str_slice(tmp, used + 1, tmp.len - used - 1));
    if (colour == -1) {
        return SESSIONS_TTY_PARSE_YES;
    }
    sessions_input_pane_request_reply(core, client,
                                      &(struct sessions_input_reply){
                                          .kind = SESSIONS_INPUT_REQUEST_PALETTE,
                                          .idx = (int32_t)idx,
                                          .colour = colour,
                                      });
    return SESSIONS_TTY_PARSE_YES;
}

// --- Keys of their own: extended keys and the mouse ------------------------------------------------

enum sessions_tty_parse sessions_tty_keys_extended_key(const struct sessions_tty *tty, str name, str buf,
                                                       size_t *size, platform_key_code *key) {
    *key = 0;
    if (tty_keys_at(buf, 0) != 0x1b) {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 1) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (tty_keys_at(buf, 1) != '[') {
        return SESSIONS_TTY_PARSE_NO;
    }
    if (buf.len == 2) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    size_t end = tty_keys_csi_end(buf, '~');
    if (end == buf.len) {
        return SESSIONS_TTY_PARSE_PARTIAL;
    }
    if (end == 64 || (tty_keys_at(buf, end) != '~' && tty_keys_at(buf, end) != 'u')) {
        return SESSIONS_TTY_PARSE_NO;
    }
    str tmp = str_slice(buf, 2, end - 2);

    uint32_t number;
    uint32_t modifiers;
    if (tty_keys_at(buf, end) == '~') {
        if (tty_keys_scan_two(tmp, STR("27;"), &modifiers, &number) != 2) {
            return SESSIONS_TTY_PARSE_NO;
        }
    } else {
        // The kitty protocol leaves out the modifier when it is 1 (none).
        uint32_t k;
        uint32_t m;
        int32_t n = tty_keys_scan_two(tmp, STR(""), &k, &m);
        if (n == 1) {
            if (str_find(tmp, STR(";")) != tmp.len) {
                return SESSIONS_TTY_PARSE_NO;
            }
            number = k;
            modifiers = 1;
        } else if (n == 2) {
            number = k;
            modifiers = m;
        } else {
            return SESSIONS_TTY_PARSE_NO;
        }
    }
    *size = end + 1;

    // Store the key.
    platform_key_code nkey;
    if (tty->verase != 0 && number == tty->verase) {
        nkey = PLATFORM_KEYC_BSPACE;
    } else if (number >= TTY_KEYS_KITTY_FIRST && number <= TTY_KEYS_KITTY_LAST) {
        nkey = tty_keys_kitty_key(number);
        if (nkey == 0) {
            sessions_log_debug("%.*s: ignoring kitty key %u", (int)name.len, name.ptr, number);
            *key = PLATFORM_KEYC_UNKNOWN;
            return SESSIONS_TTY_PARSE_YES;
        }
    } else if ((number & ~0x7fu) != 0) {
        // A UTF-32 codepoint into the internal form.
        struct sessions_utf8_data ud = {};
        sessions_utf8_char uc;
        if (!sessions_utf8_from_codepoint(number, &ud) || !sessions_utf8_from_data(&ud, &uc)) {
            return SESSIONS_TTY_PARSE_NO;
        }
        nkey = uc;
    } else {
        nkey = number;
    }

    // The modifiers.
    if (modifiers > 0) {
        modifiers--;
        if ((modifiers & 1) != 0) {
            nkey |= PLATFORM_KEYC_SHIFT;
        }
        if ((modifiers & 2) != 0) {
            nkey |= PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META; // Alt
        }
        if ((modifiers & 4) != 0) {
            nkey |= PLATFORM_KEYC_CTRL;
        }
        if ((modifiers & 8) != 0) {
            nkey |= PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META; // Meta
        }
    }

    // S-Tab is Backtab.
    if ((nkey & PLATFORM_KEYC_MASK_KEY) == 0x09 && (nkey & PLATFORM_KEYC_SHIFT) != 0) {
        nkey = PLATFORM_KEYC_BTAB | (nkey & ~PLATFORM_KEYC_MASK_KEY & ~PLATFORM_KEYC_SHIFT);
    }

    // Shift alone on a printable character is lost: terminals report S-a as A or S-A, and restoring
    // it would need the keyboard layout.
    platform_key_code onlykey = nkey & PLATFORM_KEYC_MASK_KEY;
    if (((onlykey > 0x20 && onlykey < 0x7f) || platform_key_is_unicode(nkey)) &&
        (nkey & PLATFORM_KEYC_MASK_MODIFIERS) == PLATFORM_KEYC_SHIFT) {
        nkey &= ~PLATFORM_KEYC_SHIFT;
    }

    if (sessions_log_level() != 0) {
        struct buf kn;
        buf_init(&kn, tty->a);
        sessions_key_name(&kn, nkey);
        sessions_log_debug("%.*s: extended key %.*s is %" PRIx64 " (%.*s)", (int)name.len, name.ptr, (int)*size,
                           buf.ptr, (uint64_t)nkey, (int)kn.len, kn.ptr);
        buf_drop(&kn);
    }
    *key = nkey;
    return SESSIONS_TTY_PARSE_YES;
}

enum tty_keys_mouse {
    TTY_KEYS_MOUSE_NO,
    TTY_KEYS_MOUSE_YES,
    // A mouse sequence that is not wanted (an invalid position, a wheel release).
    TTY_KEYS_MOUSE_IGNORE,
    TTY_KEYS_MOUSE_PARTIAL,
};

// One SGR number up to its end (one of ends): read into *v, or no or partial.
static enum tty_keys_mouse tty_keys_sgr_number(str buf, size_t *size, const char *ends, uint32_t *v,
                                               uint8_t *last) {
    for (;;) {
        if (buf.len <= *size) {
            return TTY_KEYS_MOUSE_PARTIAL;
        }
        uint8_t ch = tty_keys_at(buf, *size);
        (*size)++;
        if (strchr(ends, ch) != nullptr && ch != 0) {
            *last = ch;
            return TTY_KEYS_MOUSE_YES;
        }
        if (!tty_keys_digit(ch)) {
            return TTY_KEYS_MOUSE_NO;
        }
        *v = *v * 10 + (uint32_t)(ch - '0');
    }
}

// A mouse sequence: `ESC [ M b x y` (based at 32) or SGR's `ESC [ < b ; x ; y M/m`
// (tty_keys_mouse).
static enum tty_keys_mouse tty_keys_mouse(struct sessions_client *c, str buf, struct sessions_mouse *m,
                                          size_t *size) {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t b = 0;
    uint32_t sgr_b = 0;
    uint8_t sgr_type = ' ';

    if (tty_keys_at(buf, 0) != 0x1b) {
        return TTY_KEYS_MOUSE_NO;
    }
    if (buf.len == 1) {
        return TTY_KEYS_MOUSE_PARTIAL;
    }
    if (tty_keys_at(buf, 1) != '[') {
        return TTY_KEYS_MOUSE_NO;
    }
    if (buf.len == 2) {
        return TTY_KEYS_MOUSE_PARTIAL;
    }

    if (tty_keys_at(buf, 2) == 'M') {
        *size = 3;
        uint32_t v[3];
        for (size_t i = 0; i < 3; i++) {
            if (buf.len <= *size) {
                return TTY_KEYS_MOUSE_PARTIAL;
            }
            v[i] = tty_keys_at(buf, *size);
            (*size)++;
        }
        b = v[0];
        x = v[1];
        y = v[2];
        sessions_log_debug("%.*s: mouse input: %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);
        if (b < TTY_KEYS_MOUSE_PARAM_BTN_OFF || x < TTY_KEYS_MOUSE_PARAM_POS_OFF || y < TTY_KEYS_MOUSE_PARAM_POS_OFF) {
            return TTY_KEYS_MOUSE_IGNORE;
        }
        b -= TTY_KEYS_MOUSE_PARAM_BTN_OFF;
        x -= TTY_KEYS_MOUSE_PARAM_POS_OFF;
        y -= TTY_KEYS_MOUSE_PARAM_POS_OFF;
    } else if (tty_keys_at(buf, 2) == '<') {
        *size = 3;
        uint8_t last = 0;
        enum tty_keys_mouse r = tty_keys_sgr_number(buf, size, ";", &sgr_b, &last);
        if (r == TTY_KEYS_MOUSE_YES) {
            r = tty_keys_sgr_number(buf, size, ";", &x, &last);
        }
        if (r == TTY_KEYS_MOUSE_YES) {
            r = tty_keys_sgr_number(buf, size, "Mm", &y, &last);
        }
        if (r != TTY_KEYS_MOUSE_YES) {
            return r;
        }
        sessions_log_debug("%.*s: mouse input (SGR): %.*s", (int)c->name.len, c->name.ptr, (int)*size, buf.ptr);
        if (x < 1 || y < 1) {
            return TTY_KEYS_MOUSE_IGNORE;
        }
        x--;
        y--;
        b = sgr_b;
        // M for press, m for release.
        sgr_type = last;
        if (sgr_type == 'm') {
            b = 3;
        }
        // Some terminals (PuTTY 0.63) send releases for wheel presses: drop them before any program
        // sees them.
        if (sgr_type == 'm' && tty_keys_mouse_wheel(sgr_b)) {
            return TTY_KEYS_MOUSE_IGNORE;
        }
    } else {
        return TTY_KEYS_MOUSE_NO;
    }

    m->lx = c->mouse.last_x;
    m->x = x;
    m->ly = c->mouse.last_y;
    m->y = y;
    m->lb = c->mouse.last_b;
    m->b = b;
    m->sgr_type = sgr_type;
    m->sgr_b = sgr_b;

    c->mouse.last_x = x;
    c->mouse.last_y = y;
    c->mouse.last_b = b;
    return TTY_KEYS_MOUSE_YES;
}

// --- Reading -------------------------------------------------------------------------------------

// From first_key: a key from the tree or UTF-8, with or without an Escape for meta, or the byte
// itself; false if it may be the start of a longer one.
static bool tty_keys_first_key(const struct sessions_tty *tty, str name, str buf, bool expired,
                               platform_key_code *key, size_t *size) {
    int32_t n = sessions_tty_keys_next1(tty, name, buf, expired, key, size);
    if (n == 0) {
        return true;
    }
    if (n == 1) {
        return false;
    }

    // Not a complete key: one with an escape prefix (meta)?
    if (tty_keys_at(buf, 0) == 0x1b && buf.len > 1) {
        n = sessions_tty_keys_next1(tty, name, str_slice(buf, 1, buf.len - 1), expired, key, size);
        if (n == 0) {
            if ((*key & PLATFORM_KEYC_IMPLIED_META) != 0) {
                // The Escape as well as the xterm key, whose sequence includes it (\033\033[1;3D is
                // Escape then M-Left, not just M-Left).
                *key = 0x1b;
                *size = 1;
                return true;
            }
            *key |= PLATFORM_KEYC_META;
            (*size)++;
            return true;
        }
        if (n == 1) {
            return false;
        }
    }

    // Not partial with or without the escape: pass it through, timer or not.
    platform_key_code k;
    if (tty_keys_at(buf, 0) == 0x1b && buf.len >= 2) {
        k = tty_keys_at(buf, 1) | PLATFORM_KEYC_META;
        *size = 2;
    } else {
        k = tty_keys_at(buf, 0);
        *size = 1;
    }

    // C-Space is special.
    if ((k & PLATFORM_KEYC_MASK_KEY) == PLATFORM_C0_NUL) {
        k = ' ' | PLATFORM_KEYC_CTRL | (k & PLATFORM_KEYC_META);
    }

    // Backspace from the terminal's erase character, not terminfo's unreliable kbs.
    platform_key_code bspace = tty->verase;
    if (bspace != 0) {
        if (k == bspace) {
            sessions_log_debug("%.*s: key %#" PRIx64 " is BSpace", (int)name.len, name.ptr, (uint64_t)k);
            k = PLATFORM_KEYC_BSPACE;
        }
        if (k == (bspace | PLATFORM_KEYC_META)) {
            sessions_log_debug("%.*s: key %#" PRIx64 " is M-BSpace", (int)name.len, name.ptr, (uint64_t)k);
            k = PLATFORM_KEYC_BSPACE | PLATFORM_KEYC_META;
        }
    }

    // C0 controls with no key of their own become Ctrl keys, A-Z lowered (^A is a|CTRL).
    platform_key_code onlykey = k & PLATFORM_KEYC_MASK_KEY;
    if (onlykey < 0x20 && onlykey != PLATFORM_C0_HT && onlykey != PLATFORM_C0_CR && onlykey != PLATFORM_C0_ESC) {
        onlykey |= 0x40;
        if (onlykey >= 'A' && onlykey <= 'Z') {
            onlykey |= 0x20;
        }
        k = onlykey | PLATFORM_KEYC_CTRL | (k & PLATFORM_KEYC_META);
    }
    *key = k;
    return true;
}

static void tty_keys_drain(struct sessions_core *core, uint32_t client, size_t size) {
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t == nullptr) {
        return;
    }
    if (size > t->input.len) {
        size = t->input.len;
    }
    size_t rest = t->input.len - size;
    if (rest != 0) {
        memmove(t->input.ptr, &t->input.ptr[size], rest);
    }
    t->input.len = rest;
}

static bool tty_keys_current_tab(const struct sessions_core *core, uint32_t client, uint32_t *tab) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    return s != nullptr && sessions_session_current_tab(s, tab);
}

// complete_key: focus, the key fired, the bytes drained; a reply may have been the last the
// terminal owed, so its theme is asked.
static bool tty_keys_complete(struct sessions_core *core, uint32_t client, str name, str buf, platform_key_code key,
                              size_t size, struct sessions_mouse m) {
    if (size > buf.len) {
        size = buf.len;
    }
    sessions_log_debug("%.*s: complete key %.*s %#" PRIx64, (int)name.len, name.ptr, (int)size, buf.ptr,
                       (uint64_t)key);

    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_KEY);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->tty != nullptr) {
        c->tty->flags &= ~SESSIONS_TTYF_TIMER;
    }

    // Focus events.
    uint32_t tab;
    if (key == PLATFORM_KEYC_FOCUS_OUT) {
        if (c != nullptr) {
            c->flags &= ~(uint64_t)SESSIONS_CLIENT_FOCUSED;
        }
        if (tty_keys_current_tab(core, client, &tab)) {
            sessions_tab_update_focus(core, tab);
        }
        sessions_notify_client(core, "client-focus-out", client);
    } else if (key == PLATFORM_KEYC_FOCUS_IN) {
        if (c != nullptr) {
            c->flags |= SESSIONS_CLIENT_FOCUSED;
        }
        sessions_needs_window_status_seen(core);
        sessions_notify_client(core, "client-focus-in", client);
        if (tty_keys_current_tab(core, client, &tab)) {
            sessions_tab_update_focus(core, tab);
        }
    }

    // Fire the key.
    if (key != PLATFORM_KEYC_UNKNOWN) {
        struct sessions_client_key event = {.key = key, .m = m};
        event.m.valid = key == PLATFORM_KEYC_MOUSE || event.m.valid;
        buf_init(&event.buf, core->a);
        buf_put(&event.buf, str_slice(buf, 0, size));
        (void)sessions_input_handle_key(core, client, &event);
    }

    tty_keys_drain(core, client, size);

    // A reply: the terminal is answering, so more may follow in pieces.
    if (key == PLATFORM_KEYC_UNKNOWN) {
        struct sessions_tty *t = tty_keys_tty(core, client);
        if (t != nullptr) {
            sessions_tty_exchanged(t);
        }
        sessions_tty_ask_theme(core, client, false);
    }
    return true;
}

// partial_key: wait for the rest, or, the timer having run out, decide.
static bool tty_keys_partial(struct sessions_core *core, uint32_t client, str name, str buf,
                             struct sessions_mouse m) {
    sessions_log_debug("%.*s: partial key %.*s", (int)name.len, name.ptr, (int)buf.len, buf.ptr);
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t == nullptr) {
        return false;
    }
    uint32_t delay;

    // If the timer is going, check whether it has run out.
    if ((t->flags & SESSIONS_TTYF_TIMER) != 0) {
        if (!sessions_tty_timer_pending(core, client, SESSIONS_TIMER_TTY_KEY)) {
            // What only a reply starts with is no key.
            if (sessions_tty_keys_reply_start(buf)) {
                sessions_log_debug("%.*s: discarded unfinished reply %.*s", (int)name.len, name.ptr, (int)buf.len,
                                   buf.ptr);
                t->flags &= ~SESSIONS_TTYF_TIMER;
                buf_clear(&t->input);
                sessions_tty_exchanged(t);
                return true;
            }
            platform_key_code key;
            size_t size;
            if (tty_keys_first_key(t, name, buf, true, &key, &size)) {
                return tty_keys_complete(core, client, name, buf, key, size, m);
            }
            // Expired lookups never say partial; nothing can be read.
            return false;
        }

        // The sequence has grown into what may be a reply since the timer started, its first byte
        // alone perhaps: wait for its rest from now.
        if (t->key_delay >= SESSIONS_TTY_REPLY_WAIT || !tty_keys_wait_reply(t, buf)) {
            return false;
        }
        sessions_log_debug("%.*s: waiting for the rest of a reply", (int)name.len, name.ptr);
        delay = SESSIONS_TTY_REPLY_WAIT;
    } else {
        uint32_t d = (uint32_t)sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                                           STR("escape-time"));
        if (d == 0) {
            d = 1;
        }
        if ((t->flags & (SESSIONS_TTYF_WAITFG | SESSIONS_TTYF_WAITBG | SESSIONS_TTYF_WINSIZEQUERY)) != 0 ||
            (t->flags & SESSIONS_TTYF_ALL_REQUEST_FLAGS) != SESSIONS_TTYF_ALL_REQUEST_FLAGS ||
            sessions_input_client_has_requests(core, client)) {
            sessions_log_debug("%.*s: increasing delay for active query", (int)name.len, name.ptr);
            if (d < 500) {
                d = 500;
            }
        }
        if (tty_keys_wait_reply(t, buf)) {
            sessions_log_debug("%.*s: waiting for the rest of a reply", (int)name.len, name.ptr);
            if (d < SESSIONS_TTY_REPLY_WAIT) {
                d = SESSIONS_TTY_REPLY_WAIT;
            }
        } else if (buf.len == 1 && tty_keys_at(buf, 0) == 0x1b && sessions_tty_exchange_recent(t)) {
            // A reply's first byte can come alone, the rest ms later.
            sessions_log_debug("%.*s: waiting for what may follow Escape", (int)name.len, name.ptr);
            if (d < SESSIONS_TTY_ESCAPE_WAIT) {
                d = SESSIONS_TTY_ESCAPE_WAIT;
            }
        }
        delay = d;
    }

    // start_timer
    t->key_delay = delay;
    t->flags |= SESSIONS_TTYF_TIMER;
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_KEY, delay);
    return false;
}

enum tty_keys_outcome {
    TTY_KEYS_COMPLETE,
    TTY_KEYS_DISCARD,
    TTY_KEYS_PARTIAL,
};

typedef enum sessions_tty_parse tty_keys_parser(struct sessions_core *core, uint32_t client, str buf, size_t *size);

// The replies, then mouse, extended and size reports, then keys (the first half of tty_keys_next,
// up to its labels).
static enum tty_keys_outcome tty_keys_classify(struct sessions_core *core, uint32_t client, str name, str buf,
                                               struct sessions_mouse *m, platform_key_code *key, size_t *size) {
    *key = PLATFORM_KEYC_UNKNOWN;
    *size = 0;

    // A reply in a dialect (at-protocol's hello)?
    const struct sessions_terminal_dialect *d = core->registry->dialect;
    if (d != nullptr && d->reply != nullptr) {
        size_t read = 0;
        enum sessions_dialect_reply r = d->reply(core, client, buf, &read);
        switch (r) {
        case SESSIONS_DIALECT_READ:
            *size = read;
            return TTY_KEYS_COMPLETE;
        case SESSIONS_DIALECT_NOT_MINE:
            break;
        case SESSIONS_DIALECT_PARTIAL:
            return TTY_KEYS_PARTIAL;
        }
    }

    static tty_keys_parser *const replies[] = {
        tty_keys_clipboard,
        tty_keys_device_attributes,
        tty_keys_device_attributes2,
        tty_keys_extended_device_attributes,
    };
    for (size_t i = 0; i < sizeof replies / sizeof replies[0]; i++) {
        switch (replies[i](core, client, buf, size)) {
        case SESSIONS_TTY_PARSE_YES:
            return TTY_KEYS_COMPLETE;
        case SESSIONS_TTY_PARSE_NO:
            break;
        case SESSIONS_TTY_PARSE_PARTIAL:
            return TTY_KEYS_PARTIAL;
        }
    }

    // A colours response?
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return TTY_KEYS_PARTIAL;
    }
    bool has_session = c->has_session;
    uint32_t session = c->session;
    int32_t fg = c->tty->fg;
    int32_t bg = c->tty->bg;
    enum sessions_tty_parse r = sessions_tty_keys_colours(c->tty, buf_str(&c->name), buf, &fg, &bg, size);
    c->tty->fg = fg;
    c->tty->bg = bg;
    switch (r) {
    case SESSIONS_TTY_PARSE_YES:
        if (has_session) {
            sessions_session_theme_changed(core, &session);
        }
        return TTY_KEYS_COMPLETE;
    case SESSIONS_TTY_PARSE_NO:
        break;
    case SESSIONS_TTY_PARSE_PARTIAL:
        if (has_session) {
            sessions_session_theme_changed(core, &session);
        }
        return TTY_KEYS_PARTIAL;
    }

    switch (tty_keys_palette(core, client, buf, size)) {
    case SESSIONS_TTY_PARSE_YES:
        return TTY_KEYS_COMPLETE;
    case SESSIONS_TTY_PARSE_NO:
        break;
    case SESSIONS_TTY_PARSE_PARTIAL:
        return TTY_KEYS_PARTIAL;
    }

    // A mouse key press?
    c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return TTY_KEYS_PARTIAL;
    }
    switch (tty_keys_mouse(c, buf, m, size)) {
    case TTY_KEYS_MOUSE_YES:
        *key = PLATFORM_KEYC_MOUSE;
        return TTY_KEYS_COMPLETE;
    case TTY_KEYS_MOUSE_NO:
        break;
    case TTY_KEYS_MOUSE_IGNORE:
        *key = PLATFORM_KEYC_MOUSE;
        return TTY_KEYS_DISCARD;
    case TTY_KEYS_MOUSE_PARTIAL:
        return TTY_KEYS_PARTIAL;
    }

    // An extended key press?
    switch (sessions_tty_keys_extended_key(c->tty, name, buf, size, key)) {
    case SESSIONS_TTY_PARSE_YES:
        return TTY_KEYS_COMPLETE;
    case SESSIONS_TTY_PARSE_NO:
        break;
    case SESSIONS_TTY_PARSE_PARTIAL:
        return TTY_KEYS_PARTIAL;
    }
    *key = PLATFORM_KEYC_UNKNOWN;

    // A window size report?
    switch (tty_keys_winsz(core, client, name, buf, size)) {
    case SESSIONS_TTY_PARSE_YES:
        return TTY_KEYS_COMPLETE;
    case SESSIONS_TTY_PARSE_NO:
        break;
    case SESSIONS_TTY_PARSE_PARTIAL:
        return TTY_KEYS_PARTIAL;
    }

    // What is left of a string reply whose start was lost?
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t == nullptr) {
        return TTY_KEYS_PARTIAL;
    }
    size_t tail = sessions_tty_keys_reply_tail(t, buf);
    if (tail != 0) {
        sessions_log_debug("%.*s: discarded the end of a reply %.*s", (int)name.len, name.ptr, (int)tail, buf.ptr);
        *size = tail;
        return TTY_KEYS_COMPLETE;
    }

    return tty_keys_first_key(t, name, buf, false, key, size) ? TTY_KEYS_COMPLETE : TTY_KEYS_PARTIAL;
}

bool sessions_tty_keys_next(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr || c->tty->input.len == 0) {
        return false;
    }
    // Copies: what a key runs may change the input and the client.
    struct buf copy;
    struct buf name;
    buf_init(&copy, core->a);
    buf_init(&name, core->a);
    buf_put(&copy, buf_str(&c->tty->input));
    buf_put(&name, buf_str(&c->name));
    str b = buf_str(&copy);
    str n = buf_str(&name);
    sessions_log_debug("%.*s: keys are %zu (%.*s)", (int)n.len, n.ptr, b.len, (int)b.len, b.ptr);

    struct sessions_mouse m = {};
    platform_key_code key;
    size_t size;
    bool read = false;
    switch (tty_keys_classify(core, client, n, b, &m, &key, &size)) {
    case TTY_KEYS_COMPLETE:
        read = tty_keys_complete(core, client, n, b, key, size, m);
        break;
    case TTY_KEYS_DISCARD:
        sessions_log_debug("%.*s: discard key %.*s %#" PRIx64, (int)n.len, n.ptr, (int)(size < b.len ? size : b.len),
                           b.ptr, (uint64_t)key);
        tty_keys_drain(core, client, size);
        read = true;
        break;
    case TTY_KEYS_PARTIAL:
        read = tty_keys_partial(core, client, n, b, m);
        break;
    }
    buf_drop(&copy);
    buf_drop(&name);
    return read;
}

void sessions_tty_keys_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_keys_tty(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_TIMER) == 0) {
        return;
    }
    // What is waiting was read already (the Rust's read_waiting seam read nothing more).
    while (sessions_tty_keys_next(core, client)) {
    }
}
