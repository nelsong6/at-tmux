// The built-in terminfo (terminfo.c): ix/platform's terminfo.rs tests, which moved here with it.
#include <test_harness.h>

#include "sessions/terminfo.h"

static bool tp_is(str cap, const struct sessions_tparm_arg *args, size_t count, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_tparm(cap, args, count, &out);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

#define TERMINFO_INT(n) ((struct sessions_tparm_arg){(n), {"", 0}, false})
#define TERMINFO_WORDS(s) ((struct sessions_tparm_arg){0, STR(s), true})

static str cap_of(const char *name) {
    struct sessions_terminfo_value v;
    if (!sessions_terminfo_find(str_from(name), &v) || v.kind != SESSIONS_TERMINFO_STRING) {
        return STR("<none>");
    }
    return v.string;
}

TEST(cursor_moves_are_one_based) {
    struct sessions_tparm_arg a[] = {TERMINFO_INT(4), TERMINFO_INT(9)};
    CHECK(tp_is(cap_of("cup"), a, 2, STR("\x1b[5;10H")));
    struct sessions_tparm_arg b[] = {TERMINFO_INT(3)};
    CHECK(tp_is(STR("\x1b[%p1%dD"), b, 1, STR("\x1b[3D")));
}

TEST(colours_choose_their_form) {
    str setaf = cap_of("setaf");
    str setab = cap_of("setab");
    struct sessions_tparm_arg one[] = {TERMINFO_INT(1)};
    struct sessions_tparm_arg nine[] = {TERMINFO_INT(9)};
    struct sessions_tparm_arg big[] = {TERMINFO_INT(200)};
    CHECK(tp_is(setaf, one, 1, STR("\x1b[31m")));
    CHECK(tp_is(setaf, nine, 1, STR("\x1b[91m")));
    CHECK(tp_is(setaf, big, 1, STR("\x1b[38;5;200m")));
    struct sessions_tparm_arg seven[] = {TERMINFO_INT(7)};
    struct sessions_tparm_arg fifteen[] = {TERMINFO_INT(15)};
    struct sessions_tparm_arg sixteen[] = {TERMINFO_INT(16)};
    CHECK(tp_is(setab, seven, 1, STR("\x1b[47m")));
    CHECK(tp_is(setab, fifteen, 1, STR("\x1b[107m")));
    CHECK(tp_is(setab, sixteen, 1, STR("\x1b[48;5;16m")));
}

TEST(strings_and_literals) {
    struct sessions_tparm_arg link[] = {TERMINFO_WORDS("id=1"), TERMINFO_WORDS("https://x")};
    CHECK(tp_is(STR("\x1b]8;%p1%s;%p2%s\x1b\\"), link, 2, STR("\x1b]8;id=1;https://x\x1b\\")));
    CHECK(tp_is(STR("100%%"), nullptr, 0, STR("100%")));
    struct sessions_tparm_arg a65[] = {TERMINFO_INT(65)};
    struct sessions_tparm_arg zero[] = {TERMINFO_INT(0)};
    CHECK(tp_is(STR("%p1%c"), a65, 1, STR("A")));
    CHECK(tp_is(STR("a%zb"), nullptr, 0, STR("a%zb")));
    CHECK(tp_is(STR("%p1%!%d"), zero, 1, STR("1")));
    CHECK(tp_is(STR("%{12}%{5}%-%d"), nullptr, 0, STR("7")));
    CHECK(tp_is(STR("%{12}%{0}%/%d"), nullptr, 0, STR("12")));
    CHECK(tp_is(STR("%p1%d"), nullptr, 0, STR("0")));
}

TEST(nested_conditionals) {
    str cap = STR("%?%p1%t%?%p2%tA%eB%;%eC%;");
    struct sessions_tparm_arg a[] = {TERMINFO_INT(1), TERMINFO_INT(1)};
    struct sessions_tparm_arg b[] = {TERMINFO_INT(1), TERMINFO_INT(0)};
    struct sessions_tparm_arg c[] = {TERMINFO_INT(0), TERMINFO_INT(1)};
    CHECK(tp_is(cap, a, 2, STR("A")));
    CHECK(tp_is(cap, b, 2, STR("B")));
    CHECK(tp_is(cap, c, 2, STR("C")));
}

TEST(capabilities_as_the_list_reads_them) {
    CHECK_GT(sessions_terminfo_count, 100);
    CHECK(str_eq(sessions_terminfo_table[0].name, STR("am")));
    struct buf v;
    buf_init(&v, alloc_heap());
    sessions_terminfo_value_text(0, &v);
    CHECK(str_eq(buf_str(&v), STR("1")));
    bool hs = false;
    bool colors = false;
    bool enacs = false;
    for (size_t i = 0; i < sessions_terminfo_count; i++) {
        buf_clear(&v);
        sessions_terminfo_value_text(i, &v);
        str name = sessions_terminfo_table[i].name;
        hs = hs || (str_eq(name, STR("hs")) && str_eq(buf_str(&v), STR("0")));
        colors = colors || (str_eq(name, STR("colors")) && str_eq(buf_str(&v), STR("256")));
        enacs = enacs || (str_eq(name, STR("enacs")) && v.len == 0);
    }
    buf_drop(&v);
    CHECK(hs && colors && enacs);
    CHECK(str_eq(cap_of("Cr"), STR("\x1b[2 q")));
    struct sessions_terminfo_value none;
    CHECK(!sessions_terminfo_find(STR("nope"), &none));
}
