// Named terminal features (term.h; the Rust's tty/features.rs): each a set of capabilities and term
// flags, one bit of a feature mask in the table's order.
//
// Still hardcoded elsewhere, as in the C: default colours (under AX or op), AIX colours (under
// colors >= 16), the alternate escape (VT100-like); DECFRA is a flag, UTF-8 the client's.
//
// hyperlinks adds no capability, as in the Windows build and the cargo Linux build (no ncurses
// headers there): the built-in terminfo's own Hls draws links.
//
// From tmux's tty-features.c:
// Copyright (c) 2020 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/term.h"

#include "sessions/server.h"
#include "sessions/tty.h"

// A named feature (struct tty_feature).
struct features_feature {
    str name;
    const str *capabilities;
    size_t count;
    int32_t flags;
};

static const str features_ignorefkeys[] = {
    STR("kf0@"),  STR("kf1@"),  STR("kf2@"),  STR("kf3@"),  STR("kf4@"),  STR("kf5@"),  STR("kf6@"),
    STR("kf7@"),  STR("kf8@"),  STR("kf9@"),  STR("kf10@"), STR("kf11@"), STR("kf12@"), STR("kf13@"),
    STR("kf14@"), STR("kf15@"), STR("kf16@"), STR("kf17@"), STR("kf18@"), STR("kf19@"), STR("kf20@"),
    STR("kf21@"), STR("kf22@"), STR("kf23@"), STR("kf24@"), STR("kf25@"), STR("kf26@"), STR("kf27@"),
    STR("kf28@"), STR("kf29@"), STR("kf30@"), STR("kf31@"), STR("kf32@"), STR("kf33@"), STR("kf34@"),
    STR("kf35@"), STR("kf36@"), STR("kf37@"), STR("kf38@"), STR("kf39@"), STR("kf40@"), STR("kf41@"),
    STR("kf42@"), STR("kf43@"), STR("kf44@"), STR("kf45@"), STR("kf46@"), STR("kf47@"), STR("kf48@"),
    STR("kf49@"), STR("kf50@"), STR("kf51@"), STR("kf52@"), STR("kf53@"), STR("kf54@"), STR("kf55@"),
    STR("kf56@"), STR("kf57@"), STR("kf58@"), STR("kf59@"), STR("kf60@"), STR("kf61@"), STR("kf62@"),
    STR("kf63@"),
};

#define FEATURES_SETAB_256 "setab=\\E[%?%p1%{8}%<%t4%p1%d%e%p1%{16}%<%t10%p1%{8}%-%d%e48;5;%p1%d%;m"
#define FEATURES_SETAF_256 "setaf=\\E[%?%p1%{8}%<%t3%p1%d%e%p1%{16}%<%t9%p1%{8}%-%d%e38;5;%p1%d%;m"

static const str features_256[] = {STR("AX"), STR(FEATURES_SETAB_256), STR(FEATURES_SETAF_256)};
static const str features_bpaste[] = {STR("Enbp=\\E[?2004h"), STR("Dsbp=\\E[?2004l")};
static const str features_ccolour[] = {STR("Cs=\\E]12;%p1%s\\a"), STR("Cr=\\E]112\\a")};
static const str features_clipboard[] = {STR("Ms=\\E]52;%p1%s;%p2%s\\a")};
static const str features_cstyle[] = {STR("Ss=\\E[%p1%d q"), STR("Se=\\E[2 q")};
static const str features_extkeys[] = {STR("Eneks=\\E[>4;2m"), STR("Dseks=\\E[>4m")};
static const str features_focus[] = {STR("Enfcs=\\E[?1004h"), STR("Dsfcs=\\E[?1004l")};
static const str features_margins[] = {STR("Enmg=\\E[?69h"), STR("Dsmg=\\E[?69l"), STR("Clmg=\\E[s"),
                                       STR("Cmg=\\E[%i%p1%d;%p2%ds")};
static const str features_mouse[] = {STR("kmous=\\E[M")};
static const str features_osc7[] = {STR("Swd=\\E]7;"), STR("fsl=\\a")};
static const str features_overline[] = {STR("Smol=\\E[53m")};
static const str features_rectfill[] = {STR("Rect")};
static const str features_rgb[] = {STR("AX"), STR("setrgbf=\\E[38;2;%p1%d;%p2%d;%p3%dm"),
                                   STR("setrgbb=\\E[48;2;%p1%d;%p2%d;%p3%dm"), STR(FEATURES_SETAB_256),
                                   STR(FEATURES_SETAF_256)};
static const str features_sixel[] = {STR("Sxl")};
static const str features_strikethrough[] = {STR("smxx=\\E[9m")};
static const str features_sync[] = {STR("Sync=\\E[?2026%?%p1%{1}%-%tl%eh%;")};
static const str features_title[] = {STR("tsl=\\E]0;"), STR("fsl=\\a")};
static const str features_usstyle[] = {
    STR("Smulx=\\E[4::%p1%dm"),
    STR("Setulc=\\E[58::2::%p1%{65536}%/%d::%p1%{256}%/%{255}%&%d::%p1%{255}%&%d%;m"),
    STR("Setulc1=\\E[58::5::%p1%dm"),
    STR("ol=\\E[59m"),
};

#define FEATURES_ONE(n, caps, f) {STR(n), (caps), sizeof(caps) / sizeof((caps)[0]), (f)}

// The features, in the C's order: a feature's bit is its index.
static const struct features_feature features_table[SESSIONS_TERM_FEATURE_COUNT] = {
    FEATURES_ONE("256", features_256, SESSIONS_TERM_COLOURS256),
    FEATURES_ONE("bpaste", features_bpaste, 0),
    FEATURES_ONE("ccolour", features_ccolour, 0),
    FEATURES_ONE("clipboard", features_clipboard, 0),
    {STR("hyperlinks"), nullptr, 0, 0},
    FEATURES_ONE("cstyle", features_cstyle, 0),
    FEATURES_ONE("extkeys", features_extkeys, 0),
    FEATURES_ONE("focus", features_focus, 0),
    FEATURES_ONE("ignorefkeys", features_ignorefkeys, 0),
    FEATURES_ONE("margins", features_margins, SESSIONS_TERM_DECSLRM),
    FEATURES_ONE("mouse", features_mouse, 0),
    FEATURES_ONE("osc7", features_osc7, 0),
    FEATURES_ONE("overline", features_overline, 0),
    FEATURES_ONE("rectfill", features_rectfill, SESSIONS_TERM_DECFRA),
    FEATURES_ONE("RGB", features_rgb, SESSIONS_TERM_COLOURS256 | SESSIONS_TERM_RGBCOLOURS),
    FEATURES_ONE("sixel", features_sixel, SESSIONS_TERM_SIXEL),
    FEATURES_ONE("strikethrough", features_strikethrough, 0),
    FEATURES_ONE("sync", features_sync, 0),
    FEATURES_ONE("title", features_title, 0),
    FEATURES_ONE("usstyle", features_usstyle, 0),
};

#undef FEATURES_ONE

static bool features_name_eq(str a, str b) {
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

static bool features_is_separator(char c, str separators) {
    for (size_t i = 0; i < separators.len; i++) {
        if (separators.ptr[i] == c) {
            return true;
        }
    }
    return false;
}

void sessions_term_features_add(int32_t *feat, str s, str separators) {
    sessions_log_debug("adding terminal features %.*s", (int)s.len, s.ptr);
    size_t at = 0;
    for (;;) {
        size_t end = at;
        while (end < s.len && !features_is_separator(s.ptr[end], separators)) {
            end++;
        }
        str next = str_slice(s, at, end - at);
        size_t i = 0;
        while (i < SESSIONS_TERM_FEATURE_COUNT && !features_name_eq(features_table[i].name, next)) {
            i++;
        }
        if (i == SESSIONS_TERM_FEATURE_COUNT) {
            sessions_log_debug("unknown terminal feature: %.*s", (int)next.len, next.ptr);
            break;
        }
        if ((*feat & (1 << i)) == 0) {
            str name = features_table[i].name;
            sessions_log_debug("adding terminal feature: %.*s", (int)name.len, name.ptr);
            *feat |= 1 << i;
        }
        if (end >= s.len) {
            break;
        }
        at = end + 1;
    }
}

void sessions_term_features_names(int32_t feat, struct buf *out) {
    size_t start = out->len;
    bool first = true;
    for (size_t i = 0; i < SESSIONS_TERM_FEATURE_COUNT; i++) {
        if ((feat & (1 << i)) == 0) {
            continue;
        }
        if (!first) {
            buf_put_byte(out, ',');
        }
        first = false;
        buf_put(out, features_table[i].name);
    }
    if (out->len - start > 511) {
        out->len = start + 511;
    }
}

bool sessions_term_features_apply(struct sessions_term *term, int32_t feat) {
    if (feat == 0) {
        return false;
    }
    if (sessions_log_enabled()) {
        struct buf names;
        buf_init(&names, term->a);
        sessions_term_features_names(feat, &names);
        sessions_log_debug("applying terminal features: %.*s", (int)names.len, names.ptr);
        buf_drop(&names);
    }
    for (size_t i = 0; i < SESSIONS_TERM_FEATURE_COUNT; i++) {
        const struct features_feature *tf = &features_table[i];
        if ((term->features & (1 << i)) != 0 || (feat & (1 << i)) == 0) {
            continue;
        }
        sessions_log_debug("applying terminal feature: %.*s", (int)tf->name.len, tf->name.ptr);
        for (size_t j = 0; j < tf->count; j++) {
            str capability = tf->capabilities[j];
            sessions_log_debug("adding capability: %.*s", (int)capability.len, capability.ptr);
            sessions_term_apply(term, capability, true);
        }
        term->flags |= tf->flags;
    }
    if ((term->features | feat) == term->features) {
        return false;
    }
    term->features |= feat;
    return true;
}

#define FEATURES_BASE_MODERN_XTERM "256,RGB,bpaste,clipboard,mouse,strikethrough,title"
#define FEATURES_ORDOS_LIKE FEATURES_BASE_MODERN_XTERM ",ccolour,cstyle,focus,overline,usstyle,hyperlinks"

// A terminal's name, from what version on, and its features (tty_default_features' table).
struct features_default {
    str name;
    uint32_t version;
    str features;
};

static const struct features_default features_defaults[] = {
    {STR("mintty"), 0, STR(FEATURES_BASE_MODERN_XTERM ",ccolour,cstyle,extkeys,margins,overline,usstyle")},
    {STR("tmux"), 0, STR(FEATURES_ORDOS_LIKE)},
    // A pane of another ix (the laptop mirror's client runs in one of nelsonpc's): its emulator is
    // tmux's, so the same features.
    {STR("ordos"), 0, STR(FEATURES_ORDOS_LIKE)},
    {STR("rxvt-unicode"), 0, STR("256,bpaste,ccolour,cstyle,mouse,title,ignorefkeys")},
    {STR("iTerm2"), 0, STR(FEATURES_BASE_MODERN_XTERM ",cstyle,extkeys,margins,usstyle,sync,osc7,hyperlinks")},
    {STR("foot"), 0, STR(FEATURES_BASE_MODERN_XTERM ",cstyle,extkeys")},
    // Rio, which at-terminal is built on: curly and coloured underlines, the kitty keyboard
    // protocol, synchronized output, OSC 8 and 7, cursor colour and style, focus.
    {STR("Rio"), 0, STR(FEATURES_BASE_MODERN_XTERM ",ccolour,cstyle,extkeys,focus,hyperlinks,osc7,sync,usstyle")},
    // xterm's DECSLRM and DECFRA can be turned off, so come from a VT420 secondary DA.
    {STR("XTerm"), 0, STR(FEATURES_BASE_MODERN_XTERM ",ccolour,cstyle,extkeys,focus")},
};

void sessions_term_features_defaults(int32_t *feat, str name, uint32_t version) {
    for (size_t i = 0; i < sizeof features_defaults / sizeof features_defaults[0]; i++) {
        const struct features_default *d = &features_defaults[i];
        if (!str_eq(d->name, name)) {
            continue;
        }
        if (version != 0 && version < d->version) {
            continue;
        }
        sessions_term_features_add(feat, d->features, STR(","));
    }
}

// The features -T names, as a feature bit set (the Rust's life.rs features_from_names).
int32_t sessions_tty_features_from_names(const struct platform_buf_list *names) {
    int32_t feat = 0;
    for (size_t i = 0; i < names->len; i++) {
        sessions_term_features_add(&feat, buf_str(&names->items[i]), STR(","));
    }
    return feat;
}
