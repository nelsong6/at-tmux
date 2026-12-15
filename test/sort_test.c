// Sorting (objects/sort.rs): orders as text, a picker's next order, and what End and Order do.
#include <test_harness.h>

#include "sessions/sort.h"

TEST(orders_parse_and_print) {
    str title = STR("TITLE");
    str bogus = STR("bogus");
    CHECK_EQ(sessions_sort_order_from_string(&title), SESSIONS_SORT_NAME);
    CHECK_EQ(sessions_sort_order_from_string(&bogus), SESSIONS_SORT_END);
    CHECK_EQ(sessions_sort_order_from_string(nullptr), SESSIONS_SORT_END);
    str name;
    CHECK(sessions_sort_order_to_string(SESSIONS_SORT_SIZE, &name));
    CHECK_STR_EQ(name, STR("size"));
    CHECK(!sessions_sort_order_to_string(SESSIONS_SORT_END, &name));
}

TEST(next_order_wraps) {
    static const enum sessions_sort_order seq[] = {SESSIONS_SORT_INDEX, SESSIONS_SORT_NAME};
    struct sessions_sort_criteria c = {.order = SESSIONS_SORT_NAME, .reversed = false, .order_seq = seq, .norder_seq = 2};
    sessions_sort_next_order(&c);
    CHECK_EQ(c.order, SESSIONS_SORT_INDEX);
    sessions_sort_next_order(&c);
    CHECK_EQ(c.order, SESSIONS_SORT_NAME);
    c.order = SESSIONS_SORT_SIZE;
    sessions_sort_next_order(&c);
    CHECK_EQ(c.order, SESSIONS_SORT_INDEX);
}

static int compare_ints(const void *a, const void *b, void *context) {
    (void)context;
    int x = *(const int *)a;
    int y = *(const int *)b;
    return (x > y) - (x < y);
}

TEST(order_keeps_or_reverses) {
    int v[] = {3, 1, 2};
    struct sessions_sort_criteria c = sessions_sort_criteria(SESSIONS_SORT_ORDER, true);
    sessions_sort_by(v, 3, sizeof v[0], &c, compare_ints, nullptr);
    CHECK_EQ(v[0], 2);
    CHECK_EQ(v[1], 1);
    CHECK_EQ(v[2], 3);
    c = sessions_sort_criteria(SESSIONS_SORT_END, true);
    sessions_sort_by(v, 3, sizeof v[0], &c, compare_ints, nullptr);
    CHECK_EQ(v[0], 2);
    CHECK_EQ(v[1], 1);
    CHECK_EQ(v[2], 3);
    c = sessions_sort_criteria(SESSIONS_SORT_NAME, true);
    sessions_sort_by(v, 3, sizeof v[0], &c, compare_ints, nullptr);
    CHECK_EQ(v[0], 3);
    CHECK_EQ(v[1], 2);
    CHECK_EQ(v[2], 1);
}
