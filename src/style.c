// Styles: parsing a style's text over a base, writing it back, and putting it on a cell.
//
// From tmux's style.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2014 Tiago Cunha <tcunha@users.sourceforge.net>
// ISC licence: see COPYING.
#include "sessions/style.h"

#include "sessions/colour.h"

#include <string.h>

struct sessions_style sessions_style_default(void) {
    struct sessions_style sy = {
        .gc = sessions_grid_default_cell,
        .fill = 8,
        .width = SESSIONS_STYLE_WIDTH_DEFAULT,
        .pad = SESSIONS_STYLE_PAD_DEFAULT,
    };
    sy.gc.us = 0;
    return sy;
}

struct sessions_style sessions_style_from_cell(const struct sessions_grid_cell *gc) {
    struct sessions_style sy = sessions_style_default();
    sy.gc = *gc;
    return sy;
}

static char style_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool style_eq_ci(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        if (style_lower(a.ptr[i]) != style_lower(b.ptr[i])) {
            return false;
        }
    }
    return true;
}

// The rest of s after a prefix matched without regard to case, or false.
static bool style_prefix_ci(str s, str prefix, str *rest) {
    if (s.len < prefix.len || !style_eq_ci(str_slice(s, 0, prefix.len), prefix)) {
        return false;
    }
    *rest = str_slice(s, prefix.len, s.len - prefix.len);
    return true;
}

// A number from 0 to UINT32_MAX.
static bool style_number(str s, uint32_t *out) {
    int64_t n;
    struct error err;
    if (sessions_strtonum(s, 0, UINT32_MAX, &n, &err) != status_ok) {
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

// strlcpy into char[16], cut back to the start of a character.
static void style_set_range_string(struct sessions_style *sy, str s) {
    size_t n = s.len < SESSIONS_STYLE_RANGE_STRING - 1 ? s.len : SESSIONS_STYLE_RANGE_STRING - 1;
    while (n > 0 && n < s.len && ((uint8_t)s.ptr[n] & 0xc0) == 0x80) {
        n--;
    }
    memcpy(sy->range_string, s.ptr, n);
    sy->range_string_len = (uint8_t)n;
}

// One range=kind[|found] word's value; false for an error.
static bool style_parse_range(struct sessions_style *sy, str v) {
    size_t bar = str_find(v, STR("|"));
    str kind = v;
    bool has_found = false;
    str found = {"", 0};
    if (bar != v.len) {
        kind = str_slice(v, 0, bar);
        found = str_slice(v, bar + 1, v.len - bar - 1);
        if (found.len == 0) {
            return false;
        }
        has_found = true;
    }
    if (style_eq_ci(kind, STR("left")) || style_eq_ci(kind, STR("right"))) {
        if (has_found) {
            return false;
        }
        sy->range_type = style_eq_ci(kind, STR("left")) ? SESSIONS_STYLE_RANGE_LEFT : SESSIONS_STYLE_RANGE_RIGHT;
        sy->range_argument = 0;
        sy->range_string_len = 0;
    } else if (style_eq_ci(kind, STR("pane"))) {
        if (!has_found || found.ptr[0] != '%' || found.len == 1 ||
            !style_number(str_slice(found, 1, found.len - 1), &sy->range_argument)) {
            return false;
        }
        sy->range_type = SESSIONS_STYLE_RANGE_PANE;
        sy->range_string_len = 0;
    } else if (style_eq_ci(kind, STR("window"))) {
        if (!has_found || !style_number(found, &sy->range_argument)) {
            return false;
        }
        sy->range_type = SESSIONS_STYLE_RANGE_WINDOW;
        sy->range_string_len = 0;
    } else if (style_eq_ci(kind, STR("session"))) {
        if (!has_found || found.ptr[0] != '$' || found.len == 1 ||
            !style_number(str_slice(found, 1, found.len - 1), &sy->range_argument)) {
            return false;
        }
        sy->range_type = SESSIONS_STYLE_RANGE_SESSION;
        sy->range_string_len = 0;
    } else if (style_eq_ci(kind, STR("user"))) {
        if (!has_found) {
            return false;
        }
        sy->range_type = SESSIONS_STYLE_RANGE_USER;
        sy->range_argument = 0;
        style_set_range_string(sy, found);
    }
    // An unknown range changes nothing, as in tmux.
    return true;
}

// A colour word's value; false for none.
static bool style_colour(str s, int32_t *out) {
    int32_t value = sessions_colour_fromstring(s);
    if (value == -1) {
        return false;
    }
    *out = value;
    return true;
}

// One word of a style; false for an error.
static bool style_parse_word(struct sessions_style *sy, const struct sessions_grid_cell *base, str tmp) {
    size_t end = tmp.len;
    str v;
    int32_t value;
    uint16_t attr;
    if (style_eq_ci(tmp, STR("default"))) {
        sy->gc.fg = base->fg;
        sy->gc.bg = base->bg;
        sy->gc.us = base->us;
        sy->gc.attr = base->attr;
        sy->gc.flags = base->flags;
    } else if (style_eq_ci(tmp, STR("ignore"))) {
        sy->ignore = true;
    } else if (style_eq_ci(tmp, STR("noignore"))) {
        sy->ignore = false;
    } else if (style_eq_ci(tmp, STR("push-default"))) {
        sy->default_type = SESSIONS_STYLE_DEFAULT_PUSH;
    } else if (style_eq_ci(tmp, STR("pop-default"))) {
        sy->default_type = SESSIONS_STYLE_DEFAULT_POP;
    } else if (style_eq_ci(tmp, STR("set-default"))) {
        sy->default_type = SESSIONS_STYLE_DEFAULT_SET;
    } else if (style_eq_ci(tmp, STR("nolist"))) {
        sy->list = SESSIONS_STYLE_LIST_OFF;
    } else if (style_prefix_ci(tmp, STR("list="), &v)) {
        if (style_eq_ci(v, STR("on"))) {
            sy->list = SESSIONS_STYLE_LIST_ON;
        } else if (style_eq_ci(v, STR("focus"))) {
            sy->list = SESSIONS_STYLE_LIST_FOCUS;
        } else if (style_eq_ci(v, STR("left-marker"))) {
            sy->list = SESSIONS_STYLE_LIST_LEFT_MARKER;
        } else if (style_eq_ci(v, STR("right-marker"))) {
            sy->list = SESSIONS_STYLE_LIST_RIGHT_MARKER;
        } else if (style_eq_ci(v, STR("collapse"))) {
            sy->list = SESSIONS_STYLE_LIST_COLLAPSE;
        } else if (style_eq_ci(v, STR("focus-only"))) {
            sy->list = SESSIONS_STYLE_LIST_FOCUS_ONLY;
        } else {
            return false;
        }
    } else if (style_eq_ci(tmp, STR("norange"))) {
        sy->range_type = SESSIONS_STYLE_RANGE_NONE;
        sy->range_argument = 0;
        sy->range_string_len = 0;
    } else if (end > 6 && style_prefix_ci(tmp, STR("range="), &v)) {
        return style_parse_range(sy, v);
    } else if (style_eq_ci(tmp, STR("noalign"))) {
        sy->align = SESSIONS_STYLE_ALIGN_DEFAULT;
    } else if (end > 6 && style_prefix_ci(tmp, STR("align="), &v)) {
        if (style_eq_ci(v, STR("left"))) {
            sy->align = SESSIONS_STYLE_ALIGN_LEFT;
        } else if (style_eq_ci(v, STR("centre"))) {
            sy->align = SESSIONS_STYLE_ALIGN_CENTRE;
        } else if (style_eq_ci(v, STR("right"))) {
            sy->align = SESSIONS_STYLE_ALIGN_RIGHT;
        } else if (style_eq_ci(v, STR("absolute-centre"))) {
            sy->align = SESSIONS_STYLE_ALIGN_ABSOLUTE_CENTRE;
        } else {
            return false;
        }
    } else if (end > 5 && style_prefix_ci(tmp, STR("fill="), &v)) {
        if (!style_colour(v, &sy->fill)) {
            return false;
        }
    } else if (end > 3 && style_eq_ci(str_slice(tmp, 1, 2), STR("g="))) {
        if (!style_colour(str_slice(tmp, 3, end - 3), &value)) {
            return false;
        }
        if (tmp.ptr[0] == 'f' || tmp.ptr[0] == 'F') {
            sy->gc.fg = value != 8 ? value : base->fg;
        } else if (tmp.ptr[0] == 'b' || tmp.ptr[0] == 'B') {
            sy->gc.bg = value != 8 ? value : base->bg;
        } else {
            return false;
        }
    } else if (end > 3 && style_prefix_ci(tmp, STR("us="), &v)) {
        if (!style_colour(v, &value)) {
            return false;
        }
        sy->gc.us = value != 8 ? value : base->us;
    } else if (style_eq_ci(tmp, STR("none"))) {
        sy->gc.attr = 0;
    } else if (end > 2 && style_prefix_ci(tmp, STR("no"), &v)) {
        if (str_eq(v, STR("attr"))) {
            sy->gc.attr |= SESSIONS_ATTR_NOATTR;
        } else {
            if (!sessions_attributes_fromstring(v, &attr)) {
                return false;
            }
            sy->gc.attr &= (uint16_t)~attr;
        }
    } else if (end > 6 && style_prefix_ci(tmp, STR("width="), &v)) {
        uint32_t n;
        if (!style_number(v, &n)) {
            return false;
        }
        sy->width = (int32_t)n;
    } else if (end > 4 && style_prefix_ci(tmp, STR("pad="), &v)) {
        uint32_t n;
        if (!style_number(v, &n)) {
            return false;
        }
        sy->pad = (int32_t)n;
    } else {
        if (!sessions_attributes_fromstring(tmp, &attr)) {
            return false;
        }
        sy->gc.attr |= attr;
    }
    return true;
}

static bool style_is_delimiter(char c) {
    return c == ' ' || c == ',' || c == '\n';
}

STATUS enum status sessions_style_parse(struct sessions_style *sy, const struct sessions_grid_cell *base, str in,
                                        struct error *err) {
    if (in.len == 0) {
        return status_ok;
    }
    struct sessions_style saved = *sy;
    size_t i = 0;
    while (i < in.len) {
        if (style_is_delimiter(in.ptr[i])) {
            i++;
            continue;
        }
        size_t start = i;
        while (i < in.len && !style_is_delimiter(in.ptr[i])) {
            i++;
        }
        str tmp = str_slice(in, start, i - start);
        if (tmp.len > 255) {
            *sy = saved;
            error_set(err, "style word too long: %.32s...", tmp.ptr);
            return status_failed;
        }
        if (!style_parse_word(sy, base, tmp)) {
            *sy = saved;
            error_set(err, "invalid style: %.*s", (int)tmp.len, tmp.ptr);
            return status_failed;
        }
    }
    return status_ok;
}

bool sessions_style_parses(str in) {
    struct sessions_style sy = sessions_style_from_cell(&sessions_grid_default_cell);
    struct error err;
    return sessions_style_parse(&sy, &sessions_grid_default_cell, in, &err) == status_ok;
}

// Starts the next part: a comma after the first.
static void style_part(struct buf *out, bool *first) {
    if (!*first) {
        buf_put_byte(out, ',');
    }
    *first = false;
}

void sessions_style_tostring(const struct sessions_style *sy, struct buf *out) {
    bool first = true;
    if (sy->list != SESSIONS_STYLE_LIST_OFF) {
        const char *t = "";
        switch (sy->list) {
        case SESSIONS_STYLE_LIST_ON:
            t = "on";
            break;
        case SESSIONS_STYLE_LIST_FOCUS:
            t = "focus";
            break;
        case SESSIONS_STYLE_LIST_LEFT_MARKER:
            t = "left-marker";
            break;
        case SESSIONS_STYLE_LIST_RIGHT_MARKER:
            t = "right-marker";
            break;
        case SESSIONS_STYLE_LIST_COLLAPSE:
            t = "collapse";
            break;
        case SESSIONS_STYLE_LIST_FOCUS_ONLY:
            t = "focus-only";
            break;
        case SESSIONS_STYLE_LIST_OFF:
            break;
        }
        style_part(out, &first);
        buf_format(out, "list=%s", t);
    }
    if (sy->range_type != SESSIONS_STYLE_RANGE_NONE) {
        style_part(out, &first);
        buf_put(out, STR("range="));
        switch (sy->range_type) {
        case SESSIONS_STYLE_RANGE_LEFT:
            buf_put(out, STR("left"));
            break;
        case SESSIONS_STYLE_RANGE_RIGHT:
            buf_put(out, STR("right"));
            break;
        case SESSIONS_STYLE_RANGE_PANE:
            buf_format(out, "pane|%%%u", (unsigned)sy->range_argument);
            break;
        case SESSIONS_STYLE_RANGE_WINDOW:
            buf_format(out, "window|%u", (unsigned)sy->range_argument);
            break;
        case SESSIONS_STYLE_RANGE_SESSION:
            buf_format(out, "session|$%u", (unsigned)sy->range_argument);
            break;
        case SESSIONS_STYLE_RANGE_USER:
            buf_put(out, STR("user|"));
            buf_put(out, (str){sy->range_string, sy->range_string_len});
            break;
        case SESSIONS_STYLE_RANGE_NONE:
            break;
        }
    }
    if (sy->align != SESSIONS_STYLE_ALIGN_DEFAULT) {
        const char *t = "";
        switch (sy->align) {
        case SESSIONS_STYLE_ALIGN_LEFT:
            t = "left";
            break;
        case SESSIONS_STYLE_ALIGN_CENTRE:
            t = "centre";
            break;
        case SESSIONS_STYLE_ALIGN_RIGHT:
            t = "right";
            break;
        case SESSIONS_STYLE_ALIGN_ABSOLUTE_CENTRE:
            t = "absolute-centre";
            break;
        case SESSIONS_STYLE_ALIGN_DEFAULT:
            break;
        }
        style_part(out, &first);
        buf_format(out, "align=%s", t);
    }
    if (sy->default_type != SESSIONS_STYLE_DEFAULT_BASE) {
        str t = STR("set-default");
        switch (sy->default_type) {
        case SESSIONS_STYLE_DEFAULT_PUSH:
            t = STR("push-default");
            break;
        case SESSIONS_STYLE_DEFAULT_POP:
            t = STR("pop-default");
            break;
        case SESSIONS_STYLE_DEFAULT_SET:
        case SESSIONS_STYLE_DEFAULT_BASE:
            break;
        }
        style_part(out, &first);
        buf_put(out, t);
    }
    if (sy->fill != 8) {
        style_part(out, &first);
        buf_put(out, STR("fill="));
        sessions_colour_tostring(out, sy->fill);
    }
    if (sy->gc.fg != 8) {
        style_part(out, &first);
        buf_put(out, STR("fg="));
        sessions_colour_tostring(out, sy->gc.fg);
    }
    if (sy->gc.bg != 8) {
        style_part(out, &first);
        buf_put(out, STR("bg="));
        sessions_colour_tostring(out, sy->gc.bg);
    }
    if (sy->gc.us != 8) {
        style_part(out, &first);
        buf_put(out, STR("us="));
        sessions_colour_tostring(out, sy->gc.us);
    }
    if (sy->gc.attr != 0) {
        style_part(out, &first);
        sessions_attributes_tostring(out, sy->gc.attr);
    }
    if (sy->width >= 0) {
        style_part(out, &first);
        buf_format(out, "width=%d", (int)sy->width);
    }
    if (sy->pad >= 0) {
        style_part(out, &first);
        buf_format(out, "pad=%d", (int)sy->pad);
    }
    if (first) {
        buf_put(out, STR("default"));
    }
}

void sessions_style_add(struct sessions_grid_cell *gc, const struct sessions_style *sy) {
    struct sessions_style def;
    if (sy == nullptr) {
        def = sessions_style_default();
        sy = &def;
    }
    if (sy->gc.fg != 8) {
        gc->fg = sy->gc.fg;
    }
    if (sy->gc.bg != 8) {
        gc->bg = sy->gc.bg;
    }
    if (sy->gc.us != 8) {
        gc->us = sy->gc.us;
    }
    gc->attr |= sy->gc.attr;
}

void sessions_style_apply(struct sessions_grid_cell *gc, const struct sessions_style *sy) {
    *gc = sessions_grid_default_cell;
    sessions_style_add(gc, sy);
}

struct sessions_style sessions_style_scrollbar(const struct sessions_style *sy) {
    struct sessions_style sb;
    if (sy == nullptr) {
        sb = sessions_style_from_cell(&sessions_grid_default_cell);
        sb.width = SESSIONS_PANE_SCROLLBARS_DEFAULT_WIDTH;
        sb.pad = SESSIONS_PANE_SCROLLBARS_DEFAULT_PADDING;
    } else {
        sb = *sy;
        if (sb.width < 1) {
            sb.width = SESSIONS_PANE_SCROLLBARS_DEFAULT_WIDTH;
        }
        if (sb.pad < 0) {
            sb.pad = SESSIONS_PANE_SCROLLBARS_DEFAULT_PADDING;
        }
    }
    sb.gc.data = sessions_utf8_one(SESSIONS_PANE_SCROLLBARS_CHARACTER);
    return sb;
}
