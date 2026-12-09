// Writing into a screen (screen/write.rs's tests).
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/screen_write.h"

// A command that reached the recording pane's terminals.
struct rec_cmd {
    enum sessions_tty_cmd cmd;
    uint32_t ocx;
    uint32_t ocy;
    uint32_t num;
    struct buf text;
};

// A pane that records what reaches its terminals.
struct rec {
    struct sessions_screen s;
    struct rec_cmd cmds[256];
    size_t ncmds;
    uint32_t redraws;
};

static bool rec_yes(void *self) {
    (void)self;
    return true;
}

static void rec_tty(void *self, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx) {
    struct rec *r = self;
    if (r->ncmds == sizeof r->cmds / sizeof r->cmds[0]) {
        fault("too many commands recorded");
    }
    struct rec_cmd *c = &r->cmds[r->ncmds++];
    c->cmd = cmd;
    c->ocx = ctx->ocx;
    c->ocy = ctx->ocy;
    c->num = ctx->num;
    buf_init(&c->text, alloc_heap());
    if (ctx->data.kind == SESSIONS_CTX_DATA_BYTES) {
        buf_put(&c->text, ctx->data.bytes);
    } else {
        buf_put(&c->text, sessions_utf8_bytes(&ctx->cell.data));
    }
}

static void rec_redraw(void *self) {
    struct rec *r = self;
    r->redraws++;
}

static const struct sessions_write_target_ops rec_ops = {
    .is_pane = rec_yes,
    .is_active_pane = rec_yes,
    .tty = rec_tty,
    .redraw = rec_redraw,
};

static struct rec *rec_new(uint32_t sx, uint32_t sy, uint32_t hlimit) {
    struct rec *r = ALLOC_ZEROED(alloc_heap(), struct rec, 1);
    sessions_screen_init(&r->s, alloc_heap(), sx, sy, hlimit);
    return r;
}

static struct sessions_write_target rec_target(struct rec *r) {
    return (struct sessions_write_target){.screen = &r->s, .ops = &rec_ops, .self = r};
}

static void rec_drop(struct rec *r) {
    for (size_t i = 0; i < r->ncmds; i++) {
        buf_drop(&r->cmds[i].text);
    }
    sessions_screen_drop(&r->s);
    ALLOC_DROP(alloc_heap(), r, 1);
}

static size_t rec_count(const struct rec *r, enum sessions_tty_cmd cmd) {
    size_t n = 0;
    for (size_t i = 0; i < r->ncmds; i++) {
        if (r->cmds[i].cmd == cmd) {
            n++;
        }
    }
    return n;
}

// Writes each character of text as a plain cell, collected or not.
static void plain(struct sessions_screen_write *w, struct sessions_write_target *h, str text, bool collect) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(text, &l);
    for (size_t i = 0; i < l.len; i++) {
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.data = l.items[i];
        if (collect) {
            sessions_screen_write_collect_add(w, h, &gc);
        } else {
            sessions_screen_write_cell(w, h, &gc);
        }
    }
    sessions_utf8_list_drop(&l);
}

// A visible row, trimmed of trailing spaces.
static void check_row(const char *file, int line, const struct sessions_screen *s, uint32_t y, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_view_string_cells(&s->grid, 0, y, s->grid.sx, &b);
    size_t len = b.len;
    while (len > 0 && b.ptr[len - 1] == ' ') {
        len--;
    }
    str got = str_slice(buf_str(&b), 0, len);
    if (!str_eq(got, want)) {
        ammon_test_fail(file, line, "row %u is \"%.*s\", want \"%.*s\"", y, (int)got.len, got.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

#define CHECK_ROW(s, y, want) check_row(__FILE__, __LINE__, (s), (y), STR(want))

static str cell_bytes(const struct sessions_screen *s, uint32_t x, uint32_t y, struct sessions_grid_cell *gc) {
    sessions_grid_view_get_cell(&s->grid, x, y, gc);
    return sessions_utf8_bytes(&gc->data);
}

TEST(collected_text_is_one_run) {
    struct rec *r = rec_new(10, 3, 0);
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    plain(&w, &h, STR("hello"), true);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&r->s, 0, "hello");
    CHECK_EQ(r->s.cx, 5);
    CHECK_EQ(rec_count(r, SESSIONS_TTY_CELLS), 1);
    for (size_t i = 0; i < r->ncmds; i++) {
        if (r->cmds[i].cmd == SESSIONS_TTY_CELLS) {
            CHECK_EQ(r->cmds[i].ocx, 0);
            CHECK_EQ(r->cmds[i].ocy, 0);
            CHECK_EQ(r->cmds[i].num, 5);
            CHECK_STR_EQ(buf_str(&r->cmds[i].text), STR("hello"));
        }
    }
    CHECK_EQ(r->cmds[0].cmd, SESSIONS_TTY_SYNC_START);
    rec_drop(r);
}

TEST(wrapping_and_scrolling) {
    struct rec *r = rec_new(4, 2, 10);
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    plain(&w, &h, STR("abcdefghij"), true);
    sessions_screen_write_stop(&w, &h);
    struct sessions_screen *s = &r->s;
    CHECK_EQ(s->grid.hsize, 1);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_string_cells(&s->grid, 0, 0, 4, nullptr, 0, nullptr, &b);
    CHECK_STR_EQ(buf_str(&b), STR("abcd"));
    buf_drop(&b);
    CHECK_ROW(s, 0, "efgh");
    CHECK_ROW(s, 1, "ij");
    CHECK((sessions_grid_get_line(&s->grid, 0)->flags & SESSIONS_GRID_LINE_WRAPPED) != 0);
    bool scrolled = false;
    for (size_t i = 0; i < r->ncmds; i++) {
        if (r->cmds[i].cmd == SESSIONS_TTY_SCROLL_UP && r->cmds[i].num == 1) {
            scrolled = true;
        }
    }
    CHECK(scrolled);
    rec_drop(r);
}

TEST(wide_characters_and_overwrite) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 6, 1, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    plain(&w, &h, STR("a世b"), false);
    CHECK_EQ(s.cx, 4);
    sessions_screen_write_cursor_move(&w, &h, 2, 0, false);
    plain(&w, &h, STR("x"), false);
    sessions_screen_write_stop(&w, &h);
    // Writing over the padding clears the character it belonged to.
    CHECK_ROW(&s, 0, "a xb");
    sessions_screen_drop(&s);
}

TEST(combining_marks_join_their_cell) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 6, 1, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    plain(&w, &h, STR("e\xcc\x81x"), false);
    sessions_screen_write_stop(&w, &h);
    struct sessions_grid_cell gc;
    CHECK_STR_EQ(cell_bytes(&s, 0, 0, &gc), STR("e\xcc\x81"));
    CHECK_ROW(&s, 0, "e\xcc\x81x");
    CHECK_EQ(s.cx, 2);
    sessions_screen_drop(&s);
}

TEST(regional_flags_become_two_wide) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 6, 1, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    plain(&w, &h, STR("🇬🇧z"), false);
    sessions_screen_write_stop(&w, &h);
    struct sessions_grid_cell gc;
    CHECK_STR_EQ(cell_bytes(&s, 0, 0, &gc), STR("🇬🇧"));
    CHECK_EQ(gc.data.width, 2);
    CHECK_STR_EQ(cell_bytes(&s, 2, 0, &gc), STR("z"));
    sessions_screen_drop(&s);
}

TEST(clears_and_lines) {
    struct rec *r = rec_new(5, 3, 0);
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    const str rows[] = {STR("abcde"), STR("fghij"), STR("klmno")};
    for (int32_t y = 0; y < 3; y++) {
        sessions_screen_write_cursor_move(&w, &h, 0, y, false);
        plain(&w, &h, rows[y], true);
        sessions_screen_write_collect_end(&w, &h);
    }
    sessions_screen_write_cursor_move(&w, &h, 2, 1, false);
    sessions_screen_write_clear_end_of_line(&w, &h, 8);
    sessions_screen_write_cursor_move(&w, &h, 0, 0, false);
    sessions_screen_write_delete_line(&w, &h, 1, 8);
    sessions_screen_write_cursor_move(&w, &h, 1, 0, false);
    sessions_screen_write_insert_character(&w, &h, 2, 8);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&r->s, 0, "f  g");
    CHECK_ROW(&r->s, 1, "klmno");
    CHECK_ROW(&r->s, 2, "");
    bool deleted = false;
    bool inserted = false;
    for (size_t i = 0; i < r->ncmds; i++) {
        const struct rec_cmd *c = &r->cmds[i];
        if (c->cmd == SESSIONS_TTY_DELETE_LINE && c->num == 1) {
            deleted = true;
        }
        if (c->cmd == SESSIONS_TTY_INSERT_CHARACTER && c->num == 2 && c->ocx == 1) {
            inserted = true;
        }
    }
    CHECK(deleted);
    CHECK(inserted);
    rec_drop(r);
}

TEST(region_scroll_and_reverse_index) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 3, 4, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    for (int32_t y = 0; y < 4; y++) {
        sessions_screen_write_cursor_move(&w, &h, 0, y, false);
        sessions_screen_write_putc(&w, &h, &sessions_grid_default_cell, (uint8_t)('0' + y));
    }
    sessions_screen_write_scroll_region(&w, &h, 1, 2);
    sessions_screen_write_cursor_move(&w, &h, 0, 2, false);
    sessions_screen_write_linefeed(&w, &h, false, 8);
    sessions_screen_write_cursor_move(&w, &h, 0, 1, false);
    sessions_screen_write_reverse_index(&w, &h, 8);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&s, 0, "0");
    CHECK_ROW(&s, 1, "");
    CHECK_ROW(&s, 2, "2");
    CHECK_ROW(&s, 3, "3");
    sessions_screen_drop(&s);
}

TEST(nputs_limits_and_text_wraps) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 3, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_nputs(&w, &h, 4, &sessions_grid_default_cell, STR("ab世c"));
    sessions_screen_write_cursor_move(&w, &h, 0, 1, false);
    // "three" is left over, so it fails, having written what fits.
    CHECK(!sessions_screen_write_text(&w, &h, 0, 6, 2, false, &sessions_grid_default_cell, STR("one two three")));
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&s, 0, "ab世");
    CHECK_ROW(&s, 1, "one");
    CHECK_ROW(&s, 2, "two");
    CHECK_EQ(sessions_screen_write_strlen(STR("a\tb世\x01")), 5);
    sessions_screen_drop(&s);
}

TEST(boxes) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 5, 3, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_box(&w, &h, 5, 3, SESSIONS_BOX_LINES_ROUNDED, nullptr, nullptr, nullptr);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&s, 0, "╭───╮");
    CHECK_ROW(&s, 1, "│   │");
    CHECK_ROW(&s, 2, "╰───╯");
    sessions_screen_drop(&s);
}

static void menu_draw(void *arg, struct sessions_screen_write *w, struct sessions_write_target *h,
                      const struct sessions_grid_cell *gc, uint32_t width, str text) {
    (void)arg;
    sessions_screen_write_nputs(w, h, width, gc, text);
}

TEST(menus_draw_their_items) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 5, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    const str items[] = {STR("one"), {nullptr, 0}, STR("-two")};
    const str title = STR("T");
    const struct sessions_format_draw fd = {.draw = menu_draw};
    sessions_screen_write_menu(&w, &h, items, 3, 4, &title, 0, SESSIONS_BOX_LINES_SIMPLE, &sessions_grid_default_cell,
                               nullptr, &sessions_grid_default_cell, &fd);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&s, 0, "+-T----+");
    CHECK_ROW(&s, 1, "| one  |");
    CHECK_ROW(&s, 2, "+------+");
    CHECK_ROW(&s, 3, "| two  |");
    struct sessions_grid_cell gc;
    sessions_grid_view_get_cell(&s.grid, 2, 3, &gc);
    CHECK((gc.attr & SESSIONS_ATTR_DIM) != 0);
    sessions_screen_drop(&s);
}

TEST(alternate_screen_redraws) {
    struct rec *r = rec_new(3, 2, 10);
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_putc(&w, &h, &sessions_grid_default_cell, 'm');
    sessions_screen_write_alternate_on(&w, &h, &sessions_grid_default_cell, true);
    sessions_screen_write_putc(&w, &h, &sessions_grid_default_cell, 'a');
    sessions_screen_write_alternate_off(&w, &h, nullptr, true);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&r->s, 0, "m");
    CHECK_EQ(r->redraws, 2);
    rec_drop(r);
}

TEST(sync_mode_draws_nothing) {
    struct rec *r = rec_new(5, 1, 0);
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_start_sync(&w, &h);
    plain(&w, &h, STR("abc"), true);
    // input.c ends a collection before anything that isn't a plain character.
    sessions_screen_write_collect_end(&w, &h);
    plain(&w, &h, STR("d"), false);
    sessions_screen_write_stop(&w, &h);
    CHECK_ROW(&r->s, 0, "abcd");
    CHECK_EQ(rec_count(r, SESSIONS_TTY_CELLS), 0);
    CHECK_EQ(rec_count(r, SESSIONS_TTY_CELL), 0);
    CHECK(sessions_screen_sync_expired(&r->s));
    rec_drop(r);
}

TEST(sixel_scrolls_to_fit) {
    struct rec *r = rec_new(4, 3, 10);
    struct sessions_sixel_image si;
    CHECK(sessions_sixel_parse(alloc_heap(), STR("q#0;2;100;0;0!2~-!2~"), 0, 1, 6, &si));
    struct sessions_write_target h = rec_target(r);
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_cursor_move(&w, &h, 0, 2, false);
    sessions_screen_write_sixel_image(&w, &h, si, 8);
    sessions_screen_write_stop(&w, &h);
    const struct sessions_image_list *ims = &r->s.images.images;
    CHECK_EQ(ims->len, 1);
    CHECK_EQ(ims->items[0].px, 0);
    CHECK_EQ(ims->items[0].py, 0);
    CHECK_EQ(r->s.cy, 2);
    CHECK_EQ(rec_count(r, SESSIONS_TTY_SIXEL_IMAGE), 1);
    rec_drop(r);
}

TEST(fallback_screen) {
    struct sessions_sixel_image si;
    CHECK(sessions_sixel_parse(alloc_heap(), STR("q#0;2;100;0;0!3~-!3~-!3~"), 0, 1, 6, &si));
    struct sessions_screen s;
    sessions_sixel_to_screen(alloc_heap(), &si, &s);
    CHECK_EQ(s.grid.sx, 3);
    CHECK_EQ(s.grid.sy, 3);
    struct sessions_grid_cell gc;
    CHECK_STR_EQ(cell_bytes(&s, 1, 1, &gc), STR("~"));
    CHECK_STR_EQ(cell_bytes(&s, 0, 0, &gc), STR("l"));
    sessions_screen_drop(&s);
    sessions_sixel_drop(&si);
}
