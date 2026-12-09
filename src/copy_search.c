// Copy mode's searching (window-copy.c's search functions; the Rust's ui/copy/search.rs): text or a
// regular expression, up or down through the backing across wrapped lines, jumping to the next
// match and marking every match on the view.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include "pcre2_world.h"

// --- The search string ---------------------------------------------------------------------------

// The characters screen_write_nputs would write for s: a character of each UTF-8 sequence, tabs
// and printable ASCII as themselves, other control characters left out.
static void copy_string_cells(str s, struct sessions_utf8_list *out) {
    size_t i = 0;
    while (i < s.len) {
        uint8_t ch = (uint8_t)s.ptr[i];
        struct sessions_utf8_data ud = {0};
        if (ch > 0x7f && sessions_utf8_open(&ud, ch) == SESSIONS_UTF8_MORE) {
            i++;
            size_t left = s.len - i;
            if (left < (size_t)ud.size - 1) {
                break;
            }
            enum sessions_utf8_state more;
            for (;;) {
                more = sessions_utf8_append(&ud, (uint8_t)s.ptr[i]);
                if (more != SESSIONS_UTF8_MORE) {
                    break;
                }
                i++;
            }
            i++;
            if (more == SESSIONS_UTF8_DONE) {
                sessions_utf8_list_push(out, &ud);
            }
        } else {
            if (ch == '\t' || (ch > 0x1f && ch < 0x7f)) {
                struct sessions_utf8_data one = sessions_utf8_one(ch);
                sessions_utf8_list_push(out, &one);
            }
            i++;
        }
    }
}

bool sessions_copy_search_grid(struct allocator *a, str s, struct sessions_grid *gd) {
    struct sessions_utf8_list chars;
    sessions_utf8_list_init(&chars, a);
    copy_string_cells(s, &chars);
    uint32_t width = 0;
    for (size_t i = 0; i < chars.len; i++) {
        width += chars.items[i].width;
    }
    if (width == 0) {
        sessions_utf8_list_drop(&chars);
        return false;
    }
    sessions_grid_init(gd, a, width, 1, 0);
    uint32_t x = 0;
    for (size_t i = 0; i < chars.len; i++) {
        const struct sessions_utf8_data *ud = &chars.items[i];
        if (ud->width == 0) {
            continue;
        }
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.data = *ud;
        sessions_grid_set_cell(gd, x, 0, &gc);
        for (uint32_t j = 1; j < ud->width; j++) {
            sessions_grid_set_padding(gd, x + j, 0);
        }
        x += ud->width;
    }
    sessions_utf8_list_drop(&chars);
    return true;
}

// Whether a string has no upper case ASCII, so the search ignores case (window_copy_is_lowercase).
static bool copy_is_lowercase(str s) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] >= 'A' && s.ptr[i] <= 'Z') {
            return false;
        }
    }
    return true;
}

// --- Regular expressions -------------------------------------------------------------------------

// A compiled search pattern and what matching it needs, all from one general context.
struct copy_regex {
    pcre2_general_context *gc;
    pcre2_compile_context *cc;
    pcre2_code *code;
    pcre2_match_data *md;
};

// Compiles a search's regular expression (regcomp with REG_EXTENDED, REG_ICASE for cis); false if
// it doesn't, with nothing to free.
static bool copy_regex_compile(struct allocator *a, str pattern, bool cis, struct copy_regex *re) {
    re->gc = pcre2_world_context(a);
    re->cc = pcre2_compile_context_create(re->gc);
    int errcode;
    PCRE2_SIZE erroff;
    uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | (cis ? PCRE2_CASELESS : 0);
    re->code = pcre2_compile((PCRE2_SPTR)pattern.ptr, pattern.len, options, &errcode, &erroff, re->cc);
    if (re->code == nullptr) {
        pcre2_compile_context_free(re->cc);
        pcre2_general_context_free(re->gc);
        return false;
    }
    re->md = pcre2_match_data_create_from_pattern(re->code, re->gc);
    return true;
}

static void copy_regex_free(struct copy_regex *re) {
    pcre2_match_data_free(re->md);
    pcre2_code_free(re->code);
    pcre2_compile_context_free(re->cc);
    pcre2_general_context_free(re->gc);
}

// One match of re in hay (regexec with one regmatch): its start and end. notbol is REG_NOTBOL: the
// start of hay is not the start of a line, so `^` can't match there.
static bool copy_regex_exec(const struct copy_regex *re, str hay, bool notbol, size_t *so, size_t *eo) {
    PCRE2_SPTR subject = (PCRE2_SPTR)(hay.ptr != nullptr ? hay.ptr : "");
    int rc = pcre2_match(re->code, subject, hay.len, 0, notbol ? PCRE2_NOTBOL : 0, re->md, nullptr);
    if (rc < 0) {
        return false;
    }
    const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
    *so = ov[0];
    *eo = ov[1];
    return true;
}

// The search grid's text compiled (with stringify).
static bool copy_regex_of(struct allocator *a, const struct sessions_grid *sgd, bool cis, struct copy_regex *re) {
    struct buf sbuf;
    buf_init(&sbuf, a);
    sessions_copy_stringify(sgd, 0, 0, sgd->sx, &sbuf);
    bool ok = copy_regex_compile(a, buf_str(&sbuf), cis, re);
    buf_drop(&sbuf);
    return ok;
}

// --- Matching text -------------------------------------------------------------------------------

static bool copy_line_wrapped(const struct sessions_grid *gd, uint32_t py) {
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, py);
    return gl != nullptr && (gl->flags & SESSIONS_GRID_LINE_WRAPPED) != 0;
}

static uint8_t copy_ascii_lower(uint8_t b) {
    return b >= 'A' && b <= 'Z' ? (uint8_t)(b + ('a' - 'A')) : b;
}

// Whether a cell of gd is the search string's cell spx (window_copy_search_compare): a tab in the
// string matches a tab cell; case is ignored for ASCII with cis.
static bool copy_search_compare(const struct sessions_grid *gd, uint32_t px, uint32_t py,
                                const struct sessions_grid *sgd, uint32_t spx, bool cis) {
    struct sessions_grid_cell gc;
    struct sessions_grid_cell sgc;
    sessions_grid_get_cell(gd, px, py, &gc);
    sessions_grid_get_cell(sgd, spx, 0, &sgc);
    const struct sessions_utf8_data *ud = &gc.data;
    const struct sessions_utf8_data *sud = &sgc.data;
    if (sud->data[0] == '\t' && sud->size == 1 && (gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
        return true;
    }
    if (ud->size != sud->size || ud->width != sud->width) {
        return false;
    }
    if (cis && ud->size == 1) {
        return copy_ascii_lower(ud->data[0]) == sud->data[0];
    }
    for (size_t i = 0; i < ud->size; i++) {
        if (ud->data[i] != sud->data[i]) {
            return false;
        }
    }
    return true;
}

// Whether sgd matches line py starting at column ax, reading on into the lines it wraps into.
static bool copy_search_at(const struct sessions_grid *gd, const struct sessions_grid *sgd, uint32_t py, uint32_t ax,
                           bool cis) {
    uint32_t endline = gd->hsize + gd->sy - 1;
    uint32_t padding = 0;
    uint32_t bx = 0;
    while (bx < sgd->sx) {
        uint32_t px = ax + bx + padding;
        uint32_t pywrap = py;
        // Into the wrapped line.
        while (px >= gd->sx && pywrap < endline) {
            if (!copy_line_wrapped(gd, pywrap)) {
                break;
            }
            px -= gd->sx;
            pywrap++;
        }
        // Off the end of the grid.
        if (px - padding >= gd->sx) {
            break;
        }
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, px, pywrap, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
            padding += gc.data.width - 1u;
        }
        if (!copy_search_compare(gd, px, pywrap, sgd, bx, cis)) {
            break;
        }
        bx++;
    }
    return bx == sgd->sx;
}

// The first match of sgd on line py starting from a column in first..last (window_copy_search_lr).
static bool copy_search_lr(const struct sessions_grid *gd, const struct sessions_grid *sgd, uint32_t py,
                           uint32_t first, uint32_t last, bool cis, uint32_t *ppx) {
    for (uint32_t ax = first; ax < last; ax++) {
        if (copy_search_at(gd, sgd, py, ax, cis)) {
            *ppx = ax;
            return true;
        }
    }
    return false;
}

// The last match starting from a column in first..last (window_copy_search_rl).
static bool copy_search_rl(const struct sessions_grid *gd, const struct sessions_grid *sgd, uint32_t py,
                           uint32_t first, uint32_t last, bool cis, uint32_t *ppx) {
    for (uint32_t ax = last; ax > first; ax--) {
        if (copy_search_at(gd, sgd, py, ax - 1, cis)) {
            *ppx = ax - 1;
            return true;
        }
    }
    return false;
}

// A cell's text for matching (window_copy_cellstring): a space past the line's cells, nothing for
// padding, a tab for a tab.
struct copy_cellstr {
    uint8_t data[SESSIONS_UTF8_SIZE];
    size_t len;
};

static struct copy_cellstr copy_cellstring(const struct sessions_grid_line *gl, uint32_t px) {
    struct copy_cellstr out = {0};
    if (px >= gl->cellsize) {
        out.data[0] = ' ';
        out.len = 1;
        return out;
    }
    struct sessions_grid_cell gc;
    sessions_grid_line_get_cell(gl, px, &gc);
    if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        return out;
    }
    if ((gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
        out.data[0] = '\t';
        out.len = 1;
        return out;
    }
    for (size_t i = 0; i < gc.data.size; i++) {
        out.data[i] = gc.data.data[i];
    }
    out.len = gc.data.size;
    return out;
}

void sessions_copy_stringify(const struct sessions_grid *gd, uint32_t py, uint32_t first, uint32_t last,
                             struct buf *out) {
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, py);
    if (gl == nullptr) {
        return;
    }
    for (uint32_t ax = first; ax < last; ax++) {
        struct copy_cellstr cs = copy_cellstring(gl, ax);
        buf_put(out, (str){.ptr = (const char *)cs.data, .len = cs.len});
    }
}

// The cell where s starts, counting ncells cells from (px, py) on through the lines they wrap into:
// the first from which the cells' text runs on as s does; one past the end if none
// (window_copy_cstrtocellpos).
static void copy_cstrtocellpos(struct allocator *a, const struct sessions_grid *gd, uint32_t ncells, uint32_t *px,
                               uint32_t *py, str s) {
    uint32_t x = *px;
    uint32_t pywrap = *py;
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, pywrap);
    if (gl == nullptr) {
        return;
    }
    // A cell never filled (past the grid's end) is nothing.
    struct copy_cellstr *cells = ALLOC_ZEROED(a, struct copy_cellstr, ncells == 0 ? 1 : ncells);
    for (uint32_t n = 0; n < ncells; n++) {
        cells[n] = copy_cellstring(gl, x);
        x++;
        if (x == gd->sx) {
            x = 0;
            pywrap++;
            gl = sessions_grid_peek_line(gd, pywrap);
            if (gl == nullptr) {
                break;
            }
        }
    }

    // The starting cell.
    size_t len = s.len;
    uint32_t cell = 0;
    for (; cell < ncells; cell++) {
        uint32_t ccell = cell;
        size_t pos = 0;
        bool matched = true;
        for (; ccell < ncells; ccell++) {
            if (pos >= len) {
                matched = false;
                break;
            }
            const struct copy_cellstr *d = &cells[ccell];
            if (d->len == 1) {
                if ((uint8_t)s.ptr[pos] != d->data[0]) {
                    matched = false;
                    break;
                }
                pos++;
            } else {
                size_t dlen = d->len < len - pos ? d->len : len - pos;
                bool same = true;
                for (size_t i = 0; i < dlen; i++) {
                    if ((uint8_t)s.ptr[pos + i] != d->data[i]) {
                        same = false;
                        break;
                    }
                }
                if (!same) {
                    matched = false;
                    break;
                }
                pos += dlen;
            }
        }
        if (matched) {
            break;
        }
    }
    ALLOC_DROP(a, cells, ncells == 0 ? 1 : ncells);

    // One past the end if not found.
    x = *px + cell;
    uint32_t y = *py;
    while (x >= gd->sx) {
        x -= gd->sx;
        y++;
    }
    *px = x;
    *py = y;
}

// Line py from first and the lines it wraps into, as text, and how many cells that is.
static uint32_t copy_wrapped_text(const struct sessions_grid *gd, uint32_t py, uint32_t first, struct buf *out) {
    sessions_copy_stringify(gd, py, first, gd->sx, out);
    uint32_t len = gd->sx - first;
    uint32_t endline = gd->hsize + gd->sy - 1;
    uint32_t pywrap = py;
    while (pywrap <= endline && len < SESSIONS_COPY_SEARCH_MAX_LINE) {
        if (!copy_line_wrapped(gd, pywrap)) {
            break;
        }
        pywrap++;
        sessions_copy_stringify(gd, pywrap, 0, gd->sx, out);
        len += gd->sx;
    }
    return len;
}

static str copy_str_from(str s, size_t at) {
    return (str){.ptr = &s.ptr[at], .len = s.len - at};
}

// The first match of re on line py starting in first..last: its column and width in cells
// (window_copy_search_lr_regex).
static bool copy_search_lr_regex(struct allocator *a, const struct sessions_grid *gd, uint32_t py, uint32_t first,
                                 uint32_t last, const struct copy_regex *re, uint32_t *ppx, uint32_t *psx) {
    // The last match may have ended a line.
    if (first >= last) {
        return false;
    }
    struct buf b;
    buf_init(&b, a);
    uint32_t len = copy_wrapped_text(gd, py, first, &b);
    str text = buf_str(&b);
    size_t so;
    size_t eo;
    bool found = false;
    if (copy_regex_exec(re, text, first != 0, &so, &eo) && so != eo) {
        uint32_t foundx = first;
        uint32_t foundy = py;
        copy_cstrtocellpos(a, gd, len, &foundx, &foundy, copy_str_from(text, so));
        if (foundy == py && foundx < last) {
            *ppx = foundx;
            len -= foundx - first;
            copy_cstrtocellpos(a, gd, len, &foundx, &foundy, copy_str_from(text, eo));
            uint32_t sx = foundx;
            while (foundy > py) {
                sx += gd->sx;
                foundy--;
            }
            *psx = sx - *ppx;
            found = true;
        }
    }
    buf_drop(&b);
    return found;
}

// The last match in a range (window_copy_last_regex): each match in turn until one starts past
// last or on a later line.
static bool copy_last_regex(struct allocator *a, const struct sessions_grid *gd, uint32_t py, uint32_t first,
                            uint32_t last, uint32_t len, str text, const struct copy_regex *re, bool notbol,
                            uint32_t *ppx, uint32_t *psx) {
    uint32_t foundx = first;
    uint32_t foundy = py;
    uint32_t oldx = first;
    size_t px = 0;
    uint32_t savepx = 0;
    uint32_t savesx = 0;
    size_t so;
    size_t eo;
    while (copy_regex_exec(re, copy_str_from(text, px), notbol, &so, &eo)) {
        if (so == eo) {
            break;
        }
        copy_cstrtocellpos(a, gd, len, &foundx, &foundy, copy_str_from(text, px + so));
        if (foundy > py || foundx >= last) {
            break;
        }
        len -= foundx - oldx;
        savepx = foundx;
        copy_cstrtocellpos(a, gd, len, &foundx, &foundy, copy_str_from(text, px + eo));
        if (foundy > py || foundx >= last) {
            uint32_t sx = foundx;
            while (foundy > py) {
                sx += gd->sx;
                foundy--;
            }
            *ppx = savepx;
            *psx = sx - savepx;
            return true;
        }
        savesx = foundx - savepx;
        len -= savesx;
        oldx = foundx;
        px += eo;
    }
    if (savesx > 0) {
        *ppx = savepx;
        *psx = savesx;
        return true;
    }
    return false;
}

// The last match of re on line py starting in first..last (window_copy_search_rl_regex).
static bool copy_search_rl_regex(struct allocator *a, const struct sessions_grid *gd, uint32_t py, uint32_t first,
                                 uint32_t last, const struct copy_regex *re, uint32_t *ppx, uint32_t *psx) {
    struct buf b;
    buf_init(&b, a);
    uint32_t len = copy_wrapped_text(gd, py, first, &b);
    bool found = copy_last_regex(a, gd, py, first, last, len, buf_str(&b), re, first != 0, ppx, psx);
    buf_drop(&b);
    return found;
}

// A backward match at the start of a line that a wrapped line above runs into: the longest match
// ending at the same place, from the lines above (window_copy_search_back_overlap).
static void copy_search_back_overlap(struct allocator *a, const struct sessions_grid *gd, const struct copy_regex *re,
                                     uint32_t *ppx, const uint32_t *psx, uint32_t *ppy, uint32_t endline) {
    uint32_t oldendx = *ppx + *psx;
    uint32_t oldendy = *ppy - 1;
    while (oldendx > gd->sx - 1) {
        oldendx -= gd->sx;
        oldendy++;
    }
    uint32_t endx = oldendx;
    uint32_t endy = oldendy;
    uint32_t px = *ppx;
    uint32_t py = *ppy;
    bool found = true;
    while (found && px == 0 && py - 1 > endline && py >= 2 && copy_line_wrapped(gd, py - 2) && endx == oldendx &&
           endy == oldendy) {
        py--;
        uint32_t sx;
        if (copy_search_rl_regex(a, gd, py - 1, 0, gd->sx, re, &px, &sx)) {
            endx = px + sx;
            endy = py - 1;
            while (endx > gd->sx - 1) {
                endx -= gd->sx;
                endy++;
            }
            if (endx == oldendx && endy == oldendy) {
                *ppx = px;
                *ppy = py;
            }
        } else {
            found = false;
        }
    }
}

// --- Searching the backing -----------------------------------------------------------------------

// Searches for sgd (or its text as a regular expression) from (fx, fy) to endline, down if down,
// wrapping round once with wrap; jumps to the match (window_copy_search_jump).
static bool copy_search_jump(struct sessions_copy_mode *c, const struct sessions_grid *sgd, uint32_t fx, uint32_t fy,
                             uint32_t endline, bool cis, bool wrap, bool down, bool regex) {
    const struct sessions_grid *gd = &c->backing.grid;
    struct copy_regex re;
    if (regex && !copy_regex_of(c->a, sgd, cis, &re)) {
        return false;
    }

    bool found = false;
    uint32_t px = 0;
    uint32_t py = 0;
    if (down) {
        for (uint32_t i = fy; i <= endline; i++) {
            uint32_t sx;
            bool r = regex ? copy_search_lr_regex(c->a, gd, i, fx, gd->sx, &re, &px, &sx)
                           : copy_search_lr(gd, sgd, i, fx, gd->sx, cis, &px);
            if (r) {
                found = true;
                py = i;
                break;
            }
            fx = 0;
        }
    } else {
        uint32_t i = fy + 1;
        while (endline < i) {
            bool r;
            if (regex) {
                uint32_t sx;
                r = copy_search_rl_regex(c->a, gd, i - 1, 0, fx + 1, &re, &px, &sx);
                if (r) {
                    copy_search_back_overlap(c->a, gd, &re, &px, &sx, &i, endline);
                }
            } else {
                r = copy_search_rl(gd, sgd, i - 1, 0, fx + 1, cis, &px);
            }
            if (r) {
                found = true;
                py = i - 1;
                break;
            }
            fx = gd->sx - 1;
            i--;
        }
    }
    if (regex) {
        copy_regex_free(&re);
    }

    if (found) {
        sessions_copy_scroll_to(c, px, py, true);
        return true;
    }
    if (wrap) {
        return copy_search_jump(c, sgd, down ? 0 : gd->sx - 1, down ? 0 : gd->hsize + gd->sy - 1, fy, cis, false,
                                down, regex);
    }
    return false;
}

// One position left of (fx, fy) in the backing, back to the end of the grid at its start with
// wrapflag (window_copy_move_left).
static void copy_move_left(const struct sessions_copy_mode *c, uint32_t *fx, uint32_t *fy, bool wrapflag) {
    const struct sessions_grid *s = &c->backing.grid;
    if (*fx == 0) {
        if (*fy == 0) {
            if (wrapflag) {
                *fx = s->sx - 1;
                *fy = s->hsize + s->sy - 1;
            }
            return;
        }
        *fx = s->sx - 1;
        *fy -= 1;
    } else {
        *fx -= 1;
    }
}

// One position right (window_copy_move_right).
static void copy_move_right(const struct sessions_copy_mode *c, uint32_t *fx, uint32_t *fy, bool wrapflag) {
    const struct sessions_grid *s = &c->backing.grid;
    if (*fx == s->sx - 1) {
        if (*fy == s->hsize + s->sy - 1) {
            if (wrapflag) {
                *fx = 0;
                *fy = 0;
            }
            return;
        }
        *fx = 0;
        *fy += 1;
    } else {
        *fx += 1;
    }
}

// Past the match (fx, fy) is in (window_copy_move_after_search_mark).
static void copy_move_after_search_mark(const struct sessions_copy_mode *c, uint32_t *fx, uint32_t *fy,
                                        bool wrapflag) {
    if (c->searchmark == nullptr) {
        return;
    }
    const struct sessions_grid *s = &c->backing.grid;
    size_t start;
    if (!sessions_copy_search_mark_at(c, *fx, *fy, &start) || c->searchmark[start] == 0) {
        return;
    }
    size_t at;
    while (sessions_copy_search_mark_at(c, *fx, *fy, &at)) {
        if (c->searchmark[at] != c->searchmark[start]) {
            break;
        }
        // Not wrapping and at the end of the grid.
        if (!wrapflag && *fx == s->sx - 1 && *fy == s->hsize + s->sy - 1) {
            break;
        }
        copy_move_right(c, fx, fy, wrapflag);
    }
}

static bool copy_has_regex_char(str s) {
    str special = STR("^$*+()?[].\\");
    for (size_t i = 0; i < s.len; i++) {
        if (str_find(special, str_slice(s, i, 1)) < special.len) {
            return true;
        }
    }
    return false;
}

// Searches for the search string, down if down (window_copy_search): jumps to the next match,
// marks every match on the view, and leaves the cursor at the match's start (vi, or up) or just
// after it (emacs, down). A regular expression with none of its special characters is searched as
// text.
static bool copy_search(struct sessions_copy_mode *c, bool down, bool regex) {
    if (!c->has_searchstr) {
        return false;
    }
    str s = buf_str(&c->searchstr);
    if (regex && !copy_has_regex_char(s)) {
        regex = false;
    }
    c->searchdirection = down;
    if (c->timeout) {
        return false;
    }

    bool visible_only;
    if (c->searchall || !c->has_pane_search || c->pane_search_regex != regex) {
        c->searchall = false;
        visible_only = false;
    } else {
        visible_only = str_eq(buf_str(&c->pane_search), s);
    }
    if (!visible_only && c->searchmark != nullptr) {
        sessions_copy_clear_marks(c);
    }
    buf_clear(&c->pane_search);
    buf_put(&c->pane_search, s);
    c->has_pane_search = true;
    c->pane_search_regex = regex;

    uint32_t fx = c->cx;
    uint32_t fy = sessions_copy_hsize(c) - c->oy + c->cy;

    struct sessions_grid ss;
    if (!sessions_copy_search_grid(c->a, s, &ss)) {
        return false;
    }
    bool wrapflag = c->wrap_search;
    bool cis = copy_is_lowercase(s);
    enum sessions_mode_keys keys = c->keys;

    uint32_t endline;
    if (down) {
        // emacs leaves the cursor after the match going down; vi at its start either way, so a vi
        // search down starts after the match the cursor is on.
        if (keys == SESSIONS_MODE_KEYS_VI) {
            if (c->searchmark != nullptr) {
                copy_move_after_search_mark(c, &fx, &fy, wrapflag);
            } else {
                // No marks: after the cursor.
                copy_move_right(c, &fx, &fy, wrapflag);
            }
        }
        endline = c->backing.grid.hsize + c->backing.grid.sy - 1;
    } else {
        copy_move_left(c, &fx, &fy, wrapflag);
        endline = 0;
    }

    bool found = copy_search_jump(c, &ss, fx, fy, endline, cis, wrapflag, down, regex);
    if (found) {
        sessions_copy_search_marks(c, &ss, regex, visible_only);
        fx = c->cx;
        fy = sessions_copy_hsize(c) - c->oy + c->cy;

        // Down: if the cursor isn't at the match's start, search again.
        size_t at;
        if (down && c->searchmark != nullptr && sessions_copy_search_mark_at(c, fx, fy, &at) && at > 0 &&
            c->searchmark[at] == c->searchmark[at - 1]) {
            copy_move_after_search_mark(c, &fx, &fy, wrapflag);
            copy_search_jump(c, &ss, fx, fy, endline, cis, wrapflag, down, regex);
            fx = c->cx;
            fy = sessions_copy_hsize(c) - c->oy + c->cy;
        }

        size_t start;
        if (down) {
            // emacs: just after the match.
            if (keys == SESSIONS_MODE_KEYS_EMACS) {
                copy_move_after_search_mark(c, &fx, &fy, wrapflag);
                c->cx = fx;
                c->cy = fy - sessions_copy_hsize(c) + c->oy;
            }
        } else if (sessions_copy_search_mark_at(c, fx, fy, &start)) {
            // Up: at the match's start.
            while (sessions_copy_search_mark_at(c, fx, fy, &at)) {
                bool same = c->searchmark != nullptr && c->searchmark[at] == c->searchmark[start];
                if (!same) {
                    break;
                }
                c->cx = fx;
                c->cy = fy - sessions_copy_hsize(c) + c->oy;
                if (at == 0) {
                    break;
                }
                copy_move_left(c, &fx, &fy, false);
            }
        }
    }
    sessions_grid_drop(&ss);
    c->dirty = true;
    return found;
}

bool sessions_copy_search_up(struct sessions_copy_mode *c, bool regex) {
    return copy_search(c, false, regex);
}

bool sessions_copy_search_down(struct sessions_copy_mode *c, bool regex) {
    return copy_search(c, true, regex);
}

// --- Marks ---------------------------------------------------------------------------------------

// The lines the view shows, from the start of the wrapped line at its top
// (window_copy_visible_lines).
static void copy_visible_lines(const struct sessions_copy_mode *c, uint32_t *start, uint32_t *end) {
    const struct sessions_grid *gd = &c->backing.grid;
    uint32_t s = gd->hsize - c->oy;
    while (s > 0 && copy_line_wrapped(gd, s - 1)) {
        s--;
    }
    *start = s;
    *end = gd->hsize - c->oy + gd->sy;
}

bool sessions_copy_search_mark_at(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, size_t *at) {
    const struct sessions_grid *gd = &c->backing.grid;
    uint32_t top = gd->hsize - c->oy;
    if (py < top || py > top + gd->sy - 1) {
        return false;
    }
    *at = ((size_t)(py - top) * gd->sx) + px;
    return true;
}

// A width cut to what fits in the marks from b.
static uint32_t copy_clip(const struct sessions_copy_mode *c, uint32_t width, uint32_t b) {
    uint32_t cells = c->backing.grid.sx * c->backing.grid.sy;
    return b + width > cells ? cells - b : width;
}

// Marks a match of width cells at (px, py) with the next match number; returns how far it reaches
// (window_copy_search_mark_match).
static uint32_t copy_search_mark_match(struct sessions_copy_mode *c, uint32_t px, uint32_t py, uint32_t width,
                                       bool regex) {
    uint32_t w = width;
    size_t at;
    if (!sessions_copy_search_mark_at(c, px, py, &at)) {
        return w;
    }
    uint32_t b = (uint32_t)at;
    w = copy_clip(c, width, b);
    for (uint32_t i = b; i < b + w; i++) {
        if (!regex) {
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(&c->backing.grid, px + (i - b), py, &gc);
            if ((gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
                w += gc.data.width - 1u;
            }
            w = copy_clip(c, w, b);
        }
        if (c->searchmark != nullptr && c->searchmark[i] == 0) {
            c->searchmark[i] = c->searchgen;
        }
    }
    c->searchgen = c->searchgen == UINT8_MAX ? 1 : (uint8_t)(c->searchgen + 1);
    return w;
}

// Fresh marks, all 0, for the view's cells.
static void copy_new_marks(struct sessions_copy_mode *c) {
    if (c->searchmark != nullptr) {
        ALLOC_DROP(c->a, c->searchmark, c->nsearchmark);
    }
    c->nsearchmark = (size_t)c->backing.grid.sx * c->backing.grid.sy;
    c->searchmark = ALLOC_ZEROED(c->a, uint8_t, c->nsearchmark == 0 ? 1 : c->nsearchmark);
    if (c->nsearchmark == 0) {
        c->nsearchmark = 1;
    }
}

bool sessions_copy_search_marks(struct sessions_copy_mode *c, const struct sessions_grid *ssp, bool regex,
                                bool visible_only) {
    if (!c->has_searchstr) {
        return false;
    }
    str searchstr = buf_str(&c->searchstr);
    struct sessions_grid owned;
    bool has_owned = false;
    if (ssp == nullptr) {
        if (!sessions_copy_search_grid(c->a, searchstr, &owned)) {
            sessions_grid_init(&owned, c->a, 0, 1, 0);
        }
        has_owned = true;
        ssp = &owned;
    }
    uint32_t width = ssp->sx;
    bool cis = copy_is_lowercase(searchstr);

    struct copy_regex re;
    if (regex && !copy_regex_of(c->a, ssp, cis, &re)) {
        if (has_owned) {
            sessions_grid_drop(&owned);
        }
        return false;
    }
    uint64_t tstart = platform_timer_ms();

    uint32_t start;
    uint32_t end;
    bool has_stop = false;
    uint64_t stop = 0;
    if (visible_only) {
        copy_visible_lines(c, &start, &end);
    } else {
        start = 0;
        end = c->backing.grid.hsize + c->backing.grid.sy;
        has_stop = true;
        stop = platform_timer_ms() + SESSIONS_COPY_SEARCH_ALL_TIMEOUT_MS;
    }

    const struct sessions_grid *gd = &c->backing.grid;
    uint32_t sx = gd->sx;
    uint32_t nfound = 0;
    bool stopped;
    for (;;) {
        stopped = false;
        copy_new_marks(c);
        c->searchgen = 1;

        for (uint32_t py = start; py < end; py++) {
            uint32_t px = 0;
            for (;;) {
                if (regex) {
                    uint32_t x;
                    uint32_t w;
                    if (!copy_search_lr_regex(c->a, gd, py, px, sx, &re, &x, &w)) {
                        break;
                    }
                    px = x;
                    width = w;
                    struct sessions_grid_cell gc;
                    sessions_grid_get_cell(gd, px + width - 1, py, &gc);
                    if (gc.data.width > 2) {
                        width += gc.data.width - 1u;
                    }
                } else if (!copy_search_lr(gd, ssp, py, px, sx, cis, &px)) {
                    break;
                }
                nfound++;
                px += copy_search_mark_match(c, px, py, width, regex);
            }

            uint64_t t = platform_timer_ms();
            if (t - tstart > SESSIONS_COPY_SEARCH_TIMEOUT_MS) {
                c->timeout = true;
                break;
            }
            if (has_stop && t > stop) {
                stopped = true;
                break;
            }
        }
        if (c->timeout) {
            break;
        }
        if (stopped && has_stop) {
            // Again, the view alone.
            copy_visible_lines(c, &start, &end);
            has_stop = false;
            continue;
        }
        break;
    }
    if (regex) {
        copy_regex_free(&re);
    }
    if (has_owned) {
        sessions_grid_drop(&owned);
    }
    if (c->timeout) {
        sessions_copy_clear_marks(c);
        return true;
    }

    if (!visible_only) {
        if (stopped) {
            if (nfound > 1000) {
                c->searchcount = 1000;
            } else if (nfound > 100) {
                c->searchcount = 100;
            } else if (nfound > 10) {
                c->searchcount = 10;
            } else {
                c->searchcount = -1;
            }
            c->searchmore = true;
        } else {
            c->searchcount = (int32_t)nfound;
            c->searchmore = false;
        }
    }
    return true;
}

void sessions_copy_clear_marks(struct sessions_copy_mode *c) {
    c->searchcount = -1;
    c->searchmore = false;
    if (c->searchmark != nullptr) {
        ALLOC_DROP(c->a, c->searchmark, c->nsearchmark);
        c->searchmark = nullptr;
        c->nsearchmark = 0;
    }
}

void sessions_copy_match_start_end(const struct sessions_copy_mode *c, size_t at, size_t *start, size_t *end) {
    const struct sessions_grid *gd = &c->backing.grid;
    size_t last = ((size_t)gd->sy * gd->sx) - 1;
    const uint8_t *marks = c->searchmark;
    uint8_t mark = marks[at];
    size_t s = at;
    size_t e = at;
    while (s != 0 && marks[s] == mark) {
        s--;
    }
    if (marks[s] != mark) {
        s++;
    }
    while (e != last && marks[e] == mark) {
        e++;
    }
    if (marks[e] != mark) {
        e--;
    }
    *start = s;
    *end = e;
}

bool sessions_copy_match_at_cursor(const struct sessions_copy_mode *c, struct buf *out) {
    if (c->searchmark == nullptr) {
        return false;
    }
    uint32_t cy = sessions_copy_hsize(c) - c->oy + c->cy;
    size_t at;
    if (!sessions_copy_search_mark_at(c, c->cx, cy, &at)) {
        return false;
    }
    if (c->searchmark[at] == 0) {
        // One past the match will do.
        if (at == 0) {
            return false;
        }
        at--;
        if (c->searchmark[at] == 0) {
            return false;
        }
    }
    size_t start;
    size_t end;
    sessions_copy_match_start_end(c, at, &start, &end);

    // Only valid text is marked and wrapping is done, so the cells copy as they are.
    const struct sessions_grid *gd = &c->backing.grid;
    size_t sx = gd->sx;
    size_t before = out->len;
    for (size_t i = start; i <= end; i++) {
        uint32_t py = (uint32_t)(i / sx);
        uint32_t px = (uint32_t)(i - (py * sx));
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, px, gd->hsize + py - c->oy, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
            buf_put_byte(out, '\t');
        } else if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
            buf_put(out, (str){.ptr = (const char *)gc.data.data, .len = gc.data.size});
        }
    }
    return out->len != before;
}
