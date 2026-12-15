// An environment (objects/environment.rs's tests): set, clear and unset, `NAME=value` text, hidden
// variables, copies, and names without case on Windows.
#include <test_harness.h>

#include "sessions/environment.h"

// The variable's value, "(none)" for one cleared and "(gone)" for one not there.
static str value_of(const struct sessions_environment *e, const char *name) {
    const struct sessions_environment_entry *v = sessions_environment_find(e, str_from(name));
    if (v == nullptr) {
        return STR("(gone)");
    }
    return v->has_value ? buf_str(&v->value) : STR("(none)");
}

TEST(set_clear_unset) {
    struct sessions_environment *e = sessions_environment_new(alloc_heap());
    sessions_environment_set(e, STR("A"), 0, STR("1"));
    CHECK_STR_EQ(value_of(e, "A"), STR("1"));
    sessions_environment_clear(e, STR("A"));
    CHECK_STR_EQ(value_of(e, "A"), STR("(none)"));
    str v;
    CHECK(!sessions_environment_visible(e, STR("A"), &v));
    sessions_environment_unset(e, STR("A"));
    CHECK_STR_EQ(value_of(e, "A"), STR("(gone)"));
    sessions_environment_clear(e, STR("B"));
    CHECK_EQ(sessions_environment_find(e, STR("B"))->flags, 0u);
    sessions_environment_free(alloc_heap(), e);
}

TEST(put_needs_equals) {
    struct sessions_environment *e = sessions_environment_new(alloc_heap());
    sessions_environment_put(e, STR("NOEQ"), 0);
    CHECK_EQ(sessions_environment_count(e), 0u);
    sessions_environment_put(e, STR("X=a=b"), 0);
    CHECK_STR_EQ(value_of(e, "X"), STR("a=b"));
    sessions_environment_free(alloc_heap(), e);
}

TEST(hidden_is_not_given) {
    struct allocator *a = alloc_heap();
    struct sessions_environment *e = sessions_environment_new(a);
    sessions_environment_set(e, STR("H"), SESSIONS_ENVIRON_HIDDEN, STR("secret"));
    sessions_environment_set(e, STR("V"), 0, STR("shown"));
    sessions_environment_clear(e, STR("R"));
    str v;
    CHECK(!sessions_environment_visible(e, STR("H"), &v));
    struct platform_env_var *vars;
    size_t count;
    sessions_environment_for_program(e, a, &vars, &count);
    CHECK_EQ(count, 1u);
    CHECK_STR_EQ(vars[0].name, STR("V"));
    CHECK_STR_EQ(vars[0].value, STR("shown"));
    ALLOC_DROP(a, vars, count);
    sessions_environment_free(a, e);
}

TEST(copy_removes_removed) {
    struct sessions_environment *a = sessions_environment_new(alloc_heap());
    sessions_environment_clear(a, STR("GONE"));
    sessions_environment_set(a, STR("NEW"), 0, STR("n"));
    struct sessions_environment *b = sessions_environment_new(alloc_heap());
    sessions_environment_set(b, STR("GONE"), 0, STR("was"));
    sessions_environment_copy_into(a, b);
    CHECK_STR_EQ(value_of(b, "GONE"), STR("(none)"));
    str v = STR("");
    CHECK(sessions_environment_visible(b, STR("NEW"), &v));
    CHECK_STR_EQ(v, STR("n"));
    sessions_environment_free(alloc_heap(), a);
    sessions_environment_free(alloc_heap(), b);
}

#ifdef _WIN32
TEST(names_ignore_case_on_windows) {
    struct sessions_environment *e = sessions_environment_new(alloc_heap());
    sessions_environment_set(e, STR("Path"), 0, STR("a"));
    sessions_environment_set(e, STR("PATH"), 0, STR("b"));
    CHECK_EQ(sessions_environment_count(e), 1u);
    CHECK_STR_EQ(value_of(e, "path"), STR("b"));
    CHECK_STR_EQ(buf_str(&sessions_environment_find(e, STR("PATH"))->name), STR("Path"));
    sessions_environment_free(alloc_heap(), e);
}
#endif
