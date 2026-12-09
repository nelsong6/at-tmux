// Line drawing (acs.rs's tests).
#include <ammon_test.h>

#include "sessions/term.h"

// The tables are searched by halves, so every entry is found only if they are sorted: each key and
// each line-drawing character is looked up.
TEST(tables_are_sorted_for_the_search) {
    const char keys[] = "+,-.0`abcdefghijklmnopqrstuvwxyz{|}~";
    for (size_t i = 0; i + 1 < sizeof keys; i++) {
        str s;
        CHECK(sessions_acs_get(nullptr, true, (uint8_t)keys[i], &s));
    }
    const char *const lines[] = {"─", "━", "│", "┃", "┌", "┏", "┐", "┓",
                                 "└", "┗", "┘", "┛", "├", "┣", "┤", "┫",
                                 "┳", "┴", "┻", "┼", "╋", "═", "║", "╔",
                                 "╗", "╚", "╝", "╠", "╣", "╦", "╩", "╬"};
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        uint8_t key = 0;
        CHECK(sessions_acs_reverse_get(str_from(lines[i]), &key));
    }
}

TEST(utf8_clients_get_utf8_and_others_acs) {
    struct sessions_term term;
    sessions_term_create_cells(&term, alloc_heap());
    str s;
    CHECK(sessions_acs_get(&term, true, 'q', &s));
    CHECK(str_eq(s, STR("─")));
    CHECK(!sessions_acs_get(&term, true, 'Q', &s));
    // The window's terminal has no ACS characters.
    CHECK(!sessions_acs_get(&term, false, 'q', &s));
    CHECK(!sessions_acs_needed(nullptr, false));
    sessions_term_free(&term);
}

TEST(line_drawing_reverses_to_its_key) {
    uint8_t key = 0;
    CHECK(sessions_acs_reverse_get(STR("═"), &key));
    CHECK_EQ(key, 'q');
    CHECK(sessions_acs_reverse_get(STR("·"), &key));
    CHECK_EQ(key, '~');
    CHECK(!sessions_acs_reverse_get(STR("q"), &key));
    CHECK(!sessions_acs_reverse_get(STR("━x"), &key));
}

TEST(borders_are_one_cell) {
    struct sessions_utf8_data ud = sessions_acs_heavy_borders(2);
    CHECK(str_eq(sessions_utf8_bytes(&ud), STR("━")));
    CHECK_EQ(ud.size, 3);
    CHECK_EQ(ud.width, 1);
    struct sessions_utf8_data r = sessions_acs_rounded_borders(3);
    CHECK(str_eq(sessions_utf8_bytes(&r), STR("╭")));
    CHECK_EQ(sessions_acs_double_borders(12).size, 2);
    CHECK_EQ(sessions_acs_double_borders(0).size, 0);
}
