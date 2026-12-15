// Completion at the prompt (ui/prompt/complete.rs's tests): the start a list shares.
#include <test_harness.h>

#include "sessions/status.h"

// The prefix of the strings, or "<none>".
static str t_prefix(struct buf *out, const char *const *items, size_t n) {
    struct buf list[4];
    for (size_t i = 0; i < n; i++) {
        buf_init(&list[i], alloc_heap());
        buf_put(&list[i], str_from(items[i]));
    }
    buf_clear(out);
    if (!sessions_prompt_complete_prefix(list, n, out)) {
        buf_put(out, STR("<none>"));
    }
    for (size_t i = 0; i < n; i++) {
        buf_drop(&list[i]);
    }
    return buf_str(out);
}

TEST(prefixes) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(t_prefix(&b, nullptr, 0), STR("<none>"));
    const char *const one[] = {"pane"};
    CHECK_STR_EQ(t_prefix(&b, one, 1), STR("pane"));
    const char *const pa[] = {"pane", "palette", "paste"};
    CHECK_STR_EQ(t_prefix(&b, pa, 3), STR("pa"));
    const char *const none[] = {"tab", "session"};
    CHECK_STR_EQ(t_prefix(&b, none, 2), STR(""));
    const char *const e[] = {"\xc3\xa9" "a", "\xc3\xa9" "b"};
    CHECK_STR_EQ(t_prefix(&b, e, 2), STR("\xc3\xa9"));
    const char *const accents[] = {"\xc3\xa9", "\xc3\xa8"};
    CHECK_STR_EQ(t_prefix(&b, accents, 2), STR(""));
    buf_drop(&b);
}
