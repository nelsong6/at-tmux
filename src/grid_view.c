// The grid by visible position: y 0 is the first line that shows.
//
// From tmux's grid-view.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/grid.h"

static uint32_t grid_view_y(const struct sessions_grid *gd, uint32_t y) {
    return gd->hsize + y;
}

void sessions_grid_view_get_cell(const struct sessions_grid *gd, uint32_t px, uint32_t py,
                                 struct sessions_grid_cell *gc) {
    sessions_grid_get_cell(gd, px, grid_view_y(gd, py), gc);
}

void sessions_grid_view_set_cell(struct sessions_grid *gd, uint32_t px, uint32_t py,
                                 const struct sessions_grid_cell *gc) {
    sessions_grid_set_cell(gd, px, grid_view_y(gd, py), gc);
}

void sessions_grid_view_set_padding(struct sessions_grid *gd, uint32_t px, uint32_t py) {
    sessions_grid_set_padding(gd, px, grid_view_y(gd, py));
}

void sessions_grid_view_set_cells(struct sessions_grid *gd, uint32_t px, uint32_t py,
                                  const struct sessions_grid_cell *gc, str s) {
    sessions_grid_set_cells(gd, px, grid_view_y(gd, py), gc, s);
}

void sessions_grid_view_clear_history(struct sessions_grid *gd, int32_t bg) {
    uint32_t last = 0;
    for (uint32_t yy = 0; yy < gd->sy; yy++) {
        if (sessions_grid_get_line(gd, grid_view_y(gd, yy))->cellused != 0) {
            last = yy + 1;
        }
    }
    if (last == 0) {
        sessions_grid_view_clear(gd, 0, 0, gd->sx, gd->sy, bg);
        return;
    }
    for (uint32_t yy = 0; yy < last; yy++) {
        sessions_grid_collect_history(gd, false);
        sessions_grid_scroll_history(gd, bg);
    }
    if (last < gd->sy) {
        sessions_grid_view_clear(gd, 0, 0, gd->sx, gd->sy - last, bg);
    }
    gd->hscrolled = 0;
}

void sessions_grid_view_clear(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny,
                              int32_t bg) {
    sessions_grid_clear(gd, px, grid_view_y(gd, py), nx, ny, bg);
}

void sessions_grid_view_scroll_region_up(struct sessions_grid *gd, uint32_t rupper, uint32_t rlower, int32_t bg) {
    if (gd->flags & SESSIONS_GRID_HISTORY) {
        sessions_grid_collect_history(gd, false);
        if (rupper == 0 && rlower == gd->sy - 1) {
            sessions_grid_scroll_history(gd, bg);
        } else {
            uint32_t u = grid_view_y(gd, rupper);
            uint32_t l = grid_view_y(gd, rlower);
            sessions_grid_scroll_history_region(gd, u, l, bg);
        }
    } else {
        uint32_t u = grid_view_y(gd, rupper);
        uint32_t l = grid_view_y(gd, rlower);
        sessions_grid_move_lines(gd, u, u + 1, l - u, bg);
    }
}

void sessions_grid_view_scroll_region_down(struct sessions_grid *gd, uint32_t rupper, uint32_t rlower, int32_t bg) {
    uint32_t u = grid_view_y(gd, rupper);
    uint32_t l = grid_view_y(gd, rlower);
    sessions_grid_move_lines(gd, u + 1, u, l - u, bg);
}

void sessions_grid_view_insert_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg) {
    py = grid_view_y(gd, py);
    uint32_t sy = grid_view_y(gd, gd->sy);
    sessions_grid_move_lines(gd, py + ny, py, sy - py - ny, bg);
}

void sessions_grid_view_insert_lines_region(struct sessions_grid *gd, uint32_t rlower, uint32_t py, uint32_t ny,
                                            int32_t bg) {
    rlower = grid_view_y(gd, rlower);
    py = grid_view_y(gd, py);
    uint32_t ny2 = rlower + 1 - py - ny;
    sessions_grid_move_lines(gd, rlower + 1 - ny2, py, ny2, bg);
    sessions_grid_clear(gd, 0, py + ny2, gd->sx, ny - ny2, bg);
}

void sessions_grid_view_delete_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg) {
    py = grid_view_y(gd, py);
    uint32_t sy = grid_view_y(gd, gd->sy);
    sessions_grid_move_lines(gd, py, py + ny, sy - py - ny, bg);
    sessions_grid_clear(gd, 0, sy - ny, gd->sx, ny, bg);
}

void sessions_grid_view_delete_lines_region(struct sessions_grid *gd, uint32_t rlower, uint32_t py, uint32_t ny,
                                            int32_t bg) {
    rlower = grid_view_y(gd, rlower);
    py = grid_view_y(gd, py);
    uint32_t ny2 = rlower + 1 - py - ny;
    sessions_grid_move_lines(gd, py, py + ny, ny2, bg);
    sessions_grid_clear(gd, 0, py + ny2, gd->sx, ny - ny2, bg);
}

void sessions_grid_view_insert_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, int32_t bg) {
    py = grid_view_y(gd, py);
    uint32_t sx = gd->sx;
    if (px >= sx - 1) {
        sessions_grid_clear(gd, px, py, 1, 1, bg);
    } else {
        sessions_grid_move_cells(gd, px + nx, px, py, sx - px - nx, bg);
    }
}

void sessions_grid_view_delete_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, int32_t bg) {
    py = grid_view_y(gd, py);
    uint32_t sx = gd->sx;
    sessions_grid_move_cells(gd, px, px + nx, py, sx - px - nx, bg);
    sessions_grid_clear(gd, sx - nx, py, nx, 1, bg);
}

void sessions_grid_view_string_cells(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx,
                                     struct buf *out) {
    sessions_grid_string_cells(gd, px, grid_view_y(gd, py), nx, nullptr, 0, nullptr, out);
}
