// UTF-8 characters as the grid keeps them, the width overrides, the table of long sequences,
// combining, and vis(3).
//
// From tmux's utf8.c and utf8-combined.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2023 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/utf8.h"

#include "sessions/map.h"

#include "platform.h"
#include "uniseg.h"

#include <string.h>

str sessions_utf8_bytes(const struct sessions_utf8_data *ud) {
    size_t n = ud->size < SESSIONS_UTF8_SIZE ? ud->size : SESSIONS_UTF8_SIZE;
    return (str){(const char *)ud->data, n};
}

struct sessions_utf8_data sessions_utf8_one(uint8_t ch) {
    struct sessions_utf8_data ud = {.have = 1, .size = 1, .width = 1};
    ud.data[0] = ch;
    return ud;
}

void sessions_utf8_copy(struct sessions_utf8_data *to, const struct sessions_utf8_data *from) {
    *to = *from;
    for (size_t i = to->size; i < SESSIONS_UTF8_SIZE; i++) {
        to->data[i] = 0;
    }
}

static bool utf8_width(const struct sessions_utf8_data *ud, uint32_t *out) {
    uint32_t wc;
    if (!sessions_utf8_codepoint(ud, &wc)) {
        return false;
    }
    *out = sessions_utf8_codepoint_width(wc);
    return true;
}

static enum sessions_utf8_state utf8_append_inner(struct sessions_utf8_data *ud, uint8_t ch, bool no_width) {
    if (ud->have >= ud->size) {
        fault("UTF-8 character overflow");
    }
    if (ud->size > SESSIONS_UTF8_SIZE) {
        fault("UTF-8 character size too large");
    }
    if (ud->have != 0 && (ch & 0xc0) != 0x80) {
        ud->width = 0xff;
    }
    ud->data[ud->have] = ch;
    ud->have++;
    if (ud->have != ud->size) {
        return SESSIONS_UTF8_MORE;
    }
    if (!no_width) {
        if (ud->width == 0xff) {
            return SESSIONS_UTF8_ERROR;
        }
        uint32_t w;
        if (!utf8_width(ud, &w)) {
            return SESSIONS_UTF8_ERROR;
        }
        ud->width = (uint8_t)w;
    }
    return SESSIONS_UTF8_DONE;
}

enum sessions_utf8_state sessions_utf8_append(struct sessions_utf8_data *ud, uint8_t ch) {
    return utf8_append_inner(ud, ch, false);
}

enum sessions_utf8_state sessions_utf8_open(struct sessions_utf8_data *ud, uint8_t ch) {
    *ud = (struct sessions_utf8_data){0};
    if (ch >= 0xc2 && ch <= 0xdf) {
        ud->size = 2;
    } else if (ch >= 0xe0 && ch <= 0xef) {
        ud->size = 3;
    } else if (ch >= 0xf0 && ch <= 0xf4) {
        ud->size = 4;
    } else {
        return SESSIONS_UTF8_ERROR;
    }
    (void)sessions_utf8_append(ud, ch);
    return SESSIONS_UTF8_MORE;
}

// The codepoint of the n-byte sequence b starts with, if it is valid UTF-8 (no overlong form, no
// surrogate, nothing past U+10FFFF), as Rust's str::from_utf8 reads it.
static bool utf8_decode(const uint8_t *b, size_t n, uint32_t *out) {
    uint8_t lead = b[0];
    if (n == 1) {
        *out = lead;
        return true;
    }
    uint8_t lo = 0x80;
    uint8_t hi = 0xbf;
    uint32_t wc;
    if (n == 2) {
        if (lead < 0xc2) {
            return false;
        }
        wc = lead & 0x1fu;
    } else if (n == 3) {
        lo = lead == 0xe0 ? 0xa0 : 0x80;
        hi = lead == 0xed ? 0x9f : 0xbf;
        wc = lead & 0x0fu;
    } else {
        if (lead > 0xf4) {
            return false;
        }
        lo = lead == 0xf0 ? 0x90 : 0x80;
        hi = lead == 0xf4 ? 0x8f : 0xbf;
        wc = lead & 0x07u;
    }
    for (size_t i = 1; i < n; i++) {
        uint8_t c = b[i];
        if (c < (i == 1 ? lo : 0x80) || c > (i == 1 ? hi : 0xbf)) {
            return false;
        }
        wc = wc << 6 | (c & 0x3fu);
    }
    *out = wc;
    return true;
}

// The first codepoint of a byte sequence, if it starts with a valid, non-NUL one.
static bool utf8_first_codepoint(str s, uint32_t *out) {
    if (s.len == 0) {
        return false;
    }
    const uint8_t *b = (const uint8_t *)s.ptr;
    size_t n;
    if (b[0] <= 0x7f) {
        n = 1;
    } else if (b[0] >= 0xc0 && b[0] <= 0xdf) {
        n = 2;
    } else if (b[0] >= 0xe0 && b[0] <= 0xef) {
        n = 3;
    } else if (b[0] >= 0xf0 && b[0] <= 0xf7) {
        n = 4;
    } else {
        return false;
    }
    uint32_t wc;
    if (s.len < n || !utf8_decode(b, n, &wc) || wc == 0) {
        return false;
    }
    *out = wc;
    return true;
}

bool sessions_utf8_codepoint(const struct sessions_utf8_data *ud, uint32_t *out) {
    return utf8_first_codepoint(sessions_utf8_bytes(ud), out);
}

static bool utf8_is_char(uint32_t wc) {
    return wc <= 0x10ffff && (wc < 0xd800 || wc > 0xdfff);
}

// The UTF-8 bytes of a codepoint (a valid one), into b; their count.
static size_t utf8_encode(uint32_t wc, uint8_t b[4]) {
    if (wc < 0x80) {
        b[0] = (uint8_t)wc;
        return 1;
    }
    if (wc < 0x800) {
        b[0] = (uint8_t)(0xc0 | wc >> 6);
        b[1] = (uint8_t)(0x80 | (wc & 0x3f));
        return 2;
    }
    if (wc < 0x10000) {
        b[0] = (uint8_t)(0xe0 | wc >> 12);
        b[1] = (uint8_t)(0x80 | (wc >> 6 & 0x3f));
        b[2] = (uint8_t)(0x80 | (wc & 0x3f));
        return 3;
    }
    b[0] = (uint8_t)(0xf0 | wc >> 18);
    b[1] = (uint8_t)(0x80 | (wc >> 12 & 0x3f));
    b[2] = (uint8_t)(0x80 | (wc >> 6 & 0x3f));
    b[3] = (uint8_t)(0x80 | (wc & 0x3f));
    return 4;
}

bool sessions_utf8_from_codepoint(uint32_t wc, struct sessions_utf8_data *out) {
    if (!utf8_is_char(wc) || wc == 0) {
        return false;
    }
    struct sessions_utf8_data ud = {0};
    uint8_t n = (uint8_t)utf8_encode(wc, ud.data);
    ud.size = n;
    ud.have = n;
    uint32_t w;
    if (!utf8_width(&ud, &w)) {
        return false;
    }
    ud.width = (uint8_t)w;
    *out = ud;
    return true;
}

bool sessions_utf8_has_zwj(const struct sessions_utf8_data *ud) {
    return ud->size >= 3 && str_ends_with(sessions_utf8_bytes(ud), STR("\xe2\x80\x8d"));
}

bool sessions_utf8_is_zwj(const struct sessions_utf8_data *ud) {
    return str_eq(sessions_utf8_bytes(ud), STR("\xe2\x80\x8d"));
}

bool sessions_utf8_is_vs(const struct sessions_utf8_data *ud) {
    return str_eq(sessions_utf8_bytes(ud), STR("\xef\xb8\x8f"));
}

bool sessions_utf8_is_hangul_filler(const struct sessions_utf8_data *ud) {
    return str_eq(sessions_utf8_bytes(ud), STR("\xe3\x85\xa4"));
}

// ---- The width overrides (codepoint-widths)

struct utf8_width_entry {
    uint32_t wc;
    uint32_t width;
};

static const struct utf8_width_entry utf8_default_widths[] = {
    {0x0261D, 2}, {0x026F9, 2}, {0x0270A, 2}, {0x0270B, 2}, {0x0270C, 2}, {0x0270D, 2}, {0x1F1E6, 1},
    {0x1F1E7, 1}, {0x1F1E8, 1}, {0x1F1E9, 1}, {0x1F1EA, 1}, {0x1F1EB, 1}, {0x1F1EC, 1}, {0x1F1ED, 1},
    {0x1F1EE, 1}, {0x1F1EF, 1}, {0x1F1F0, 1}, {0x1F1F1, 1}, {0x1F1F2, 1}, {0x1F1F3, 1}, {0x1F1F4, 1},
    {0x1F1F5, 1}, {0x1F1F6, 1}, {0x1F1F7, 1}, {0x1F1F8, 1}, {0x1F1F9, 1}, {0x1F1FA, 1}, {0x1F1FB, 1},
    {0x1F1FC, 1}, {0x1F1FD, 1}, {0x1F1FE, 1}, {0x1F1FF, 1}, {0x1F385, 2}, {0x1F3C2, 2}, {0x1F3C3, 2},
    {0x1F3C4, 2}, {0x1F3C7, 2}, {0x1F3CA, 2}, {0x1F3CB, 2}, {0x1F3CC, 2}, {0x1F3FB, 2}, {0x1F3FC, 2},
    {0x1F3FD, 2}, {0x1F3FE, 2}, {0x1F3FF, 2}, {0x1F442, 2}, {0x1F443, 2}, {0x1F446, 2}, {0x1F447, 2},
    {0x1F448, 2}, {0x1F449, 2}, {0x1F44A, 2}, {0x1F44B, 2}, {0x1F44C, 2}, {0x1F44D, 2}, {0x1F44E, 2},
    {0x1F44F, 2}, {0x1F450, 2}, {0x1F466, 2}, {0x1F467, 2}, {0x1F468, 2}, {0x1F469, 2}, {0x1F46B, 2},
    {0x1F46C, 2}, {0x1F46D, 2}, {0x1F46E, 2}, {0x1F470, 2}, {0x1F471, 2}, {0x1F472, 2}, {0x1F473, 2},
    {0x1F474, 2}, {0x1F475, 2}, {0x1F476, 2}, {0x1F477, 2}, {0x1F478, 2}, {0x1F47C, 2}, {0x1F481, 2},
    {0x1F482, 2}, {0x1F483, 2}, {0x1F485, 2}, {0x1F486, 2}, {0x1F487, 2}, {0x1F48F, 2}, {0x1F491, 2},
    {0x1F4AA, 2}, {0x1F574, 2}, {0x1F575, 2}, {0x1F57A, 2}, {0x1F590, 2}, {0x1F595, 2}, {0x1F596, 2},
    {0x1F645, 2}, {0x1F646, 2}, {0x1F647, 2}, {0x1F64B, 2}, {0x1F64C, 2}, {0x1F64D, 2}, {0x1F64E, 2},
    {0x1F64F, 2}, {0x1F6A3, 2}, {0x1F6B4, 2}, {0x1F6B5, 2}, {0x1F6B6, 2}, {0x1F6C0, 2}, {0x1F6CC, 2},
    {0x1F90C, 2}, {0x1F90F, 2}, {0x1F918, 2}, {0x1F919, 2}, {0x1F91A, 2}, {0x1F91B, 2}, {0x1F91C, 2},
    {0x1F91D, 2}, {0x1F91E, 2}, {0x1F91F, 2}, {0x1F926, 2}, {0x1F930, 2}, {0x1F931, 2}, {0x1F932, 2},
    {0x1F933, 2}, {0x1F934, 2}, {0x1F935, 2}, {0x1F936, 2}, {0x1F937, 2}, {0x1F938, 2}, {0x1F939, 2},
    {0x1F93D, 2}, {0x1F93E, 2}, {0x1F977, 2}, {0x1F9B5, 2}, {0x1F9B6, 2}, {0x1F9B8, 2}, {0x1F9B9, 2},
    {0x1F9BB, 2}, {0x1F9CD, 2}, {0x1F9CE, 2}, {0x1F9CF, 2}, {0x1F9D1, 2}, {0x1F9D2, 2}, {0x1F9D3, 2},
    {0x1F9D4, 2}, {0x1F9D5, 2}, {0x1F9D6, 2}, {0x1F9D7, 2}, {0x1F9D8, 2}, {0x1F9D9, 2}, {0x1F9DA, 2},
    {0x1F9DB, 2}, {0x1F9DC, 2}, {0x1F9DD, 2}, {0x1FAC3, 2}, {0x1FAC4, 2}, {0x1FAC5, 2}, {0x1FAF0, 2},
    {0x1FAF1, 2}, {0x1FAF2, 2}, {0x1FAF3, 2}, {0x1FAF4, 2}, {0x1FAF5, 2}, {0x1FAF6, 2}, {0x1FAF7, 2},
    {0x1FAF8, 2},
};

// The overrides, process-wide as tmux's: made on first use, rebuilt by an update.
static struct platform_mutex utf8_width_lock = PLATFORM_MUTEX_INIT;
static struct sessions_map utf8_width_cache;
static bool utf8_width_cache_made;

static void utf8_width_put(uint32_t wc, uint32_t width) {
    bool added;
    struct utf8_width_entry *e = sessions_map_put(&utf8_width_cache, &wc, &added);
    e->wc = wc;
    e->width = width;
}

// The defaults alone, the lock held.
static void utf8_width_defaults(void) {
    if (!utf8_width_cache_made) {
        SESSIONS_MAP_INIT(&utf8_width_cache, alloc_process(), struct utf8_width_entry, sessions_map_compare_u32);
        utf8_width_cache_made = true;
    }
    sessions_map_clear(&utf8_width_cache);
    for (size_t i = 0; i < sizeof utf8_default_widths / sizeof utf8_default_widths[0]; i++) {
        utf8_width_put(utf8_default_widths[i].wc, utf8_default_widths[i].width);
    }
}

static int utf8_hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void utf8_list_from(str src, bool no_width, struct sessions_utf8_list *out);

// One codepoint-widths item, U+XXXX=W or c=W (utf8_add_to_width_cache); false for a bad one.
static bool utf8_parse_width_item(str s, uint32_t *wc_out, uint32_t *width_out) {
    size_t eq = str_find(s, STR("="));
    if (eq == s.len) {
        return false;
    }
    str cp = str_slice(s, 0, eq);
    str w = str_slice(s, eq + 1, s.len);
    // An integer 0 to 2, as Rust's i64 parse reads it: an optional -, digits, nothing else; a +
    // is refused.
    if (w.len == 0) {
        return false;
    }
    size_t i = w.ptr[0] == '-' ? 1 : 0;
    if (i == w.len) {
        return false;
    }
    bool negative = i == 1;
    uint64_t n = 0;
    for (; i < w.len; i++) {
        if (w.ptr[i] < '0' || w.ptr[i] > '9') {
            return false;
        }
        n = n * 10 + (uint64_t)(w.ptr[i] - '0');
        if (n > 2) {
            return false;
        }
    }
    if (negative && n != 0) {
        return false;
    }
    uint32_t wc;
    if (str_starts_with(cp, STR("U+"))) {
        str hex = str_slice(cp, 2, cp.len);
        // Rust's from_str_radix takes a leading +.
        if (hex.len > 1 && hex.ptr[0] == '+') {
            hex = str_slice(hex, 1, hex.len);
        }
        if (hex.len == 0) {
            return false;
        }
        uint64_t v = 0;
        for (size_t j = 0; j < hex.len; j++) {
            int d = utf8_hex_digit(hex.ptr[j]);
            if (d < 0) {
                return false;
            }
            v = v * 16 + (uint64_t)d;
            if (v > 0x10ffff) {
                return false;
            }
        }
        if (v == 0) {
            return false;
        }
        wc = (uint32_t)v;
    } else {
        struct sessions_utf8_list ud;
        sessions_utf8_list_init(&ud, alloc_heap());
        utf8_list_from(cp, true, &ud);
        bool ok = ud.len == 1 && sessions_utf8_codepoint(&ud.items[0], &wc);
        sessions_utf8_list_drop(&ud);
        if (!ok) {
            return false;
        }
    }
    *wc_out = wc;
    *width_out = (uint32_t)n;
    return true;
}

void sessions_utf8_update_width_cache(const str *items, size_t count) {
    platform_mutex_lock(&utf8_width_lock);
    utf8_width_defaults();
    for (size_t i = 0; i < count; i++) {
        uint32_t wc;
        uint32_t w;
        if (utf8_parse_width_item(items[i], &wc, &w)) {
            utf8_width_put(wc, w);
        }
    }
    platform_mutex_unlock(&utf8_width_lock);
}

static bool utf8_is_private_use(uint32_t wc) {
    return (wc >= 0xe000 && wc <= 0xf8ff) || (wc >= 0xf0000 && wc <= 0xffffd) || (wc >= 0x100000 && wc <= 0x10fffd);
}

uint32_t sessions_utf8_codepoint_width(uint32_t wc) {
    platform_mutex_lock(&utf8_width_lock);
    if (!utf8_width_cache_made) {
        utf8_width_defaults();
    }
    const struct utf8_width_entry *e = sessions_map_find(&utf8_width_cache, &wc);
    bool found = e != nullptr;
    uint32_t w = found ? e->width : 0;
    platform_mutex_unlock(&utf8_width_lock);
    if (found) {
        return w;
    }
    if (!utf8_is_char(wc) || utf8_is_private_use(wc)) {
        return 1;
    }
    if ((wc >= 0x80 && wc <= 0x9f) || wc < 0x20 || wc == 0x7f) {
        return 0;
    }
    uint8_t b[4];
    size_t n = utf8_encode(wc, b);
    return (uint32_t)uniseg_string_width((str){(const char *)b, n});
}

// ---- The table of long sequences

struct utf8_item {
    str data; // its bytes, the process's
    uint32_t index;
};

static struct platform_mutex utf8_table_lock = PLATFORM_MUTEX_INIT;
static struct sessions_map utf8_by_data; // struct utf8_item by data
static str *utf8_by_index;
static size_t utf8_by_index_len;
static size_t utf8_by_index_cap;

static bool utf8_put_item(str data, uint32_t *out) {
    platform_mutex_lock(&utf8_table_lock);
    if (utf8_by_data.a == nullptr) {
        SESSIONS_MAP_INIT(&utf8_by_data, alloc_process(), struct utf8_item, sessions_map_compare_str);
    }
    const struct utf8_item *found = sessions_map_find(&utf8_by_data, &data);
    if (found != nullptr) {
        *out = found->index;
        platform_mutex_unlock(&utf8_table_lock);
        return true;
    }
    if (utf8_by_index_len == 0xffffff + 1) {
        platform_mutex_unlock(&utf8_table_lock);
        return false;
    }
    if (utf8_by_index_len == utf8_by_index_cap) {
        size_t cap = utf8_by_index_cap == 0 ? 64 : utf8_by_index_cap * 2;
        utf8_by_index = utf8_by_index == nullptr ? ALLOC(alloc_process(), str, cap)
                                                 : ALLOC_RESIZE(alloc_process(), utf8_by_index, utf8_by_index_cap, cap);
        utf8_by_index_cap = cap;
    }
    char *bytes = ALLOC(alloc_process(), char, data.len);
    memcpy(bytes, data.ptr, data.len);
    str kept = {bytes, data.len};
    uint32_t index = (uint32_t)utf8_by_index_len;
    utf8_by_index[utf8_by_index_len++] = kept;
    bool added;
    struct utf8_item *item = sessions_map_put(&utf8_by_data, &kept, &added);
    item->data = kept;
    item->index = index;
    platform_mutex_unlock(&utf8_table_lock);
    *out = index;
    return true;
}

static uint8_t utf8_get_size(sessions_utf8_char uc) {
    return (uint8_t)(uc >> 24 & 0x1f);
}

static uint8_t utf8_get_width(sessions_utf8_char uc) {
    return (uint8_t)((uc >> 29) - 1);
}

static sessions_utf8_char utf8_set_size(uint8_t size) {
    return (sessions_utf8_char)size << 24;
}

static sessions_utf8_char utf8_set_width(uint8_t width) {
    return ((sessions_utf8_char)width + 1) << 29;
}

bool sessions_utf8_from_data(const struct sessions_utf8_data *ud, sessions_utf8_char *out) {
    if (ud->width > 2) {
        fault("invalid UTF-8 width: %u", (unsigned)ud->width);
    }
    uint32_t index;
    if (ud->size <= 3) {
        index = (uint32_t)ud->data[2] << 16 | (uint32_t)ud->data[1] << 8 | ud->data[0];
    } else if (ud->size > SESSIONS_UTF8_SIZE || !utf8_put_item(sessions_utf8_bytes(ud), &index)) {
        switch (ud->width) {
        case 0:
            *out = utf8_set_size(0) | utf8_set_width(0);
            break;
        case 1:
            *out = utf8_set_size(1) | utf8_set_width(1) | 0x20;
            break;
        default:
            *out = utf8_set_size(1) | utf8_set_width(1) | 0x2020;
            break;
        }
        return false;
    }
    *out = utf8_set_size(ud->size) | utf8_set_width(ud->width) | index;
    return true;
}

struct sessions_utf8_data sessions_utf8_to_data(sessions_utf8_char uc) {
    struct sessions_utf8_data ud = {0};
    ud.size = utf8_get_size(uc);
    ud.have = ud.size;
    ud.width = utf8_get_width(uc);
    if (ud.size <= 3) {
        ud.data[2] = (uint8_t)(uc >> 16);
        ud.data[1] = (uint8_t)(uc >> 8 & 0xff);
        ud.data[0] = (uint8_t)(uc & 0xff);
        return ud;
    }
    size_t index = uc & 0xffffff;
    size_t n = ud.size;
    platform_mutex_lock(&utf8_table_lock);
    if (index < utf8_by_index_len && utf8_by_index[index].len >= n) {
        memcpy(ud.data, utf8_by_index[index].ptr, n);
    } else {
        memset(ud.data, ' ', n);
    }
    platform_mutex_unlock(&utf8_table_lock);
    return ud;
}

// ---- Combining (utf8-combined.c)

static const uint32_t utf8_modified[] = {
    0x1F44B, 0x1F44C, 0x1F44D, 0x1F44E, 0x1F44F, 0x1F450, 0x1F466, 0x1F467, 0x1F468, 0x1F469, 0x1F46E, 0x1F470,
    0x1F471, 0x1F472, 0x1F473, 0x1F474, 0x1F475, 0x1F476, 0x1F477, 0x1F478, 0x1F47C, 0x1F481, 0x1F482, 0x1F483,
    0x1F485, 0x1F486, 0x1F487, 0x1F4AA, 0x1F575, 0x1F57A, 0x1F590, 0x1F595, 0x1F596, 0x1F645, 0x1F646, 0x1F647,
    0x1F64B, 0x1F64C, 0x1F64D, 0x1F64E, 0x1F64F, 0x1F6B4, 0x1F6B5, 0x1F6B6, 0x1F926, 0x1F937, 0x1F938, 0x1F939,
    0x1F93D, 0x1F93E, 0x1F9B5, 0x1F9B6, 0x1F9B8, 0x1F9B9, 0x1F9CD, 0x1F9CE, 0x1F9CF, 0x1F9D1, 0x1F9D2, 0x1F9D3,
    0x1F9D4, 0x1F9D5, 0x1F9D6, 0x1F9D7, 0x1F9D8, 0x1F9D9, 0x1F9DA, 0x1F9DB, 0x1F9DC, 0x1F9DD, 0x1F9DE, 0x1F9DF,
};

bool sessions_utf8_should_combine(const struct sessions_utf8_data *with, const struct sessions_utf8_data *add) {
    uint32_t w;
    uint32_t a;
    if (!sessions_utf8_codepoint(with, &w) || !sessions_utf8_codepoint(add, &a)) {
        return false;
    }
    if (a >= 0x1F1E6 && a <= 0x1F1FF && w >= 0x1F1E6 && w <= 0x1F1FF) {
        return true;
    }
    if (w < 0x1F3FB || w > 0x1F3FF) {
        return false;
    }
    for (size_t i = 0; i < sizeof utf8_modified / sizeof utf8_modified[0]; i++) {
        if (utf8_modified[i] == a) {
            return true;
        }
    }
    return false;
}

enum utf8_jamo_class : uint8_t {
    utf8_jamo_none,
    utf8_jamo_choseong,
    utf8_jamo_jungseong,
    utf8_jamo_jongseong,
};

// The class of the three-byte character at s (hanguljamo_get_subclass and _get_class).
static enum utf8_jamo_class utf8_jamo_class_of(uint8_t a, uint8_t b, uint8_t c) {
    if (a == 0xe1) {
        if (b == 0x84 && c >= 0x80 && c <= 0xbf) {
            return utf8_jamo_choseong;
        }
        if (b == 0x85 && c >= 0x80 && c <= 0x9f) {
            return utf8_jamo_choseong;
        }
        if (b == 0x85 && c >= 0xa0 && c <= 0xbf) {
            return utf8_jamo_jungseong;
        }
        if (b == 0x86 && c >= 0x80 && c <= 0xa7) {
            return utf8_jamo_jungseong;
        }
        if (b == 0x86 && c >= 0xa8 && c <= 0xbf) {
            return utf8_jamo_jongseong;
        }
        if (b == 0x87 && c >= 0x80 && c <= 0xbf) {
            return utf8_jamo_jongseong;
        }
    }
    if (a == 0xea && b == 0xa5 && c >= 0xa0 && c <= 0xbc) {
        return utf8_jamo_choseong;
    }
    if (a == 0xed) {
        if (b == 0x9e && c >= 0xb0 && c <= 0xbf) {
            return utf8_jamo_jungseong;
        }
        if (b == 0x9f && c >= 0x80 && c <= 0x86) {
            return utf8_jamo_jungseong;
        }
        if (b == 0x9f && c >= 0x8b && c <= 0xbb) {
            return utf8_jamo_jongseong;
        }
    }
    return utf8_jamo_none;
}

static enum sessions_hanguljamo_state utf8_jamo_tail(const struct sessions_utf8_data *prev, enum utf8_jamo_class want) {
    if (prev->size < 3) {
        return SESSIONS_HANGULJAMO_NOT_COMPOSABLE;
    }
    str p = sessions_utf8_bytes(prev);
    const uint8_t *b = (const uint8_t *)p.ptr;
    size_t n = p.len;
    return utf8_jamo_class_of(b[n - 3], b[n - 2], b[n - 1]) == want ? SESSIONS_HANGULJAMO_COMPOSABLE
                                                                    : SESSIONS_HANGULJAMO_NOT_COMPOSABLE;
}

enum sessions_hanguljamo_state sessions_hanguljamo_check_state(const struct sessions_utf8_data *prev,
                                                               const struct sessions_utf8_data *ud) {
    if (ud->size != 3) {
        return SESSIONS_HANGULJAMO_NOT_HANGULJAMO;
    }
    switch (utf8_jamo_class_of(ud->data[0], ud->data[1], ud->data[2])) {
    case utf8_jamo_choseong:
        return SESSIONS_HANGULJAMO_CHOSEONG;
    case utf8_jamo_jungseong:
        return utf8_jamo_tail(prev, utf8_jamo_choseong);
    case utf8_jamo_jongseong:
        return utf8_jamo_tail(prev, utf8_jamo_jungseong);
    case utf8_jamo_none:
        return SESSIONS_HANGULJAMO_NOT_HANGULJAMO;
    }
    return SESSIONS_HANGULJAMO_NOT_HANGULJAMO;
}

// ---- Strings

static bool utf8_isgraph(uint8_t c) {
    return c >= 0x21 && c <= 0x7e;
}

static bool utf8_glob(uint8_t c) {
    return c == '*' || c == '?' || c == '[' || c == '#';
}

void sessions_utf8_vis(struct buf *dst, uint8_t c, int flag, uint8_t nextc) {
    bool visible = (c == '\\' || (flag & SESSIONS_VIS_ALL) == 0) &&
                   ((c < 0x80 && (!utf8_glob(c) || (flag & SESSIONS_VIS_GLOB) == 0) && utf8_isgraph(c)) ||
                    ((flag & SESSIONS_VIS_SP) == 0 && c == ' ') || ((flag & SESSIONS_VIS_TAB) == 0 && c == '\t') ||
                    ((flag & SESSIONS_VIS_NL) == 0 && c == '\n') ||
                    ((flag & SESSIONS_VIS_SAFE) != 0 && (c == 8 || c == 7 || c == '\r' || utf8_isgraph(c))));
    if (visible) {
        if ((c == '"' && (flag & SESSIONS_VIS_DQ) != 0) || (c == '\\' && (flag & SESSIONS_VIS_NOSLASH) == 0)) {
            buf_put_byte(dst, '\\');
        }
        buf_put_byte(dst, (char)c);
        return;
    }
    if ((flag & SESSIONS_VIS_CSTYLE) != 0) {
        char esc = 0;
        switch (c) {
        case '\n':
            esc = 'n';
            break;
        case '\r':
            esc = 'r';
            break;
        case 8:
            esc = 'b';
            break;
        case 7:
            esc = 'a';
            break;
        case 0x0b:
            esc = 'v';
            break;
        case '\t':
            esc = 't';
            break;
        case 0x0c:
            esc = 'f';
            break;
        case ' ':
            esc = 's';
            break;
        case 0:
            esc = '0';
            break;
        default:
            break;
        }
        if (esc != 0) {
            buf_put_byte(dst, '\\');
            buf_put_byte(dst, esc);
            if (c == 0 && nextc >= '0' && nextc <= '7') {
                buf_put(dst, STR("00"));
            }
            return;
        }
    }
    if ((c & 0x7f) == ' ' || (flag & SESSIONS_VIS_OCTAL) != 0 || ((flag & SESSIONS_VIS_GLOB) != 0 && utf8_glob(c))) {
        buf_put_byte(dst, '\\');
        buf_put_byte(dst, (char)('0' + (c >> 6 & 7)));
        buf_put_byte(dst, (char)('0' + (c >> 3 & 7)));
        buf_put_byte(dst, (char)('0' + (c & 7)));
        return;
    }
    if ((flag & SESSIONS_VIS_NOSLASH) == 0) {
        buf_put_byte(dst, '\\');
    }
    if ((c & 0x80) != 0) {
        c &= 0x7f;
        buf_put_byte(dst, 'M');
    }
    if (c < 0x20 || c == 0x7f) {
        buf_put_byte(dst, '^');
        buf_put_byte(dst, c == 0x7f ? '?' : (char)(c + '@'));
    } else {
        buf_put_byte(dst, '-');
        buf_put_byte(dst, (char)c);
    }
}

// Reads the character starting at src's byte i: true with it and its length if a whole valid
// multi-byte one starts there, else false (the byte stands alone).
static bool utf8_read_at(str src, size_t i, bool stop_at_nul, struct sessions_utf8_data *ud, size_t *len) {
    const uint8_t *b = (const uint8_t *)src.ptr;
    if (sessions_utf8_open(ud, b[i]) != SESSIONS_UTF8_MORE) {
        return false;
    }
    enum sessions_utf8_state more = SESSIONS_UTF8_MORE;
    for (size_t j = i + 1; j < src.len && more == SESSIONS_UTF8_MORE; j++) {
        if (stop_at_nul && b[j] == 0) {
            break;
        }
        more = sessions_utf8_append(ud, b[j]);
    }
    if (more != SESSIONS_UTF8_DONE) {
        return false;
    }
    *len = ud->have;
    return true;
}

static bool utf8_is_alpha(uint8_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

void sessions_utf8_strvis(struct buf *dst, str src, int flag) {
    const uint8_t *b = (const uint8_t *)src.ptr;
    size_t end = src.len;
    size_t i = 0;
    while (i < end) {
        struct sessions_utf8_data ud;
        size_t n;
        if (utf8_read_at(src, i, false, &ud, &n)) {
            buf_put(dst, sessions_utf8_bytes(&ud));
            i += n;
            continue;
        }
        if ((flag & SESSIONS_VIS_DQ) != 0 && b[i] == '$' && i + 1 < end) {
            uint8_t next = b[i + 1];
            if (utf8_is_alpha(next) || next == '_' || next == '{') {
                buf_put_byte(dst, '\\');
            }
            buf_put_byte(dst, '$');
        } else if (i + 1 < end) {
            sessions_utf8_vis(dst, b[i], flag, b[i + 1]);
        } else {
            sessions_utf8_vis(dst, b[i], flag, 0);
        }
        i++;
    }
}

// s to its first NUL.
static str utf8_until_nul(str s) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == 0) {
            return str_slice(s, 0, i);
        }
    }
    return s;
}

bool sessions_utf8_isvalid(str s) {
    s = utf8_until_nul(s);
    const uint8_t *b = (const uint8_t *)s.ptr;
    size_t i = 0;
    while (i < s.len) {
        struct sessions_utf8_data ud;
        size_t n;
        if (utf8_read_at(s, i, false, &ud, &n)) {
            i += n;
            continue;
        }
        if (sessions_utf8_open(&ud, b[i]) == SESSIONS_UTF8_MORE) {
            return false;
        }
        if (b[i] < 0x20 || b[i] > 0x7e) {
            return false;
        }
        i++;
    }
    return true;
}

void sessions_utf8_sanitize(struct buf *dst, str src) {
    src = utf8_until_nul(src);
    const uint8_t *b = (const uint8_t *)src.ptr;
    size_t i = 0;
    while (i < src.len) {
        struct sessions_utf8_data ud;
        size_t n;
        if (utf8_read_at(src, i, true, &ud, &n)) {
            for (uint8_t k = 0; k < ud.width; k++) {
                buf_put_byte(dst, '_');
            }
            i += n;
            continue;
        }
        uint8_t c = b[i];
        buf_put_byte(dst, c > 0x1f && c < 0x7f ? (char)c : '_');
        i++;
    }
}

void sessions_utf8_list_init(struct sessions_utf8_list *l, struct allocator *a) {
    *l = (struct sessions_utf8_list){.a = a};
}

void sessions_utf8_list_drop(struct sessions_utf8_list *l) {
    if (l->items != nullptr) {
        ALLOC_DROP(l->a, l->items, l->cap);
    }
    l->items = nullptr;
    l->len = 0;
    l->cap = 0;
}

void sessions_utf8_list_push(struct sessions_utf8_list *l, const struct sessions_utf8_data *ud) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->items = l->items == nullptr ? ALLOC(l->a, struct sessions_utf8_data, cap)
                                       : ALLOC_RESIZE(l->a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len++] = *ud;
}

uint32_t sessions_utf8_strwidth(const struct sessions_utf8_data *s, size_t count) {
    uint32_t width = 0;
    for (size_t i = 0; i < count; i++) {
        width += s[i].width;
    }
    return width;
}

static void utf8_list_from(str src, bool no_width, struct sessions_utf8_list *out) {
    src = utf8_until_nul(src);
    const uint8_t *b = (const uint8_t *)src.ptr;
    size_t i = 0;
    while (i < src.len) {
        struct sessions_utf8_data ud;
        if (sessions_utf8_open(&ud, b[i]) == SESSIONS_UTF8_MORE) {
            enum sessions_utf8_state more = SESSIONS_UTF8_MORE;
            size_t j = i + 1;
            while (j < src.len && more == SESSIONS_UTF8_MORE) {
                more = utf8_append_inner(&ud, b[j], no_width);
                j++;
            }
            if (more == SESSIONS_UTF8_DONE) {
                sessions_utf8_list_push(out, &ud);
                i = j;
                continue;
            }
        }
        struct sessions_utf8_data one = sessions_utf8_one(b[i]);
        sessions_utf8_list_push(out, &one);
        i++;
    }
}

void sessions_utf8_fromcstr(str src, struct sessions_utf8_list *out) {
    utf8_list_from(src, false, out);
}

void sessions_utf8_tocstr(struct buf *dst, const struct sessions_utf8_data *s, size_t count) {
    for (size_t i = 0; i < count; i++) {
        buf_put(dst, sessions_utf8_bytes(&s[i]));
    }
}

uint32_t sessions_utf8_cstrwidth(str s) {
    s = utf8_until_nul(s);
    const uint8_t *b = (const uint8_t *)s.ptr;
    uint32_t width = 0;
    size_t i = 0;
    while (i < s.len) {
        struct sessions_utf8_data ud;
        size_t n;
        if (utf8_read_at(s, i, false, &ud, &n)) {
            width += ud.width;
            i += n;
            continue;
        }
        uint8_t c = b[i];
        if (c > 0x1f && c != 0x7f && c < 0x80) {
            width++;
        }
        i++;
    }
    return width;
}

void sessions_utf8_padcstr(struct buf *dst, str s, uint32_t width) {
    uint32_t n = sessions_utf8_cstrwidth(s);
    buf_put(dst, s);
    for (uint32_t i = n; i < width; i++) {
        buf_put_byte(dst, ' ');
    }
}

void sessions_utf8_rpadcstr(struct buf *dst, str s, uint32_t width) {
    uint32_t n = sessions_utf8_cstrwidth(s);
    for (uint32_t i = n; i < width; i++) {
        buf_put_byte(dst, ' ');
    }
    buf_put(dst, s);
}

bool sessions_utf8_cstrhas(str s, const struct sessions_utf8_data *ud) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(s, &l);
    bool has = false;
    for (size_t i = 0; i < l.len && !has; i++) {
        has = str_eq(sessions_utf8_bytes(&l.items[i]), sessions_utf8_bytes(ud));
    }
    sessions_utf8_list_drop(&l);
    return has;
}
