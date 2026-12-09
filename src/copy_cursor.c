// Moving copy mode's cursor and view (window-copy.c's cursor, page, paragraph, jump, word, prompt
// and scroll functions; the Rust's ui/copy/cursor.rs), the grid reader doing the walking over the
// backing.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/grid_reader.h"
#include "sessions/pane.h"

// Marks found again after the view moved, if a search shows them.
static void copy_marks_again(struct sessions_copy_mode *c) {
    if (c->searchmark != nullptr && !c->timeout) {
        sessions_copy_search_marks(c, nullptr, c->searchregex, true);
    }
}

// Remembers the column before a vertical move (lastcx, lastsx).
static void copy_note_column(struct sessions_copy_mode *c) {
    uint32_t oy = sessions_copy_cursor_line(c);
    uint32_t ox = sessions_copy_find_length(c, oy);
    if (c->cx != ox) {
        c->lastcx = c->cx;
        c->lastsx = ox;
    }
    c->cx = c->lastcx;
}

// Keeps the cursor at the end of a shorter line it lands on, when it was at the end of its line
// before (the lastcx, lastsx check every vertical move makes).
static void copy_keep_end_of_line(struct sessions_copy_mode *c) {
    if (!c->screen.has_sel || !c->rectflag) {
        uint32_t py = sessions_copy_cursor_line(c);
        uint32_t px = sessions_copy_find_length(c, py);
        if ((c->cx >= c->lastsx && c->cx != px) || c->cx > px) {
            sessions_copy_cursor_end_of_line(c);
        }
    }
}

bool sessions_copy_scroll1(struct sessions_copy_mode *c, struct sessions_core *core, int32_t sl_mpos, uint32_t my,
                           bool scroll_exit) {
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p == nullptr) {
        return false;
    }
    int64_t slider_height = p->sb_slider_h;
    int64_t sb_height = p->sy;
    int64_t sb_top = p->yoff;
    int64_t yoff = p->yoff;
    uint32_t sy = c->backing.grid.sy;
    int64_t m = my;
    int64_t mpos = sl_mpos;

    // sl_mpos is where in the slider the mouse holds it, from the slider's top.
    int64_t new_slider_y;
    if (m <= sb_top + mpos) {
        // At the top.
        new_slider_y = sb_top - yoff;
    } else if (m - mpos > sb_top + sb_height - slider_height) {
        // At the bottom.
        new_slider_y = sb_top - yoff + (sb_height - slider_height);
    } else {
        new_slider_y = m - yoff - mpos;
    }

    uint32_t size = sessions_copy_hsize(c);
    uint32_t offset = size - c->oy;

    // The inverse of the scrollbar's drawing (screen_redraw_draw_pane_scrollbar).
    uint32_t new_offset =
        (uint32_t)(int64_t)((float)new_slider_y * (((float)size + (float)sb_height) / (float)sb_height));
    int64_t delta = (int64_t)offset - (int64_t)new_offset;

    // Move the view by delta, keeping the selection.
    copy_note_column(c);

    if (delta >= 0) {
        uint32_t n = (uint32_t)delta;
        if (c->oy + n > sessions_copy_hsize(c)) {
            c->oy = sessions_copy_hsize(c);
            if (c->cy < n) {
                c->cy = 0;
            } else {
                c->cy -= n;
            }
        } else {
            c->oy += n;
        }
    } else {
        uint32_t n = (uint32_t)-delta;
        if (c->oy < n) {
            c->oy = 0;
            if (c->cy + (n - c->oy) >= sy) {
                c->cy = sy - 1;
            } else {
                c->cy += n - c->oy;
            }
        } else {
            c->oy -= n;
        }
    }

    // The selection's tail doesn't follow a scrollbar drag.
    c->cursordrag = SESSIONS_COPY_DRAG_NONE;
    copy_keep_end_of_line(c);

    if (scroll_exit && c->oy == 0) {
        return true;
    }
    copy_marks_again(c);
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
    return false;
}

// How far a page moves: the view less two lines, half of it, or one on a small view.
static uint32_t copy_page_lines(const struct sessions_copy_mode *c, bool half_page) {
    uint32_t sy = sessions_copy_sy(c);
    if (sy > 2) {
        return half_page ? sy / 2 : sy - 2;
    }
    return 1;
}

void sessions_copy_pageup1(struct sessions_copy_mode *c, bool half_page) {
    copy_note_column(c);
    uint32_t n = copy_page_lines(c, half_page);
    if (c->oy + n > sessions_copy_hsize(c)) {
        c->oy = sessions_copy_hsize(c);
        if (c->cy < n) {
            c->cy = 0;
        } else {
            c->cy -= n;
        }
    } else {
        c->oy += n;
    }
    copy_keep_end_of_line(c);
    copy_marks_again(c);
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
}

bool sessions_copy_pagedown1(struct sessions_copy_mode *c, bool half_page, bool scroll_exit) {
    copy_note_column(c);
    uint32_t n = copy_page_lines(c, half_page);
    if (c->oy < n) {
        c->oy = 0;
        if (c->cy + (n - c->oy) >= c->backing.grid.sy) {
            c->cy = c->backing.grid.sy - 1;
        } else {
            c->cy += n - c->oy;
        }
    } else {
        c->oy -= n;
    }
    copy_keep_end_of_line(c);
    if (scroll_exit && c->oy == 0) {
        return true;
    }
    copy_marks_again(c);
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
    return false;
}

void sessions_copy_previous_paragraph(struct sessions_copy_mode *c) {
    uint32_t oy = sessions_copy_cursor_line(c);
    while (oy > 0 && sessions_copy_find_length(c, oy) == 0) {
        oy--;
    }
    while (oy > 0 && sessions_copy_find_length(c, oy) > 0) {
        oy--;
    }
    sessions_copy_scroll_to(c, 0, oy, false);
}

void sessions_copy_next_paragraph(struct sessions_copy_mode *c) {
    uint32_t oy = sessions_copy_cursor_line(c);
    uint32_t maxy = sessions_copy_hsize(c) + sessions_copy_sy(c) - 1;
    while (oy < maxy && sessions_copy_find_length(c, oy) == 0) {
        oy++;
    }
    while (oy < maxy && sessions_copy_find_length(c, oy) > 0) {
        oy++;
    }
    sessions_copy_scroll_to(c, sessions_copy_find_length(c, oy), oy, false);
}

void sessions_copy_scroll_to(struct sessions_copy_mode *c, uint32_t px, uint32_t py, bool no_redraw) {
    uint32_t hsize = c->backing.grid.hsize;
    uint32_t sy = c->backing.grid.sy;
    c->cx = px;
    if (py >= hsize - c->oy && py < hsize - c->oy + sy) {
        c->cy = py - (hsize - c->oy);
    } else {
        uint32_t gap = sy / 4;
        uint32_t offset;
        if (py < sy) {
            offset = 0;
            c->cy = py;
        } else if (py > hsize + sy - gap) {
            offset = hsize;
            c->cy = py - hsize;
        } else {
            offset = py + gap - sy;
            c->cy = py - offset;
        }
        c->oy = hsize - offset;
    }
    if (!no_redraw) {
        copy_marks_again(c);
    }
    sessions_copy_update_selection(c, true, false);
    if (!no_redraw) {
        c->dirty = true;
    }
}

void sessions_copy_goto_line(struct sessions_copy_mode *c, str linestr) {
    int64_t lineno;
    struct error err;
    if (sessions_strtonum(linestr, -1, INT32_MAX, &lineno, &err) != status_ok) {
        return;
    }
    if (lineno < 0 || (uint32_t)lineno > sessions_copy_hsize(c)) {
        lineno = sessions_copy_hsize(c);
    }
    c->oy = (uint32_t)lineno;
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
}

void sessions_copy_update_cursor(struct sessions_copy_mode *c, uint32_t cx, uint32_t cy) {
    c->cx = cx;
    c->cy = cy;
    c->dirty = true;
}

// The cursor to a position the reader found above, scrolling up to it if it left the view
// (window_copy_acquire_cursor_up).
static void copy_acquire_cursor_up(struct sessions_copy_mode *c, uint32_t hsize, uint32_t oy, uint32_t px,
                                   uint32_t py) {
    uint32_t yy = hsize - oy;
    uint32_t ny = 0;
    uint32_t cy = 0;
    if (py < yy) {
        ny = yy - py;
    } else {
        cy = py - yy;
    }
    while (ny > 0) {
        sessions_copy_cursor_up(c, true);
        ny--;
    }
    sessions_copy_update_cursor(c, px, cy);
    sessions_copy_update_selection(c, true, false);
}

// The same below (window_copy_acquire_cursor_down).
static void copy_acquire_cursor_down(struct sessions_copy_mode *c, uint32_t hsize, uint32_t sy, uint32_t oy,
                                     uint32_t px, uint32_t py, bool no_reset) {
    uint32_t cy = py - hsize + oy;
    uint32_t yy = sy - 1;
    uint32_t ny = cy > yy ? cy - yy : 0;
    while (ny > 0) {
        sessions_copy_cursor_down(c, true);
        ny--;
    }
    sessions_copy_update_cursor(c, px, cy > yy ? yy : cy);
    sessions_copy_update_selection(c, true, no_reset);
}

// A reader over the backing at the cursor, x moved by dx.
static void copy_reader(const struct sessions_copy_mode *c, uint32_t dx, struct sessions_grid_reader *gr) {
    sessions_grid_reader_start(gr, &c->backing.grid, c->cx + dx, sessions_copy_hsize(c) + c->cy - c->oy);
}

// Where the reader ended up, the cursor taken there going up.
static void copy_reader_up(struct sessions_copy_mode *c, const struct sessions_grid_reader *gr) {
    uint32_t px;
    uint32_t py;
    sessions_grid_reader_get_cursor(gr, &px, &py);
    copy_acquire_cursor_up(c, sessions_copy_hsize(c), c->oy, px, py);
}

// The same going down.
static void copy_reader_down(struct sessions_copy_mode *c, const struct sessions_grid_reader *gr, bool no_reset) {
    uint32_t px;
    uint32_t py;
    sessions_grid_reader_get_cursor(gr, &px, &py);
    copy_acquire_cursor_down(c, sessions_copy_hsize(c), c->backing.grid.sy, c->oy, px, py, no_reset);
}

void sessions_copy_cursor_start_of_line(struct sessions_copy_mode *c) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_start_of_line(&gr, true);
    copy_reader_up(c, &gr);
}

void sessions_copy_cursor_back_to_indentation(struct sessions_copy_mode *c) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_back_to_indentation(&gr);
    copy_reader_up(c, &gr);
}

void sessions_copy_cursor_end_of_line(struct sessions_copy_mode *c) {
    bool all = c->screen.has_sel && c->rectflag;
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_end_of_line(&gr, true, all);
    copy_reader_down(c, &gr, false);
}

void sessions_copy_other_end(struct sessions_copy_mode *c) {
    if (!c->screen.has_sel && c->lineflag == SESSIONS_COPY_LINE_NONE) {
        return;
    }
    switch (c->lineflag) {
    case SESSIONS_COPY_LINE_LEFT_RIGHT:
        c->lineflag = SESSIONS_COPY_LINE_RIGHT_LEFT;
        break;
    case SESSIONS_COPY_LINE_RIGHT_LEFT:
        c->lineflag = SESSIONS_COPY_LINE_LEFT_RIGHT;
        break;
    case SESSIONS_COPY_LINE_NONE:
        break;
    }
    switch (c->cursordrag) {
    case SESSIONS_COPY_DRAG_NONE:
    case SESSIONS_COPY_DRAG_SEL:
        c->cursordrag = SESSIONS_COPY_DRAG_ENDSEL;
        break;
    case SESSIONS_COPY_DRAG_ENDSEL:
        c->cursordrag = SESSIONS_COPY_DRAG_SEL;
        break;
    }

    uint32_t selx = c->cursordrag == SESSIONS_COPY_DRAG_SEL ? c->selx : c->endselx;
    uint32_t sely = c->cursordrag == SESSIONS_COPY_DRAG_SEL ? c->sely : c->endsely;

    uint32_t cy = c->cy;
    uint32_t yy = sessions_copy_cursor_line(c);
    c->cx = selx;
    uint32_t hsize = sessions_copy_hsize(c);
    uint32_t sy = sessions_copy_sy(c);
    if (sely < hsize - c->oy) {
        // Above.
        c->oy = hsize - sely;
        c->cy = 0;
    } else if (sely > hsize - c->oy + sy) {
        // Below.
        c->oy = hsize - sely + sy - 1;
        c->cy = sy - 1;
    } else {
        c->cy = cy + sely - yy;
    }
    sessions_copy_update_selection(c, true, true);
    c->dirty = true;
}

void sessions_copy_cursor_left(struct sessions_copy_mode *c) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_left(&gr, true);
    copy_reader_up(c, &gr);
}

void sessions_copy_cursor_right(struct sessions_copy_mode *c, bool all) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_right(&gr, true, all);
    copy_reader_down(c, &gr, false);
}

// After a line up or down: the cursor kept at its line's end, and a line selection's ends.
static void copy_after_vertical(struct sessions_copy_mode *c, bool norectsel) {
    if (norectsel) {
        uint32_t py = sessions_copy_cursor_line(c);
        uint32_t px = sessions_copy_find_length(c, py);
        if ((c->cx >= c->lastsx && c->cx != px) || c->cx > px) {
            sessions_copy_update_cursor(c, px, c->cy);
            sessions_copy_update_selection(c, true, false);
        }
    }
    switch (c->lineflag) {
    case SESSIONS_COPY_LINE_LEFT_RIGHT: {
        uint32_t py = sessions_copy_cursor_line(c);
        uint32_t px = c->rectflag ? c->backing.grid.sx : sessions_copy_find_length(c, py);
        sessions_copy_update_cursor(c, px, c->cy);
        sessions_copy_update_selection(c, true, false);
        break;
    }
    case SESSIONS_COPY_LINE_RIGHT_LEFT:
        sessions_copy_update_cursor(c, 0, c->cy);
        sessions_copy_update_selection(c, true, false);
        break;
    case SESSIONS_COPY_LINE_NONE:
        break;
    }
}

void sessions_copy_cursor_up(struct sessions_copy_mode *c, bool scroll_only) {
    bool norectsel = !c->screen.has_sel || !c->rectflag;
    uint32_t oy = sessions_copy_cursor_line(c);
    uint32_t ox = sessions_copy_find_length(c, oy);
    if (norectsel && c->cx != ox) {
        c->lastcx = c->cx;
        c->lastsx = ox;
    }

    if (c->lineflag == SESSIONS_COPY_LINE_LEFT_RIGHT && oy == c->sely) {
        sessions_copy_other_end(c);
    }

    if (scroll_only || c->cy == 0) {
        if (norectsel) {
            c->cx = c->lastcx;
        }
        sessions_copy_scroll_down(c, 1);
    } else {
        sessions_copy_update_cursor(c, norectsel ? c->lastcx : c->cx, c->cy - 1);
        sessions_copy_update_selection(c, true, false);
    }
    copy_after_vertical(c, norectsel);
}

void sessions_copy_cursor_down(struct sessions_copy_mode *c, bool scroll_only) {
    bool norectsel = !c->screen.has_sel || !c->rectflag;
    uint32_t oy = sessions_copy_cursor_line(c);
    uint32_t ox = sessions_copy_find_length(c, oy);
    if (norectsel && c->cx != ox) {
        c->lastcx = c->cx;
        c->lastsx = ox;
    }

    if (c->lineflag == SESSIONS_COPY_LINE_RIGHT_LEFT && oy == c->endsely) {
        sessions_copy_other_end(c);
    }

    if (scroll_only || c->cy == sessions_copy_sy(c) - 1) {
        if (norectsel) {
            c->cx = c->lastcx;
        }
        sessions_copy_scroll_up(c, 1);
    } else {
        sessions_copy_update_cursor(c, norectsel ? c->lastcx : c->cx, c->cy + 1);
        sessions_copy_update_selection(c, true, false);
    }
    copy_after_vertical(c, norectsel);
}

void sessions_copy_cursor_jump(struct sessions_copy_mode *c) {
    if (!c->has_jumpchar) {
        return;
    }
    struct sessions_grid_reader gr;
    copy_reader(c, 1, &gr);
    if (sessions_grid_reader_cursor_jump(&gr, &c->jumpchar)) {
        copy_reader_down(c, &gr, false);
    }
}

void sessions_copy_cursor_jump_back(struct sessions_copy_mode *c) {
    if (!c->has_jumpchar) {
        return;
    }
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_left(&gr, false);
    if (sessions_grid_reader_cursor_jump_back(&gr, &c->jumpchar)) {
        copy_reader_up(c, &gr);
    }
}

void sessions_copy_cursor_jump_to(struct sessions_copy_mode *c) {
    if (!c->has_jumpchar) {
        return;
    }
    struct sessions_grid_reader gr;
    copy_reader(c, 2, &gr);
    if (sessions_grid_reader_cursor_jump(&gr, &c->jumpchar)) {
        sessions_grid_reader_cursor_left(&gr, true);
        copy_reader_down(c, &gr, false);
    }
}

void sessions_copy_cursor_jump_to_back(struct sessions_copy_mode *c) {
    if (!c->has_jumpchar) {
        return;
    }
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_left(&gr, false);
    sessions_grid_reader_cursor_left(&gr, false);
    if (sessions_grid_reader_cursor_jump_back(&gr, &c->jumpchar)) {
        sessions_grid_reader_cursor_right(&gr, true, false);
        copy_reader_up(c, &gr);
    }
}

void sessions_copy_cursor_next_word(struct sessions_copy_mode *c, str separators) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_next_word(&gr, separators);
    copy_reader_down(c, &gr, false);
}

void sessions_copy_next_word_end_pos(const struct sessions_copy_mode *c, str separators, uint32_t *px, uint32_t *py) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    if (c->keys == SESSIONS_MODE_KEYS_VI) {
        if (sessions_grid_reader_in_set(&gr, SESSIONS_WHITESPACE) == 0) {
            sessions_grid_reader_cursor_right(&gr, false, false);
        }
        sessions_grid_reader_cursor_next_word_end(&gr, separators);
        sessions_grid_reader_cursor_left(&gr, true);
    } else {
        sessions_grid_reader_cursor_next_word_end(&gr, separators);
    }
    sessions_grid_reader_get_cursor(&gr, px, py);
}

void sessions_copy_cursor_next_word_end(struct sessions_copy_mode *c, str separators, bool no_reset) {
    uint32_t px;
    uint32_t py;
    sessions_copy_next_word_end_pos(c, separators, &px, &py);
    copy_acquire_cursor_down(c, sessions_copy_hsize(c), c->backing.grid.sy, c->oy, px, py, no_reset);
}

void sessions_copy_previous_word_pos(const struct sessions_copy_mode *c, str separators, uint32_t *px, uint32_t *py) {
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_previous_word(&gr, separators, false, true);
    sessions_grid_reader_get_cursor(&gr, px, py);
}

void sessions_copy_cursor_previous_word(struct sessions_copy_mode *c, str separators, bool already) {
    bool stop_at_eol = c->keys == SESSIONS_MODE_KEYS_EMACS;
    struct sessions_grid_reader gr;
    copy_reader(c, 0, &gr);
    sessions_grid_reader_cursor_previous_word(&gr, separators, already, stop_at_eol);
    copy_reader_up(c, &gr);
}

void sessions_copy_cursor_prompt(struct sessions_copy_mode *c, bool down, bool start_output) {
    const struct sessions_grid *gd = &c->backing.grid;
    uint32_t line = gd->hsize - c->oy + c->cy;
    int32_t flag = start_output ? SESSIONS_GRID_LINE_START_OUTPUT : SESSIONS_GRID_LINE_START_PROMPT;
    uint32_t end_line = down ? gd->hsize + gd->sy - 1 : 0;
    for (;;) {
        if (line == end_line) {
            return;
        }
        if (down) {
            line++;
        } else {
            line--;
        }
        const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, line);
        if (gl != nullptr && (gl->flags & flag) != 0) {
            break;
        }
    }
    uint32_t hsize = gd->hsize;
    c->cx = 0;
    if (line > hsize) {
        c->cy = line - hsize;
        c->oy = 0;
    } else {
        c->cy = 0;
        c->oy = hsize - line;
    }
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
}

void sessions_copy_scroll_up(struct sessions_copy_mode *c, uint32_t ny) {
    if (ny > c->oy) {
        ny = c->oy;
    }
    if (ny == 0) {
        return;
    }
    c->oy -= ny;
    copy_marks_again(c);
    sessions_copy_update_selection(c, false, false);
    c->dirty = true;
}

void sessions_copy_scroll_down(struct sessions_copy_mode *c, uint32_t ny) {
    uint32_t hsize = sessions_copy_hsize(c);
    if (ny > hsize) {
        return;
    }
    if (c->oy > hsize - ny) {
        ny = hsize - c->oy;
    }
    if (ny == 0) {
        return;
    }
    c->oy += ny;
    copy_marks_again(c);
    sessions_copy_update_selection(c, false, false);
    c->dirty = true;
}

void sessions_copy_rectangle_set(struct sessions_copy_mode *c, bool rectflag) {
    c->rectflag = rectflag;
    uint32_t py = sessions_copy_cursor_line(c);
    uint32_t px = sessions_copy_find_length(c, py);
    if (c->cx > px) {
        sessions_copy_update_cursor(c, px, c->cy);
    }
    sessions_copy_update_selection(c, true, false);
    c->dirty = true;
}

void sessions_copy_jump_to_mark(struct sessions_copy_mode *c) {
    uint32_t tmx = c->cx;
    uint32_t tmy = sessions_copy_cursor_line(c);
    c->cx = c->mx;
    uint32_t hsize = sessions_copy_hsize(c);
    if (c->my < hsize) {
        c->cy = 0;
        c->oy = hsize - c->my;
    } else {
        c->cy = c->my - hsize;
        c->oy = 0;
    }
    c->mx = tmx;
    c->my = tmy;
    c->showmark = true;
    sessions_copy_update_selection(c, false, false);
    c->dirty = true;
}
