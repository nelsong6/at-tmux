// Formats: #{...} expansion over the world's state, kept for what draws (the status bars, a tab's
// name, `message show`, `-F` on list commands), never for logic in a binding. A tree names its
// client, session, winlink, tab, pane and paste buffer by number and reads the core; expanding
// reads, never changes, the world. `#(command)` runs nothing.
//
// From tmux's format.c:
// Copyright (c) 2011 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/format.h"

#include "sessions/answer.h"
#include "sessions/colour.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/fnmatch.h"
#include "sessions/format_draw.h"
#include "sessions/format_time.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/regsub.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/ui.h"

#include "pcre2_world.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

// Modifiers (format.c's FORMAT_TIMESTRING ...).
#define FORMAT_M_TIMESTRING 0x1u
#define FORMAT_M_BASENAME 0x2u
#define FORMAT_M_DIRNAME 0x4u
#define FORMAT_M_QUOTE_SHELL 0x8u
#define FORMAT_M_LITERAL 0x10u
#define FORMAT_M_EXPAND 0x20u
#define FORMAT_M_EXPANDTIME 0x40u
#define FORMAT_M_SESSIONS 0x80u
#define FORMAT_M_WINDOWS 0x100u
#define FORMAT_M_PANES 0x200u
#define FORMAT_M_PRETTY 0x400u
#define FORMAT_M_LENGTH 0x800u
#define FORMAT_M_WIDTH 0x1000u
#define FORMAT_M_QUOTE_STYLE 0x2000u
#define FORMAT_M_WINDOW_NAME 0x4000u
#define FORMAT_M_SESSION_NAME 0x8000u
#define FORMAT_M_CHARACTER 0x10000u
#define FORMAT_M_COLOUR 0x20000u
#define FORMAT_M_CLIENTS 0x40000u
#define FORMAT_M_NOT 0x80000u
#define FORMAT_M_NOT_NOT 0x100000u
#define FORMAT_M_REPEAT 0x200000u

// Limit on recursion.
#define FORMAT_LOOP_LIMIT 100u

// Expand flags (FORMAT_EXPAND_*).
#define FORMAT_EXPAND_TIME 0x1u

// A str's length and bytes for "%.*s".
#define FORMAT_S(s) (int)(s).len, (s).ptr

// Expansion's state (struct format_expand_state): the recursion depth, the time it reads, and its
// flags.
struct format_state {
    uint32_t loop;
    bool has_time;
    struct sessions_tm time;
    uint32_t flags;
};

// Whose a loop's sort is and how (struct sort_criteria): sort.c's orders.
enum format_sort_order : uint8_t {
    // The objects' own order (the sessions row's, a session's tab indexes, clients').
    FORMAT_SORT_ORDER,
    FORMAT_SORT_INDEX,
    FORMAT_SORT_NAME,
    FORMAT_SORT_ACTIVITY,
    FORMAT_SORT_CREATION,
};

struct format_sort {
    enum format_sort_order order;
    bool reversed;
};

// A modifier and its expanded arguments (struct format_modifier).
struct format_modifier {
    char modifier[3];
    size_t len;
    struct buf *argv;
    size_t argc;
    size_t cap;
};

struct format_modifiers {
    struct allocator *a;
    struct format_modifier *items;
    size_t len;
    size_t cap;
};

// --- Small helpers -------------------------------------------------------------------------------

static bool format_has_byte(str s, char c) {
    return s.len != 0 && memchr(s.ptr, c, s.len) != nullptr;
}

// Is logging on for this tree (format_logging)?
static bool format_logging(const struct sessions_format_tree *ft) {
    return (ft->flags & SESSIONS_FORMAT_TREE_VERBOSE) != 0 || sessions_log_enabled();
}

[[gnu::format(printf, 3, 4)]] static void format_log(const struct sessions_format_tree *ft,
                                                     const struct format_state *es, const char *fmt, ...) {
    if (!format_logging(ft)) {
        return;
    }
    struct buf text;
    buf_init(&text, ft->core->a);
    va_list ap;
    va_start(ap, fmt);
    buf_vformat(&text, fmt, ap);
    va_end(ap);
    str s = buf_str(&text);
    sessions_log_debug("%.*s", FORMAT_S(s));
    if ((ft->flags & SESSIONS_FORMAT_TREE_VERBOSE) != 0) {
        // cmdq_print of "#" with the depth in spaces: the command's -v output; until the item is
        // reachable from a tree, to the log.
        int depth = es->loop < 10 ? (int)es->loop : 10;
        sessions_log_debug("#%.*s%.*s", depth, "          ", FORMAT_S(s));
    }
    buf_drop(&text);
}

// Where an error goes that expansion reads once or not at all: struct error is 2 KB, and expansion
// recurses (a format nests 100 deep), so none is kept in its frames.
static thread_local struct error format_error;

// strtonum, true with the number if it is one.
static bool format_strtonum(str s, int64_t min, int64_t max, int64_t *out) {
    return sessions_strtonum(s, min, max, out, &format_error) == status_ok;
}

// Single-character aliases (format_upper, format_lower).
static const char *format_alias(char ch) {
    switch (ch) {
    case 'D':
        return "pane_id";
    case 'F':
        return "tab_flags";
    case 'H':
        return "host";
    case 'I':
        return "tab_index";
    case 'P':
        return "pane_index";
    case 'S':
        return "session_name";
    case 'T':
        return "pane_title";
    case 'W':
        return "tab_name";
    case 'h':
        return "host_short";
    default:
        return nullptr;
    }
}

bool sessions_format_is_true(str s) {
    return s.len != 0 && !str_eq(s, STR("0"));
}

static bool format_escaped(char c) {
    return c == ',' || c == '#' || c == '{' || c == '}' || c == ':';
}

bool sessions_format_skip(str s, str end, size_t *at) {
    int32_t brackets = 0;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '#' && i + 1 < s.len && s.ptr[i + 1] == '{') {
            brackets++;
        }
        if (s.ptr[i] == '#' && i + 1 < s.len && format_escaped(s.ptr[i + 1])) {
            i += 2;
            continue;
        }
        if (s.ptr[i] == '}') {
            brackets--;
        }
        if (format_has_byte(end, s.ptr[i]) && brackets == 0) {
            *at = i;
            return true;
        }
        i++;
    }
    return false;
}

// Unescape escaped characters outside #{...} (format_unescape), appended to out.
static void format_unescape(str s, struct buf *out) {
    int32_t brackets = 0;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '#' && i + 1 < s.len && s.ptr[i + 1] == '{') {
            brackets++;
        }
        if (brackets == 0 && s.ptr[i] == '#' && i + 1 < s.len && format_escaped(s.ptr[i + 1])) {
            buf_put_byte(out, s.ptr[i + 1]);
            i += 2;
            continue;
        }
        if (s.ptr[i] == '}') {
            brackets--;
        }
        buf_put_byte(out, s.ptr[i]);
        i++;
    }
}

// Remove escaped characters, keeping those inside #{...} (format_strip), appended to out.
static void format_strip(str s, struct buf *out) {
    int32_t brackets = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '#' && i + 1 < s.len && s.ptr[i + 1] == '{') {
            brackets++;
        }
        if (s.ptr[i] == '#' && i + 1 < s.len && format_escaped(s.ptr[i + 1])) {
            if (brackets != 0) {
                buf_put_byte(out, s.ptr[i]);
            }
            continue;
        }
        if (s.ptr[i] == '}') {
            brackets--;
        }
        buf_put_byte(out, s.ptr[i]);
    }
}

// Quote shell special characters (format_quote_shell), appended to out.
static void format_quote_shell(str s, struct buf *out) {
    static const char special[] = "|&;<>()$`\\\"'*?[# =%";
    for (size_t i = 0; i < s.len; i++) {
        if (format_has_byte((str){special, sizeof special - 1}, s.ptr[i])) {
            buf_put_byte(out, '\\');
        }
        buf_put_byte(out, s.ptr[i]);
    }
}

// Double every # (format_quote_style), appended to out.
static void format_quote_style(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '#') {
            buf_put_byte(out, '#');
        }
        buf_put_byte(out, s.ptr[i]);
    }
}

#ifdef _WIN32
static bool format_sep(char c) {
    return c == '/' || c == '\\';
}
#else
static bool format_sep(char c) {
    return c == '/';
}
#endif

// basename(3), as the platform's C library gave it, appended to out.
static void format_basename(str path, struct buf *out) {
    if (path.len == 0) {
        buf_put_byte(out, '.');
        return;
    }
    size_t end = path.len;
    while (end > 0 && format_sep(path.ptr[end - 1])) {
        end--;
    }
    if (end == 0) {
#ifndef _WIN32
        // win32_basename of "/" stops at the first character and steps past it: "".
        buf_put_byte(out, '/');
#endif
        return;
    }
    size_t start = end;
    while (start > 0 && !format_sep(path.ptr[start - 1])) {
        start--;
    }
    buf_put(out, str_slice(path, start, end - start));
}

// dirname(3), as the platform's C library gave it, appended to out.
static void format_dirname(str path, struct buf *out) {
    if (path.len == 0) {
        buf_put_byte(out, '.');
        return;
    }
#ifdef _WIN32
    size_t p = path.len - 1;
    while (p > 0 && format_sep(path.ptr[p])) {
        p--;
    }
    while (p > 0 && !format_sep(path.ptr[p])) {
        p--;
    }
    if (p == 0) {
        if (format_sep(path.ptr[0])) {
            buf_put(out, str_slice(path, 0, 1));
        } else {
            buf_put_byte(out, '.');
        }
        return;
    }
    buf_put(out, str_slice(path, 0, p));
#else
    size_t end = path.len;
    while (end > 0 && path.ptr[end - 1] == '/') {
        end--;
    }
    if (end == 0) {
        buf_put_byte(out, '/');
        return;
    }
    size_t slash = end;
    while (slash > 0 && path.ptr[slash - 1] != '/') {
        slash--;
    }
    if (slash == 0) {
        buf_put_byte(out, '.');
        return;
    }
    size_t d = slash - 1;
    while (d > 0 && path.ptr[d - 1] == '/') {
        d--;
    }
    if (d == 0) {
        buf_put_byte(out, '/');
        return;
    }
    buf_put(out, str_slice(path, 0, d));
#endif
}

static char format_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool format_digit(char c) {
    return c >= '0' && c <= '9';
}

static int format_hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

// i64::from_str_radix(s, 16) over lowercase text: an optional sign, then hex digits only.
static bool format_parse_hex(str s, double *out) {
    size_t i = 0;
    bool negative = false;
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {
        negative = s.ptr[i] == '-';
        i++;
    }
    if (i == s.len) {
        return false;
    }
    uint64_t v = 0;
    uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    for (; i < s.len; i++) {
        int d = format_hex_digit(s.ptr[i]);
        if (d < 0 || v > (limit - (uint64_t)d) / 16) {
            return false;
        }
        v = v * 16 + (uint64_t)d;
    }
    *out = negative ? -(double)v : (double)v;
    return true;
}

// Whether text is a decimal float as Rust's f64 parse reads one: an optional sign, digits with an
// optional point (a digit on one side at least), and an optional exponent.
static bool format_float_text(str s) {
    size_t i = 0;
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {
        i++;
    }
    size_t digits = 0;
    while (i < s.len && format_digit(s.ptr[i])) {
        i++;
        digits++;
    }
    if (i < s.len && s.ptr[i] == '.') {
        i++;
        while (i < s.len && format_digit(s.ptr[i])) {
            i++;
            digits++;
        }
    }
    if (digits == 0) {
        return false;
    }
    if (i < s.len && (s.ptr[i] == 'e' || s.ptr[i] == 'E')) {
        i++;
        if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {
            i++;
        }
        size_t exp = 0;
        while (i < s.len && format_digit(s.ptr[i])) {
            i++;
            exp++;
        }
        if (exp == 0) {
            return false;
        }
    }
    return i == s.len;
}

// strtod over a whole string: false if anything is left after the number.
static bool format_strtod(struct allocator *a, str s, double *out) {
    size_t start = 0;
    while (start < s.len && (s.ptr[start] == ' ' || s.ptr[start] == '\t' || s.ptr[start] == '\n' ||
                             s.ptr[start] == '\r' || s.ptr[start] == '\x0b' || s.ptr[start] == '\x0c')) {
        start++;
    }
    str t = str_slice(s, start, s.len - start);
    if (t.len == 0) {
        // strtod of "" reads nothing, which leaves the end at the start: "".
        *out = 0.0;
        return s.len == 0;
    }
    struct buf lower;
    buf_init(&lower, a);
    for (size_t i = 0; i < t.len; i++) {
        buf_put_byte(&lower, format_lower(t.ptr[i]));
    }
    str l = buf_str(&lower);
    bool ok = false;
    if (str_starts_with(l, STR("0x"))) {
        ok = format_parse_hex(str_slice(l, 2, l.len - 2), out);
    } else if (str_starts_with(l, STR("+0x"))) {
        ok = format_parse_hex(str_slice(l, 3, l.len - 3), out);
    } else if (str_starts_with(l, STR("-0x"))) {
        ok = format_parse_hex(str_slice(l, 3, l.len - 3), out);
        if (ok) {
            *out = -*out;
        }
    } else if (str_eq(l, STR("inf")) || str_eq(l, STR("+inf")) || str_eq(l, STR("infinity")) ||
               str_eq(l, STR("+infinity"))) {
        *out = INFINITY;
        ok = true;
    } else if (str_eq(l, STR("-inf")) || str_eq(l, STR("-infinity"))) {
        *out = -INFINITY;
        ok = true;
    } else if (str_eq(l, STR("nan")) || str_eq(l, STR("+nan")) || str_eq(l, STR("-nan"))) {
        *out = NAN;
        ok = true;
    } else if (format_float_text(t)) {
        buf_clear(&lower);
        buf_put(&lower, t);
        buf_put_byte(&lower, '\0');
        *out = strtod(lower.ptr, nullptr);
        ok = true;
    }
    buf_drop(&lower);
    return ok;
}

// A double as `as i64` makes it: toward zero, saturating, NaN 0.
static int64_t format_to_i64(double d) {
    if (isnan(d)) {
        return 0;
    }
    if (d >= 9223372036854775807.0) {
        return INT64_MAX;
    }
    if (d <= -9223372036854775808.0) {
        return INT64_MIN;
    }
    return (int64_t)d;
}

// The remainder of x / y with the sign of x, exactly (Rust's % on f64, C's fmod), from their bits.
static double format_fmod(double x, double y) {
    uint64_t ux;
    uint64_t uy;
    memcpy(&ux, &x, sizeof ux);
    memcpy(&uy, &y, sizeof uy);
    int64_t ex = (int64_t)((ux >> 52) & 0x7ff);
    int64_t ey = (int64_t)((uy >> 52) & 0x7ff);
    uint64_t sign = ux >> 63;
    if ((uy << 1) == 0 || isnan(y) || ex == 0x7ff) {
        return NAN;
    }
    if ((ux << 1) <= (uy << 1)) {
        return (ux << 1) == (uy << 1) ? 0.0 * x : x;
    }
    // The significands, normalised: a subnormal's shifted up, its exponent below 1.
    if (ex == 0) {
        for (uint64_t i = ux << 12; (i >> 63) == 0; i <<= 1) {
            ex--;
        }
        ux <<= -ex + 1;
    } else {
        ux &= UINT64_MAX >> 12;
        ux |= (uint64_t)1 << 52;
    }
    if (ey == 0) {
        for (uint64_t i = uy << 12; (i >> 63) == 0; i <<= 1) {
            ey--;
        }
        uy <<= -ey + 1;
    } else {
        uy &= UINT64_MAX >> 12;
        uy |= (uint64_t)1 << 52;
    }
    // Long division, keeping only the remainder.
    for (; ex > ey; ex--) {
        uint64_t i = ux - uy;
        if ((i >> 63) == 0) {
            if (i == 0) {
                return 0.0 * x;
            }
            ux = i;
        }
        ux <<= 1;
    }
    uint64_t i = ux - uy;
    if ((i >> 63) == 0) {
        if (i == 0) {
            return 0.0 * x;
        }
        ux = i;
    }
    for (; (ux >> 52) == 0; ux <<= 1) {
        ex--;
    }
    if (ex > 0) {
        ux -= (uint64_t)1 << 52;
        ux |= (uint64_t)ex << 52;
    } else {
        ux >>= -ex + 1;
    }
    ux |= sign << 63;
    double r;
    memcpy(&r, &ux, sizeof r);
    return r;
}

// printf's %.*f, appended to out.
static void format_printf_f(double v, int prec, struct buf *out) {
    if (isnan(v)) {
        buf_put(out, signbit(v) ? STR("-nan") : STR("nan"));
        return;
    }
    if (isinf(v)) {
        buf_put(out, v < 0.0 ? STR("-inf") : STR("inf"));
        return;
    }
    buf_format(out, "%.*f", prec, v);
}

// Match against an fnmatch(3) pattern or, with r, a regular expression (format_match); i ignores
// case.
static bool format_match(struct allocator *a, const struct format_modifier *fm, str pattern, str text) {
    str s = fm->argc >= 1 ? buf_str(&fm->argv[0]) : STR("");
    bool icase = format_has_byte(s, 'i');
    if (!format_has_byte(s, 'r')) {
        return sessions_fnmatch(pattern, text, icase);
    }
    pcre2_general_context *gc = pcre2_world_context(a);
    pcre2_compile_context *cc = pcre2_compile_context_create(gc);
    int errcode;
    PCRE2_SIZE erroff;
    uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | (icase ? PCRE2_CASELESS : 0);
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)pattern.ptr, pattern.len, options, &errcode, &erroff, cc);
    bool matched = false;
    if (code != nullptr) {
        pcre2_match_data *md = pcre2_match_data_create_from_pattern(code, nullptr);
        matched = pcre2_match(code, (PCRE2_SPTR)text.ptr, text.len, 0, 0, md, nullptr) >= 0;
        pcre2_match_data_free(md);
        pcre2_code_free(code);
    }
    pcre2_compile_context_free(cc);
    pcre2_general_context_free(gc);
    return matched;
}

// --- Values --------------------------------------------------------------------------------------

bool sessions_format_value_text(const struct sessions_format_value *v, struct buf *out) {
    if (!v->has) {
        return false;
    }
    switch (v->kind) {
    case SESSIONS_FORMAT_TEXT:
        buf_put(out, buf_str(&v->text));
        break;
    case SESSIONS_FORMAT_NUMBER:
    case SESSIONS_FORMAT_TIME:
        buf_format(out, "%" PRId64, v->number);
        break;
    case SESSIONS_FORMAT_FLAG:
        buf_put_byte(out, v->flag ? '1' : '0');
        break;
    case SESSIONS_FORMAT_PANE:
        buf_format(out, "%%%" PRIu32, v->id);
        break;
    case SESSIONS_FORMAT_TAB:
        buf_format(out, "@%" PRIu32, v->id);
        break;
    case SESSIONS_FORMAT_SESSION:
        buf_format(out, "$%" PRIu32, v->id);
        break;
    }
    return true;
}

// --- The tree ------------------------------------------------------------------------------------

// The paste buffer a list's row is about (format_defaults_paste_buffer): `buffer list` expands
// each row with it, where every other tree has the newest.
static thread_local bool format_row_has;
static thread_local str format_row_name;

void sessions_format_with_buffer(str name, void (*run)(void *arg), void *arg) {
    bool had = format_row_has;
    str before = format_row_name;
    format_row_has = true;
    format_row_name = name;
    run(arg);
    format_row_has = had;
    format_row_name = before;
}

// A tree with nothing set but its client, flags and tag.
static void format_tree_bare(struct sessions_format_tree *ft, const struct sessions_core *core,
                             const uint32_t *client, uint32_t tag, uint32_t flags) {
    *ft = (struct sessions_format_tree){.core = core, .flags = flags, .tag = tag};
    if (client != nullptr) {
        ft->has_client = true;
        ft->client = *client;
    }
    buf_init(&ft->pb, core->a);
    SESSIONS_MAP_INIT(&ft->entries, core->a, struct sessions_format_entry, sessions_map_compare_str);
}

// The mouse event a command ran with, as a tree keeps it (format_create_add_item's copy): its place
// and the client's status lines (none is -1, as tmux's statusat).
static struct sessions_format_mouse format_mouse_at(const struct sessions_mouse *m) {
    return (struct sessions_format_mouse){
        .valid = m->valid,
        .has_pane = m->has_pane,
        .x = m->x,
        .y = m->y,
        .b = m->b,
        .pane = m->pane,
        .statusat = m->has_status_at ? (int32_t)m->status_at : -1,
        .statuslines = m->status_lines,
        .event = *m,
    };
}

void sessions_format_tree_init(struct sessions_format_tree *ft, const struct sessions_core *core,
                               const uint32_t *client, const struct sessions_item *item, uint32_t tag,
                               uint32_t flags) {
    format_tree_bare(ft, core, client, tag, flags);
    bool low = item != nullptr && item->low_trust;
    if (!low && client != nullptr) {
        const struct sessions_client *c = sessions_core_client(core, *client);
        low = c != nullptr && sessions_client_low_trust(c);
    }
    if (low) {
        ft->flags |= SESSIONS_FORMAT_TREE_NOJOBS;
    }
    // The event the item ran with (format_create_add_item); the item's own formats
    // (cmdq_merge_formats) are the queue's, added by its caller.
    if (item != nullptr && item->has_event && item->event.has_mouse) {
        ft->m = format_mouse_at(&item->event.mouse);
    }
}

void sessions_format_tree_init_defaults(struct sessions_format_tree *ft, const struct sessions_core *core,
                                        const struct sessions_item *item, const uint32_t *c, const uint32_t *s,
                                        const struct sessions_winlink_ref *wl, const uint32_t *wp) {
    const uint32_t *client = item != nullptr && item->has_client ? &item->client : nullptr;
    sessions_format_tree_init(ft, core, client, item, SESSIONS_FORMAT_TAG_NONE, 0);
    sessions_format_defaults(ft, c, s, wl, wp);
}

static void format_entry_drop(struct sessions_format_entry *e) {
    buf_drop(&e->owned);
    buf_drop(&e->text);
}

void sessions_format_tree_drop(struct sessions_format_tree *ft) {
    for (size_t i = 0; i < sessions_map_count(&ft->entries); i++) {
        format_entry_drop(sessions_map_at(&ft->entries, i));
    }
    sessions_map_drop(&ft->entries);
    buf_drop(&ft->pb);
}

// key's entry, made if new (its text empty either way).
static struct sessions_format_entry *format_entry_put(struct sessions_format_tree *ft, str key) {
    bool added;
    struct sessions_format_entry *e = sessions_map_put(&ft->entries, &key, &added);
    if (added) {
        buf_init(&e->owned, ft->core->a);
        buf_put(&e->owned, key);
        e->key = buf_str(&e->owned);
        buf_init(&e->text, ft->core->a);
    } else {
        buf_clear(&e->text);
    }
    e->time = 0;
    e->callback = nullptr;
    return e;
}

void sessions_format_add(struct sessions_format_tree *ft, str key, str value) {
    struct sessions_format_entry *e = format_entry_put(ft, key);
    e->kind = SESSIONS_FORMAT_ENTRY_TEXT;
    buf_put(&e->text, value);
}

void sessions_format_add_time(struct sessions_format_tree *ft, str key, int64_t seconds) {
    struct sessions_format_entry *e = format_entry_put(ft, key);
    e->kind = SESSIONS_FORMAT_ENTRY_TIME;
    e->time = seconds;
}

void sessions_format_add_callback(struct sessions_format_tree *ft, str key, sessions_format_entry_callback *cb) {
    struct sessions_format_entry *e = format_entry_put(ft, key);
    e->kind = SESSIONS_FORMAT_ENTRY_CALLBACK;
    e->callback = cb;
}

void sessions_format_merge(struct sessions_format_tree *ft, const struct sessions_format_tree *from) {
    for (size_t i = 0; i < sessions_map_count(&from->entries); i++) {
        const struct sessions_format_entry *e = sessions_map_at(&from->entries, i);
        switch (e->kind) {
        case SESSIONS_FORMAT_ENTRY_TEXT:
            sessions_format_add(ft, e->key, buf_str(&e->text));
            break;
        case SESSIONS_FORMAT_ENTRY_TIME:
        case SESSIONS_FORMAT_ENTRY_CALLBACK:
            break;
        }
    }
}

// Every entry of from copied into ft (a loop's child tree takes the command item's own).
static void format_copy_entries(struct sessions_format_tree *ft, const struct sessions_format_tree *from) {
    for (size_t i = 0; i < sessions_map_count(&from->entries); i++) {
        const struct sessions_format_entry *e = sessions_map_at(&from->entries, i);
        switch (e->kind) {
        case SESSIONS_FORMAT_ENTRY_TEXT:
            sessions_format_add(ft, e->key, buf_str(&e->text));
            break;
        case SESSIONS_FORMAT_ENTRY_TIME:
            sessions_format_add_time(ft, e->key, e->time);
            break;
        case SESSIONS_FORMAT_ENTRY_CALLBACK:
            sessions_format_add_callback(ft, e->key, e->callback);
            break;
        }
    }
}

void sessions_format_defaults(struct sessions_format_tree *ft, const uint32_t *c, const uint32_t *s,
                              const struct sessions_winlink_ref *wl, const uint32_t *wp) {
    const struct sessions_core *core = ft->core;
    ft->type = wp != nullptr   ? SESSIONS_FORMAT_TYPE_PANE
               : wl != nullptr ? SESSIONS_FORMAT_TYPE_TAB
               : s != nullptr  ? SESSIONS_FORMAT_TYPE_SESSION
                               : SESSIONS_FORMAT_TYPE_UNKNOWN;

    // What isn't given comes from what is.
    bool has_s = s != nullptr;
    uint32_t sid = has_s ? *s : 0;
    if (!has_s && c != nullptr) {
        const struct sessions_client *cl = sessions_core_client(core, *c);
        has_s = cl != nullptr && sessions_client_session(cl, &sid);
    }
    bool has_wl = wl != nullptr;
    struct sessions_winlink_ref link = has_wl ? *wl : (struct sessions_winlink_ref){0};
    if (!has_wl && has_s) {
        const struct sessions_session *session = sessions_core_session(core, sid);
        if (session != nullptr && session->has_current) {
            has_wl = true;
            link = (struct sessions_winlink_ref){.session = sid, .idx = session->current};
        }
    }
    bool has_wp = wp != nullptr;
    uint32_t pid = has_wp ? *wp : 0;
    if (!has_wp && has_wl) {
        const struct sessions_session *session = sessions_core_session(core, link.session);
        const struct sessions_winlink *winlink =
            session == nullptr ? nullptr : sessions_session_winlink(session, link.idx);
        const struct sessions_tab *tab = winlink == nullptr ? nullptr : sessions_core_tab(core, winlink->tab);
        if (tab != nullptr && tab->has_active) {
            has_wp = true;
            pid = tab->active;
        }
    }

    if (c != nullptr) {
        const struct sessions_client *cl = sessions_core_client(core, *c);
        if (cl != nullptr) {
            if (!ft->has_s) {
                ft->has_s = sessions_client_session(cl, &ft->s);
            }
            ft->has_c = true;
            ft->c = *c;
        }
    }
    if (has_s) {
        ft->has_s = true;
        ft->s = sid;
    }
    if (has_wl) {
        if (!ft->has_w) {
            const struct sessions_session *session = sessions_core_session(core, link.session);
            const struct sessions_winlink *winlink =
                session == nullptr ? nullptr : sessions_session_winlink(session, link.idx);
            if (winlink != nullptr) {
                ft->has_w = true;
                ft->w = winlink->tab;
            }
        }
        ft->has_wl = true;
        ft->wl_session = link.session;
        ft->wl_idx = link.idx;
    }
    if (has_wp) {
        const struct sessions_pane *p = sessions_core_pane(core, pid);
        if (!ft->has_w && p != nullptr) {
            ft->has_w = true;
            ft->w = p->tab;
        }
        ft->has_wp = true;
        ft->wp = pid;
        // The pane's mode adds its own variables (wme->mode->formats): copy mode's
        // scroll_position, selection_present, copy_cursor_x and the rest.
        if (p != nullptr && p->nmodes != 0) {
            sessions_mode_formats(p->modes[0], core, ft);
        }
    }
    buf_clear(&ft->pb);
    ft->has_pb = false;
    if (format_row_has) {
        ft->has_pb = true;
        buf_put(&ft->pb, format_row_name);
    } else {
        const struct sessions_paste_buffer *top = sessions_paste_top(core->buffers);
        if (top != nullptr) {
            ft->has_pb = true;
            buf_put(&ft->pb, buf_str(&top->name));
        }
    }
}

void sessions_format_set_tab(struct sessions_format_tree *ft, uint32_t tab) {
    ft->has_w = true;
    ft->w = tab;
}

bool sessions_format_tree_pane(const struct sessions_format_tree *ft, uint32_t *pane) {
    if (ft->has_wp) {
        *pane = ft->wp;
    }
    return ft->has_wp;
}

struct sessions_format_context sessions_format_tree_context(const struct sessions_format_tree *ft) {
    return (struct sessions_format_context){
        .has_client = ft->has_c,
        .has_session = ft->has_s,
        .has_tab = ft->has_w,
        .has_pane = ft->has_wp,
        .client = ft->c,
        .session = ft->s,
        .tab = ft->w,
        .pane = ft->wp,
    };
}

// An entry's text as format_each and the lookups give it.
static void format_entry_text(const struct sessions_format_tree *ft, const struct sessions_format_entry *e,
                              struct buf *out) {
    switch (e->kind) {
    case SESSIONS_FORMAT_ENTRY_TEXT:
        buf_put(out, buf_str(&e->text));
        break;
    case SESSIONS_FORMAT_ENTRY_TIME:
        buf_format(out, "%" PRId64, e->time);
        break;
    case SESSIONS_FORMAT_ENTRY_CALLBACK:
        e->callback(ft, out);
        break;
    }
}

void sessions_format_each(const struct sessions_format_tree *ft, void (*cb)(void *arg, str key, str value),
                          void *arg) {
    struct allocator *a = ft->core->a;
    struct buf text;
    buf_init(&text, a);
    for (size_t i = 0; i < sessions_format_field_count(); i++) {
        struct sessions_format_value v = {0};
        buf_init(&v.text, a);
        sessions_format_field_get(i, ft, &v);
        buf_clear(&text);
        if (sessions_format_value_text(&v, &text)) {
            cb(arg, str_from(sessions_format_field_name(i)), buf_str(&text));
        }
        buf_drop(&v.text);
    }
    for (size_t i = 0; i < sessions_map_count(&ft->entries); i++) {
        const struct sessions_format_entry *e = sessions_map_at(&ft->entries, i);
        buf_clear(&text);
        format_entry_text(ft, e, &text);
        cb(arg, e->key, buf_str(&text));
    }
    buf_drop(&text);
}

bool sessions_format_field(const struct sessions_format_tree *ft, str key, struct allocator *a,
                           struct sessions_format_value *out) {
    (void)a;
    size_t i;
    if (!sessions_format_field_find(key, &i)) {
        return false;
    }
    sessions_format_field_get(i, ft, out);
    return true;
}

static bool format_answer_field(const void *context, str name, struct allocator *a,
                                struct sessions_format_value *out) {
    return sessions_format_field(context, name, a, out);
}

static bool format_answer_user_option(const void *context, str name, struct buf *out) {
    return sessions_format_lookup(context, name, out);
}

void sessions_format_answer_fields(const struct sessions_format_tree *ft, struct sessions_answer_fields *out) {
    *out = (struct sessions_answer_fields){
        .context = ft,
        .field = format_answer_field,
        .user_option = format_answer_user_option,
    };
}

// --- Finding a variable --------------------------------------------------------------------------

// An environment variable a format names: the session's, else the global one (environ_find).
static bool format_environment_value(const struct sessions_core *core, bool has_session, uint32_t session, str key,
                                     struct buf *out) {
    const struct sessions_environment_entry *e = nullptr;
    if (has_session) {
        const struct sessions_environment *env = sessions_environment_get(
            core, (struct sessions_environment_which){.has_session = true, .session = session});
        e = env == nullptr ? nullptr : sessions_environment_find(env, key);
    }
    if (e == nullptr) {
        const struct sessions_environment *env =
            sessions_environment_get(core, (struct sessions_environment_which){0});
        e = env == nullptr ? nullptr : sessions_environment_find(env, key);
    }
    if (e == nullptr || !e->has_value) {
        return false;
    }
    buf_put(out, buf_str(&e->value));
    return true;
}

// A registered field (format_register) by name, or nullptr.
static const struct sessions_registry_format *format_registered(const struct sessions_core *core, str name) {
    if (core->registry == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < core->registry->formats.len; i++) {
        const struct sessions_registry_format *f = &core->registry->formats.items[i];
        if (str_eq(str_from(f->name), name)) {
            return f;
        }
    }
    return nullptr;
}

// Find a variable (format_find_key), appended to out: an option (the server's, the pane's, the
// tab's, the global tab ones, the session's, the global session ones), a field, a registered field,
// a variable added to the tree, or (unless it is to be a time) the environment; false for none.
static bool format_find(const struct sessions_format_tree *ft, str key, uint32_t modifiers, const str *time_format,
                        struct buf *out) {
    const struct sessions_core *core = ft->core;
    struct allocator *a = core->a;
    struct sessions_place places[6];
    size_t nplaces = 0;
    places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_SERVER};
    if (ft->has_wp) {
        places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = ft->wp};
    }
    if (ft->has_w) {
        places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = ft->w};
    }
    places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB};
    if (ft->has_s) {
        places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = ft->s};
    }
    places[nplaces++] = (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION};

    struct buf found;
    buf_init(&found, a);
    bool has_found = false;
    int64_t t = 0;
    bool have = false;
    for (size_t i = 0; i < nplaces && !have; i++) {
        bool has_idx = false;
        uint32_t idx = 0;
        const struct sessions_option_item *o = sessions_options_parse_get(core, places[i], key, false, &has_idx, &idx);
        if (o != nullptr) {
            sessions_options_to_string(&found, o, has_idx ? &idx : nullptr, true);
            has_found = true;
            have = true;
        }
    }
    size_t field;
    if (!have && sessions_format_field_find(key, &field)) {
        struct sessions_format_value v = {0};
        buf_init(&v.text, a);
        sessions_format_field_get(field, ft, &v);
        if (v.kind == SESSIONS_FORMAT_TIME) {
            if (v.has) {
                t = v.number;
            }
        } else {
            has_found = sessions_format_value_text(&v, &found);
        }
        buf_drop(&v.text);
        have = true;
    }
    if (!have) {
        const struct sessions_registry_format *f = format_registered(core, key);
        if (f != nullptr) {
            struct sessions_format_context ctx = sessions_format_tree_context(ft);
            has_found = f->callback(core, &ctx, &found);
            have = true;
        }
    }
    if (!have) {
        const struct sessions_format_entry *e = sessions_map_find(&ft->entries, &key);
        if (e != nullptr) {
            switch (e->kind) {
            case SESSIONS_FORMAT_ENTRY_TIME:
                t = e->time;
                break;
            case SESSIONS_FORMAT_ENTRY_TEXT:
            case SESSIONS_FORMAT_ENTRY_CALLBACK:
                format_entry_text(ft, e, &found);
                has_found = true;
                break;
            }
            have = true;
        }
    }
    if (!have && (modifiers & FORMAT_M_TIMESTRING) == 0) {
        if (format_environment_value(core, ft->has_s, ft->s, key, &found)) {
            has_found = true;
            have = true;
        }
    }
    bool ok = have;
    if (!have) {
        goto done;
    }

    if ((modifiers & FORMAT_M_TIMESTRING) != 0) {
        if (t == 0 && has_found && !format_strtonum(buf_str(&found), 0, INT64_MAX, &t)) {
            t = 0;
        }
        if (t == 0) {
            ok = false;
            goto done;
        }
        if ((modifiers & FORMAT_M_PRETTY) != 0) {
            sessions_pretty_time(t, false, sessions_time_now(), out);
            goto done;
        }
        struct sessions_tm tm = sessions_localtime(t);
        if (time_format != nullptr) {
            sessions_strftime(*time_format, &tm, out);
        } else {
            sessions_ctime(&tm, out);
        }
        goto done;
    }

    if (t != 0) {
        buf_clear(&found);
        buf_format(&found, "%" PRId64, t);
    } else if (!has_found) {
        ok = false;
        goto done;
    }
    struct buf next;
    buf_init(&next, a);
    if ((modifiers & FORMAT_M_BASENAME) != 0) {
        format_basename(buf_str(&found), &next);
        buf_clear(&found);
        buf_put(&found, buf_str(&next));
        buf_clear(&next);
    }
    if ((modifiers & FORMAT_M_DIRNAME) != 0) {
        format_dirname(buf_str(&found), &next);
        buf_clear(&found);
        buf_put(&found, buf_str(&next));
        buf_clear(&next);
    }
    if ((modifiers & FORMAT_M_QUOTE_SHELL) != 0) {
        format_quote_shell(buf_str(&found), &next);
        buf_clear(&found);
        buf_put(&found, buf_str(&next));
        buf_clear(&next);
    }
    if ((modifiers & FORMAT_M_QUOTE_STYLE) != 0) {
        format_quote_style(buf_str(&found), &next);
        buf_clear(&found);
        buf_put(&found, buf_str(&next));
    }
    buf_drop(&next);
    buf_put(out, buf_str(&found));
done:
    buf_drop(&found);
    return ok;
}

bool sessions_format_lookup(const struct sessions_format_tree *ft, str key, struct buf *out) {
    return format_find(ft, key, 0, nullptr, out);
}

// --- Expanding ------------------------------------------------------------------------------------

static void format_expand1(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                           struct buf *out);
static bool format_replace(const struct sessions_format_tree *ft, struct format_state *es, str key,
                           struct buf *out);

void sessions_format_tree_expand(const struct sessions_format_tree *ft, str fmt, struct buf *out) {
    struct format_state es = {0};
    format_expand1(ft, &es, fmt, out);
}

void sessions_format_tree_expand_time(const struct sessions_format_tree *ft, str fmt, struct buf *out) {
    struct format_state es = {.flags = FORMAT_EXPAND_TIME};
    format_expand1(ft, &es, fmt, out);
}

// Expand keys in a template (format_expand1), appended to out. The bytes are kept as they are
// (the Rust made the result valid UTF-8, a bad byte becoming U+FFFD).
static void format_expand1(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                           struct buf *out) {
    if (es->loop == 0 && ft->core->registry != nullptr && ft->core->registry->format_expanding != nullptr) {
        ft->core->registry->format_expanding(fmt);
    }
    if (fmt.len == 0) {
        return;
    }
    if (es->loop == FORMAT_LOOP_LIMIT) {
        format_log(ft, es, "reached loop limit (%u)", FORMAT_LOOP_LIMIT);
        return;
    }
    es->loop++;
    format_log(ft, es, "expanding format: %.*s", FORMAT_S(fmt));

    struct buf timed;
    buf_init(&timed, ft->core->a);
    if ((es->flags & FORMAT_EXPAND_TIME) != 0 && format_has_byte(fmt, '%')) {
        if (!es->has_time) {
            es->time = sessions_localtime(sessions_time_now());
            es->has_time = true;
        }
        sessions_strftime(fmt, &es->time, &timed);
        // strftime's buffer was 8192: an empty or longer result is "too long".
        if (timed.len == 0 || timed.len >= 8192) {
            format_log(ft, es, "format is too long");
            es->loop--;
            buf_drop(&timed);
            return;
        }
        if (!str_eq(buf_str(&timed), fmt)) {
            format_log(ft, es, "after time expanded: %.*s", FORMAT_S(buf_str(&timed)));
        }
        fmt = buf_str(&timed);
    }

    size_t start = out->len;
    size_t i = 0;
    bool has_style_end = false;
    size_t style_end = 0;
    while (i < fmt.len) {
        if (fmt.ptr[i] != '#') {
            buf_put_byte(out, fmt.ptr[i]);
            i++;
            continue;
        }
        i++;
        if (i == fmt.len) {
            buf_put_byte(out, '#');
            break;
        }
        char ch = fmt.ptr[i];
        i++;
        if (ch == '(') {
            uint32_t brackets = 1;
            size_t ptr = i;
            while (ptr < fmt.len) {
                if (fmt.ptr[ptr] == '(') {
                    brackets++;
                }
                if (fmt.ptr[ptr] == ')') {
                    brackets--;
                    if (brackets == 0) {
                        break;
                    }
                }
                ptr++;
            }
            if (ptr >= fmt.len || brackets != 0) {
                break;
            }
            format_log(ft, es, "found #(): %.*s", FORMAT_S(str_slice(fmt, i, ptr - i)));
            // No command runs from a format.
            format_log(ft, es, "#() is disabled");
            i = ptr + 1;
            continue;
        }
        if (ch == '{') {
            size_t end;
            if (!sessions_format_skip(str_slice(fmt, i - 2, fmt.len - (i - 2)), STR("}"), &end)) {
                break;
            }
            end += i - 2;
            str key = str_slice(fmt, i, end - i);
            format_log(ft, es, "found #{}: %.*s", FORMAT_S(key));
            if (!format_replace(ft, es, key, out)) {
                break;
            }
            i = end + 1;
            continue;
        }
        if (ch == '[' || ch == '#') {
            // ##[ (two or more #s) is a style, left for drawing to handle.
            size_t ptr = ch == '[' ? i - 1 : i;
            size_t n = ch == '[' ? 1 : 2;
            while (ptr < fmt.len && fmt.ptr[ptr] == '#') {
                ptr++;
                n++;
            }
            if (ptr < fmt.len && fmt.ptr[ptr] == '[') {
                size_t e;
                has_style_end = sessions_format_skip(str_slice(fmt, i - 2, fmt.len - (i - 2)), STR("]"), &e);
                style_end = i - 2 + (has_style_end ? e : 0);
                format_log(ft, es, "found #*%zu[", n);
                buf_put(out, str_slice(fmt, i - 2, n + 1));
                i = ptr + 1;
                continue;
            }
            format_log(ft, es, "found #%c", ch);
            buf_put_byte(out, ch);
            continue;
        }
        if (ch == '}' || ch == ',') {
            format_log(ft, es, "found #%c", ch);
            buf_put_byte(out, ch);
            continue;
        }
        const char *s = !has_style_end || i > style_end ? format_alias(ch) : nullptr;
        if (s == nullptr) {
            buf_put_byte(out, '#');
            buf_put_byte(out, ch);
            continue;
        }
        format_log(ft, es, "found #%c: %s", ch, s);
        if (!format_replace(ft, es, str_from(s), out)) {
            break;
        }
    }
    format_log(ft, es, "result is: %.*s", FORMAT_S(str_slice(buf_str(out), start, out->len - start)));
    es->loop--;
    buf_drop(&timed);
}

// fmt expanded into a new buf of the tree's allocator.
static void format_expand_new(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                              struct buf *out) {
    buf_init(out, ft->core->a);
    format_expand1(ft, es, fmt, out);
}

// --- Modifiers ------------------------------------------------------------------------------------

static void format_modifiers_init(struct format_modifiers *l, struct allocator *a) {
    *l = (struct format_modifiers){.a = a};
}

static void format_modifiers_drop(struct format_modifiers *l) {
    for (size_t i = 0; i < l->len; i++) {
        struct format_modifier *fm = &l->items[i];
        for (size_t j = 0; j < fm->argc; j++) {
            buf_drop(&fm->argv[j]);
        }
        if (fm->cap != 0) {
            ALLOC_DROP(l->a, fm->argv, fm->cap);
        }
    }
    if (l->cap != 0) {
        ALLOC_DROP(l->a, l->items, l->cap);
    }
    *l = (struct format_modifiers){.a = l->a};
}

static struct format_modifier *format_modifiers_push(struct format_modifiers *l, str m) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 4 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC(l->a, struct format_modifier, cap)
                               : ALLOC_RESIZE(l->a, l->items, l->cap, cap);
        l->cap = cap;
    }
    struct format_modifier *fm = &l->items[l->len++];
    *fm = (struct format_modifier){.len = m.len};
    memcpy(fm->modifier, m.ptr, m.len);
    return fm;
}

// A new argument of a modifier, empty.
static struct buf *format_modifier_arg(struct allocator *a, struct format_modifier *fm) {
    if (fm->argc == fm->cap) {
        size_t cap = fm->cap == 0 ? 2 : fm->cap * 2;
        fm->argv = fm->cap == 0 ? ALLOC(a, struct buf, cap) : ALLOC_RESIZE(a, fm->argv, fm->cap, cap);
        fm->cap = cap;
    }
    struct buf *arg = &fm->argv[fm->argc++];
    buf_init(arg, a);
    return arg;
}

static bool format_is_end(char c) {
    return c == ';' || c == ':';
}

static bool format_punctuation(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

// Build the modifier list at the start of a key (format_build_modifiers): the list and where the
// rest starts after its ':', or false if the key has none or they don't parse.
static bool format_build_modifiers(const struct sessions_format_tree *ft, struct format_state *es, str s,
                                   struct format_modifiers *list, size_t *rest) {
    struct allocator *a = list->a;
#define FORMAT_AT(i) ((i) < s.len ? s.ptr[(i)] : '\0')
    size_t cp = 0;
    while (cp < s.len && s.ptr[cp] != ':') {
        if (s.ptr[cp] == ';') {
            cp++;
        }
        char c0 = FORMAT_AT(cp);
        // Single character modifiers with no arguments.
        if (c0 != '\0' && format_has_byte(STR("labcdnwETSWPL!<>"), c0) && format_is_end(FORMAT_AT(cp + 1))) {
            format_modifiers_push(list, str_slice(s, cp, 1));
            cp++;
            continue;
        }
        // Double character with no arguments.
        if (cp + 2 <= s.len && format_is_end(FORMAT_AT(cp + 2))) {
            str two = str_slice(s, cp, 2);
            if (str_eq(two, STR("||")) || str_eq(two, STR("&&")) || str_eq(two, STR("!!")) ||
                str_eq(two, STR("!=")) || str_eq(two, STR("==")) || str_eq(two, STR("<=")) ||
                str_eq(two, STR(">="))) {
                format_modifiers_push(list, two);
                cp += 2;
                continue;
            }
        }
        // Single character with arguments.
        if (c0 == '\0' || !format_has_byte(STR("mCLNPSst=pReqW"), c0)) {
            break;
        }
        str c = str_slice(s, cp, 1);
        if (format_is_end(FORMAT_AT(cp + 1))) {
            format_modifiers_push(list, c);
            cp++;
            continue;
        }
        char c1 = FORMAT_AT(cp + 1);
        // A single argument with no wrapper character.
        if (!format_punctuation(c1) || c1 == '-') {
            size_t end;
            if (!sessions_format_skip(str_slice(s, cp + 1, s.len - (cp + 1)), STR(":;"), &end)) {
                break;
            }
            end += cp + 1;
            format_modifiers_push(list, c);
            struct buf arg;
            format_expand_new(ft, es, str_slice(s, cp + 1, end - (cp + 1)), &arg);
            // The list may have moved while expanding: find the modifier again.
            struct format_modifier *fm = &list->items[list->len - 1];
            *format_modifier_arg(a, fm) = arg;
            cp = end;
            continue;
        }
        // Several arguments with a wrapper character.
        char wrapper = c1;
        char last_bytes[3] = {wrapper, ';', ':'};
        str last = {last_bytes, 3};
        cp++;
        format_modifiers_push(list, c);
        for (;;) {
            if (FORMAT_AT(cp) == wrapper && format_is_end(FORMAT_AT(cp + 1))) {
                cp++;
                break;
            }
            size_t end;
            if (cp + 1 > s.len || !sessions_format_skip(str_slice(s, cp + 1, s.len - (cp + 1)), last, &end)) {
                break;
            }
            end += cp + 1;
            cp++;
            struct buf arg;
            format_expand_new(ft, es, str_slice(s, cp, end - cp), &arg);
            *format_modifier_arg(a, &list->items[list->len - 1]) = arg;
            cp = end;
            if (format_is_end(FORMAT_AT(cp))) {
                break;
            }
        }
    }
    if (FORMAT_AT(cp) != ':') {
        return false;
    }
    *rest = cp + 1;
    return true;
#undef FORMAT_AT
}

// Does argument i of a modifier hold c?
static bool format_mod_has(const struct format_modifier *fm, size_t i, char c) {
    return i < fm->argc && format_has_byte(buf_str(&fm->argv[i]), c);
}

static bool format_mod_is(const struct format_modifier *fm, const char *m) {
    return str_eq((str){fm->modifier, fm->len}, str_from(m));
}

// A loop's sort from its argument's letters: i, n, t pick the order (the first found in that order
// of preference), r reverses; none is the default.
static struct format_sort format_sort_from(const struct format_modifier *fm, enum format_sort_order fallback,
                                           const enum format_sort_order picks[3]) {
    if (fm->argc == 0) {
        return (struct format_sort){.order = fallback};
    }
    str arg = buf_str(&fm->argv[0]);
    enum format_sort_order order = fallback;
    static const char letters[3] = {'i', 'n', 't'};
    for (size_t i = 0; i < 3; i++) {
        if (format_has_byte(arg, letters[i])) {
            order = picks[i];
            break;
        }
    }
    return (struct format_sort){.order = order, .reversed = format_has_byte(arg, 'r')};
}

// --- Sorting the loops' objects ----------------------------------------------------------------------

struct format_sort_item {
    uint32_t id;
    str name;
    bool has_time;
    int64_t time;
    uint32_t order;
};

typedef int format_sort_compare(const struct format_sort_item *a, const struct format_sort_item *b);

// A stable sort (Rust's sort_by), by insertion: there are few.
static void format_sort_items(struct format_sort_item *items, size_t n, format_sort_compare *cmp) {
    for (size_t i = 1; i < n; i++) {
        struct format_sort_item x = items[i];
        size_t j = i;
        while (j > 0 && cmp(&items[j - 1], &x) > 0) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = x;
    }
}

static int format_sort_by_name(const struct format_sort_item *a, const struct format_sort_item *b) {
    return str_compare(a->name, b->name);
}

static int format_cmp_i64(int64_t a, int64_t b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

// Newest first, a missing time (none) after every time.
static int format_sort_by_activity(const struct format_sort_item *a, const struct format_sort_item *b) {
    if (a->has_time != b->has_time) {
        return a->has_time ? -1 : 1;
    }
    return format_cmp_i64(b->time, a->time);
}

static int format_sort_by_time(const struct format_sort_item *a, const struct format_sort_item *b) {
    return format_cmp_i64(a->time, b->time);
}

static int format_sort_by_order(const struct format_sort_item *a, const struct format_sort_item *b) {
    return a->order < b->order ? -1 : a->order > b->order ? 1 : 0;
}

static int format_sort_by_id(const struct format_sort_item *a, const struct format_sort_item *b) {
    return a->id < b->id ? -1 : a->id > b->id ? 1 : 0;
}

static void format_sort_reverse(struct format_sort_item *items, size_t n) {
    for (size_t i = 0; i < n / 2; i++) {
        struct format_sort_item x = items[i];
        items[i] = items[n - 1 - i];
        items[n - 1 - i] = x;
    }
}

// Sessions sorted (sort_get_sessions): by the sessions row's order, name or activity.
static struct format_sort_item *format_sorted_sessions(const struct sessions_core *core, struct format_sort sc,
                                                       size_t *n) {
    *n = sessions_map_count(&core->sessions);
    struct format_sort_item *items = ALLOC(core->a, struct format_sort_item, *n == 0 ? 1 : *n);
    for (size_t i = 0; i < *n; i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
        const struct sessions_session *s = e->session;
        items[i] = (struct format_sort_item){.id = s->id, .name = buf_str(&s->name), .order = s->order};
        items[i].has_time = true;
        items[i].time = sc.order == FORMAT_SORT_CREATION ? s->created : s->activity;
    }
    switch (sc.order) {
    case FORMAT_SORT_NAME:
        format_sort_items(items, *n, format_sort_by_name);
        break;
    case FORMAT_SORT_ACTIVITY:
        format_sort_items(items, *n, format_sort_by_activity);
        break;
    case FORMAT_SORT_CREATION:
        format_sort_items(items, *n, format_sort_by_time);
        break;
    case FORMAT_SORT_INDEX:
    case FORMAT_SORT_ORDER:
        format_sort_items(items, *n, format_sort_by_order);
        break;
    }
    if (sc.reversed) {
        format_sort_reverse(items, *n);
    }
    return items;
}

// A session's winlinks sorted (sort_get_winlinks_session): by index, tab name or activity; their
// indexes are the items' ids.
static struct format_sort_item *format_sorted_winlinks(const struct sessions_core *core,
                                                       const struct sessions_session *s, struct format_sort sc,
                                                       size_t *n) {
    *n = sessions_map_count(&s->tabs);
    struct format_sort_item *items = ALLOC(core->a, struct format_sort_item, *n == 0 ? 1 : *n);
    for (size_t i = 0; i < *n; i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        items[i] = (struct format_sort_item){
            .id = wl->idx,
            .name = t == nullptr ? STR("") : buf_str(&t->name),
            .has_time = t != nullptr,
            .time = t == nullptr ? 0 : t->activity,
        };
    }
    switch (sc.order) {
    case FORMAT_SORT_NAME:
        format_sort_items(items, *n, format_sort_by_name);
        break;
    case FORMAT_SORT_ACTIVITY:
        format_sort_items(items, *n, format_sort_by_activity);
        break;
    case FORMAT_SORT_ORDER:
    case FORMAT_SORT_INDEX:
    case FORMAT_SORT_CREATION:
        break;
    }
    if (sc.reversed) {
        format_sort_reverse(items, *n);
    }
    return items;
}

// A tab's panes sorted by when they were made (sort_get_panes_window).
static struct format_sort_item *format_sorted_panes(const struct sessions_core *core, const struct sessions_tab *w,
                                                    struct format_sort sc, size_t *n) {
    *n = w->panes.len;
    struct format_sort_item *items = ALLOC(core->a, struct format_sort_item, *n == 0 ? 1 : *n);
    for (size_t i = 0; i < *n; i++) {
        items[i] = (struct format_sort_item){.id = w->panes.items[i]};
    }
    if (sc.order == FORMAT_SORT_CREATION) {
        format_sort_items(items, *n, format_sort_by_id);
    }
    if (sc.reversed) {
        format_sort_reverse(items, *n);
    }
    return items;
}

// Clients sorted (sort_get_clients): as they connected, or by name. Their names are kept in names
// (one buf each, dropped by the caller).
static struct format_sort_item *format_sorted_clients(const struct sessions_core *core, struct format_sort sc,
                                                      struct buf **names, size_t *n) {
    *n = sessions_map_count(&core->clients);
    struct format_sort_item *items = ALLOC(core->a, struct format_sort_item, *n == 0 ? 1 : *n);
    *names = ALLOC(core->a, struct buf, *n == 0 ? 1 : *n);
    for (size_t i = 0; i < *n; i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        buf_init(&(*names)[i], core->a);
        sessions_client_name(core, e->id, &(*names)[i]);
        items[i] = (struct format_sort_item){.id = e->id, .name = buf_str(&(*names)[i])};
    }
    if (sc.order == FORMAT_SORT_NAME) {
        format_sort_items(items, *n, format_sort_by_name);
    }
    if (sc.reversed) {
        format_sort_reverse(items, *n);
    }
    return items;
}

static void format_sort_free(const struct sessions_core *core, struct format_sort_item *items, size_t n) {
    ALLOC_DROP(core->a, items, n == 0 ? 1 : n);
}

// --- Loops -----------------------------------------------------------------------------------------

// A child tree for a loop's object, expanded with the loop's state, appended to out.
static void format_expand_child(const struct sessions_format_tree *ft, struct format_state *es,
                                const uint32_t *client, uint32_t tag, bool last, const uint32_t *c,
                                const uint32_t *s, const struct sessions_winlink_ref *wl, const uint32_t *wp,
                                str fmt, struct buf *out) {
    struct sessions_format_tree nft;
    format_tree_bare(&nft, ft->core, client, tag, ft->flags | (last ? SESSIONS_FORMAT_TREE_LAST : 0));
    nft.m = ft->m;
    // The command item's own variables go with it (format_create's item).
    format_copy_entries(&nft, ft);
    sessions_format_defaults(&nft, c, s, wl, wp);
    struct format_state next = *es;
    format_expand1(&nft, &next, fmt, out);
    es->has_time = next.has_time;
    es->time = next.time;
    sessions_format_tree_drop(&nft);
}

// Left and right alternatives separated by a comma (format_choose), expanded or not; new bufs.
static bool format_choose(const struct sessions_format_tree *ft, struct format_state *es, str s, bool expand,
                          struct buf *left, struct buf *right) {
    size_t cp;
    if (!sessions_format_skip(s, STR(","), &cp)) {
        return false;
    }
    str l = str_slice(s, 0, cp);
    str r = str_slice(s, cp + 1, s.len - cp - 1);
    if (expand) {
        format_expand_new(ft, es, l, left);
        format_expand_new(ft, es, r, right);
    } else {
        buf_init(left, ft->core->a);
        buf_put(left, l);
        buf_init(right, ft->core->a);
        buf_put(right, r);
    }
    return true;
}

// A loop's format for every object, and with a comma one for the current object.
struct format_loop_formats {
    struct buf all;
    struct buf active;
    bool has_active;
};

static void format_loop_formats(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                                struct format_loop_formats *out) {
    out->has_active = format_choose(ft, es, fmt, false, &out->all, &out->active);
    if (!out->has_active) {
        buf_init(&out->all, ft->core->a);
        buf_put(&out->all, fmt);
        buf_init(&out->active, ft->core->a);
    }
}

static void format_loop_formats_drop(struct format_loop_formats *f) {
    buf_drop(&f->all);
    buf_drop(&f->active);
}

// The session a client on a hidden session shows (session_shown): its first visible session of
// its group, else its own.
static bool format_session_shown(const struct sessions_core *core, bool has_session, uint32_t session,
                                 uint32_t *out) {
    if (!has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return false;
    }
    *out = session;
    if (!sessions_session_hidden(s)) {
        return true;
    }
    for (size_t i = 0; i < sessions_map_count(&core->objects->groups); i++) {
        const struct sessions_session_group *g = sessions_map_at(&core->objects->groups, i);
        if (!sessions_id_list_contains(&g->members, session)) {
            continue;
        }
        for (size_t j = 0; j < g->members.len; j++) {
            const struct sessions_session *m = sessions_core_session(core, g->members.items[j]);
            if (m != nullptr && !sessions_session_hidden(m)) {
                *out = g->members.items[j];
                return true;
            }
        }
        break;
    }
    return true;
}

// Loop over sessions (format_loop_sessions): hidden ones left out, and a client on one has the
// session it is grouped with as its own.
static void format_loop_sessions(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                                 struct format_sort sc, struct buf *value) {
    const struct sessions_core *core = ft->core;
    struct format_loop_formats f;
    format_loop_formats(ft, es, fmt, &f);
    bool has_shown = false;
    uint32_t shown = 0;
    if (ft->has_c) {
        const struct sessions_client *cl = sessions_core_client(core, ft->c);
        uint32_t session;
        if (cl != nullptr && sessions_client_session(cl, &session)) {
            has_shown = format_session_shown(core, true, session, &shown);
        }
    }
    size_t n;
    struct format_sort_item *list = format_sorted_sessions(core, sc, &n);
    size_t nvisible = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_session *s = sessions_core_session(core, list[i].id);
        if (s != nullptr && !sessions_session_hidden(s)) {
            list[nvisible++] = list[i];
        }
    }
    for (size_t i = 0; i < nvisible; i++) {
        uint32_t s = list[i].id;
        format_log(ft, es, "session loop: $%" PRIu32, s);
        str use = f.has_active && has_shown && s == shown ? buf_str(&f.active) : buf_str(&f.all);
        format_expand_child(ft, es, ft->has_client ? &ft->client : nullptr, SESSIONS_FORMAT_TAG_NONE,
                            i + 1 == nvisible, ft->has_c ? &ft->c : nullptr, &s, nullptr, nullptr, use, value);
    }
    format_sort_free(core, list, n);
    format_loop_formats_drop(&f);
}

// Loop over the tree's session's tabs (format_loop_windows); false with no session.
static bool format_loop_windows(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                                struct format_sort sc, struct buf *value) {
    const struct sessions_core *core = ft->core;
    const struct sessions_session *session = ft->has_s ? sessions_core_session(core, ft->s) : nullptr;
    if (session == nullptr) {
        format_log(ft, es, "window loop but no session");
        return false;
    }
    uint32_t sid = ft->s;
    struct format_loop_formats f;
    format_loop_formats(ft, es, fmt, &f);
    size_t n;
    struct format_sort_item *list = format_sorted_winlinks(core, session, sc, &n);
    for (size_t i = 0; i < n; i++) {
        uint32_t idx = list[i].id;
        const struct sessions_winlink *wl = sessions_session_winlink(session, idx);
        if (wl == nullptr) {
            continue;
        }
        uint32_t tab = wl->tab;
        format_log(ft, es, "window loop: %" PRIu32 " @%" PRIu32, idx, tab);
        str use = f.has_active && session->has_current && idx == session->current ? buf_str(&f.active)
                                                                                  : buf_str(&f.all);
        struct sessions_winlink_ref ref = {.session = sid, .idx = idx};
        format_expand_child(ft, es, ft->has_client ? &ft->client : nullptr, SESSIONS_FORMAT_TAG_WINDOW | tab,
                            i + 1 == n, ft->has_c ? &ft->c : nullptr, &sid, &ref, nullptr, use, value);
    }
    format_sort_free(core, list, n);
    format_loop_formats_drop(&f);
    return true;
}

// Loop over the tree's tab's panes (format_loop_panes); false with no tab.
static bool format_loop_panes(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                              struct format_sort sc, struct buf *value) {
    const struct sessions_core *core = ft->core;
    const struct sessions_tab *w = ft->has_w ? sessions_core_tab(core, ft->w) : nullptr;
    if (w == nullptr) {
        format_log(ft, es, "pane loop but no window");
        return false;
    }
    struct format_loop_formats f;
    format_loop_formats(ft, es, fmt, &f);
    size_t n;
    struct format_sort_item *list = format_sorted_panes(core, w, sc, &n);
    struct sessions_winlink_ref wl = {.session = ft->wl_session, .idx = ft->wl_idx};
    for (size_t i = 0; i < n; i++) {
        uint32_t wp = list[i].id;
        format_log(ft, es, "pane loop: %%%" PRIu32, wp);
        str use = f.has_active && w->has_active && wp == w->active ? buf_str(&f.active) : buf_str(&f.all);
        format_expand_child(ft, es, ft->has_client ? &ft->client : nullptr, SESSIONS_FORMAT_TAG_PANE | wp,
                            i + 1 == n, ft->has_c ? &ft->c : nullptr, ft->has_s ? &ft->s : nullptr,
                            ft->has_wl ? &wl : nullptr, &wp, use, value);
    }
    format_sort_free(core, list, n);
    format_loop_formats_drop(&f);
    return true;
}

// Loop over clients (format_loop_clients).
static void format_loop_clients(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                                struct format_sort sc, struct buf *value) {
    const struct sessions_core *core = ft->core;
    size_t n;
    struct buf *names;
    struct format_sort_item *list = format_sorted_clients(core, sc, &names, &n);
    struct sessions_winlink_ref wl = {.session = ft->wl_session, .idx = ft->wl_idx};
    for (size_t i = 0; i < n; i++) {
        uint32_t c = list[i].id;
        format_log(ft, es, "client loop: %.*s", FORMAT_S(list[i].name));
        format_expand_child(ft, es, &c, 0, i + 1 == n, &c, ft->has_s ? &ft->s : nullptr, ft->has_wl ? &wl : nullptr,
                            ft->has_wp ? &ft->wp : nullptr, fmt, value);
    }
    for (size_t i = 0; i < n; i++) {
        buf_drop(&names[i]);
    }
    ALLOC_DROP(core->a, names, n == 0 ? 1 : n);
    format_sort_free(core, list, n);
}

// Does a tab of this name exist in the tree's session (format_window_name)? False with no session.
static bool format_window_name(const struct sessions_format_tree *ft, struct format_state *es, str fmt,
                               struct buf *value) {
    const struct sessions_core *core = ft->core;
    const struct sessions_session *s = ft->has_s ? sessions_core_session(core, ft->s) : nullptr;
    if (s == nullptr) {
        format_log(ft, es, "window name but no session");
        return false;
    }
    struct buf name;
    format_expand_new(ft, es, fmt, &name);
    bool found = false;
    for (size_t i = 0; i < sessions_map_count(&s->tabs) && !found; i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        found = t != nullptr && str_eq(buf_str(&t->name), buf_str(&name));
    }
    buf_drop(&name);
    buf_put_byte(value, found ? '1' : '0');
    return true;
}

// --- Operators -----------------------------------------------------------------------------------

// A conditional (format_replace's '?'): for each pair of condition and value, the value of the
// first condition that holds; else the last unpaired one, or "".
static void format_conditional(const struct sessions_format_tree *ft, struct format_state *es, str s,
                               uint32_t modifiers, const str *time_format, struct buf *value) {
    struct allocator *a = ft->core->a;
    str cp = s;
    for (;;) {
        size_t end;
        if (!sessions_format_skip(cp, STR(","), &end)) {
            format_log(ft, es, "no condition matched in '%.*s'; using last arg", FORMAT_S(s));
            format_expand1(ft, es, cp, value);
            return;
        }
        str condition = str_slice(cp, 0, end);
        format_log(ft, es, "condition is: %.*s", FORMAT_S(condition));
        struct buf found;
        buf_init(&found, a);
        if (format_find(ft, condition, modifiers, time_format, &found)) {
            format_log(ft, es, "condition '%.*s' found: %.*s", FORMAT_S(condition), FORMAT_S(buf_str(&found)));
        } else {
            // Not a variable: expand it, and if that changes nothing, it is false.
            format_expand1(ft, es, condition, &found);
            if (str_eq(buf_str(&found), condition)) {
                format_log(ft, es, "condition '%.*s' not found; assuming false", FORMAT_S(condition));
                buf_clear(&found);
            }
        }
        cp = str_slice(cp, end + 1, cp.len - end - 1);
        size_t next;
        bool has_next = sessions_format_skip(cp, STR(","), &next);
        bool truth = sessions_format_is_true(buf_str(&found));
        buf_drop(&found);
        if (truth) {
            format_log(ft, es, "condition '%.*s' is true", FORMAT_S(condition));
            format_expand1(ft, es, has_next ? str_slice(cp, 0, next) : cp, value);
            return;
        }
        format_log(ft, es, "condition '%.*s' is false", FORMAT_S(condition));
        if (!has_next) {
            format_log(ft, es, "no condition matched in '%.*s'; using empty string", FORMAT_S(s));
            return;
        }
        cp = str_slice(cp, next + 1, cp.len - next - 1);
    }
}

// "!" and "!!" (format_bool_op_1).
static void format_bool_op_1(const struct sessions_format_tree *ft, struct format_state *es, str fmt, bool not,
                             struct buf *value) {
    struct buf expanded;
    format_expand_new(ft, es, fmt, &expanded);
    bool result = sessions_format_is_true(buf_str(&expanded)) != not;
    buf_drop(&expanded);
    buf_put_byte(value, result ? '1' : '0');
}

// "&&" and "||" over any number of operands, stopping at the first that decides
// (format_bool_op_n).
static void format_bool_op_n(const struct sessions_format_tree *ft, struct format_state *es, str fmt, bool and,
                             struct buf *value) {
    bool result = and;
    str cp = fmt;
    while (and ? result : !result) {
        size_t end;
        bool has_end = sessions_format_skip(cp, STR(","), &end);
        str raw = has_end ? str_slice(cp, 0, end) : cp;
        struct buf expanded;
        format_expand_new(ft, es, raw, &expanded);
        format_log(ft, es, "operator %s has operand: %.*s", and ? "&&" : "||", FORMAT_S(buf_str(&expanded)));
        bool truth = sessions_format_is_true(buf_str(&expanded));
        buf_drop(&expanded);
        result = and ? result && truth : result || truth;
        if (!has_end) {
            break;
        }
        cp = str_slice(cp, end + 1, cp.len - end - 1);
    }
    buf_put_byte(value, result ? '1' : '0');
}

enum format_op : uint8_t {
    FORMAT_OP_ADD,
    FORMAT_OP_SUB,
    FORMAT_OP_MUL,
    FORMAT_OP_DIV,
    FORMAT_OP_MOD,
    FORMAT_OP_EQ,
    FORMAT_OP_NE,
    FORMAT_OP_GT,
    FORMAT_OP_GE,
    FORMAT_OP_LT,
    FORMAT_OP_LE,
};

// Arithmetic and numeric comparison (format_replace_expression): e|op|flags|precision, appended to
// value; false (nothing) when it can't be worked out.
static bool format_expression(const struct sessions_format_tree *ft, struct format_state *es,
                              const struct format_modifier *mexp, str copy, struct buf *value) {
    struct allocator *a = ft->core->a;
    str o = buf_str(&mexp->argv[0]);
    enum format_op op;
    if (str_eq(o, STR("+"))) {
        op = FORMAT_OP_ADD;
    } else if (str_eq(o, STR("-"))) {
        op = FORMAT_OP_SUB;
    } else if (str_eq(o, STR("*"))) {
        op = FORMAT_OP_MUL;
    } else if (str_eq(o, STR("/"))) {
        op = FORMAT_OP_DIV;
    } else if (str_eq(o, STR("%")) || str_eq(o, STR("m"))) {
        op = FORMAT_OP_MOD;
    } else if (str_eq(o, STR("=="))) {
        op = FORMAT_OP_EQ;
    } else if (str_eq(o, STR("!="))) {
        op = FORMAT_OP_NE;
    } else if (str_eq(o, STR(">"))) {
        op = FORMAT_OP_GT;
    } else if (str_eq(o, STR("<"))) {
        op = FORMAT_OP_LT;
    } else if (str_eq(o, STR(">="))) {
        op = FORMAT_OP_GE;
    } else if (str_eq(o, STR("<="))) {
        op = FORMAT_OP_LE;
    } else {
        format_log(ft, es, "expression has no valid operator: '%.*s'", FORMAT_S(o));
        return false;
    }
    bool use_fp = false;
    int64_t prec = 0;
    if (mexp->argc >= 2 && format_has_byte(buf_str(&mexp->argv[1]), 'f')) {
        use_fp = true;
        prec = 2;
    }
    if (mexp->argc >= 3) {
        str p = buf_str(&mexp->argv[2]);
        if (sessions_strtonum(p, INT32_MIN, INT32_MAX, &prec, &format_error) != status_ok) {
            format_log(ft, es, "expression precision %.*s: %.*s", FORMAT_S(error_text(&format_error)), FORMAT_S(p));
            return false;
        }
    }
    // %.*f with a negative precision is as if none were given (6).
    int precision = prec < 0 ? 6 : (int)prec;
    struct buf left;
    struct buf right;
    if (!format_choose(ft, es, copy, true, &left, &right)) {
        format_log(ft, es, "expression syntax error");
        return false;
    }
    double ml;
    double mr;
    bool ok = false;
    if (!format_strtod(a, buf_str(&left), &ml)) {
        format_log(ft, es, "expression left side is invalid: %.*s", FORMAT_S(buf_str(&left)));
        goto done;
    }
    if (!format_strtod(a, buf_str(&right), &mr)) {
        format_log(ft, es, "expression right side is invalid: %.*s", FORMAT_S(buf_str(&right)));
        goto done;
    }
    if (!use_fp) {
        ml = (double)format_to_i64(ml);
        mr = (double)format_to_i64(mr);
    }
    if (format_logging(ft)) {
        struct buf shown;
        buf_init(&shown, a);
        format_printf_f(ml, precision, &shown);
        format_log(ft, es, "expression left side is: %.*s", FORMAT_S(buf_str(&shown)));
        buf_clear(&shown);
        format_printf_f(mr, precision, &shown);
        format_log(ft, es, "expression right side is: %.*s", FORMAT_S(buf_str(&shown)));
        buf_drop(&shown);
    }
    double diff = ml - mr < 0.0 ? mr - ml : ml - mr;
    double result = 0.0;
    switch (op) {
    case FORMAT_OP_ADD:
        result = ml + mr;
        break;
    case FORMAT_OP_SUB:
        result = ml - mr;
        break;
    case FORMAT_OP_MUL:
        result = ml * mr;
        break;
    case FORMAT_OP_DIV:
        result = ml / mr;
        break;
    case FORMAT_OP_MOD:
        result = format_fmod(ml, mr);
        break;
    case FORMAT_OP_EQ:
        result = diff < 1e-9 ? 1.0 : 0.0;
        break;
    case FORMAT_OP_NE:
        result = diff > 1e-9 ? 1.0 : 0.0;
        break;
    case FORMAT_OP_GT:
        result = ml > mr ? 1.0 : 0.0;
        break;
    case FORMAT_OP_GE:
        result = ml >= mr ? 1.0 : 0.0;
        break;
    case FORMAT_OP_LT:
        result = ml < mr ? 1.0 : 0.0;
        break;
    case FORMAT_OP_LE:
        result = ml <= mr ? 1.0 : 0.0;
        break;
    }
    double shown = use_fp ? result : (double)format_to_i64(result);
    size_t start = value->len;
    format_printf_f(shown, precision, value);
    format_log(ft, es, "expression result is %.*s", FORMAT_S(str_slice(buf_str(value), start, value->len - start)));
    ok = true;
done:
    buf_drop(&left);
    buf_drop(&right);
    return ok;
}

// --- Replacing a key -----------------------------------------------------------------------------

// What a key's modifiers ask for.
struct format_parsed {
    uint32_t modifiers;
    int32_t limit;
    int32_t width;
    const struct buf *marker;
    bool has_time_format;
    struct buf time_format;
    const struct format_modifier *cmp;
    const struct format_modifier *search;
    const struct format_modifier *mexp;
    const struct format_modifier *bool_op_n;
    struct format_sort sc;
};

static void format_parse_modifiers(const struct sessions_format_tree *ft, const struct format_state *es,
                                   const struct format_modifiers *list, struct format_parsed *p) {
    static const enum format_sort_order session_picks[3] = {FORMAT_SORT_INDEX, FORMAT_SORT_NAME,
                                                            FORMAT_SORT_ACTIVITY};
    static const enum format_sort_order other_picks[3] = {FORMAT_SORT_ORDER, FORMAT_SORT_NAME,
                                                          FORMAT_SORT_ACTIVITY};
    for (size_t n = 0; n < list->len; n++) {
        const struct format_modifier *fm = &list->items[n];
        if (format_logging(ft)) {
            format_log(ft, es, "modifier %zu is %.*s", n, (int)fm->len, fm->modifier);
            for (size_t j = 0; j < fm->argc; j++) {
                format_log(ft, es, "modifier %zu argument %zu: %.*s", n, j, FORMAT_S(buf_str(&fm->argv[j])));
            }
        }
        size_t argc = fm->argc;
        if (fm->len == 1) {
            switch (fm->modifier[0]) {
            case 'm':
            case '<':
            case '>':
                p->cmp = fm;
                break;
            case '!':
                p->modifiers |= FORMAT_M_NOT;
                break;
            case 'C':
                p->search = fm;
                break;
            case '=':
                if (argc >= 1) {
                    int64_t v;
                    p->limit =
                        format_strtonum(buf_str(&fm->argv[0]), INT32_MIN, INT32_MAX, &v) ? (int32_t)v : 0;
                    if (argc >= 2) {
                        p->marker = &fm->argv[1];
                    }
                }
                break;
            case 'p':
                if (argc >= 1) {
                    int64_t v;
                    p->width =
                        format_strtonum(buf_str(&fm->argv[0]), INT32_MIN, INT32_MAX, &v) ? (int32_t)v : 0;
                }
                break;
            case 'w':
                p->modifiers |= FORMAT_M_WIDTH;
                break;
            case 'e':
                if (argc >= 1 && argc <= 3) {
                    p->mexp = fm;
                }
                break;
            case 'l':
                p->modifiers |= FORMAT_M_LITERAL;
                break;
            case 'a':
                p->modifiers |= FORMAT_M_CHARACTER;
                break;
            case 'b':
                p->modifiers |= FORMAT_M_BASENAME;
                break;
            case 'c':
                p->modifiers |= FORMAT_M_COLOUR;
                break;
            case 'd':
                p->modifiers |= FORMAT_M_DIRNAME;
                break;
            case 'n':
                p->modifiers |= FORMAT_M_LENGTH;
                break;
            case 't':
                p->modifiers |= FORMAT_M_TIMESTRING;
                if (argc >= 1) {
                    if (format_mod_has(fm, 0, 'p')) {
                        p->modifiers |= FORMAT_M_PRETTY;
                    } else if (argc >= 2 && format_mod_has(fm, 0, 'f')) {
                        buf_clear(&p->time_format);
                        format_strip(buf_str(&fm->argv[1]), &p->time_format);
                        p->has_time_format = true;
                    }
                }
                break;
            case 'q':
                if (argc < 1) {
                    p->modifiers |= FORMAT_M_QUOTE_SHELL;
                } else if (format_mod_has(fm, 0, 'e') || format_mod_has(fm, 0, 'h')) {
                    p->modifiers |= FORMAT_M_QUOTE_STYLE;
                }
                break;
            case 'E':
                p->modifiers |= FORMAT_M_EXPAND;
                break;
            case 'T':
                p->modifiers |= FORMAT_M_EXPANDTIME;
                break;
            case 'N':
                if (argc < 1 || format_mod_has(fm, 0, 'w')) {
                    p->modifiers |= FORMAT_M_WINDOW_NAME;
                } else if (format_mod_has(fm, 0, 's')) {
                    p->modifiers |= FORMAT_M_SESSION_NAME;
                }
                break;
            case 'S':
                p->modifiers |= FORMAT_M_SESSIONS;
                p->sc = format_sort_from(fm, FORMAT_SORT_INDEX, session_picks);
                break;
            case 'W':
                p->modifiers |= FORMAT_M_WINDOWS;
                p->sc = format_sort_from(fm, FORMAT_SORT_ORDER, other_picks);
                break;
            case 'P':
                p->modifiers |= FORMAT_M_PANES;
                p->sc = (struct format_sort){.order = FORMAT_SORT_CREATION,
                                             .reversed = argc >= 1 && format_mod_has(fm, 0, 'r')};
                break;
            case 'L':
                p->modifiers |= FORMAT_M_CLIENTS;
                p->sc = format_sort_from(fm, FORMAT_SORT_ORDER, other_picks);
                break;
            case 'R':
                p->modifiers |= FORMAT_M_REPEAT;
                break;
            default:
                break;
            }
        } else if (fm->len == 2) {
            if (format_mod_is(fm, "||") || format_mod_is(fm, "&&")) {
                p->bool_op_n = fm;
            } else if (format_mod_is(fm, "!!")) {
                p->modifiers |= FORMAT_M_NOT_NOT;
            } else if (format_mod_is(fm, "==") || format_mod_is(fm, "!=") || format_mod_is(fm, ">=") ||
                       format_mod_is(fm, "<=")) {
                p->cmp = fm;
            }
        }
    }
}

// The value before the substitutions, limits and padding (format_replace's middle), into value;
// false if the key can't be replaced.
static bool format_replace_value(const struct sessions_format_tree *ft, struct format_state *es,
                                 const struct format_parsed *p, str copy, struct buf *value) {
    const struct sessions_core *core = ft->core;
    struct allocator *a = core->a;
    uint32_t modifiers = p->modifiers;
    const str *time_format = p->has_time_format ? &(str){p->time_format.ptr, p->time_format.len} : nullptr;

    // A literal string.
    if ((modifiers & FORMAT_M_LITERAL) != 0) {
        format_log(ft, es, "literal string is '%.*s'", FORMAT_S(copy));
        format_unescape(copy, value);
        return true;
    }
    // A character.
    if ((modifiers & FORMAT_M_CHARACTER) != 0) {
        struct buf next;
        format_expand_new(ft, es, copy, &next);
        int64_t c;
        if (format_strtonum(buf_str(&next), 32, 126, &c)) {
            buf_put_byte(value, (char)c);
        }
        buf_drop(&next);
        return true;
    }
    // A colour.
    if ((modifiers & FORMAT_M_COLOUR) != 0) {
        struct buf next;
        format_expand_new(ft, es, copy, &next);
        int32_t c = sessions_colour_fromstring(buf_str(&next));
        if (c != -1) {
            int32_t rgb = sessions_colour_force_rgb(c);
            if (rgb != -1) {
                buf_format(value, "%06x", (unsigned)rgb & 0xffffffu);
            }
        }
        buf_drop(&next);
        return true;
    }
    // A loop, operator, comparison or condition.
    if ((modifiers & FORMAT_M_SESSIONS) != 0) {
        format_loop_sessions(ft, es, copy, p->sc, value);
        return true;
    }
    if ((modifiers & FORMAT_M_WINDOWS) != 0) {
        return format_loop_windows(ft, es, copy, p->sc, value);
    }
    if ((modifiers & FORMAT_M_PANES) != 0) {
        return format_loop_panes(ft, es, copy, p->sc, value);
    }
    if ((modifiers & FORMAT_M_CLIENTS) != 0) {
        format_loop_clients(ft, es, copy, p->sc, value);
        return true;
    }
    if ((modifiers & FORMAT_M_WINDOW_NAME) != 0) {
        return format_window_name(ft, es, copy, value);
    }
    if ((modifiers & FORMAT_M_SESSION_NAME) != 0) {
        struct buf name;
        format_expand_new(ft, es, copy, &name);
        bool found = false;
        for (size_t i = 0; i < sessions_map_count(&core->sessions) && !found; i++) {
            const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
            found = str_eq(buf_str(&e->session->name), buf_str(&name));
        }
        buf_drop(&name);
        buf_put_byte(value, found ? '1' : '0');
        return true;
    }
    if (p->search != nullptr) {
        struct buf next;
        format_expand_new(ft, es, copy, &next);
        if (!ft->has_wp) {
            format_log(ft, es, "search '%.*s' but no pane", FORMAT_S(buf_str(&next)));
            buf_put_byte(value, '0');
        } else {
            format_log(ft, es, "search '%.*s' pane %%%" PRIu32, FORMAT_S(buf_str(&next)), ft->wp);
            bool regex = format_mod_has(p->search, 0, 'r');
            bool ignore = format_mod_has(p->search, 0, 'i');
            buf_format(value, "%" PRIu32, sessions_pane_search(core, ft->wp, buf_str(&next), regex, ignore));
        }
        buf_drop(&next);
        return true;
    }
    if ((modifiers & FORMAT_M_REPEAT) != 0) {
        struct buf left;
        struct buf right;
        if (!format_choose(ft, es, copy, true, &left, &right)) {
            format_log(ft, es, "repeat syntax error: %.*s", FORMAT_S(copy));
            return false;
        }
        int64_t n;
        if (format_strtonum(buf_str(&right), 1, 10000, &n)) {
            for (int64_t i = 0; i < n; i++) {
                buf_put(value, buf_str(&left));
            }
        }
        buf_drop(&left);
        buf_drop(&right);
        return true;
    }
    if ((modifiers & FORMAT_M_NOT) != 0) {
        format_bool_op_1(ft, es, copy, true, value);
        return true;
    }
    if ((modifiers & FORMAT_M_NOT_NOT) != 0) {
        format_bool_op_1(ft, es, copy, false, value);
        return true;
    }
    if (p->bool_op_n != nullptr) {
        format_bool_op_n(ft, es, copy, format_mod_is(p->bool_op_n, "&&"), value);
        return true;
    }
    if (p->cmp != nullptr) {
        const struct format_modifier *fm = p->cmp;
        struct buf left;
        struct buf right;
        if (!format_choose(ft, es, copy, true, &left, &right)) {
            format_log(ft, es, "compare %.*s syntax error: %.*s", (int)fm->len, fm->modifier, FORMAT_S(copy));
            return false;
        }
        format_log(ft, es, "compare %.*s left is: %.*s", (int)fm->len, fm->modifier, FORMAT_S(buf_str(&left)));
        format_log(ft, es, "compare %.*s right is: %.*s", (int)fm->len, fm->modifier, FORMAT_S(buf_str(&right)));
        int ord = str_compare(buf_str(&left), buf_str(&right));
        bool result;
        if (format_mod_is(fm, "==")) {
            result = ord == 0;
        } else if (format_mod_is(fm, "!=")) {
            result = ord != 0;
        } else if (format_mod_is(fm, "<")) {
            result = ord < 0;
        } else if (format_mod_is(fm, ">")) {
            result = ord > 0;
        } else if (format_mod_is(fm, "<=")) {
            result = ord <= 0;
        } else if (format_mod_is(fm, ">=")) {
            result = ord >= 0;
        } else {
            result = format_match(a, fm, buf_str(&left), buf_str(&right));
        }
        buf_drop(&left);
        buf_drop(&right);
        buf_put_byte(value, result ? '1' : '0');
        return true;
    }
    if (copy.len != 0 && copy.ptr[0] == '?') {
        format_conditional(ft, es, str_slice(copy, 1, copy.len - 1), modifiers, time_format, value);
        return true;
    }
    if (p->mexp != nullptr) {
        size_t start = value->len;
        if (!format_expression(ft, es, p->mexp, copy, value)) {
            value->len = start;
        }
        return true;
    }
    if (str_find(copy, STR("#{")) != copy.len) {
        format_log(ft, es, "expanding inner format '%.*s'", FORMAT_S(copy));
        format_expand1(ft, es, copy, value);
        return true;
    }
    size_t start = value->len;
    if (!format_find(ft, copy, modifiers, time_format, value)) {
        format_log(ft, es, "format '%.*s' not found", FORMAT_S(copy));
    } else {
        format_log(ft, es, "format '%.*s' found: %.*s", FORMAT_S(copy),
                   FORMAT_S(str_slice(buf_str(value), start, value->len - start)));
    }
    return true;
}

// value replaced by next (the buffers swapped, next emptied).
static void format_take(struct buf *value, struct buf *next) {
    struct buf t = *value;
    *value = *next;
    *next = t;
    buf_clear(next);
}

// Replace a key with its value (format_replace), appended to out; false if it can't be, which ends
// the expansion of the rest of the format.
static bool format_replace(const struct sessions_format_tree *ft, struct format_state *es, str key,
                           struct buf *out) {
    struct allocator *a = ft->core->a;
    struct format_modifiers list;
    format_modifiers_init(&list, a);
    size_t rest;
    if (!format_build_modifiers(ft, es, key, &list, &rest)) {
        format_modifiers_drop(&list);
        rest = 0;
    }
    str copy = str_slice(key, rest, key.len - rest);

    struct format_parsed p = {.sc = {.order = FORMAT_SORT_ORDER}};
    buf_init(&p.time_format, a);
    format_parse_modifiers(ft, es, &list, &p);

    struct buf value;
    buf_init(&value, a);
    struct buf next;
    buf_init(&next, a);
    bool ok = format_replace_value(ft, es, &p, copy, &value);
    if (!ok) {
        format_log(ft, es, "failed %.*s", FORMAT_S(key));
        goto done;
    }

    // Expand again if required.
    if ((p.modifiers & FORMAT_M_EXPAND) != 0) {
        format_expand1(ft, es, buf_str(&value), &next);
        format_take(&value, &next);
    } else if ((p.modifiers & FORMAT_M_EXPANDTIME) != 0) {
        struct format_state again = *es;
        again.flags |= FORMAT_EXPAND_TIME;
        format_expand1(ft, &again, buf_str(&value), &next);
        format_take(&value, &next);
    }

    // Substitutions.
    for (size_t n = 0; n < list.len; n++) {
        const struct format_modifier *fm = &list.items[n];
        if (fm->len != 1 || fm->modifier[0] != 's' || fm->argc < 2) {
            continue;
        }
        struct buf left;
        struct buf right;
        format_expand_new(ft, es, buf_str(&fm->argv[0]), &left);
        format_expand_new(ft, es, buf_str(&fm->argv[1]), &right);
        bool icase = format_mod_has(fm, 2, 'i');
        if (!sessions_regsub(a, buf_str(&left), buf_str(&right), buf_str(&value), icase, &next)) {
            buf_clear(&next);
            buf_put(&next, buf_str(&value));
        }
        format_log(ft, es, "substitute '%.*s' to '%.*s': %.*s", FORMAT_S(buf_str(&left)), FORMAT_S(buf_str(&right)),
                   FORMAT_S(buf_str(&next)));
        format_take(&value, &next);
        buf_drop(&left);
        buf_drop(&right);
    }

    // Truncate.
    if (p.limit > 0) {
        sessions_format_trim_left(buf_str(&value), (uint32_t)p.limit, &next);
        if (p.marker != nullptr && !str_eq(buf_str(&next), buf_str(&value))) {
            buf_put(&next, buf_str(p.marker));
        }
        format_take(&value, &next);
        format_log(ft, es, "applied length limit %" PRId32 ": %.*s", p.limit, FORMAT_S(buf_str(&value)));
    } else if (p.limit < 0) {
        uint32_t limit = (uint32_t)0 - (uint32_t)p.limit;
        sessions_format_trim_right(buf_str(&value), limit, &next);
        if (p.marker != nullptr && !str_eq(buf_str(&next), buf_str(&value))) {
            struct buf marked;
            buf_init(&marked, a);
            buf_put(&marked, buf_str(p.marker));
            buf_put(&marked, buf_str(&next));
            format_take(&next, &marked);
            buf_drop(&marked);
        }
        format_take(&value, &next);
        format_log(ft, es, "applied length limit %" PRId32 ": %.*s", p.limit, FORMAT_S(buf_str(&value)));
    }

    // Pad.
    if (p.width > 0) {
        sessions_format_pad(buf_str(&value), (uint32_t)p.width, false, &next);
        format_take(&value, &next);
        format_log(ft, es, "applied padding width %" PRId32 ": %.*s", p.width, FORMAT_S(buf_str(&value)));
    } else if (p.width < 0) {
        sessions_format_pad(buf_str(&value), (uint32_t)0 - (uint32_t)p.width, true, &next);
        format_take(&value, &next);
        format_log(ft, es, "applied padding width %" PRId32 ": %.*s", p.width, FORMAT_S(buf_str(&value)));
    }

    // The length or width instead.
    if ((p.modifiers & FORMAT_M_LENGTH) != 0) {
        buf_format(&next, "%zu", value.len);
        format_take(&value, &next);
        format_log(ft, es, "replacing with length: %.*s", FORMAT_S(buf_str(&value)));
    }
    if ((p.modifiers & FORMAT_M_WIDTH) != 0) {
        buf_format(&next, "%" PRIu32, sessions_format_width(buf_str(&value)));
        format_take(&value, &next);
        format_log(ft, es, "replacing with width: %.*s", FORMAT_S(buf_str(&value)));
    }

    format_log(ft, es, "replaced '%.*s' with '%.*s'", FORMAT_S(key), FORMAT_S(buf_str(&value)));
    buf_put(out, buf_str(&value));
done:
    buf_drop(&next);
    buf_drop(&value);
    buf_drop(&p.time_format);
    format_modifiers_drop(&list);
    return ok;
}

// --- Entry points --------------------------------------------------------------------------------

bool sessions_format_alias_text(uint32_t idx, char *letter, struct buf *out) {
    char c;
    if (idx < 26) {
        c = (char)('A' + idx);
    } else if (idx < 52) {
        c = (char)('a' + (idx - 26));
    } else {
        return false;
    }
    const char *name = format_alias(c);
    if (name == nullptr) {
        *letter = '\0';
        return true;
    }
    *letter = c;
    buf_format(out, "#{%s}", name);
    return true;
}

void sessions_format_single(const struct sessions_core *core, const struct sessions_item *item, str fmt,
                            const uint32_t *c, const uint32_t *s, const struct sessions_winlink_ref *wl,
                            const uint32_t *wp, struct buf *out) {
    struct sessions_format_tree ft;
    sessions_format_tree_init_defaults(&ft, core, item, c, s, wl, wp);
    sessions_format_tree_expand(&ft, fmt, out);
    sessions_format_tree_drop(&ft);
}

// The winlink a context's session shows its tab at, if it does.
static bool format_winlink_of(const struct sessions_core *core, const struct sessions_format_context *ctx,
                              struct sessions_winlink_ref *out) {
    if (!ctx->has_session || !ctx->has_tab) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, ctx->session);
    if (s == nullptr) {
        return false;
    }
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        if (wl->tab == ctx->tab) {
            *out = (struct sessions_winlink_ref){.session = ctx->session, .idx = wl->idx};
            return true;
        }
    }
    return false;
}

// A tree with the context's defaults.
static void format_tree_for(struct sessions_format_tree *ft, const struct sessions_core *core,
                            const struct sessions_format_context *ctx) {
    struct sessions_winlink_ref wl;
    bool has_wl = format_winlink_of(core, ctx, &wl);
    sessions_format_tree_init_defaults(ft, core, nullptr, ctx->has_client ? &ctx->client : nullptr,
                                       ctx->has_session ? &ctx->session : nullptr, has_wl ? &wl : nullptr,
                                       ctx->has_pane ? &ctx->pane : nullptr);
}

void sessions_format_expand(const struct sessions_core *core, const struct sessions_format_context *ctx, str fmt,
                            struct buf *out) {
    sessions_format_expand_with(core, ctx, nullptr, 0, fmt, out);
}

void sessions_format_expand_time(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                 str fmt, struct buf *out) {
    struct sessions_format_tree ft;
    format_tree_for(&ft, core, ctx);
    sessions_format_tree_expand_time(&ft, fmt, out);
    sessions_format_tree_drop(&ft);
}

void sessions_format_expand_with(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                 const struct sessions_format_extra *extra, size_t nextra, str fmt,
                                 struct buf *out) {
    struct sessions_format_tree ft;
    format_tree_for(&ft, core, ctx);
    for (size_t i = 0; i < nextra; i++) {
        sessions_format_add(&ft, extra[i].key, extra[i].value);
    }
    sessions_format_tree_expand(&ft, fmt, out);
    sessions_format_tree_drop(&ft);
}

void sessions_format_expand_context(const struct sessions_core *core, const uint32_t *client,
                                    const uint32_t *session, const uint32_t *tab, const uint32_t *pane, str fmt,
                                    struct buf *out) {
    struct sessions_format_context ctx = {
        .has_client = client != nullptr,
        .has_session = session != nullptr,
        .has_tab = tab != nullptr,
        .has_pane = pane != nullptr,
        .client = client != nullptr ? *client : 0,
        .session = session != nullptr ? *session : 0,
        .tab = tab != nullptr ? *tab : 0,
        .pane = pane != nullptr ? *pane : 0,
    };
    sessions_format_expand(core, &ctx, fmt, out);
}
