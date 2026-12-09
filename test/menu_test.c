// Menus (ui/menu.rs's tests): placement, the first choice, keys, the mouse and pages.
#include <ammon_test.h>

#include "sessions/menu.h"

// A menu of names (nullptr a separator), each named line's key 'a' plus its place, 10 wide.
static void t_menu(struct sessions_menu *m, const char *const *names, size_t n) {
    sessions_menu_init(m, alloc_heap(), STR(""));
    for (size_t i = 0; i < n; i++) {
        struct sessions_menu_item item = {.key = PLATFORM_KEYC_NONE};
        if (names[i] != nullptr) {
            item.has_name = true;
            buf_init(&item.name, alloc_heap());
            buf_put(&item.name, str_from(names[i]));
            item.key = 'a' + i;
        }
        if (m->count == m->cap) {
            size_t cap = m->cap == 0 ? 8 : m->cap * 2;
            m->items = m->cap == 0 ? ALLOC(m->a, struct sessions_menu_item, cap)
                                   : ALLOC_RESIZE(m->a, m->items, m->cap, cap);
            m->cap = cap;
        }
        m->items[m->count++] = item;
    }
    m->width = 10;
}

// An open menu of names on an 80 by 24 client at 0,0.
static void t_data(struct sessions_menu_data *md, const char *const *names, size_t n, uint32_t flags, int32_t start) {
    struct sessions_menu m;
    t_menu(&m, names, n);
    CHECK(sessions_menu_data_init(md, &m, flags, start, 0, 0, 80, 24, SESSIONS_BOX_LINES_SINGLE));
}

static const struct sessions_mouse t_no_mouse = {0};

static struct sessions_mouse t_at(uint32_t x, uint32_t y, uint32_t b) {
    return (struct sessions_mouse){.valid = true, .x = x, .y = y, .b = b};
}

TEST(placement) {
    const char *const names[] = {"one", "two"};
    struct sessions_menu m;
    struct sessions_menu_data md;
    t_menu(&m, names, 2);
    CHECK(!sessions_menu_data_init(&md, &m, 0, 0, 0, 0, 13, 24, SESSIONS_BOX_LINES_SINGLE));
    t_menu(&m, names, 2);
    CHECK(!sessions_menu_data_init(&md, &m, 0, 0, 0, 0, 80, 3, SESSIONS_BOX_LINES_SINGLE));
    t_menu(&m, names, 2);
    CHECK(sessions_menu_data_init(&md, &m, 0, 0, 75, 23, 80, 24, SESSIONS_BOX_LINES_SINGLE));
    CHECK(md.px == 66 && md.py == 20);
    sessions_menu_data_drop(&md);
    t_menu(&m, names, 2);
    CHECK(sessions_menu_data_init(&md, &m, 0, 0, 66, 20, 80, 24, SESSIONS_BOX_LINES_SINGLE));
    sessions_menu_data_follow_resize(&md, 40, 10);
    CHECK(md.px == 26 && md.py == 6);
    sessions_menu_data_follow_resize(&md, 5, 2);
    CHECK(md.px == 0 && md.py == 0);
    sessions_menu_data_drop(&md);
}

static int32_t t_start(const char *const *names, size_t n, uint32_t flags, int32_t start) {
    struct sessions_menu_data md;
    t_data(&md, names, n, flags, start);
    int32_t choice = md.choice;
    sessions_menu_data_drop(&md);
    return choice;
}

TEST(starting_choice_skips_lines_that_cant_be_picked) {
    const char *const names[] = {"-off", nullptr, "two", "three"};
    CHECK(t_start(names, 4, 0, 0) == -1);
    CHECK(t_start(names, 4, SESSIONS_MENU_NOMOUSE, 0) == 2);
    CHECK(t_start(names, 4, SESSIONS_MENU_NOMOUSE, 9) == 3);
    CHECK(t_start(names, 4, SESSIONS_MENU_NOMOUSE, -1) == -1);
    const char *const two[] = {"one", "-off"};
    CHECK(t_start(two, 2, SESSIONS_MENU_NOMOUSE, 1) == 0);
}

TEST(keys_move_and_pick) {
    const char *const names[] = {"one", nullptr, "-off", "four"};
    struct sessions_menu_data md;
    t_data(&md, names, 4, SESSIONS_MENU_NOMOUSE, 0);
    CHECK(md.choice == 0);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_DOWN, &t_no_mouse) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 3);
    CHECK(sessions_menu_data_key(&md, 'j', &t_no_mouse) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 0);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_UP, &t_no_mouse) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 3);
    CHECK(sessions_menu_data_key(&md, 'g', &t_no_mouse) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 0);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_END, &t_no_mouse) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 3);
    CHECK(sessions_menu_data_key(&md, '\r', &t_no_mouse) == SESSIONS_MENU_CHOSEN);
    // A line's own key picks it; a dimmed line's doesn't.
    CHECK(sessions_menu_data_key(&md, 'a', &t_no_mouse) == SESSIONS_MENU_CHOSEN);
    CHECK(md.choice == 0);
    CHECK(sessions_menu_data_key(&md, 'c', &t_no_mouse) == SESSIONS_MENU_KEEP);
    CHECK(sessions_menu_data_key(&md, 0x1b, &t_no_mouse) == SESSIONS_MENU_CLOSE);
    CHECK(sessions_menu_data_key(&md, 'q', &t_no_mouse) == SESSIONS_MENU_CLOSE);
    // Tab and Backspace only in a completion menu.
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_BSPACE, &t_no_mouse) == SESSIONS_MENU_KEEP);
    sessions_menu_data_drop(&md);
    t_data(&md, names, 4, SESSIONS_MENU_NOMOUSE | SESSIONS_MENU_TAB, 3);
    CHECK(sessions_menu_data_key(&md, 0x09, &t_no_mouse) == SESSIONS_MENU_CLOSE);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_BSPACE, &t_no_mouse) == SESSIONS_MENU_CLOSE);
    sessions_menu_data_drop(&md);
}

TEST(the_mouse) {
    const char *const names[] = {"one", "two", "three"};
    struct sessions_menu m;
    struct sessions_menu_data md;
    t_menu(&m, names, 3);
    CHECK(sessions_menu_data_init(&md, &m, 0, 0, 10, 5, 80, 24, SESSIONS_BOX_LINES_SINGLE));
    // Moving over a line with a button held selects it.
    struct sessions_mouse at = t_at(12, 7, 32);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEDRAG1_PANE, &at) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == 1);
    // Releasing on it picks it.
    at = t_at(12, 7, 3);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEUP1_PANE, &at) == SESSIONS_MENU_CHOSEN);
    // Outside, a release closes it; a drag only clears the choice.
    at = t_at(40, 7, 32);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEDRAG1_PANE, &at) == SESSIONS_MENU_KEEP_REDRAW);
    CHECK(md.choice == -1);
    at = t_at(40, 7, 3);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEUP1_PANE, &at) == SESSIONS_MENU_CLOSE);
    sessions_menu_data_drop(&md);
    // Without the mouse, the first button keeps it and others close it.
    t_data(&md, names, 3, SESSIONS_MENU_NOMOUSE, 0);
    at = t_at(0, 0, 0);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEDOWN1_PANE, &at) == SESSIONS_MENU_KEEP);
    at = t_at(0, 0, 2);
    CHECK(sessions_menu_data_key(&md, PLATFORM_KEYC_MOUSEDOWN3_PANE, &at) == SESSIONS_MENU_CLOSE);
    sessions_menu_data_drop(&md);
}

TEST(pages) {
    const char *names[20];
    for (size_t i = 0; i < 20; i++) {
        names[i] = "x";
    }
    struct sessions_menu_data md;
    t_data(&md, names, 20, SESSIONS_MENU_NOMOUSE, 0);
    sessions_menu_data_key(&md, PLATFORM_KEYC_NPAGE, &t_no_mouse);
    CHECK(md.choice == 5);
    sessions_menu_data_key(&md, PLATFORM_KEYC_NPAGE, &t_no_mouse);
    CHECK(md.choice == 10);
    sessions_menu_data_key(&md, PLATFORM_KEYC_PPAGE, &t_no_mouse);
    CHECK(md.choice == 5);
    sessions_menu_data_key(&md, PLATFORM_KEYC_PPAGE, &t_no_mouse);
    CHECK(md.choice == 0);
    md.choice = 17;
    sessions_menu_data_key(&md, PLATFORM_KEYC_NPAGE, &t_no_mouse);
    CHECK(md.choice == 19);
    sessions_menu_data_drop(&md);
}
