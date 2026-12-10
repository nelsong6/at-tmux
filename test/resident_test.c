// Residents' menus (resident.h): a popup's keys and clicks as resident.proto's, a menu's cells drawn
// into a screen, the picker's text rows read back typed, and a menu's round trip through a provider:
// its start, input, size and close going out, its cells and end coming back to the popup.
#include <ammon_test.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/job.h"
#include "sessions/mouse.h"
#include "sessions/popup.h"
#include "sessions/resident.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/typed.h"

#include "command_world.h"

// --- Keys and clicks ------------------------------------------------------------------------------

// The key's text, or "" for a named key.
static str key_text(const struct lang_key *k) {
    const str *text = lang_key_get_text(k);
    return text == nullptr ? STR("") : *text;
}

static enum lang_named_key key_named(const struct lang_key *k) {
    const enum lang_named_key *named = lang_key_get_named(k);
    return named == nullptr ? lang_key_none : *named;
}

static struct lang_key *key_of(platform_key_code key) {
    struct lang_key *k = nullptr;
    if (!sessions_typed_key(alloc_heap(), key, &k)) {
        fault("no key for %llx", (unsigned long long)key);
    }
    return k;
}

TEST(keys_go_as_text_or_named_with_their_modifiers) {
    struct allocator *a = alloc_heap();
    struct lang_key *k = key_of('a');
    CHECK_STR_EQ(key_text(k), STR("a"));
    CHECK(!k->ctrl && !k->meta && !k->shift);
    lang_free(a, &lang_key_desc, k);

    // A C0 control is its letter with Ctrl, as is the letter Ctrl was held for.
    k = key_of(1);
    CHECK_STR_EQ(key_text(k), STR("a"));
    CHECK(k->ctrl);
    lang_free(a, &lang_key_desc, k);
    k = key_of('a' | PLATFORM_KEYC_CTRL | PLATFORM_KEYC_META);
    CHECK_STR_EQ(key_text(k), STR("a"));
    CHECK(k->ctrl && k->meta);
    lang_free(a, &lang_key_desc, k);

    k = key_of(PLATFORM_C0_CR);
    CHECK(key_named(k) == lang_key_enter);
    lang_free(a, &lang_key_desc, k);
    k = key_of(PLATFORM_C0_ESC);
    CHECK(key_named(k) == lang_key_escape);
    CHECK(!k->ctrl);
    lang_free(a, &lang_key_desc, k);
    k = key_of(0x7f);
    CHECK(key_named(k) == lang_key_backspace);
    lang_free(a, &lang_key_desc, k);
    k = key_of(PLATFORM_KEYC_UP | PLATFORM_KEYC_SHIFT);
    CHECK(key_named(k) == lang_key_up);
    CHECK(k->shift);
    lang_free(a, &lang_key_desc, k);
    k = key_of(PLATFORM_KEYC_F1 + 4);
    CHECK(key_named(k) == lang_key_f5);
    lang_free(a, &lang_key_desc, k);
    k = key_of(PLATFORM_KEYC_KP_ENTER);
    CHECK(key_named(k) == lang_key_kp_enter);
    CHECK(k->keypad);
    lang_free(a, &lang_key_desc, k);

    // A character past ASCII goes as its UTF-8.
    k = key_of(0xe9);
    CHECK_STR_EQ(key_text(k), STR("\xc3\xa9"));
    lang_free(a, &lang_key_desc, k);

    // A paste's marks and a click are not keys.
    struct lang_key *none = nullptr;
    CHECK(!sessions_typed_key(a, PLATFORM_KEYC_PASTE_START, &none));
    CHECK(!sessions_typed_key(a, PLATFORM_KEYC_MOUSE, &none));
    CHECK(none == nullptr);
}

TEST(clicks_say_their_button_action_and_place) {
    struct allocator *a = alloc_heap();
    // A press of the left button, the old way.
    struct sessions_mouse m = {.b = SESSIONS_MOUSE_BUTTON_1, .sgr_type = ' '};
    struct lang_mouse *out = sessions_typed_mouse(a, &m, 3, 4);
    CHECK_EQ(out->col, 3);
    CHECK_EQ(out->row, 4);
    CHECK(out->button == lang_mouse_button_left);
    CHECK(out->action == lang_mouse_press);
    lang_free(a, &lang_mouse_desc, out);

    // An old release names no button: the last event's was let go.
    m = (struct sessions_mouse){.b = 3, .lb = SESSIONS_MOUSE_BUTTON_3, .sgr_type = ' '};
    out = sessions_typed_mouse(a, &m, 0, 0);
    CHECK(out->button == lang_mouse_button_right);
    CHECK(out->action == lang_mouse_release);
    lang_free(a, &lang_mouse_desc, out);

    // SGR says a release in its final byte and keeps the button.
    m = (struct sessions_mouse){.sgr_type = 'm', .sgr_b = SESSIONS_MOUSE_BUTTON_2 | SESSIONS_MOUSE_MASK_CTRL};
    out = sessions_typed_mouse(a, &m, 1, 1);
    CHECK(out->button == lang_mouse_button_middle);
    CHECK(out->action == lang_mouse_release);
    CHECK(out->ctrl);
    lang_free(a, &lang_mouse_desc, out);

    // A drag is motion; the wheel is a button.
    m = (struct sessions_mouse){.sgr_type = 'M', .sgr_b = SESSIONS_MOUSE_BUTTON_1 | SESSIONS_MOUSE_MASK_DRAG};
    out = sessions_typed_mouse(a, &m, 0, 0);
    CHECK(out->action == lang_mouse_motion);
    lang_free(a, &lang_mouse_desc, out);
    m = (struct sessions_mouse){.sgr_type = 'M', .sgr_b = SESSIONS_MOUSE_WHEEL_DOWN};
    out = sessions_typed_mouse(a, &m, 0, 0);
    CHECK(out->button == lang_mouse_button_wheel_down);
    CHECK(out->action == lang_mouse_press);
    lang_free(a, &lang_mouse_desc, out);
}

// --- Cells ---------------------------------------------------------------------------------------

static struct lang_colour *colour(struct allocator *a, enum lang_colour_kind kind, uint32_t value) {
    struct lang_colour *c = lang_new(a, &lang_colour_desc);
    c->kind = kind;
    c->value = value;
    return c;
}

// A run of text at (col, row), a cell a byte.
static struct lang_run *run_of(struct allocator *a, struct lang_draw *d, uint32_t col, uint32_t row, const char *text) {
    struct lang_run *run = lang_new(a, &lang_run_desc);
    run->col = col;
    run->row = row;
    str t = str_from(text);
    for (size_t i = 0; i < t.len; i++) {
        struct lang_cell *c = lang_list_push(a, &lang_cell_desc, &run->cells);
        c->text = lang_str_copy(a, str_slice(t, i, 1));
        c->width = 1;
    }
    lang_draw_op_set_run(lang_list_push(a, &lang_draw_op_desc, &d->ops), run);
    return run;
}

// Row y of the screen as text.
static void row_text(const struct sessions_screen *s, uint32_t y, struct buf *out) {
    buf_clear(out);
    for (uint32_t x = 0; x < s->grid.sx; x++) {
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(&s->grid, x, y, &gc);
        buf_put(out, sessions_utf8_bytes(&gc.data));
    }
}

TEST(a_menus_cells_are_drawn_where_it_put_them) {
    struct allocator *a = alloc_heap();
    struct sessions_screen s;
    sessions_screen_init(&s, a, 6, 3, 0);
    struct sessions_write_target h = {.screen = &s};
    struct sessions_screen_write w;

    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    struct lang_run *run = run_of(a, d, 1, 0, "abc");
    run->style = lang_new(a, &lang_style_desc);
    run->style->fg = colour(a, lang_colour_indexed, 3);
    run->style->bg = colour(a, lang_colour_rgb, 0x102030);
    run->style->bright = true;
    run->style->underline = lang_underline_curly;
    run_of(a, d, 0, 2, "xyz");
    struct lang_cursor *cursor = lang_new(a, &lang_cursor_desc);
    cursor->col = 2;
    cursor->row = 1;
    cursor->visible = true;
    lang_draw_op_set_cursor(lang_list_push(a, &lang_draw_op_desc, &d->ops), cursor);
    sessions_screen_write_start(&w, &h);
    sessions_typed_draw(&w, &h, d, nullptr, nullptr);
    sessions_screen_write_stop(&w, &h);
    lang_free(a, &lang_draw_desc, d);

    struct buf row;
    buf_init(&row, a);
    row_text(&s, 0, &row);
    CHECK_STR_EQ(buf_str(&row), STR(" abc  "));
    row_text(&s, 2, &row);
    CHECK_STR_EQ(buf_str(&row), STR("xyz   "));
    struct sessions_grid_cell gc;
    sessions_grid_get_cell(&s.grid, 1, 0, &gc);
    CHECK_EQ(gc.fg, 3 | SESSIONS_COLOUR_FLAG_256);
    CHECK_EQ(gc.bg, 0x102030 | SESSIONS_COLOUR_FLAG_RGB);
    CHECK((gc.attr & SESSIONS_ATTR_BRIGHT) != 0);
    CHECK((gc.attr & SESSIONS_ATTR_UNDERSCORE_3) != 0);
    CHECK_EQ(s.cx, 2);
    CHECK_EQ(s.cy, 1);
    CHECK((s.mode & SESSIONS_MODE_CURSOR) != 0);

    // A clear blanks its box, a width of 0 nothing; a hidden cursor is hidden.
    d = lang_new(a, &lang_draw_desc);
    struct lang_clear *clear = lang_new(a, &lang_clear_desc);
    clear->col = 2;
    clear->row = 0;
    clear->cols = 1;
    clear->rows = 3;
    lang_draw_op_set_clear(lang_list_push(a, &lang_draw_op_desc, &d->ops), clear);
    cursor = lang_new(a, &lang_cursor_desc);
    lang_draw_op_set_cursor(lang_list_push(a, &lang_draw_op_desc, &d->ops), cursor);
    sessions_screen_write_start(&w, &h);
    sessions_typed_draw(&w, &h, d, nullptr, nullptr);
    sessions_screen_write_stop(&w, &h);
    lang_free(a, &lang_draw_desc, d);
    row_text(&s, 0, &row);
    CHECK_STR_EQ(buf_str(&row), STR(" a c  "));
    row_text(&s, 2, &row);
    CHECK_STR_EQ(buf_str(&row), STR("xy    "));
    CHECK((s.mode & SESSIONS_MODE_CURSOR) == 0);

    buf_drop(&row);
    sessions_screen_drop(&s);
}

// --- Rows ----------------------------------------------------------------------------------------

TEST(the_pickers_text_rows_read_back_typed) {
    struct allocator *a = alloc_heap();
    struct lang_picker_open *rows = lang_new(a, &lang_picker_open_desc);
    struct lang_row *r = lang_list_push(a, &lang_row_desc, &rows->rows);
    r->name = lang_str_copy(a, STR("new"));
    r->description = lang_str_copy(a, STR("a new tab"));
    r->id = 7;
    lang_strs_push(a, &r->tags, STR("tab"));
    lang_strs_push(a, &r->tags, STR("window"));
    r = lang_list_push(a, &lang_row_desc, &rows->rows);
    r->depth = 1;
    r->name = lang_str_copy(a, STR("rename"));
    r->hint = lang_str_copy(a, STR("name"));
    r->id = 8;
    struct buf text;
    buf_init(&text, a);
    sessions_answer_picker_rows(rows->rows.items, rows->rows.len, &text);

    struct lang_picker_open *back = lang_new(a, &lang_picker_open_desc);
    sessions_answer_picker_parse_rows(a, buf_str(&text), back);
    CHECK(lang_equal(&lang_picker_open_desc, rows, back));

    // A line that isn't a row is read as best it can be; an empty one is none.
    lang_free(a, &lang_picker_open_desc, back);
    back = lang_new(a, &lang_picker_open_desc);
    sessions_answer_picker_parse_rows(a, STR("just text\r\n\nx\t\t\t\t12\n"), back);
    CHECK_EQ(back->rows.len, 2);
    CHECK_STR_EQ(back->rows.items[0].name, STR(""));
    CHECK_EQ(back->rows.items[0].depth, 0);
    CHECK_EQ(back->rows.items[1].depth, 0);
    CHECK_STR_EQ(back->rows.items[1].name, STR(""));
    CHECK_EQ(back->rows.items[1].id, 12);

    buf_drop(&text);
    lang_free(a, &lang_picker_open_desc, back);
    lang_free(a, &lang_picker_open_desc, rows);
}

// --- A menu's round trip -------------------------------------------------------------------------

// A provider that keeps what it is sent.
struct fake_provider {
    struct allocator *a;
    bool refuse;
    struct buf program;
    struct lang_menu_start *start;
    struct lang_to_resident *sent[16];
    size_t nsent;
    uint32_t pane_menu;
    uint32_t pane;
};

static bool fake_start(struct sessions_core *core, void *self, str program, struct lang_menu_start *start) {
    (void)core;
    struct fake_provider *f = self;
    if (f->refuse) {
        lang_free(f->a, &lang_menu_start_desc, start);
        return false;
    }
    buf_clear(&f->program);
    buf_put(&f->program, program);
    lang_free(f->a, &lang_menu_start_desc, f->start);
    f->start = start;
    return true;
}

static void fake_send(struct sessions_core *core, void *self, struct lang_to_resident *message) {
    (void)core;
    struct fake_provider *f = self;
    if (f->nsent == sizeof f->sent / sizeof f->sent[0]) {
        fault("the fake provider was sent too much");
    }
    f->sent[f->nsent++] = message;
}

static void fake_set_pane(struct sessions_core *core, void *self, uint32_t menu, uint32_t pane_plus_one) {
    (void)core;
    struct fake_provider *f = self;
    f->pane_menu = menu;
    f->pane = pane_plus_one;
}

static uint32_t fake_over(const struct sessions_core *core, void *self, uint32_t job) {
    (void)core;
    (void)self;
    return job + 100;
}

static void fake_drop(struct fake_provider *f) {
    for (size_t i = 0; i < f->nsent; i++) {
        lang_free(f->a, &lang_to_resident_desc, f->sent[i]);
    }
    lang_free(f->a, &lang_menu_start_desc, f->start);
    buf_drop(&f->program);
}

// What the job's owner was told.
struct told {
    size_t draws;
    size_t ops;
    bool completed;
    int32_t status;
    struct buf output;
    struct lang_picker_answer *pick;
};

static void told_draw(struct sessions_core *core, uint32_t job, const struct lang_draw *draw, void *data) {
    (void)core;
    (void)job;
    struct told *t = data;
    t->draws++;
    t->ops += draw->ops.len;
}

static void told_complete(struct sessions_core *core, uint32_t job, void *data) {
    struct told *t = data;
    t->completed = true;
    struct platform_exit_status st;
    if (sessions_job_status(core, job, &st)) {
        t->status = st.code;
    }
    sessions_job_take_input(core, job, &t->output);
    t->pick = sessions_job_resident_take_pick(core, job);
}

static struct lang_from_resident *exit_of(struct allocator *a, uint32_t menu, int32_t code, const uint32_t *row,
                                          str output) {
    struct lang_menu_exit *e = lang_new(a, &lang_menu_exit_desc);
    e->menu = menu;
    e->code = code;
    e->output = lang_str_copy(a, output);
    if (row != nullptr) {
        e->pick = lang_new(a, &lang_picker_answer_desc);
        lang_picker_answer_set_row(e->pick, *row);
        e->pick->text = lang_str_copy(a, STR("typed"));
    }
    struct lang_from_resident *from = lang_new(a, &lang_from_resident_desc);
    lang_from_resident_set_exit(from, e);
    return from;
}

static struct lang_from_resident *draw_of(struct allocator *a, uint32_t menu, const char *text) {
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 0, 0, text);
    struct lang_menu_draw *md = lang_new(a, &lang_menu_draw_desc);
    md->menu = menu;
    md->draw = d;
    struct lang_from_resident *from = lang_new(a, &lang_from_resident_desc);
    lang_from_resident_set_draw(from, md);
    return from;
}

TEST(a_menu_goes_out_typed_and_its_end_comes_back) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world_core();
    struct fake_provider f = {.a = a};
    buf_init(&f.program, a);
    struct sessions_popup_provider p = {
        .self = &f, .start = fake_start, .send = fake_send, .set_pane = fake_set_pane, .over = fake_over};

    // No provider: no menu.
    struct told t = {0};
    buf_init(&t.output, a);
    struct sessions_job_callbacks cb = {.complete = told_complete, .draw = told_draw, .data = &t};
    uint32_t job = 0;
    str args[] = {STR("pick"), STR("--prompt")};
    CHECK(!sessions_job_run_resident(core, STR("fzt-automate"), args, 2, nullptr, &cb, 40, 10, nullptr, 0, &job));

    sessions_popup_provider_register(core, &p);
    struct lang_row row = {.name = STR("one"), .depth = 0, .id = 5};
    str cwd = STR("C:/work");
    CHECK(sessions_job_run_resident(core, STR("fzt-automate"), args, 2, &cwd, &cb, 40, 10, &row, 1, &job));
    CHECK(sessions_job_is_resident(core, job));
    CHECK_STR_EQ(buf_str(&f.program), STR("fzt-automate"));
    CHECK_EQ(f.start->menu, job);
    CHECK_EQ(f.start->cols, 40);
    CHECK_EQ(f.start->rows, 10);
    CHECK_EQ(f.start->args.len, 2);
    CHECK_STR_EQ(f.start->args.items[1], STR("--prompt"));
    CHECK_EQ(f.start->items.len, 1);
    CHECK_STR_EQ(f.start->items.items[0].name, STR("one"));
    CHECK_EQ(f.start->items.items[0].id, 5);
    CHECK_STR_EQ(f.start->working_directory, STR("C:/work"));

    // The same size is told nothing; another is.
    sessions_job_resize(core, job, 40, 10);
    CHECK_EQ(f.nsent, 0);
    sessions_job_resize(core, job, 30, 8);
    CHECK_EQ(f.nsent, 1);
    const struct lang_menu_resize *rs = lang_to_resident_get_resize(f.sent[0]);
    CHECK(rs != nullptr && rs->menu == job && rs->size->cols == 30 && rs->size->rows == 8);

    // Input goes with the menu's number; bytes are dropped.
    struct lang_menu_input *in = lang_new(a, &lang_menu_input_desc);
    lang_menu_input_set_key(in, key_of(PLATFORM_KEYC_DOWN));
    sessions_job_resident_input(core, job, in);
    sessions_job_write(core, job, STR("j"));
    CHECK_EQ(f.nsent, 2);
    const struct lang_menu_input *sent = lang_to_resident_get_input(f.sent[1]);
    CHECK(sent != nullptr && sent->menu == job && lang_menu_input_get_key(sent) != nullptr);

    sessions_job_set_pane(core, job, 4);
    CHECK_EQ(f.pane_menu, job);
    CHECK_EQ(f.pane, 4);

    // Its cells reach the owner; another menu's are passed over.
    sessions_resident_answer(core, draw_of(a, job, "hi"));
    sessions_resident_answer(core, draw_of(a, job + 1, "no"));
    CHECK_EQ(t.draws, 1);
    CHECK_EQ(t.ops, 1);

    // Its end: the code, output and pick are the owner's, the job goes, and no close follows.
    uint32_t picked = 5;
    sessions_resident_answer(core, exit_of(a, job, 0, &picked, STR("5\ttyped\n")));
    CHECK(t.completed);
    CHECK_EQ(t.status, 0);
    CHECK_STR_EQ(buf_str(&t.output), STR("5\ttyped\n"));
    CHECK(t.pick != nullptr && lang_picker_answer_get_row(t.pick) != nullptr);
    CHECK_STR_EQ(t.pick->text, STR("typed"));
    CHECK(sessions_job_get(core, job) == nullptr);
    CHECK_EQ(f.nsent, 2);
    lang_free(a, &lang_picker_answer_desc, t.pick);

    // A menu whose popup goes first is closed; one lost ends with code 1 and says why.
    t = (struct told){.output = t.output};
    buf_clear(&t.output);
    CHECK(sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));
    sessions_job_free(core, job);
    CHECK_EQ(f.nsent, 3);
    CHECK(lang_to_resident_get_close(f.sent[2]) != nullptr);
    CHECK(!t.completed);
    CHECK(sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));
    sessions_resident_lost(core, job, STR("\r\nThe menu's program ended (3).\r\n"));
    CHECK_EQ(t.draws, 1);
    CHECK(t.completed);
    CHECK_EQ(t.status, 1);
    CHECK(t.pick == nullptr);
    CHECK_EQ(f.nsent, 3);

    // A provider that opens none.
    f.refuse = true;
    CHECK(!sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));

    buf_drop(&t.output);
    fake_drop(&f);
    sessions_core_drop(core);
}

// What a popup's owner was told as it closed.
struct closed_with {
    bool closed;
    int32_t status;
    bool picked;
    uint32_t row;
    struct buf output;
};

static void popup_closed_with(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick,
                              str output, void *data) {
    (void)core;
    struct closed_with *c = data;
    c->closed = true;
    c->status = status;
    const uint32_t *row = pick == nullptr ? nullptr : lang_picker_answer_get_row(pick);
    c->picked = row != nullptr;
    c->row = row == nullptr ? 0 : *row;
    buf_put(&c->output, output);
}

TEST(a_popup_sends_a_resident_typed_keys_and_shows_its_cells) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world();
    struct fake_provider f = {.a = a};
    buf_init(&f.program, a);
    struct sessions_popup_provider p = {
        .self = &f, .start = fake_start, .send = fake_send, .set_pane = fake_set_pane, .over = fake_over};
    sessions_popup_provider_register(core, &p);

    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, client);
    c->has_session = true;
    c->session = 1;
    c->tty->sx = 80;
    c->tty->sy = 24;

    struct closed_with cw = {0};
    buf_init(&cw.output, a);
    struct sessions_popup_callback cb = {.closed = popup_closed_with, .data = &cw};
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_CLOSEEXITCANCEL, .lines = SESSIONS_BOX_LINES_NONE, .px = 0, .py = 0, .sx = 20, .sy = 5};
    str argv[] = {STR("fzt-automate"), STR("pick")};
    uint64_t id;
    CHECK(sessions_popup_display_resident(core, client, &spec, argv, 2, nullptr, nullptr, 0, &cb, &id));
    CHECK(f.start != nullptr);
    uint32_t menu = f.start->menu;
    CHECK_EQ(f.start->cols, 20);
    CHECK_EQ(f.start->rows, 5);

    // A key, then a paste gathered whole.
    c = sessions_core_client(core, client);
    struct sessions_client_key ev = {.key = 'q'};
    buf_init(&ev.buf, a);
    CHECK_EQ(c->overlay->ops->key(core, client, c->overlay->data, &ev), 0);
    const platform_key_code paste[] = {PLATFORM_KEYC_PASTE_START, 'h', 0xe9, PLATFORM_KEYC_PASTE_END};
    for (size_t i = 0; i < sizeof paste / sizeof paste[0]; i++) {
        ev.key = paste[i];
        CHECK_EQ(c->overlay->ops->key(core, client, c->overlay->data, &ev), 0);
    }
    // Escape goes to the menu, not closing the popup.
    ev.key = PLATFORM_C0_ESC;
    CHECK_EQ(c->overlay->ops->key(core, client, c->overlay->data, &ev), 0);
    buf_drop(&ev.buf);
    CHECK_EQ(f.nsent, 3);
    const struct lang_menu_input *in = lang_to_resident_get_input(f.sent[0]);
    CHECK(in != nullptr && in->menu == menu);
    CHECK_STR_EQ(key_text(lang_menu_input_get_key(in)), STR("q"));
    in = lang_to_resident_get_input(f.sent[1]);
    CHECK(in != nullptr && lang_menu_input_get_paste(in) != nullptr);
    CHECK_STR_EQ(lang_menu_input_get_paste(in)->text, STR("h\xc3\xa9"));
    in = lang_to_resident_get_input(f.sent[2]);
    CHECK(in != nullptr && key_named(lang_menu_input_get_key(in)) == lang_key_escape);

    // Its cells show in the popup.
    sessions_resident_answer(core, draw_of(a, menu, "pick me"));
    CHECK(sessions_popup_present(core, client));

    // Its end closes the popup (code 0) with its pick and output.
    uint32_t row = 2;
    sessions_resident_answer(core, exit_of(a, menu, 0, &row, STR("2\n")));
    CHECK(!sessions_popup_present(core, client));
    CHECK(cw.closed);
    CHECK_EQ(cw.status, 0);
    CHECK(cw.picked);
    CHECK_EQ(cw.row, 2);
    CHECK_STR_EQ(buf_str(&cw.output), STR("2\n"));
    // Ended: no close is sent.
    CHECK_EQ(f.nsent, 3);

    buf_drop(&cw.output);
    fake_drop(&f);
    sessions_core_drop(core);
}
