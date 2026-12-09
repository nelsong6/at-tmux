// A terminal's description (term.h; the Rust's tty/term.rs).
//
// From tmux's tty-term.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/term.h"

#include "sessions/colour.h"
#include "sessions/fnmatch.h"
#include "sessions/server.h"
#include "sessions/terminfo.h"

// The C's buffer for an item or a stripped string: what fits in it, less its zero.
#define TERM_ITEM_MAX (8192u - 1u)

const struct sessions_term_code_entry sessions_term_codes[SESSIONS_TTYC_COUNT] = {
    {STR("acsc"), SESSIONS_TERM_CODE_STRING},
    {STR("am"), SESSIONS_TERM_CODE_FLAG},
    {STR("AX"), SESSIONS_TERM_CODE_FLAG},
    {STR("bce"), SESSIONS_TERM_CODE_FLAG},
    {STR("bel"), SESSIONS_TERM_CODE_STRING},
    {STR("Bidi"), SESSIONS_TERM_CODE_STRING},
    {STR("blink"), SESSIONS_TERM_CODE_STRING},
    {STR("bold"), SESSIONS_TERM_CODE_STRING},
    {STR("civis"), SESSIONS_TERM_CODE_STRING},
    {STR("clear"), SESSIONS_TERM_CODE_STRING},
    {STR("Clmg"), SESSIONS_TERM_CODE_STRING},
    {STR("Cmg"), SESSIONS_TERM_CODE_STRING},
    {STR("cnorm"), SESSIONS_TERM_CODE_STRING},
    {STR("colors"), SESSIONS_TERM_CODE_NUMBER},
    {STR("Cr"), SESSIONS_TERM_CODE_STRING},
    {STR("Cs"), SESSIONS_TERM_CODE_STRING},
    {STR("csr"), SESSIONS_TERM_CODE_STRING},
    {STR("cub"), SESSIONS_TERM_CODE_STRING},
    {STR("cub1"), SESSIONS_TERM_CODE_STRING},
    {STR("cud"), SESSIONS_TERM_CODE_STRING},
    {STR("cud1"), SESSIONS_TERM_CODE_STRING},
    {STR("cuf"), SESSIONS_TERM_CODE_STRING},
    {STR("cuf1"), SESSIONS_TERM_CODE_STRING},
    {STR("cup"), SESSIONS_TERM_CODE_STRING},
    {STR("cuu"), SESSIONS_TERM_CODE_STRING},
    {STR("cuu1"), SESSIONS_TERM_CODE_STRING},
    {STR("cvvis"), SESSIONS_TERM_CODE_STRING},
    {STR("dch"), SESSIONS_TERM_CODE_STRING},
    {STR("dch1"), SESSIONS_TERM_CODE_STRING},
    {STR("dim"), SESSIONS_TERM_CODE_STRING},
    {STR("dl"), SESSIONS_TERM_CODE_STRING},
    {STR("dl1"), SESSIONS_TERM_CODE_STRING},
    {STR("Dsbp"), SESSIONS_TERM_CODE_STRING},
    {STR("Dseks"), SESSIONS_TERM_CODE_STRING},
    {STR("Dsfcs"), SESSIONS_TERM_CODE_STRING},
    {STR("Dsmg"), SESSIONS_TERM_CODE_STRING},
    {STR("E3"), SESSIONS_TERM_CODE_STRING},
    {STR("ech"), SESSIONS_TERM_CODE_STRING},
    {STR("ed"), SESSIONS_TERM_CODE_STRING},
    {STR("el"), SESSIONS_TERM_CODE_STRING},
    {STR("el1"), SESSIONS_TERM_CODE_STRING},
    {STR("enacs"), SESSIONS_TERM_CODE_STRING},
    {STR("Enbp"), SESSIONS_TERM_CODE_STRING},
    {STR("Eneks"), SESSIONS_TERM_CODE_STRING},
    {STR("Enfcs"), SESSIONS_TERM_CODE_STRING},
    {STR("Enmg"), SESSIONS_TERM_CODE_STRING},
    {STR("fsl"), SESSIONS_TERM_CODE_STRING},
    {STR("Hls"), SESSIONS_TERM_CODE_STRING},
    {STR("home"), SESSIONS_TERM_CODE_STRING},
    {STR("hpa"), SESSIONS_TERM_CODE_STRING},
    {STR("ich"), SESSIONS_TERM_CODE_STRING},
    {STR("ich1"), SESSIONS_TERM_CODE_STRING},
    {STR("il"), SESSIONS_TERM_CODE_STRING},
    {STR("il1"), SESSIONS_TERM_CODE_STRING},
    {STR("indn"), SESSIONS_TERM_CODE_STRING},
    {STR("invis"), SESSIONS_TERM_CODE_STRING},
    {STR("kcbt"), SESSIONS_TERM_CODE_STRING},
    {STR("kcub1"), SESSIONS_TERM_CODE_STRING},
    {STR("kcud1"), SESSIONS_TERM_CODE_STRING},
    {STR("kcuf1"), SESSIONS_TERM_CODE_STRING},
    {STR("kcuu1"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC3"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC4"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC5"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC6"), SESSIONS_TERM_CODE_STRING},
    {STR("kDC7"), SESSIONS_TERM_CODE_STRING},
    {STR("kdch1"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN3"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN4"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN5"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN6"), SESSIONS_TERM_CODE_STRING},
    {STR("kDN7"), SESSIONS_TERM_CODE_STRING},
    {STR("kend"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND3"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND4"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND5"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND6"), SESSIONS_TERM_CODE_STRING},
    {STR("kEND7"), SESSIONS_TERM_CODE_STRING},
    {STR("kf1"), SESSIONS_TERM_CODE_STRING},
    {STR("kf10"), SESSIONS_TERM_CODE_STRING},
    {STR("kf11"), SESSIONS_TERM_CODE_STRING},
    {STR("kf12"), SESSIONS_TERM_CODE_STRING},
    {STR("kf13"), SESSIONS_TERM_CODE_STRING},
    {STR("kf14"), SESSIONS_TERM_CODE_STRING},
    {STR("kf15"), SESSIONS_TERM_CODE_STRING},
    {STR("kf16"), SESSIONS_TERM_CODE_STRING},
    {STR("kf17"), SESSIONS_TERM_CODE_STRING},
    {STR("kf18"), SESSIONS_TERM_CODE_STRING},
    {STR("kf19"), SESSIONS_TERM_CODE_STRING},
    {STR("kf2"), SESSIONS_TERM_CODE_STRING},
    {STR("kf20"), SESSIONS_TERM_CODE_STRING},
    {STR("kf21"), SESSIONS_TERM_CODE_STRING},
    {STR("kf22"), SESSIONS_TERM_CODE_STRING},
    {STR("kf23"), SESSIONS_TERM_CODE_STRING},
    {STR("kf24"), SESSIONS_TERM_CODE_STRING},
    {STR("kf25"), SESSIONS_TERM_CODE_STRING},
    {STR("kf26"), SESSIONS_TERM_CODE_STRING},
    {STR("kf27"), SESSIONS_TERM_CODE_STRING},
    {STR("kf28"), SESSIONS_TERM_CODE_STRING},
    {STR("kf29"), SESSIONS_TERM_CODE_STRING},
    {STR("kf3"), SESSIONS_TERM_CODE_STRING},
    {STR("kf30"), SESSIONS_TERM_CODE_STRING},
    {STR("kf31"), SESSIONS_TERM_CODE_STRING},
    {STR("kf32"), SESSIONS_TERM_CODE_STRING},
    {STR("kf33"), SESSIONS_TERM_CODE_STRING},
    {STR("kf34"), SESSIONS_TERM_CODE_STRING},
    {STR("kf35"), SESSIONS_TERM_CODE_STRING},
    {STR("kf36"), SESSIONS_TERM_CODE_STRING},
    {STR("kf37"), SESSIONS_TERM_CODE_STRING},
    {STR("kf38"), SESSIONS_TERM_CODE_STRING},
    {STR("kf39"), SESSIONS_TERM_CODE_STRING},
    {STR("kf4"), SESSIONS_TERM_CODE_STRING},
    {STR("kf40"), SESSIONS_TERM_CODE_STRING},
    {STR("kf41"), SESSIONS_TERM_CODE_STRING},
    {STR("kf42"), SESSIONS_TERM_CODE_STRING},
    {STR("kf43"), SESSIONS_TERM_CODE_STRING},
    {STR("kf44"), SESSIONS_TERM_CODE_STRING},
    {STR("kf45"), SESSIONS_TERM_CODE_STRING},
    {STR("kf46"), SESSIONS_TERM_CODE_STRING},
    {STR("kf47"), SESSIONS_TERM_CODE_STRING},
    {STR("kf48"), SESSIONS_TERM_CODE_STRING},
    {STR("kf49"), SESSIONS_TERM_CODE_STRING},
    {STR("kf5"), SESSIONS_TERM_CODE_STRING},
    {STR("kf50"), SESSIONS_TERM_CODE_STRING},
    {STR("kf51"), SESSIONS_TERM_CODE_STRING},
    {STR("kf52"), SESSIONS_TERM_CODE_STRING},
    {STR("kf53"), SESSIONS_TERM_CODE_STRING},
    {STR("kf54"), SESSIONS_TERM_CODE_STRING},
    {STR("kf55"), SESSIONS_TERM_CODE_STRING},
    {STR("kf56"), SESSIONS_TERM_CODE_STRING},
    {STR("kf57"), SESSIONS_TERM_CODE_STRING},
    {STR("kf58"), SESSIONS_TERM_CODE_STRING},
    {STR("kf59"), SESSIONS_TERM_CODE_STRING},
    {STR("kf6"), SESSIONS_TERM_CODE_STRING},
    {STR("kf60"), SESSIONS_TERM_CODE_STRING},
    {STR("kf61"), SESSIONS_TERM_CODE_STRING},
    {STR("kf62"), SESSIONS_TERM_CODE_STRING},
    {STR("kf63"), SESSIONS_TERM_CODE_STRING},
    {STR("kf7"), SESSIONS_TERM_CODE_STRING},
    {STR("kf8"), SESSIONS_TERM_CODE_STRING},
    {STR("kf9"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM3"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM4"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM5"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM6"), SESSIONS_TERM_CODE_STRING},
    {STR("kHOM7"), SESSIONS_TERM_CODE_STRING},
    {STR("khome"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC3"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC4"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC5"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC6"), SESSIONS_TERM_CODE_STRING},
    {STR("kIC7"), SESSIONS_TERM_CODE_STRING},
    {STR("kich1"), SESSIONS_TERM_CODE_STRING},
    {STR("kind"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT3"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT4"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT5"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT6"), SESSIONS_TERM_CODE_STRING},
    {STR("kLFT7"), SESSIONS_TERM_CODE_STRING},
    {STR("kmous"), SESSIONS_TERM_CODE_STRING},
    {STR("knp"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT3"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT4"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT5"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT6"), SESSIONS_TERM_CODE_STRING},
    {STR("kNXT7"), SESSIONS_TERM_CODE_STRING},
    {STR("kpp"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV3"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV4"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV5"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV6"), SESSIONS_TERM_CODE_STRING},
    {STR("kPRV7"), SESSIONS_TERM_CODE_STRING},
    {STR("kri"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT3"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT4"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT5"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT6"), SESSIONS_TERM_CODE_STRING},
    {STR("kRIT7"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP3"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP4"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP5"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP6"), SESSIONS_TERM_CODE_STRING},
    {STR("kUP7"), SESSIONS_TERM_CODE_STRING},
    {STR("Ms"), SESSIONS_TERM_CODE_STRING},
    {STR("Nobr"), SESSIONS_TERM_CODE_STRING},
    {STR("ol"), SESSIONS_TERM_CODE_STRING},
    {STR("op"), SESSIONS_TERM_CODE_STRING},
    {STR("Rect"), SESSIONS_TERM_CODE_STRING},
    {STR("rev"), SESSIONS_TERM_CODE_STRING},
    {STR("RGB"), SESSIONS_TERM_CODE_FLAG},
    {STR("ri"), SESSIONS_TERM_CODE_STRING},
    {STR("rin"), SESSIONS_TERM_CODE_STRING},
    {STR("rmacs"), SESSIONS_TERM_CODE_STRING},
    {STR("rmcup"), SESSIONS_TERM_CODE_STRING},
    {STR("rmkx"), SESSIONS_TERM_CODE_STRING},
    {STR("Se"), SESSIONS_TERM_CODE_STRING},
    {STR("setab"), SESSIONS_TERM_CODE_STRING},
    {STR("setaf"), SESSIONS_TERM_CODE_STRING},
    {STR("setal"), SESSIONS_TERM_CODE_STRING},
    {STR("setrgbb"), SESSIONS_TERM_CODE_STRING},
    {STR("setrgbf"), SESSIONS_TERM_CODE_STRING},
    {STR("Setulc"), SESSIONS_TERM_CODE_STRING},
    {STR("Setulc1"), SESSIONS_TERM_CODE_STRING},
    {STR("sgr0"), SESSIONS_TERM_CODE_STRING},
    {STR("sitm"), SESSIONS_TERM_CODE_STRING},
    {STR("smacs"), SESSIONS_TERM_CODE_STRING},
    {STR("smcup"), SESSIONS_TERM_CODE_STRING},
    {STR("smkx"), SESSIONS_TERM_CODE_STRING},
    {STR("Smol"), SESSIONS_TERM_CODE_STRING},
    {STR("smso"), SESSIONS_TERM_CODE_STRING},
    {STR("smul"), SESSIONS_TERM_CODE_STRING},
    {STR("Smulx"), SESSIONS_TERM_CODE_STRING},
    {STR("smxx"), SESSIONS_TERM_CODE_STRING},
    {STR("Sxl"), SESSIONS_TERM_CODE_FLAG},
    {STR("Ss"), SESSIONS_TERM_CODE_STRING},
    {STR("Swd"), SESSIONS_TERM_CODE_STRING},
    {STR("Sync"), SESSIONS_TERM_CODE_STRING},
    {STR("Tc"), SESSIONS_TERM_CODE_FLAG},
    {STR("tsl"), SESSIONS_TERM_CODE_STRING},
    {STR("U8"), SESSIONS_TERM_CODE_NUMBER},
    {STR("vpa"), SESSIONS_TERM_CODE_STRING},
    {STR("XT"), SESSIONS_TERM_CODE_FLAG},
};

void sessions_term_strip(str s, struct buf *out) {
    if (str_find(s, STR("$")) == s.len) {
        buf_put(out, s);
        return;
    }
    size_t start = out->len;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '$' && i + 1 < s.len && s.ptr[i + 1] == '<') {
            while (i < s.len && s.ptr[i] != '>') {
                i++;
            }
            if (i < s.len && s.ptr[i] == '>') {
                i++;
            }
            if (i >= s.len) {
                break;
            }
        }
        buf_put_byte(out, s.ptr[i]);
        if (out->len - start == TERM_ITEM_MAX) {
            break;
        }
        i++;
    }
}

bool sessions_term_override_next(str s, size_t *offset, struct buf *out) {
    size_t at = *offset;
    if (at >= s.len) {
        return false;
    }
    size_t start = out->len;
    while (at < s.len) {
        if (s.ptr[at] == ':') {
            if (at + 1 < s.len && s.ptr[at + 1] == ':') {
                buf_put_byte(out, ':');
                at += 2;
            } else {
                break;
            }
        } else {
            buf_put_byte(out, s.ptr[at]);
            at++;
        }
        if (out->len - start == TERM_ITEM_MAX) {
            out->len = start;
            return false;
        }
    }
    *offset = at < s.len ? at + 1 : at;
    return true;
}

// strunvis's states, and what unvis returned for a character: a byte, a byte and this character
// again, nothing yet, or a bad sequence.
enum term_unvis_state : uint8_t {
    TERM_UNVIS_GROUND,
    TERM_UNVIS_START,
    TERM_UNVIS_META,
    TERM_UNVIS_META1,
    TERM_UNVIS_CTRL,
    TERM_UNVIS_OCTAL2,
    TERM_UNVIS_OCTAL3,
};
enum term_unvis_result : uint8_t {
    TERM_UNVIS_VALID,
    TERM_UNVIS_PUSH,
    TERM_UNVIS_NOTHING,
    TERM_UNVIS_BAD,
};

// The byte a one-letter escape stands for after a backslash; -1 for none.
static int term_unvis_letter(uint8_t c) {
    switch (c) {
    case '\\':
        return '\\';
    case 'n':
        return '\n';
    case 'r':
        return '\r';
    case 'b':
        return 0x08;
    case 'a':
        return 0x07;
    case 'v':
        return 0x0b;
    case 't':
        return '\t';
    case 'f':
        return 0x0c;
    case 's':
        return ' ';
    case 'E':
        return 0x1b;
    default:
        return -1;
    }
}

static enum term_unvis_result term_unvis_step(enum term_unvis_state *state, uint8_t *cp, uint8_t c) {
    switch (*state) {
    case TERM_UNVIS_GROUND:
        if (c == '\\') {
            *state = TERM_UNVIS_START;
            return TERM_UNVIS_NOTHING;
        }
        *cp = c;
        return TERM_UNVIS_VALID;
    case TERM_UNVIS_START: {
        *state = TERM_UNVIS_GROUND;
        if (c >= '0' && c <= '7') {
            *cp = (uint8_t)(c - '0');
            *state = TERM_UNVIS_OCTAL2;
            return TERM_UNVIS_NOTHING;
        }
        if (c == 'M') {
            *cp = 0200;
            *state = TERM_UNVIS_META;
            return TERM_UNVIS_NOTHING;
        }
        if (c == '^') {
            *cp = 0;
            *state = TERM_UNVIS_CTRL;
            return TERM_UNVIS_NOTHING;
        }
        // A hidden newline or marker.
        if (c == '\n' || c == '$') {
            return TERM_UNVIS_NOTHING;
        }
        int letter = term_unvis_letter(c);
        if (letter < 0) {
            return TERM_UNVIS_BAD;
        }
        *cp = (uint8_t)letter;
        return TERM_UNVIS_VALID;
    }
    case TERM_UNVIS_META:
        if (c == '-') {
            *state = TERM_UNVIS_META1;
            return TERM_UNVIS_NOTHING;
        }
        if (c == '^') {
            *state = TERM_UNVIS_CTRL;
            return TERM_UNVIS_NOTHING;
        }
        *state = TERM_UNVIS_GROUND;
        return TERM_UNVIS_BAD;
    case TERM_UNVIS_META1:
        *state = TERM_UNVIS_GROUND;
        *cp |= c;
        return TERM_UNVIS_VALID;
    case TERM_UNVIS_CTRL:
        if (c == '?') {
            *cp |= 0177;
        } else {
            *cp |= (uint8_t)(c & 037u);
        }
        *state = TERM_UNVIS_GROUND;
        return TERM_UNVIS_VALID;
    case TERM_UNVIS_OCTAL2:
        if (c >= '0' && c <= '7') {
            *cp = (uint8_t)((uint8_t)(*cp << 3u) + (c - '0'));
            *state = TERM_UNVIS_OCTAL3;
            return TERM_UNVIS_NOTHING;
        }
        *state = TERM_UNVIS_GROUND;
        return TERM_UNVIS_PUSH;
    case TERM_UNVIS_OCTAL3:
        *state = TERM_UNVIS_GROUND;
        if (c >= '0' && c <= '7') {
            *cp = (uint8_t)((uint8_t)(*cp << 3u) + (c - '0'));
            return TERM_UNVIS_VALID;
        }
        return TERM_UNVIS_PUSH;
    }
    return TERM_UNVIS_BAD;
}

bool sessions_term_strunvis(str src, struct buf *out) {
    size_t start = out->len;
    enum term_unvis_state state = TERM_UNVIS_GROUND;
    uint8_t cp = 0;
    for (size_t i = 0; i < src.len; i++) {
        uint8_t c = (uint8_t)src.ptr[i];
        for (;;) {
            enum term_unvis_result r = term_unvis_step(&state, &cp, c);
            if (r == TERM_UNVIS_VALID) {
                buf_put_byte(out, (char)cp);
                break;
            }
            if (r == TERM_UNVIS_PUSH) {
                buf_put_byte(out, (char)cp);
                continue;
            }
            if (r == TERM_UNVIS_NOTHING) {
                break;
            }
            out->len = start;
            return false;
        }
    }
    switch (state) {
    case TERM_UNVIS_OCTAL2:
    case TERM_UNVIS_OCTAL3:
        buf_put_byte(out, (char)cp);
        break;
    case TERM_UNVIS_GROUND:
        break;
    case TERM_UNVIS_START:
    case TERM_UNVIS_META:
    case TERM_UNVIS_META1:
    case TERM_UNVIS_CTRL:
        out->len = start;
        return false;
    }
    return true;
}

static void term_set_none(struct sessions_term_value *v) {
    buf_clear(&v->text);
    v->number = 0;
    v->type = SESSIONS_TERM_CODE_NONE;
}

static void term_empty(struct sessions_term *term, struct allocator *a, str name) {
    term->a = a;
    buf_init(&term->name, a);
    buf_put(&term->name, name);
    for (size_t i = 0; i < SESSIONS_TTYC_COUNT; i++) {
        buf_init(&term->codes[i].text, a);
        term->codes[i].number = 0;
        term->codes[i].type = SESSIONS_TERM_CODE_NONE;
    }
    term->features = 0;
    term->flags = 0;
    for (size_t i = 0; i < 256; i++) {
        term->acs[i] = 0;
    }
}

void sessions_term_free(struct sessions_term *term) {
    buf_drop(&term->name);
    for (size_t i = 0; i < SESSIONS_TTYC_COUNT; i++) {
        buf_drop(&term->codes[i].text);
    }
}

// A whole number between 0 and INT32_MAX (strtonum), or the error's words.
static bool term_number(str value, int32_t *n, struct error *err) {
    int64_t v = 0;
    if (sessions_strtonum(value, 0, INT32_MAX, &v, err) != status_ok) {
        return false;
    }
    *n = (int32_t)v;
    return true;
}

// One item applied: the codes named name set to value, or removed.
static void term_apply_item(struct sessions_term *term, str name, str value, bool remove) {
    for (size_t i = 0; i < SESSIONS_TTYC_COUNT; i++) {
        if (!str_eq(sessions_term_codes[i].name, name)) {
            continue;
        }
        // No bidi isolates: they are bytes for a parser.
        if (i == SESSIONS_TTYC_BIDI) {
            continue;
        }
        struct sessions_term_value *v = &term->codes[i];
        if (remove) {
            term_set_none(v);
            continue;
        }
        switch (sessions_term_codes[i].type) {
        case SESSIONS_TERM_CODE_NONE:
            break;
        case SESSIONS_TERM_CODE_STRING:
            buf_clear(&v->text);
            buf_put(&v->text, value);
            v->number = 0;
            v->type = SESSIONS_TERM_CODE_STRING;
            break;
        case SESSIONS_TERM_CODE_NUMBER: {
            int32_t n = 0;
            struct error err;
            if (term_number(value, &n, &err)) {
                buf_clear(&v->text);
                v->number = n;
                v->type = SESSIONS_TERM_CODE_NUMBER;
            }
            break;
        }
        case SESSIONS_TERM_CODE_FLAG:
            buf_clear(&v->text);
            v->number = 1;
            v->type = SESSIONS_TERM_CODE_FLAG;
            break;
        }
    }
}

void sessions_term_apply(struct sessions_term *term, str capabilities, bool quiet) {
    struct buf item;
    buf_init(&item, term->a);
    struct buf value;
    buf_init(&value, term->a);
    size_t offset = 0;
    for (;;) {
        buf_clear(&item);
        if (!sessions_term_override_next(capabilities, &offset, &item)) {
            break;
        }
        str s = buf_str(&item);
        if (s.len == 0) {
            continue;
        }
        buf_clear(&value);
        str name = s;
        bool remove = false;
        size_t eq = str_find(s, STR("="));
        if (eq < s.len) {
            name = str_slice(s, 0, eq);
            str raw = str_slice(s, eq + 1, s.len);
            if (sessions_term_strunvis(raw, &value)) {
                // As the C's string held it: up to the first NUL.
                value.len = str_find(buf_str(&value), (str){"\0", 1});
            } else {
                buf_put(&value, raw);
            }
        } else if (str_ends_with(s, STR("@"))) {
            name = str_slice(s, 0, s.len - 1);
            remove = true;
        }

        if (!quiet) {
            str tn = buf_str(&term->name);
            if (remove) {
                sessions_log_debug("%.*s override: %.*s@", (int)tn.len, tn.ptr, (int)name.len, name.ptr);
            } else if (value.len == 0) {
                sessions_log_debug("%.*s override: %.*s", (int)tn.len, tn.ptr, (int)name.len, name.ptr);
            } else {
                sessions_log_debug("%.*s override: %.*s=%.*s", (int)tn.len, tn.ptr, (int)name.len, name.ptr,
                                   (int)value.len, value.ptr);
            }
        }
        term_apply_item(term, name, buf_str(&value), remove);
    }
    buf_drop(&value);
    buf_drop(&item);
}

// A flag set or cleared, and its state for the log.
static void term_set_flag(struct sessions_term *term, const char *name, int32_t flag, bool on) {
    if (on) {
        term->flags |= flag;
    } else {
        term->flags &= ~flag;
    }
    sessions_log_debug("%s flag is %d", name, on ? 1 : 0);
}

void sessions_term_apply_overrides(struct sessions_term *term, const struct platform_buf_list *overrides) {
    struct buf first;
    buf_init(&first, term->a);
    for (size_t i = 0; overrides != nullptr && i < overrides->len; i++) {
        str s = buf_str(&overrides->items[i]);
        size_t offset = 0;
        buf_clear(&first);
        if (sessions_term_override_next(s, &offset, &first) &&
            sessions_fnmatch(buf_str(&first), buf_str(&term->name), false)) {
            sessions_term_apply(term, str_slice(s, offset, s.len), false);
        }
    }
    buf_drop(&first);

#ifdef _WIN32
    // Client output passes through the Windows console, which does not keep DECSLRM: scrolling to
    // clear a pane would clear whole rows, its neighbours' too. Never from probes, features or a
    // hand-over's capabilities.
    sessions_term_apply(term, STR("Enmg@:Dsmg@:Clmg@:Cmg@"), true);
#endif

    sessions_log_debug("SIXEL flag is %d", (term->flags & SESSIONS_TERM_SIXEL) != 0 ? 1 : 0);
    term_set_flag(term, "RGBCOLOURS", SESSIONS_TERM_RGBCOLOURS,
                  sessions_term_has(term, SESSIONS_TTYC_SETRGBF) && sessions_term_has(term, SESSIONS_TTYC_SETRGBB));
    term_set_flag(term, "DECSLRM", SESSIONS_TERM_DECSLRM,
                  sessions_term_has(term, SESSIONS_TTYC_CMG) && sessions_term_has(term, SESSIONS_TTYC_CLMG));
    term_set_flag(term, "DECFRA", SESSIONS_TERM_DECFRA, sessions_term_has(term, SESSIONS_TTYC_RECT));
    // Without am the terminal wraps a column short; tty.c works around it.
    term_set_flag(term, "NOAM", SESSIONS_TERM_NOAM, !sessions_term_flag(term, SESSIONS_TTYC_AM));

    // The ACS table; with none, the nearest ASCII.
    for (size_t i = 0; i < 256; i++) {
        term->acs[i] = 0;
    }
    str acs = sessions_term_has(term, SESSIONS_TTYC_ACSC) ? sessions_term_string(term, SESSIONS_TTYC_ACSC)
                                                           : STR("a#j+k+l+m+n+o-p-q-r-s-t+u+v+w+x|y<z>~.");
    for (size_t i = 0; i + 1 < acs.len; i += 2) {
        term->acs[(uint8_t)acs.ptr[i]] = (uint8_t)acs.ptr[i + 1];
    }
}

void sessions_term_read_list(str name, struct platform_buf_list *out) {
    (void)name;
    struct buf item;
    buf_init(&item, alloc_heap());
    for (size_t i = 0; i < sessions_terminfo_count; i++) {
        buf_clear(&item);
        buf_put(&item, sessions_terminfo_table[i].name);
        buf_put_byte(&item, '=');
        sessions_terminfo_value_text(i, &item);
        platform_buf_list_push(out, buf_str(&item));
    }
    buf_drop(&item);
}

// Whether terminal-features' pattern takes the terminal: on Windows a part of its name, else
// fnmatch.
static bool term_feature_matches(str pattern, str name) {
#ifdef _WIN32
    return pattern.len == 0 || str_find(name, pattern) < name.len;
#else
    return sessions_fnmatch(pattern, name, false);
#endif
}

// ASCII letters compared in either case.
static bool term_ascii_case_eq(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

// The capabilities read in, each "name=value" (tty_term_create's loop over the list).
static void term_read_caps(struct sessions_term *term, const struct platform_buf_list *caps) {
    for (size_t c = 0; caps != nullptr && c < caps->len; c++) {
        str s = buf_str(&caps->items[c]);
        size_t eq = str_find(s, STR("="));
        str cap = str_slice(s, 0, eq);
        str value = eq < s.len ? str_slice(s, eq + 1, s.len) : STR("");
        if (cap.len == 0) {
            continue;
        }
        for (size_t j = 0; j < SESSIONS_TTYC_COUNT; j++) {
            if (!str_eq(sessions_term_codes[j].name, cap)) {
                continue;
            }
            struct sessions_term_value *v = &term->codes[j];
            term_set_none(v);
            switch (sessions_term_codes[j].type) {
            case SESSIONS_TERM_CODE_NONE:
                break;
            case SESSIONS_TERM_CODE_STRING:
                v->type = SESSIONS_TERM_CODE_STRING;
                sessions_term_strip(value, &v->text);
                break;
            case SESSIONS_TERM_CODE_NUMBER: {
                int32_t n = 0;
                struct error why;
                if (term_number(value, &n, &why)) {
                    v->number = n;
                    v->type = SESSIONS_TERM_CODE_NUMBER;
                } else {
                    str e = error_text(&why);
                    sessions_log_debug("%.*s: %.*s", (int)cap.len, cap.ptr, (int)e.len, e.ptr);
                }
                break;
            }
            case SESSIONS_TERM_CODE_FLAG:
                v->number = str_starts_with(value, STR("1")) ? 1 : 0;
                v->type = SESSIONS_TERM_CODE_FLAG;
                break;
            }
        }
    }
}

enum status sessions_term_create(struct sessions_term *term, struct allocator *a, str name,
                                 const struct platform_buf_list *caps, int32_t *feat,
                                 const struct sessions_term_options *opts, str client_name, struct error *err) {
    sessions_log_debug("adding term %.*s", (int)name.len, name.ptr);
    term_empty(term, a, name);
    term_read_caps(term, caps);

    // terminal-features.
    struct buf first;
    buf_init(&first, a);
    for (size_t i = 0; opts->features != nullptr && i < opts->features->len; i++) {
        str s = buf_str(&opts->features->items[i]);
        size_t offset = 0;
        buf_clear(&first);
        if (sessions_term_override_next(s, &offset, &first) &&
            term_feature_matches(buf_str(&first), buf_str(&term->name))) {
            sessions_term_features_add(feat, str_slice(s, offset, s.len), STR(":"));
        }
    }
    buf_drop(&first);

    if (opts->has_colorterm) {
        str ct = opts->colorterm;
        sessions_log_debug("%.*s COLORTERM=%.*s", (int)client_name.len, client_name.ptr, (int)ct.len, ct.ptr);
        if (term_ascii_case_eq(ct, STR("truecolor")) || term_ascii_case_eq(ct, STR("24bit"))) {
            sessions_term_features_add(feat, STR("RGB"), STR(","));
        } else if (str_find(ct, STR("256")) < ct.len) {
            sessions_term_features_add(feat, STR("256"), STR(","));
        }
    }

#ifdef _WIN32
    // Windows Terminal and conhost always take 256 and RGB colours, and the replies that would say
    // so may come too late, so they are always on there.
    sessions_term_features_add(feat, STR("256,RGB"), STR(","));
#endif

    sessions_term_apply_overrides(term, opts->overrides);

    if (!sessions_term_has(term, SESSIONS_TTYC_CLEAR)) {
        error_set(err, "terminal does not support clear");
        sessions_term_free(term);
        return status_failed;
    }
    if (!sessions_term_has(term, SESSIONS_TTYC_CUP)) {
        error_set(err, "terminal does not support cup");
        sessions_term_free(term);
        return status_failed;
    }

    // XT, or clear starting with CSI: the terminal is VT100-like, so device attributes are asked
    // and a few features it takes or ignores are added.
    if (sessions_term_flag(term, SESSIONS_TTYC_XT) ||
        str_starts_with(sessions_term_string(term, SESSIONS_TTYC_CLEAR), STR("\x1b["))) {
        term->flags |= SESSIONS_TERM_VT100LIKE;
        sessions_term_features_add(feat, STR("bpaste,focus,title"), STR(","));
    }

    if ((sessions_term_flag(term, SESSIONS_TTYC_TC) || sessions_term_has(term, SESSIONS_TTYC_RGB)) &&
        (!sessions_term_has(term, SESSIONS_TTYC_SETRGBF) || !sessions_term_has(term, SESSIONS_TTYC_SETRGBB))) {
        sessions_term_features_add(feat, STR("RGB"), STR(","));
    }

    if (sessions_term_features_apply(term, *feat)) {
        sessions_term_apply_overrides(term, opts->overrides);
    }

    if (sessions_log_enabled()) {
        struct buf line;
        buf_init(&line, a);
        for (size_t i = 0; i < SESSIONS_TTYC_COUNT; i++) {
            buf_clear(&line);
            buf_put(&line, name);
            sessions_term_describe(term, (enum sessions_term_code)i, &line);
            sessions_log_debug("%.*s", (int)line.len, line.ptr);
        }
        buf_drop(&line);
    }
    return status_ok;
}

void sessions_term_create_cells(struct sessions_term *term, struct allocator *a) {
    term_empty(term, a, STR("at-terminal"));
    for (size_t i = 0; i < SESSIONS_TTYC_COUNT; i++) {
        struct sessions_term_value *v = &term->codes[i];
        switch (sessions_term_codes[i].type) {
        case SESSIONS_TERM_CODE_NONE:
            break;
        case SESSIONS_TERM_CODE_STRING:
            v->type = SESSIONS_TERM_CODE_STRING;
            break;
        case SESSIONS_TERM_CODE_NUMBER:
            v->type = SESSIONS_TERM_CODE_NUMBER;
            v->number = i == SESSIONS_TTYC_COLORS ? 256 : 1;
            break;
        case SESSIONS_TERM_CODE_FLAG:
            if (i != SESSIONS_TTYC_SXL) {
                v->type = SESSIONS_TERM_CODE_FLAG;
                v->number = 1;
            }
            break;
        }
    }
    term->flags = SESSIONS_TERM_COLOURS256 | SESSIONS_TERM_RGBCOLOURS | SESSIONS_TERM_DECSLRM | SESSIONS_TERM_VT100LIKE;
}

bool sessions_term_has(const struct sessions_term *term, enum sessions_term_code code) {
    return term->codes[code].type != SESSIONS_TERM_CODE_NONE;
}

str sessions_term_string(const struct sessions_term *term, enum sessions_term_code code) {
    const struct sessions_term_value *v = &term->codes[code];
    return v->type == SESSIONS_TERM_CODE_STRING ? buf_str(&v->text) : STR("");
}

static struct sessions_tparm_arg term_int(int32_t n) {
    return (struct sessions_tparm_arg){n, {"", 0}, false};
}

static struct sessions_tparm_arg term_words(str s) {
    return (struct sessions_tparm_arg){0, s, true};
}

void sessions_term_string_i(const struct sessions_term *term, enum sessions_term_code code, int32_t a,
                            struct buf *out) {
    struct sessions_tparm_arg args[] = {term_int(a)};
    sessions_tparm(sessions_term_string(term, code), args, 1, out);
}

void sessions_term_string_ii(const struct sessions_term *term, enum sessions_term_code code, int32_t a, int32_t b,
                             struct buf *out) {
    struct sessions_tparm_arg args[] = {term_int(a), term_int(b)};
    sessions_tparm(sessions_term_string(term, code), args, 2, out);
}

void sessions_term_string_iii(const struct sessions_term *term, enum sessions_term_code code, int32_t a, int32_t b,
                              int32_t c, struct buf *out) {
    struct sessions_tparm_arg args[] = {term_int(a), term_int(b), term_int(c)};
    sessions_tparm(sessions_term_string(term, code), args, 3, out);
}

void sessions_term_string_s(const struct sessions_term *term, enum sessions_term_code code, str a, struct buf *out) {
    struct sessions_tparm_arg args[] = {term_words(a)};
    sessions_tparm(sessions_term_string(term, code), args, 1, out);
}

void sessions_term_string_ss(const struct sessions_term *term, enum sessions_term_code code, str a, str b,
                             struct buf *out) {
    struct sessions_tparm_arg args[] = {term_words(a), term_words(b)};
    sessions_tparm(sessions_term_string(term, code), args, 2, out);
}

int32_t sessions_term_number(const struct sessions_term *term, enum sessions_term_code code) {
    const struct sessions_term_value *v = &term->codes[code];
    return v->type == SESSIONS_TERM_CODE_NUMBER ? v->number : 0;
}

bool sessions_term_flag(const struct sessions_term *term, enum sessions_term_code code) {
    const struct sessions_term_value *v = &term->codes[code];
    return v->type == SESSIONS_TERM_CODE_FLAG && v->number != 0;
}

// Cuts what was appended to b after start to max bytes, back to a character's start.
static void term_truncate(struct buf *b, size_t start, size_t max) {
    if (b->len - start <= max) {
        return;
    }
    size_t end = start + max;
    while (end > start && ((uint8_t)b->ptr[end] & 0xc0u) == 0x80u) {
        end--;
    }
    b->len = end;
}

void sessions_term_describe(const struct sessions_term *term, enum sessions_term_code code, struct buf *out) {
    size_t start = out->len;
    size_t n = code;
    str name = sessions_term_codes[n].name;
    const struct sessions_term_value *v = &term->codes[n];
    switch (v->type) {
    case SESSIONS_TERM_CODE_NONE:
        buf_format(out, "%4zu: %.*s: [missing]", n, (int)name.len, name.ptr);
        break;
    case SESSIONS_TERM_CODE_STRING: {
        buf_format(out, "%4zu: %.*s: (string) ", n, (int)name.len, name.ptr);
        size_t at = out->len;
        sessions_utf8_strvis(out, buf_str(&v->text),
                             SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE | SESSIONS_VIS_TAB | SESSIONS_VIS_NL);
        term_truncate(out, at, 127);
        break;
    }
    case SESSIONS_TERM_CODE_NUMBER:
        buf_format(out, "%4zu: %.*s: (number) %d", n, (int)name.len, name.ptr, (int)v->number);
        break;
    case SESSIONS_TERM_CODE_FLAG:
        buf_format(out, "%4zu: %.*s: (flag) %s", n, (int)name.len, name.ptr, v->number != 0 ? "true" : "false");
        break;
    }
    term_truncate(out, start, 255);
}
