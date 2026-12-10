// Typed programs (typed.h): each kind of op in a Draw written onto a screen as the window would
// show it. The keys and clicks, and Run, Clear and Cursor's place, are resident_test's.
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/grid.h"
#include "sessions/hyperlinks.h"
#include "sessions/screen.h"
#include "sessions/typed.h"

struct typed_case {
    struct allocator *a;
    struct sessions_screen s;
    struct sessions_write_target h;
    struct buf row;
};

// A screen of rows, each its letter repeated ("aaaaaa", "bbbbbb", ...).
static void typed_case_init(struct typed_case *t, uint32_t sx, uint32_t sy) {
    t->a = alloc_heap();
    sessions_screen_init(&t->s, t->a, sx, sy, 0);
    t->h = (struct sessions_write_target){.screen = &t->s};
    buf_init(&t->row, t->a);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    for (uint32_t y = 0; y < sy; y++) {
        for (uint32_t x = 0; x < sx; x++) {
            gc.data = sessions_utf8_one((unsigned char)('a' + y));
            sessions_grid_view_set_cell(&t->s.grid, x, y, &gc);
        }
    }
}

static void typed_case_drop(struct typed_case *t) {
    buf_drop(&t->row);
    sessions_screen_drop(&t->s);
}

// Row y as text.
static str typed_row(struct typed_case *t, uint32_t y) {
    buf_clear(&t->row);
    for (uint32_t x = 0; x < t->s.grid.sx; x++) {
        struct sessions_grid_cell gc;
        sessions_grid_view_get_cell(&t->s.grid, x, y, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
            buf_put(&t->row, sessions_utf8_bytes(&gc.data));
        }
    }
    return buf_str(&t->row);
}

static struct lang_draw_op *typed_op(struct typed_case *t, struct lang_draw *d) {
    return lang_list_push(t->a, &lang_draw_op_desc, &d->ops);
}

// Writes the draw onto the screen and frees it.
static void typed_apply(struct typed_case *t, struct lang_draw *d, sessions_typed_place_fn *place, void *data) {
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &t->h);
    sessions_typed_draw(&w, &t->h, d, place, data);
    sessions_screen_write_stop(&w, &t->h);
    lang_free(t->a, &lang_draw_desc, d);
}

static struct lang_run *typed_run_of(struct typed_case *t, struct lang_draw *d, uint32_t col, uint32_t row,
                                     const char *text) {
    struct lang_run *run = lang_new(t->a, &lang_run_desc);
    run->col = col;
    run->row = row;
    str s = str_from(text);
    for (size_t i = 0; i < s.len; i++) {
        struct lang_cell *c = lang_list_push(t->a, &lang_cell_desc, &run->cells);
        c->text = lang_str_copy(t->a, str_slice(s, i, 1));
        c->width = 1;
    }
    lang_draw_op_set_run(typed_op(t, d), run);
    return run;
}

TEST(a_run_keeps_its_link_and_says_whether_its_row_wraps) {
    struct typed_case t;
    typed_case_init(&t, 6, 3);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    struct lang_run *run = typed_run_of(&t, d, 0, 0, "link");
    run->link = lang_new(t.a, &lang_link_desc);
    run->link->uri = lang_str_copy(t.a, STR("https://example.org"));
    run->link->id = lang_str_copy(t.a, STR("x"));
    run->wraps = true;
    // A wide cell that doesn't fit the row's end isn't drawn, and the run stops there.
    run = typed_run_of(&t, d, 4, 1, "z");
    struct lang_cell *wide = lang_list_push(t.a, &lang_cell_desc, &run->cells);
    wide->text = lang_str_copy(t.a, STR("\xe7\x8c\xab"));
    wide->width = 2;
    typed_apply(&t, d, nullptr, nullptr);

    CHECK_STR_EQ(typed_row(&t, 0), STR("linkaa"));
    CHECK_STR_EQ(typed_row(&t, 1), STR("bbbbzb"));
    CHECK((sessions_grid_get_line(&t.s.grid, t.s.grid.hsize)->flags & SESSIONS_GRID_LINE_WRAPPED) != 0);
    struct sessions_grid_cell gc;
    sessions_grid_view_get_cell(&t.s.grid, 1, 0, &gc);
    CHECK(gc.link != 0);
    struct sessions_hyperlink hl;
    sessions_hyperlink_init(&hl, t.a);
    CHECK(sessions_hyperlinks_get(t.s.hyperlinks, gc.link, &hl));
    CHECK_STR_EQ(buf_str(&hl.uri), STR("https://example.org"));
    CHECK_STR_EQ(buf_str(&hl.internal_id), STR("x"));
    sessions_hyperlink_drop(&hl);

    // A run to the row's end without wraps says the row doesn't go on.
    d = lang_new(t.a, &lang_draw_desc);
    typed_run_of(&t, d, 0, 0, "abcdef");
    typed_apply(&t, d, nullptr, nullptr);
    CHECK((sessions_grid_get_line(&t.s.grid, t.s.grid.hsize)->flags & SESSIONS_GRID_LINE_WRAPPED) == 0);
    typed_case_drop(&t);
}

static void typed_scroll_of(struct typed_case *t, struct lang_draw *d, uint32_t top, uint32_t bottom, uint32_t left,
                            uint32_t right, int32_t lines) {
    struct lang_scroll *c = lang_new(t->a, &lang_scroll_desc);
    *c = (struct lang_scroll){.top = top, .bottom = bottom, .left = left, .right = right, .lines = lines};
    lang_draw_op_set_scroll(typed_op(t, d), c);
}

TEST(scroll_moves_a_boxs_rows_up_or_down) {
    struct typed_case t;
    typed_case_init(&t, 4, 5);
    // The whole width, rows 1 to 3, up one: b goes, a blank comes in at the bottom.
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    typed_scroll_of(&t, d, 1, 3, 0, 3, 1);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("aaaa"));
    CHECK_STR_EQ(typed_row(&t, 1), STR("cccc"));
    CHECK_STR_EQ(typed_row(&t, 2), STR("dddd"));
    CHECK_STR_EQ(typed_row(&t, 3), STR("    "));
    CHECK_STR_EQ(typed_row(&t, 4), STR("eeee"));
    // The program's scroll region is as it was.
    CHECK_EQ(t.s.rupper, 0);
    CHECK_EQ(t.s.rlower, 4);

    // Down two in the whole screen.
    d = lang_new(t.a, &lang_draw_desc);
    typed_scroll_of(&t, d, 0, 4, 0, 3, -2);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("    "));
    CHECK_STR_EQ(typed_row(&t, 1), STR("    "));
    CHECK_STR_EQ(typed_row(&t, 2), STR("aaaa"));
    CHECK_STR_EQ(typed_row(&t, 3), STR("cccc"));
    CHECK_STR_EQ(typed_row(&t, 4), STR("dddd"));
    typed_case_drop(&t);
}

TEST(scroll_in_a_narrow_box_leaves_the_rest_of_its_rows) {
    struct typed_case t;
    typed_case_init(&t, 4, 4);
    // Columns 1 and 2 of rows 0 to 2, up one, then of rows 1 to 3 down one.
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    typed_scroll_of(&t, d, 0, 2, 1, 2, 1);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("abba"));
    CHECK_STR_EQ(typed_row(&t, 1), STR("bccb"));
    CHECK_STR_EQ(typed_row(&t, 2), STR("c  c"));
    CHECK_STR_EQ(typed_row(&t, 3), STR("dddd"));
    d = lang_new(t.a, &lang_draw_desc);
    typed_scroll_of(&t, d, 1, 3, 1, 2, -1);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("abba"));
    CHECK_STR_EQ(typed_row(&t, 1), STR("b  b"));
    CHECK_STR_EQ(typed_row(&t, 2), STR("cccc"));
    CHECK_STR_EQ(typed_row(&t, 3), STR("d  d"));
    typed_case_drop(&t);
}

static void typed_shift_of(struct typed_case *t, struct lang_draw *d, uint32_t row, uint32_t col, uint32_t right,
                           int32_t cells) {
    struct lang_shift *c = lang_new(t->a, &lang_shift_desc);
    *c = (struct lang_shift){.row = row, .col = col, .right = right, .cells = cells};
    lang_draw_op_set_shift(typed_op(t, d), c);
}

TEST(shift_moves_a_rows_cells_right_or_left) {
    struct typed_case t;
    typed_case_init(&t, 6, 2);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    typed_run_of(&t, d, 0, 0, "abcdef");
    typed_run_of(&t, d, 0, 1, "abcdef");
    // To the row's end: inserted and deleted as a terminal does.
    typed_shift_of(&t, d, 0, 1, 5, 2);
    // Short of it: only those cells move.
    typed_shift_of(&t, d, 1, 1, 3, -1);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("a  bcd"));
    CHECK_STR_EQ(typed_row(&t, 1), STR("acd ef"));

    d = lang_new(t.a, &lang_draw_desc);
    typed_shift_of(&t, d, 0, 0, 5, -3);
    typed_shift_of(&t, d, 1, 0, 2, 1);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("bcd   "));
    CHECK_STR_EQ(typed_row(&t, 1), STR(" ac ef"));
    typed_case_drop(&t);
}

TEST(a_rows_size_is_set_and_set_back) {
    struct typed_case t;
    typed_case_init(&t, 6, 3);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    struct lang_row_size *size = lang_new(t.a, &lang_row_size_desc);
    size->row = 1;
    size->size = lang_line_size_double_top;
    lang_draw_op_set_line_size(typed_op(&t, d), size);
    typed_apply(&t, d, nullptr, nullptr);
    uint32_t flags = sessions_grid_get_line(&t.s.grid, t.s.grid.hsize + 1)->flags;
    CHECK((flags & SESSIONS_GRID_LINE_SIZE) == SESSIONS_GRID_LINE_DOUBLE_TOP);
    CHECK_EQ(sessions_screen_line_size_x(&t.s, 1), 3);
    CHECK((sessions_grid_get_line(&t.s.grid, t.s.grid.hsize)->flags & SESSIONS_GRID_LINE_SIZE) == 0);

    d = lang_new(t.a, &lang_draw_desc);
    size = lang_new(t.a, &lang_row_size_desc);
    size->row = 1;
    lang_draw_op_set_line_size(typed_op(&t, d), size);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK((sessions_grid_get_line(&t.s.grid, t.s.grid.hsize + 1)->flags & SESSIONS_GRID_LINE_SIZE) == 0);
    typed_case_drop(&t);
}

TEST(the_cursor_takes_its_shape_blinking_and_colour) {
    struct typed_case t;
    typed_case_init(&t, 6, 3);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    struct lang_cursor *cursor = lang_new(t.a, &lang_cursor_desc);
    cursor->col = 4;
    cursor->row = 2;
    cursor->visible = true;
    cursor->shape = lang_cursor_bar;
    cursor->blinking = true;
    cursor->colour = lang_new(t.a, &lang_colour_desc);
    cursor->colour->kind = lang_colour_rgb;
    cursor->colour->value = 0xff8000;
    lang_draw_op_set_cursor(typed_op(&t, d), cursor);
    // The cursor applies last, wherever it comes in the draw.
    typed_run_of(&t, d, 0, 0, "x");
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_EQ(t.s.cx, 4);
    CHECK_EQ(t.s.cy, 2);
    CHECK_EQ(t.s.cstyle, SESSIONS_SCREEN_CURSOR_BAR);
    CHECK((t.s.mode & SESSIONS_MODE_CURSOR_BLINKING) != 0);
    CHECK((t.s.mode & SESSIONS_MODE_CURSOR) != 0);
    CHECK_EQ(t.s.ccolour, 0xff8000 | SESSIONS_COLOUR_FLAG_RGB);

    // The default shape, steady and of no colour; a draw with no cursor leaves it where it was.
    d = lang_new(t.a, &lang_draw_desc);
    cursor = lang_new(t.a, &lang_cursor_desc);
    cursor->col = 1;
    cursor->visible = true;
    lang_draw_op_set_cursor(typed_op(&t, d), cursor);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_EQ(t.s.cstyle, SESSIONS_SCREEN_CURSOR_DEFAULT);
    CHECK((t.s.mode & SESSIONS_MODE_CURSOR_BLINKING) == 0);
    CHECK_EQ(t.s.ccolour, -1);
    d = lang_new(t.a, &lang_draw_desc);
    typed_run_of(&t, d, 2, 2, "yy");
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_EQ(t.s.cx, 1);
    CHECK_EQ(t.s.cy, 0);
    typed_case_drop(&t);
}

TEST(sync_begins_and_ends_a_synchronized_update) {
    struct typed_case t;
    typed_case_init(&t, 4, 2);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    struct lang_sync *sync = lang_new(t.a, &lang_sync_desc);
    sync->begin = true;
    lang_draw_op_set_sync(typed_op(&t, d), sync);
    typed_apply(&t, d, nullptr, nullptr);
    CHECK((t.s.mode & SESSIONS_MODE_SYNC) != 0);
    d = lang_new(t.a, &lang_draw_desc);
    lang_draw_op_set_sync(typed_op(&t, d), lang_new(t.a, &lang_sync_desc));
    typed_apply(&t, d, nullptr, nullptr);
    CHECK((t.s.mode & SESSIONS_MODE_SYNC) == 0);
    typed_case_drop(&t);
}

static void typed_count_place(struct sessions_screen_write *w, struct sessions_write_target *h,
                              const struct lang_image_place *place, void *data) {
    (void)w;
    (void)h;
    *(uint32_t *)data += place->id;
}

TEST(a_picture_placed_goes_to_the_caller) {
    struct typed_case t;
    typed_case_init(&t, 4, 2);
    struct lang_draw *d = lang_new(t.a, &lang_draw_desc);
    struct lang_image_place *place = lang_new(t.a, &lang_image_place_desc);
    place->id = 7;
    lang_draw_op_set_image_place(typed_op(&t, d), place);
    uint32_t placed = 0;
    typed_apply(&t, d, typed_count_place, &placed);
    CHECK_EQ(placed, 7);

    // With no one to take it, it is passed over.
    d = lang_new(t.a, &lang_draw_desc);
    lang_draw_op_set_image_place(typed_op(&t, d), lang_new(t.a, &lang_image_place_desc));
    typed_apply(&t, d, nullptr, nullptr);
    CHECK_STR_EQ(typed_row(&t, 0), STR("aaaa"));
    typed_case_drop(&t);
}
