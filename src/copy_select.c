// Copy mode's selection (window-copy.c's selection functions; the Rust's ui/copy/select.rs): where
// it starts and ends in the backing, how a word or line selection follows the cursor, the text it
// holds, and copying it.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/grid_reader.h"
#include "sessions/input.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/paste.h"
#include "sessions/term.h"

// Where a selection corner is against the view (WINDOW_COPY_REL_POS_*).
enum copy_rel_pos : uint8_t {
    COPY_REL_ABOVE,
    COPY_REL_ON_SCREEN,
    COPY_REL_BELOW,
};

// The end of the selection the cursor drags follows it, a word or line selection growing by words
// or lines and turning round at where it started (window_copy_synchronize_cursor_end).
static void copy_synchronize_cursor_end(struct sessions_copy_mode *c, bool begin, bool no_reset) {
    uint32_t xx = c->cx;
    uint32_t yy = sessions_copy_cursor_line(c);
    switch (c->selflag) {
    case SESSIONS_COPY_SEL_WORD:
        if (!no_reset) {
            begin = false;
            str separators = buf_str(&c->separators);
            if (c->dy > yy || (c->dy == yy && c->dx > xx)) {
                // Right to left; the end goes back.
                sessions_copy_previous_word_pos(c, separators, &xx, &yy);
                begin = true;
                c->endselx = c->endselrx;
                c->endsely = c->endselry;
            } else {
                // Left to right; the start goes back.
                if (xx >= sessions_copy_find_length(c, yy) || !sessions_copy_in_set(c, xx + 1, yy, SESSIONS_WHITESPACE)) {
                    sessions_copy_next_word_end_pos(c, separators, &xx, &yy);
                }
                c->selx = c->selrx;
                c->sely = c->selry;
            }
        }
        break;
    case SESSIONS_COPY_SEL_LINE:
        if (!no_reset) {
            begin = false;
            if (c->dy > yy) {
                // Right to left.
                xx = 0;
                begin = true;
                c->endselx = c->endselrx;
                c->endsely = c->endselry;
            } else {
                // Left to right.
                if (yy < c->endselry) {
                    yy = c->endselry;
                }
                xx = sessions_copy_find_length(c, yy);
                c->selx = c->selrx;
                c->sely = c->selry;
            }
        }
        break;
    case SESSIONS_COPY_SEL_CHAR:
        break;
    }
    if (begin) {
        c->selx = xx;
        c->sely = yy;
    } else {
        c->endselx = xx;
        c->endsely = yy;
    }
}

// window_copy_synchronize_cursor.
static void copy_synchronize_cursor(struct sessions_copy_mode *c, bool no_reset) {
    switch (c->cursordrag) {
    case SESSIONS_COPY_DRAG_ENDSEL:
        copy_synchronize_cursor_end(c, false, no_reset);
        break;
    case SESSIONS_COPY_DRAG_SEL:
        copy_synchronize_cursor_end(c, true, no_reset);
        break;
    case SESSIONS_COPY_DRAG_NONE:
        break;
    }
}

void sessions_copy_start_selection(struct sessions_copy_mode *c) {
    c->selx = c->cx;
    c->sely = sessions_copy_cursor_line(c);
    c->endselx = c->selx;
    c->endsely = c->sely;
    c->cursordrag = SESSIONS_COPY_DRAG_ENDSEL;
    sessions_copy_set_selection(c, true, false);
}

// A corner of the selection on the view: clamped to the view's edge when off it
// (window_copy_adjust_selection).
static enum copy_rel_pos copy_adjust_selection(const struct sessions_copy_mode *c, uint32_t *selx, uint32_t *sely) {
    uint32_t sx = *selx;
    uint32_t sy = *sely;
    uint32_t ty = sessions_copy_hsize(c) - c->oy;
    enum copy_rel_pos relpos;
    if (sy < ty) {
        relpos = COPY_REL_ABOVE;
        if (!c->rectflag) {
            sx = 0;
        }
        sy = 0;
    } else if (sy > ty + sessions_copy_sy(c) - 1) {
        relpos = COPY_REL_BELOW;
        if (!c->rectflag) {
            sx = sessions_copy_sx(c) - 1;
        }
        sy = sessions_copy_sy(c) - 1;
    } else {
        relpos = COPY_REL_ON_SCREEN;
        sy -= ty;
    }
    *selx = sx;
    *sely = sy;
    return relpos;
}

bool sessions_copy_update_selection(struct sessions_copy_mode *c, bool may_redraw, bool no_reset) {
    if (!c->screen.has_sel && c->lineflag == SESSIONS_COPY_LINE_NONE) {
        return false;
    }
    return sessions_copy_set_selection(c, may_redraw, no_reset);
}

bool sessions_copy_set_selection(struct sessions_copy_mode *c, bool may_redraw, bool no_reset) {
    copy_synchronize_cursor(c, no_reset);

    uint32_t sx = c->selx;
    uint32_t sy = c->sely;
    enum copy_rel_pos startrelpos = copy_adjust_selection(c, &sx, &sy);
    uint32_t endsx = c->endselx;
    uint32_t endsy = c->endsely;
    enum copy_rel_pos endrelpos = copy_adjust_selection(c, &endsx, &endsy);

    // Off the view altogether.
    if (startrelpos == endrelpos && startrelpos != COPY_REL_ON_SCREEN) {
        sessions_screen_hide_selection(&c->screen);
        return false;
    }

    // Its cell is copy-mode-selection-style, set when the view draws.
    struct sessions_grid_cell cell = c->screen.has_sel ? c->screen.sel.cell : sessions_grid_default_cell;
    int32_t modekeys = c->modekeys == SESSIONS_MODE_KEYS_VI ? 1 : 0;
    sessions_screen_set_selection(&c->screen, sx, sy, endsx, endsy, c->rectflag, modekeys, &cell);
    if (c->rectflag && may_redraw) {
        c->dirty = true;
    }
    return true;
}

void sessions_copy_clear_selection(struct sessions_copy_mode *c) {
    sessions_screen_clear_selection(&c->screen);
    c->cursordrag = SESSIONS_COPY_DRAG_NONE;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    uint32_t py = sessions_copy_cursor_line(c);
    uint32_t px = sessions_copy_find_length(c, py);
    if (c->cx > px) {
        sessions_copy_update_cursor(c, px, c->cy);
    }
}

void sessions_copy_redraw_selection(struct sessions_copy_mode *c, uint32_t old_y) {
    (void)old_y;
    c->dirty = true;
}

// The text of line sy of the backing from sx to ex, then a newline unless it wraps whole onto the
// next (window_copy_copy_line). Line-drawing characters are written as their Unicode forms.
static void copy_copy_line(const struct sessions_copy_mode *c, struct buf *out, uint32_t sy, uint32_t sx, uint32_t ex) {
    if (sx > ex) {
        return;
    }
    const struct sessions_grid *gd = &c->backing.grid;
    // Wrapped at the edge, and all of it on screen.
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, sy);
    uint32_t cellsize = gl != nullptr ? gl->cellsize : 0;
    bool wrapped = gl != nullptr && (gl->flags & SESSIONS_GRID_LINE_WRAPPED) != 0 && cellsize <= gd->sx;

    // A wrapped line keeps its spaces (its whole length).
    uint32_t xx = wrapped ? cellsize : sessions_copy_find_length(c, sy);
    if (ex > xx) {
        ex = xx;
    }
    if (sx > xx) {
        sx = xx;
    }

    for (uint32_t i = sx; i < ex; i++) {
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, i, sy, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
            continue;
        }
        struct sessions_utf8_data ud = (gc.flags & SESSIONS_GRID_FLAG_TAB) != 0 ? sessions_utf8_one('\t') : gc.data;
        if (ud.size == 1 && (gc.attr & SESSIONS_ATTR_CHARSET) != 0) {
            str s;
            if (sessions_acs_get(nullptr, true, ud.data[0], &s) && s.len <= sizeof ud.data) {
                struct sessions_utf8_data u = {0};
                for (size_t j = 0; j < s.len; j++) {
                    u.data[j] = (uint8_t)s.ptr[j];
                }
                u.size = (uint8_t)s.len;
                u.have = u.size;
                u.width = ud.width;
                ud = u;
            }
        }
        buf_put(out, (str){.ptr = (const char *)ud.data, .len = ud.size});
    }

    // A newline unless the line wrapped.
    if (!wrapped || ex != xx) {
        buf_put_byte(out, '\n');
    }
}

bool sessions_copy_get_selection(const struct sessions_copy_mode *c, struct buf *out) {
    if (!c->screen.has_sel && c->lineflag == SESSIONS_COPY_LINE_NONE) {
        return sessions_copy_match_at_cursor(c, out);
    }

    // From selx,sely to the (adjusted) end, in reading order.
    uint32_t sx;
    uint32_t sy;
    uint32_t ex;
    uint32_t ey;
    if (c->endsely < c->sely || (c->endsely == c->sely && c->endselx < c->selx)) {
        sx = c->endselx;
        sy = c->endsely;
        ex = c->selx;
        ey = c->sely;
    } else {
        sx = c->selx;
        sy = c->sely;
        ex = c->endselx;
        ey = c->endsely;
    }

    // The end no further than its line's text.
    uint32_t ey_last = sessions_copy_find_length(c, ey);
    if (ex > ey_last) {
        ex = ey_last;
    }

    // A rectangle: the first line's start (firstsx), the last's end (lastex), and the rest's
    // (restsx, restex). emacs keeps the top left character and drops the bottom right, whichever
    // way it was made; vi keeps both.
    uint32_t xx = sessions_copy_sx(c);
    enum sessions_mode_keys keys = c->keys;
    uint32_t firstsx;
    uint32_t lastex;
    uint32_t restsx;
    uint32_t restex;
    if (c->rectflag) {
        // Leave out the cursor's column, so which side it is on matters.
        uint32_t selx = c->cursordrag == SESSIONS_COPY_DRAG_ENDSEL ? c->selx : c->endselx;
        if (selx < c->cx) {
            // The start on the left.
            if (keys == SESSIONS_MODE_KEYS_EMACS) {
                lastex = c->cx;
                restex = c->cx;
            } else {
                lastex = c->cx + 1;
                restex = c->cx + 1;
            }
            firstsx = selx;
            restsx = selx;
        } else {
            // The cursor on the left.
            lastex = selx + 1;
            restex = selx + 1;
            firstsx = c->cx;
            restsx = c->cx;
        }
    } else {
        lastex = keys == SESSIONS_MODE_KEYS_EMACS ? ex : ex + 1;
        restex = xx;
        firstsx = sx;
        restsx = 0;
    }

    size_t start = out->len;
    for (uint32_t i = sy; i <= ey; i++) {
        uint32_t s = i == sy ? firstsx : restsx;
        uint32_t e = i == ey ? lastex : restex;
        copy_copy_line(c, out, i, s, e);
    }

    if (out->len == start) {
        return false;
    }
    // The last newline goes (unless vi at the end of its line).
    const struct sessions_grid_line *gl = sessions_grid_peek_line(&c->backing.grid, ey);
    bool ey_wrapped = gl != nullptr && (gl->flags & SESSIONS_GRID_LINE_WRAPPED) != 0;
    if ((keys == SESSIONS_MODE_KEYS_EMACS || lastex <= ey_last) && (!ey_wrapped || lastex != ey_last)) {
        out->len--;
    }
    return true;
}

// The copied text to the clipboards of the terminals showing the pane (screen_write_setselection,
// then notify_pane).
static void copy_set_clipboard(const struct sessions_copy_mode *c, struct sessions_core *core, str data) {
    if (sessions_core_pane(core, c->pane) == nullptr) {
        return;
    }
    sessions_input_pane_set_clipboard(core, c->pane, STR(""), data);
    sessions_notify_pane(core, "pane-set-clipboard", c->pane);
}

// Puts copied text in a new paste buffer and, with set-clipboard on, the terminals' clipboards
// (window_copy_copy_buffer).
void sessions_copy_copy_buffer(const struct sessions_copy_mode *c, struct sessions_core *core, const str *prefix,
                               str data, bool set_paste, bool set_clip) {
    if (set_clip && sessions_opts_server_number(core, STR("set-clipboard")) != 0) {
        copy_set_clipboard(c, core, data);
    }
    if (set_paste) {
        sessions_paste_add(core, prefix, data);
    }
}

void sessions_copy_copy_selection(const struct sessions_copy_mode *c, struct sessions_core *core, const str *prefix,
                                  bool set_paste, bool set_clip) {
    struct buf b;
    buf_init(&b, c->a);
    if (sessions_copy_get_selection(c, &b)) {
        sessions_copy_copy_buffer(c, core, prefix, buf_str(&b), set_paste, set_clip);
    }
    buf_drop(&b);
}

void sessions_copy_append_selection(const struct sessions_copy_mode *c, struct sessions_core *core) {
    struct buf b;
    buf_init(&b, c->a);
    if (!sessions_copy_get_selection(c, &b)) {
        buf_drop(&b);
        return;
    }
    if (sessions_opts_server_number(core, STR("set-clipboard")) != 0) {
        copy_set_clipboard(c, core, buf_str(&b));
    }
    const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
    struct buf data;
    buf_init(&data, c->a);
    struct buf name;
    buf_init(&name, c->a);
    bool has_name = pb != nullptr;
    if (pb != nullptr) {
        buf_put(&data, buf_str(&pb->data));
        buf_put(&name, buf_str(&pb->name));
    }
    buf_put(&data, buf_str(&b));
    str n = buf_str(&name);
    struct error err;
    (void)sessions_paste_set(core, buf_str(&data), has_name ? &n : nullptr, &err);
    buf_drop(&name);
    buf_drop(&data);
    buf_drop(&b);
}
