// OSC 8 hyperlinks (hyperlinks.rs's tests).
#include <ammon_test.h>

#include "sessions/hyperlinks.h"

TEST(named_links_are_reused_and_anonymous_are_not) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    uint32_t a = sessions_hyperlinks_put(hl, STR("https://example.com"), STR("x"));
    uint32_t b = sessions_hyperlinks_put(hl, STR("https://example.com"), STR("x"));
    uint32_t c = sessions_hyperlinks_put(hl, STR("https://example.com"), STR(""));
    uint32_t d = sessions_hyperlinks_put(hl, STR("https://example.com"), STR(""));
    CHECK_EQ(a, b);
    CHECK(c != d);
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(hl, a, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("https://example.com"));
    CHECK_STR_EQ(buf_str(&h.internal_id), STR("x"));
    CHECK(str_starts_with(buf_str(&h.external_id), STR("tmux")));
    CHECK(!sessions_hyperlinks_get(hl, 999, &h));
    sessions_hyperlink_drop(&h);
    sessions_hyperlinks_drop(hl);
}

TEST(shared_sets_live_until_the_last_handle) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    uint32_t a = sessions_hyperlinks_put(hl, STR("u"), STR("i"));
    struct sessions_hyperlinks *copy = sessions_hyperlinks_share(hl);
    sessions_hyperlinks_drop(hl);
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(copy, a, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("u"));
    sessions_hyperlinks_reset(copy);
    CHECK(!sessions_hyperlinks_get(copy, a, &h));
    sessions_hyperlink_drop(&h);
    sessions_hyperlinks_drop(copy);
}

TEST(uri_is_made_visible) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    // VIS_OCTAL|VIS_CSTYLE without VIS_NL keeps a newline as it is.
    uint32_t a = sessions_hyperlinks_put(hl, STR("a\x01"
                                                 "b\nc"),
                                         STR(""));
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(hl, a, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("a\\001b\nc"));
    sessions_hyperlink_drop(&h);
    sessions_hyperlinks_drop(hl);
}
