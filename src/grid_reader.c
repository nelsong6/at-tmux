// A virtual cursor over a grid, for copy mode's movement by characters, words and lines.
//
// From tmux's grid-reader.c:
// Copyright (c) 2020 Anindya Mukherjee <anindya49@hotmail.com>
// ISC licence: see COPYING.
#include "sessions/grid_reader.h"

static uint32_t grid_reader_last_line(const struct sessions_grid_reader *gr) {
    return gr->gd->hsize + gr->gd->sy - 1;
}

static bool grid_reader_padding(const struct sessions_grid_reader *gr) {
    struct sessions_grid_cell gc;
    sessions_grid_get_cell(gr->gd, gr->cx, gr->cy, &gc);
    return gc.flags & SESSIONS_GRID_FLAG_PADDING;
}

static bool grid_reader_wrapped(const struct sessions_grid_reader *gr, uint32_t y) {
    if (y >= gr->gd->lines) {
        fault("grid reader: line %u of %u", y, gr->gd->lines);
    }
    return gr->gd->linedata[y].flags & SESSIONS_GRID_LINE_WRAPPED;
}

void sessions_grid_reader_start(struct sessions_grid_reader *gr, const struct sessions_grid *gd, uint32_t cx,
                                uint32_t cy) {
    *gr = (struct sessions_grid_reader){gd, cx, cy};
}

void sessions_grid_reader_get_cursor(const struct sessions_grid_reader *gr, uint32_t *cx, uint32_t *cy) {
    *cx = gr->cx;
    *cy = gr->cy;
}

uint32_t sessions_grid_reader_line_length(const struct sessions_grid_reader *gr) {
    return sessions_grid_line_length(gr->gd, gr->cy);
}

void sessions_grid_reader_cursor_right(struct sessions_grid_reader *gr, bool wrap, bool all) {
    uint32_t px = all ? gr->gd->sx : sessions_grid_reader_line_length(gr);
    if (wrap && gr->cx >= px && gr->cy < grid_reader_last_line(gr)) {
        sessions_grid_reader_cursor_start_of_line(gr, false);
        sessions_grid_reader_cursor_down(gr);
    } else if (gr->cx < px) {
        gr->cx++;
        while (gr->cx < px) {
            if (!grid_reader_padding(gr)) {
                break;
            }
            gr->cx++;
        }
    }
}

void sessions_grid_reader_cursor_left(struct sessions_grid_reader *gr, bool wrap) {
    while (gr->cx > 0) {
        if (!grid_reader_padding(gr)) {
            break;
        }
        gr->cx--;
    }
    if (gr->cx == 0 && gr->cy > 0 && (wrap || grid_reader_wrapped(gr, gr->cy - 1))) {
        sessions_grid_reader_cursor_up(gr);
        sessions_grid_reader_cursor_end_of_line(gr, false, false);
    } else if (gr->cx > 0) {
        gr->cx--;
    }
}

static void grid_reader_off_padding(struct sessions_grid_reader *gr) {
    while (gr->cx > 0) {
        if (!grid_reader_padding(gr)) {
            break;
        }
        gr->cx--;
    }
}

void sessions_grid_reader_cursor_down(struct sessions_grid_reader *gr) {
    if (gr->cy < grid_reader_last_line(gr)) {
        gr->cy++;
    }
    grid_reader_off_padding(gr);
}

void sessions_grid_reader_cursor_up(struct sessions_grid_reader *gr) {
    if (gr->cy > 0) {
        gr->cy--;
    }
    grid_reader_off_padding(gr);
}

void sessions_grid_reader_cursor_start_of_line(struct sessions_grid_reader *gr, bool wrap) {
    if (wrap) {
        while (gr->cy > 0 && grid_reader_wrapped(gr, gr->cy - 1)) {
            gr->cy--;
        }
    }
    gr->cx = 0;
}

void sessions_grid_reader_cursor_end_of_line(struct sessions_grid_reader *gr, bool wrap, bool all) {
    if (wrap) {
        uint32_t yy = grid_reader_last_line(gr);
        while (gr->cy < yy && grid_reader_wrapped(gr, gr->cy)) {
            gr->cy++;
        }
    }
    gr->cx = all ? gr->gd->sx : sessions_grid_reader_line_length(gr);
}

// Keeps the cursor inside the area, wrapping to the next line; false if it would wrap past the
// bottom (grid_reader_handle_wrap).
static bool grid_reader_handle_wrap(struct sessions_grid_reader *gr, uint32_t *xx, const uint32_t *yy) {
    while (gr->cx > *xx) {
        if (gr->cy == *yy) {
            return false;
        }
        sessions_grid_reader_cursor_start_of_line(gr, false);
        sessions_grid_reader_cursor_down(gr);
        *xx = grid_reader_wrapped(gr, gr->cy) ? gr->gd->sx - 1 : sessions_grid_reader_line_length(gr);
    }
    return true;
}

uint32_t sessions_grid_reader_in_set(const struct sessions_grid_reader *gr, str set) {
    return sessions_grid_in_set(gr->gd, gr->cx, gr->cy, set);
}

// Where word movement stops: the line's end (wrapped words are not broken up) and the last line.
static void grid_reader_word_bounds(const struct sessions_grid_reader *gr, uint32_t *xx, uint32_t *yy) {
    *xx = grid_reader_wrapped(gr, gr->cy) ? gr->gd->sx - 1 : sessions_grid_reader_line_length(gr);
    *yy = grid_reader_last_line(gr);
}

void sessions_grid_reader_cursor_next_word(struct sessions_grid_reader *gr, str separators) {
    uint32_t xx;
    uint32_t yy;
    grid_reader_word_bounds(gr, &xx, &yy);
    if (!grid_reader_handle_wrap(gr, &xx, &yy)) {
        return;
    }
    if (sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) == 0) {
        if (sessions_grid_reader_in_set(gr, separators) != 0) {
            do {
                gr->cx++;
            } while (grid_reader_handle_wrap(gr, &xx, &yy) && sessions_grid_reader_in_set(gr, separators) != 0 &&
                     sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) == 0);
        } else {
            do {
                gr->cx++;
            } while (grid_reader_handle_wrap(gr, &xx, &yy) &&
                     !(sessions_grid_reader_in_set(gr, separators) != 0 ||
                       sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) != 0));
        }
    }
    while (grid_reader_handle_wrap(gr, &xx, &yy)) {
        uint32_t width = sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE);
        if (width == 0) {
            break;
        }
        gr->cx += width;
    }
}

void sessions_grid_reader_cursor_next_word_end(struct sessions_grid_reader *gr, str separators) {
    uint32_t xx;
    uint32_t yy;
    grid_reader_word_bounds(gr, &xx, &yy);
    while (grid_reader_handle_wrap(gr, &xx, &yy)) {
        if (sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) != 0) {
            gr->cx++;
        } else if (sessions_grid_reader_in_set(gr, separators) != 0) {
            do {
                gr->cx++;
            } while (grid_reader_handle_wrap(gr, &xx, &yy) && sessions_grid_reader_in_set(gr, separators) != 0 &&
                     sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) == 0);
            return;
        } else {
            do {
                gr->cx++;
            } while (grid_reader_handle_wrap(gr, &xx, &yy) &&
                     !(sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) != 0 ||
                       sessions_grid_reader_in_set(gr, separators) != 0));
            return;
        }
    }
}

void sessions_grid_reader_cursor_previous_word(struct sessions_grid_reader *gr, str separators, bool already,
                                               bool stop_at_eol) {
    bool word_is_letters;
    if (already || sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) != 0) {
        for (;;) {
            if (gr->cx > 0) {
                gr->cx--;
                if (sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) == 0) {
                    word_is_letters = sessions_grid_reader_in_set(gr, separators) == 0;
                    break;
                }
            } else {
                if (gr->cy == 0) {
                    return;
                }
                sessions_grid_reader_cursor_up(gr);
                sessions_grid_reader_cursor_end_of_line(gr, false, false);

                // Stop at a separator at the end of the line.
                if (stop_at_eol && gr->cx > 0) {
                    uint32_t oldx = gr->cx;
                    gr->cx--;
                    bool at_eol = sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) != 0;
                    gr->cx = oldx;
                    if (at_eol) {
                        word_is_letters = false;
                        break;
                    }
                }
            }
        }
    } else {
        word_is_letters = sessions_grid_reader_in_set(gr, separators) == 0;
    }

    // Back to the beginning of this word.
    uint32_t oldx;
    uint32_t oldy;
    do {
        oldx = gr->cx;
        oldy = gr->cy;
        if (gr->cx == 0) {
            if (gr->cy == 0 || !grid_reader_wrapped(gr, gr->cy - 1)) {
                break;
            }
            sessions_grid_reader_cursor_up(gr);
            sessions_grid_reader_cursor_end_of_line(gr, false, true);
        }
        if (gr->cx > 0) {
            gr->cx--;
        }
    } while (sessions_grid_reader_in_set(gr, SESSIONS_WHITESPACE) == 0 &&
             word_is_letters != (sessions_grid_reader_in_set(gr, separators) != 0));
    gr->cx = oldx;
    gr->cy = oldy;
}

// Whether a cell holds a character (grid_reader_cell_equals_data).
static bool grid_reader_cell_equals_data(const struct sessions_grid_cell *gc, const struct sessions_utf8_data *ud) {
    if (gc->flags & SESSIONS_GRID_FLAG_PADDING) {
        return false;
    }
    if ((gc->flags & SESSIONS_GRID_FLAG_TAB) && str_eq(sessions_utf8_bytes(ud), STR("\t"))) {
        return true;
    }
    return gc->data.size == ud->size && str_eq(sessions_utf8_bytes(&gc->data), sessions_utf8_bytes(ud));
}

bool sessions_grid_reader_cursor_jump(struct sessions_grid_reader *gr, const struct sessions_utf8_data *jc) {
    uint32_t px = gr->cx;
    uint32_t yy = grid_reader_last_line(gr);
    for (uint32_t py = gr->cy; py <= yy; py++) {
        uint32_t xx = sessions_grid_line_length(gr->gd, py);
        while (px < xx) {
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(gr->gd, px, py, &gc);
            if (grid_reader_cell_equals_data(&gc, jc)) {
                gr->cx = px;
                gr->cy = py;
                return true;
            }
            px++;
        }
        if (py == yy || !grid_reader_wrapped(gr, py)) {
            return false;
        }
        px = 0;
    }
    return false;
}

bool sessions_grid_reader_cursor_jump_back(struct sessions_grid_reader *gr, const struct sessions_utf8_data *jc) {
    uint32_t xx = gr->cx + 1;
    for (uint32_t py = gr->cy + 1; py > 0; py--) {
        for (uint32_t px = xx; px > 0; px--) {
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(gr->gd, px - 1, py - 1, &gc);
            if (grid_reader_cell_equals_data(&gc, jc)) {
                gr->cx = px - 1;
                gr->cy = py - 1;
                return true;
            }
        }
        if (py == 1 || !grid_reader_wrapped(gr, py - 2)) {
            return false;
        }
        xx = sessions_grid_line_length(gr->gd, py - 2);
    }
    return false;
}

void sessions_grid_reader_cursor_back_to_indentation(struct sessions_grid_reader *gr) {
    uint32_t yy = grid_reader_last_line(gr);
    uint32_t oldx = gr->cx;
    uint32_t oldy = gr->cy;
    sessions_grid_reader_cursor_start_of_line(gr, true);
    for (uint32_t py = gr->cy; py <= yy; py++) {
        uint32_t xx = sessions_grid_line_length(gr->gd, py);
        for (uint32_t px = 0; px < xx; px++) {
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(gr->gd, px, py, &gc);
            if ((gc.data.size != 1 || gc.data.data[0] != ' ') && !(gc.flags & SESSIONS_GRID_FLAG_TAB) &&
                !(gc.flags & SESSIONS_GRID_FLAG_PADDING)) {
                gr->cx = px;
                gr->cy = py;
                return;
            }
        }
        if (!grid_reader_wrapped(gr, py)) {
            break;
        }
    }
    gr->cx = oldx;
    gr->cy = oldy;
}
