// Named terminal features (features.rs's tests).
#include <ammon_test.h>

#include "sessions/term.h"

static bool names_are(int32_t feat, str want) {
    struct buf names;
    buf_init(&names, alloc_heap());
    sessions_term_features_names(feat, &names);
    bool same = str_eq(buf_str(&names), want);
    buf_drop(&names);
    return same;
}

TEST(names_and_bits_follow_the_table) {
    int32_t feat = 0;
    sessions_term_features_add(&feat, STR("RGB,256,nonsense,title"), STR(","));
    // The unknown name stops the rest.
    CHECK_EQ(feat, (1 << 14) | 1);
    CHECK(names_are(feat, STR("256,RGB")));
    sessions_term_features_add(&feat, STR("Title:SYNC"), STR(":"));
    CHECK(names_are(feat, STR("256,RGB,sync,title")));
}

TEST(a_known_terminal_gets_its_features) {
    int32_t feat = 0;
    sessions_term_features_defaults(&feat, STR("ordos"), 0);
    CHECK(names_are(
        feat,
        STR("256,bpaste,ccolour,clipboard,hyperlinks,cstyle,focus,mouse,overline,RGB,strikethrough,title,usstyle")));
    int32_t none = 0;
    sessions_term_features_defaults(&none, STR("ordos-256color"), 0);
    CHECK_EQ(none, 0);
}
