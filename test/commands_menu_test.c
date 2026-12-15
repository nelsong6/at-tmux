// menu open, popup open and picker open (the unit tests of commands/menu.rs): where a box opens,
// as cmd_display_menu_get_pos works it out, a popup's close flags, and a picker's rows and pick as
// the requests piece wrote them.
#include <test_harness.h>

#include "sessions/answer.h"
#include "sessions/commands.h"
#include "sessions/popup.h"

// A variable's value, or "(none)".
static str var(const struct sessions_menu_pos_vars *v, const char *name) {
    for (size_t i = 0; i < v->n; i++) {
        if (str_eq(v->v[i].key, str_from(name))) {
            return v->v[i].value;
        }
    }
    return STR("(none)");
}

// A position's text expanded with no core, as the Rust's expand_pos(None, ...).
static void expanded(const struct sessions_menu_pos_vars *v, str template, struct buf *out) {
    struct sessions_format_context ctx = {0};
    sessions_menu_cmd_expand_pos(nullptr, &ctx, v, template, out);
}

TEST(a_box_is_centred_and_kept_on_the_terminal) {
    struct sessions_menu_pos_facts f = {.tty_sx = 80, .tty_sy = 24, .status_at = -1, .pane_sx = 80, .pane_sy = 24};
    struct sessions_menu_pos_vars v;
    sessions_menu_cmd_pos_vars(&f, 20, 10, &v);
    CHECK_STR_EQ(var(&v, "popup_centre_x"), STR("29"));
    CHECK_STR_EQ(var(&v, "popup_centre_y"), STR("16"));
    CHECK_STR_EQ(var(&v, "popup_pane_right"), STR("60"));
    CHECK_STR_EQ(var(&v, "popup_pane_bottom"), STR("24"));
    CHECK_STR_EQ(var(&v, "popup_mouse_x"), STR("(none)"));
    struct buf x;
    struct buf y;
    buf_init(&x, alloc_heap());
    buf_init(&y, alloc_heap());
    expanded(&v, sessions_menu_cmd_x_template(nullptr), &x);
    expanded(&v, sessions_menu_cmd_y_template(nullptr), &y);
    // y is the box's bottom: 16 less its 10 rows.
    uint32_t px;
    uint32_t py;
    sessions_menu_cmd_place(buf_str(&x), buf_str(&y), 80, 24, 20, 10, &px, &py);
    CHECK_EQ(px, 29u);
    CHECK_EQ(py, 6u);
    // A number past the edge is pulled back; a negative one is 0.
    sessions_menu_cmd_place(STR("75"), STR("30"), 80, 24, 20, 10, &px, &py);
    CHECK_EQ(px, 60u);
    CHECK_EQ(py, 14u);
    sessions_menu_cmd_place(STR("-4"), STR("3"), 80, 24, 20, 10, &px, &py);
    CHECK_EQ(px, 0u);
    CHECK_EQ(py, 0u);
    buf_drop(&x);
    buf_drop(&y);
}

TEST(the_mouse_and_status_bar_give_their_variables) {
    struct sessions_menu_pos_facts f = {.tty_sx = 100,
                                        .tty_sy = 40,
                                        .has_mouse = true,
                                        .mouse_x = 10,
                                        .mouse_y = 30,
                                        .status_at = 39,
                                        .status_lines = 1,
                                        .status_position = 1,
                                        .has_tab_range = true,
                                        .tab_range_line = 0,
                                        .tab_range_start = 12,
                                        .pane_sx = 100,
                                        .pane_sy = 39};
    struct sessions_menu_pos_vars v;
    sessions_menu_cmd_pos_vars(&f, 30, 8, &v);
    CHECK_STR_EQ(var(&v, "popup_mouse_centre_x"), STR("0"));
    CHECK_STR_EQ(var(&v, "popup_mouse_centre_y"), STR("26"));
    CHECK_STR_EQ(var(&v, "popup_mouse_top"), STR("38"));
    CHECK_STR_EQ(var(&v, "popup_mouse_bottom"), STR("22"));
    CHECK_STR_EQ(var(&v, "popup_tab_status_line_x"), STR("12"));
    CHECK_STR_EQ(var(&v, "popup_tab_status_line_y"), STR("39"));
    CHECK_STR_EQ(var(&v, "popup_status_line_y"), STR("39"));
    // The status bar at the top moves the pane down by its lines.
    struct sessions_menu_pos_facts top = f;
    top.status_at = 0;
    top.status_position = 0;
    sessions_menu_cmd_pos_vars(&top, 30, 8, &v);
    CHECK_STR_EQ(var(&v, "popup_pane_bottom"), STR("40"));
    CHECK_STR_EQ(var(&v, "popup_status_line_y"), STR("9"));
    CHECK_STR_EQ(var(&v, "popup_tab_status_line_y"), STR("9"));
    // The mouse near the top: the C's unsigned subtraction wraps, so the box goes to the bottom.
    struct sessions_menu_pos_facts near = f;
    near.mouse_y = 2;
    sessions_menu_cmd_pos_vars(&near, 30, 8, &v);
    CHECK_STR_EQ(var(&v, "popup_mouse_centre_y"), STR("32"));
}

TEST(positions_read_as_strtol_reads_them) {
    CHECK_EQ(sessions_menu_cmd_strtol(STR("12")), 12);
    CHECK_EQ(sessions_menu_cmd_strtol(STR(" -3x")), -3);
    CHECK_EQ(sessions_menu_cmd_strtol(STR("x")), 0);
    CHECK_EQ(sessions_menu_cmd_strtol(STR("")), 0);
    str r = STR("R");
    str s = STR("S");
    str seven = STR("7");
    CHECK_STR_EQ(sessions_menu_cmd_x_template(&r), STR("#{popup_pane_right}"));
    CHECK_STR_EQ(sessions_menu_cmd_y_template(&s), STR("#{popup_status_line_y}"));
    CHECK_STR_EQ(sessions_menu_cmd_x_template(&seven), STR("7"));
}

TEST(close_flags_as_the_c_sets_them) {
    CHECK_EQ(sessions_popup_cmd_close_flags(lang_popup_close_never, false, false, false), 0);
    CHECK_EQ(sessions_popup_cmd_close_flags(lang_popup_close_never, false, false, true), -1);
    CHECK_EQ(sessions_popup_cmd_close_flags(lang_popup_close_on_exit, false, false, true),
             (int32_t)SESSIONS_POPUP_CLOSEEXIT);
    CHECK_EQ(sessions_popup_cmd_close_flags(lang_popup_close_on_success, true, false, false),
             (int32_t)(SESSIONS_POPUP_CLOSEEXITZERO | SESSIONS_POPUP_CLOSEANYKEY));
    CHECK_EQ(sessions_popup_cmd_close_flags(lang_popup_close_never, false, true, true), 0);
}

// Whether the picker's output reads as want_row (nullptr: a cancel) and want_text.
static bool picked(int status, str out, const uint32_t *want_row, const char *want_text) {
    struct buf text;
    buf_init(&text, alloc_heap());
    uint32_t row = 0;
    bool got = sessions_answer_picker_output(status, out, &row, &text);
    bool same = got == (want_row != nullptr) && (want_row == nullptr || row == *want_row) &&
                str_eq(buf_str(&text), str_from(want_text));
    buf_drop(&text);
    return same;
}

TEST(rows_and_picks_as_the_requests_piece_wrote_them) {
    str tags[] = {STR("a"), STR("b")};
    const struct lang_row rows[] = {
        {.depth = 1, .name = STR("n"), .description = STR("d"), .id = 4, .tags = {.items = tags, .len = 2}},
    };
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_answer_picker_rows(rows, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("1\tn\td\t\t4\ta b\n"));
    buf_drop(&b);
    const uint32_t four = 4;
    const uint32_t two = 2;
    CHECK(picked(0, STR("4\n"), &four, ""));
    CHECK(picked(0, STR("2\tsome text\r\n"), &two, "some text"));
    CHECK(picked(130, STR("4"), nullptr, ""));
    CHECK(picked(0, STR(""), nullptr, ""));
    CHECK(picked(0, STR("4x"), nullptr, ""));
}
