// Copy mode's searching (window-copy.c's search functions; the Rust's ui/copy/search.rs): text, up or down
// through the backing across wrapped lines, jumping to the next match and marking every match on the view.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"
#include "platform/core.h"

// --- The search string ---------------------------------------------------------------------------

// The characters screen_write_nputs would write for s: a character of each UTF-8 sequence, tabs
// and printable ASCII as themselves, other control characters left out.
static void copy_string_cells(str s, struct vt_utf8_list *out) {
    size_t i = 0;
    while (i < s.len) {
        uint8_t ch = (uint8_t)s.ptr[i];
        struct vt_utf8_data ud = {0};
        if (ch > 0x7f && vt_utf8_open(&ud, ch) == VT_UTF8_MORE) {
            i++;
            size_t left = s.len - i;
            if (left < (size_t)ud.size - 1) {
                break;
            }
            enum vt_utf8_state more;
            for (;;) {
                more = vt_utf8_append(&ud, (uint8_t)s.ptr[i]);
                if (more != VT_UTF8_MORE) {
                    break;
                }
                i++;
            }
            i++;
            if (more == VT_UTF8_DONE) {
                vt_utf8_list_push(out, &ud);
            }
        } else {
            if (ch == '\t' || (ch > 0x1f && ch < 0x7f)) {
                struct vt_utf8_data one = vt_utf8_one(ch);
                vt_utf8_list_push(out, &one);
            }
            i++;
        }
    }
}

bool sessions_copy_search_grid(struct allocator *a, str s, struct vt_grid *gd) {
    struct vt_utf8_list chars;
    vt_utf8_list_init(&chars, a);
    copy_string_cells(s, &chars);
    uint32_t width = 0;
    for (size_t i = 0; i < chars.len; i++) {
        width += chars.items[i].width;
    }
    if (width == 0) {
        vt_utf8_list_drop(&chars);
        return false;
    }
    vt_grid_init(gd, a, width, 1, 0);
    uint32_t x = 0;
    for (size_t i = 0; i < chars.len; i++) {
        const struct vt_utf8_data *ud = &chars.items[i];
        if (ud->width == 0) {
            continue;
        }
        struct vt_grid_cell gc = vt_grid_default_cell;
        gc.data = *ud;
        vt_grid_set_cell(gd, x, 0, &gc);
        for (uint32_t j = 1; j < ud->width; j++) {
            vt_grid_set_padding(gd, x + j, 0);
        }
        x += ud->width;
    }
    vt_utf8_list_drop(&chars);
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

// --- Matching text -------------------------------------------------------------------------------

static bool copy_line_wrapped(const struct vt_grid *gd, uint32_t py) {
    const struct vt_grid_line *gl = vt_grid_peek_line(gd, py);
    return gl != nullptr && (gl->flags & VT_GRID_LINE_WRAPPED) != 0;
}

static uint8_t copy_ascii_lower(uint8_t b) {
    return b >= 'A' && b <= 'Z' ? (uint8_t)(b + ('a' - 'A')) : b;
}

// Whether a cell of gd is the search string's cell spx (window_copy_search_compare): a tab in the
// string matches a tab cell; case is ignored for ASCII with cis.
static bool copy_search_compare(const struct vt_grid *gd, uint32_t px, uint32_t py,
                                const struct vt_grid *sgd, uint32_t spx, bool cis) {
    struct vt_grid_cell gc;
    struct vt_grid_cell sgc;
    vt_grid_get_cell(gd, px, py, &gc);
    vt_grid_get_cell(sgd, spx, 0, &sgc);
    const struct vt_utf8_data *ud = &gc.data;
    const struct vt_utf8_data *sud = &sgc.data;
    if (sud->data[0] == '\t' && sud->size == 1 && (gc.flags & VT_GRID_FLAG_TAB) != 0) {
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
static bool copy_search_at(const struct vt_grid *gd, const struct vt_grid *sgd, uint32_t py, uint32_t ax,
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
        struct vt_grid_cell gc;
        vt_grid_get_cell(gd, px, pywrap, &gc);
        if ((gc.flags & VT_GRID_FLAG_TAB) != 0) {
            padding += gc.data.width - 1u;
        }
        if (!copy_search_compare(gd, px, pywrap, sgd, bx, cis)) {
            break;
        }
        bx++;
    }
    return bx == sgd->sx;
}

// Whether a match may start at column ax of a line: what its first cell alone says, read without
// making a cell of it, so a long history is passed over quickly. A line's end is spaces.
static bool copy_search_may_start(const struct vt_grid_line *gl, uint32_t ax, const struct vt_utf8_data *first,
                                  bool cis) {
    if (first->size == 1 && first->data[0] == '\t') {
        return true;
    }
    if (ax >= gl->cellsize) {
        return first->size == 1 && first->data[0] == ' ';
    }
    const struct vt_grid_cell_entry *gce = &gl->celldata[ax];
    if ((gce->flags & VT_GRID_FLAG_EXTENDED) != 0) {
        return true;
    }
    uint8_t b = cis ? copy_ascii_lower(gce->data[3]) : gce->data[3];
    return first->size == 1 && b == first->data[0];
}

// The first match of sgd on line py starting from a column in first..last (window_copy_search_lr).
static bool copy_search_lr(const struct vt_grid *gd, const struct vt_grid *sgd, uint32_t py,
                           uint32_t first, uint32_t last, bool cis, uint32_t *ppx) {
    const struct vt_grid_line *gl = vt_grid_peek_line(gd, py);
    if (gl == nullptr) {
        return false;
    }
    struct vt_grid_cell start;
    vt_grid_get_cell(sgd, 0, 0, &start);
    for (uint32_t ax = first; ax < last; ax++) {
        if (copy_search_may_start(gl, ax, &start.data, cis) && copy_search_at(gd, sgd, py, ax, cis)) {
            *ppx = ax;
            return true;
        }
    }
    return false;
}

// The last match starting from a column in first..last (window_copy_search_rl).
static bool copy_search_rl(const struct vt_grid *gd, const struct vt_grid *sgd, uint32_t py,
                           uint32_t first, uint32_t last, bool cis, uint32_t *ppx) {
    const struct vt_grid_line *gl = vt_grid_peek_line(gd, py);
    if (gl == nullptr) {
        return false;
    }
    struct vt_grid_cell start;
    vt_grid_get_cell(sgd, 0, 0, &start);
    for (uint32_t ax = last; ax > first; ax--) {
        if (copy_search_may_start(gl, ax - 1, &start.data, cis) && copy_search_at(gd, sgd, py, ax - 1, cis)) {
            *ppx = ax - 1;
            return true;
        }
    }
    return false;
}

// --- Searching the backing -----------------------------------------------------------------------

// Searches for sgd from (fx, fy) to endline, down if down,
// wrapping round once with wrap; jumps to the match (window_copy_search_jump).
static bool copy_search_jump(struct sessions_copy_mode *c, const struct vt_grid *sgd, uint32_t fx, uint32_t fy,
                             uint32_t endline, bool cis, bool wrap, bool down) {
    const struct vt_grid *gd = &c->backing.grid;

    bool found = false;
    uint32_t px = 0;
    uint32_t py = 0;
    if (down) {
        for (uint32_t i = fy; i <= endline; i++) {
            if (copy_search_lr(gd, sgd, i, fx, gd->sx, cis, &px)) {
                found = true;
                py = i;
                break;
            }
            fx = 0;
        }
    } else {
        uint32_t i = fy + 1;
        while (endline < i) {
            if (copy_search_rl(gd, sgd, i - 1, 0, fx + 1, cis, &px)) {
                found = true;
                py = i - 1;
                break;
            }
            fx = gd->sx - 1;
            i--;
        }
    }

    if (found) {
        sessions_copy_scroll_to(c, px, py, true);
        return true;
    }
    if (wrap) {
        return copy_search_jump(c, sgd, down ? 0 : gd->sx - 1, down ? 0 : gd->hsize + gd->sy - 1, fy, cis, false,
                                down);
    }
    return false;
}

// One position left of (fx, fy) in the backing, back to the end of the grid at its start with
// wrapflag (window_copy_move_left).
static void copy_move_left(const struct sessions_copy_mode *c, uint32_t *fx, uint32_t *fy, bool wrapflag) {
    const struct vt_grid *s = &c->backing.grid;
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
    const struct vt_grid *s = &c->backing.grid;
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
    const struct vt_grid *s = &c->backing.grid;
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

// Searches for the search string, down if down (window_copy_search): jumps to the next match,
// marks every match on the view, and leaves the cursor at the match's start (vi, or up) or just
// after it (emacs, down).
static bool copy_search(struct sessions_copy_mode *c, bool down) {
    if (!c->has_searchstr) {
        return false;
    }
    str s = buf_str(&c->searchstr);
    c->searchdirection = down;
    if (c->timeout) {
        return false;
    }

    bool visible_only;
    if (c->searchall || !c->has_pane_search) {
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

    uint32_t fx = c->cx;
    uint32_t fy = sessions_copy_hsize(c) - c->oy + c->cy;

    struct vt_grid ss;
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

    bool found = copy_search_jump(c, &ss, fx, fy, endline, cis, wrapflag, down);
    if (found) {
        sessions_copy_search_marks(c, &ss, visible_only);
        fx = c->cx;
        fy = sessions_copy_hsize(c) - c->oy + c->cy;

        // Down: if the cursor isn't at the match's start, search again.
        size_t at;
        if (down && c->searchmark != nullptr && sessions_copy_search_mark_at(c, fx, fy, &at) && at > 0 &&
            c->searchmark[at] == c->searchmark[at - 1]) {
            copy_move_after_search_mark(c, &fx, &fy, wrapflag);
            copy_search_jump(c, &ss, fx, fy, endline, cis, wrapflag, down);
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
    vt_grid_drop(&ss);
    c->dirty = true;
    return found;
}

bool sessions_copy_search_up(struct sessions_copy_mode *c) {
    bool found = copy_search(c, false);
    c->no_match = !found && !c->timeout;
    return found;
}

bool sessions_copy_search_down(struct sessions_copy_mode *c) {
    bool found = copy_search(c, true);
    c->no_match = !found && !c->timeout;
    return found;
}

// --- Marks ---------------------------------------------------------------------------------------

// The lines the view shows, from the start of the wrapped line at its top
// (window_copy_visible_lines).
static void copy_visible_lines(const struct sessions_copy_mode *c, uint32_t *start, uint32_t *end) {
    const struct vt_grid *gd = &c->backing.grid;
    uint32_t s = gd->hsize - c->oy;
    while (s > 0 && copy_line_wrapped(gd, s - 1)) {
        s--;
    }
    *start = s;
    *end = gd->hsize - c->oy + gd->sy;
}

bool sessions_copy_search_mark_at(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, size_t *at) {
    const struct vt_grid *gd = &c->backing.grid;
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
static uint32_t copy_search_mark_match(struct sessions_copy_mode *c, uint32_t px, uint32_t py, uint32_t width) {
    uint32_t w = width;
    size_t at;
    if (!sessions_copy_search_mark_at(c, px, py, &at)) {
        return w;
    }
    uint32_t b = (uint32_t)at;
    w = copy_clip(c, width, b);
    for (uint32_t i = b; i < b + w; i++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(&c->backing.grid, px + (i - b), py, &gc);
        if ((gc.flags & VT_GRID_FLAG_TAB) != 0) {
            w += gc.data.width - 1u;
        }
        w = copy_clip(c, w, b);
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

bool sessions_copy_search_marks(struct sessions_copy_mode *c, const struct vt_grid *ssp, bool visible_only) {
    if (!c->has_searchstr) {
        return false;
    }
    str searchstr = buf_str(&c->searchstr);
    struct vt_grid owned;
    bool has_owned = false;
    if (ssp == nullptr) {
        if (!sessions_copy_search_grid(c->a, searchstr, &owned)) {
            vt_grid_init(&owned, c->a, 0, 1, 0);
        }
        has_owned = true;
        ssp = &owned;
    }
    uint32_t width = ssp->sx;
    bool cis = copy_is_lowercase(searchstr);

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

    const struct vt_grid *gd = &c->backing.grid;
    uint32_t sx = gd->sx;
    uint32_t nfound = 0;
    bool stopped;
    for (;;) {
        stopped = false;
        copy_new_marks(c);
        c->searchgen = 1;

        for (uint32_t py = start; py < end; py++) {
            uint32_t px = 0;
            while (copy_search_lr(gd, ssp, py, px, sx, cis, &px)) {
                nfound++;
                px += copy_search_mark_match(c, px, py, width);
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
    if (has_owned) {
        vt_grid_drop(&owned);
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
    const struct vt_grid *gd = &c->backing.grid;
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
    const struct vt_grid *gd = &c->backing.grid;
    size_t sx = gd->sx;
    size_t before = out->len;
    for (size_t i = start; i <= end; i++) {
        uint32_t py = (uint32_t)(i / sx);
        uint32_t px = (uint32_t)(i - (py * sx));
        struct vt_grid_cell gc;
        vt_grid_get_cell(gd, px, gd->hsize + py - c->oy, &gc);
        if ((gc.flags & VT_GRID_FLAG_TAB) != 0) {
            buf_put_byte(out, '\t');
        } else if ((gc.flags & VT_GRID_FLAG_PADDING) == 0) {
            buf_put(out, (str){.ptr = (const char *)gc.data.data, .len = gc.data.size});
        }
    }
    return out->len != before;
}
