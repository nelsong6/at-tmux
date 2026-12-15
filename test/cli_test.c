// The command client's relay scanner and exit messages (server/cli.rs's tests).
#include <test_harness.h>

#include "sessions/cli.h"

// What a push releases, compared with what it should; out is emptied for the next.
static bool released(struct sessions_relay_scanner *s, str in, str want, struct buf *out) {
    buf_clear(out);
    sessions_relay_scanner_push(s, in, out);
    EXPECT_STR_EQ(buf_str(out), want);
    return str_eq(buf_str(out), want);
}

#define CHECK_PUSH(in, want)                                                                                           \
    do {                                                                                                               \
        bool same_ = released(&s, STR(in), STR(want), &out);                                                           \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
            sessions_relay_scanner_drop(&s);                                                                           \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

TEST(output_waits_for_the_end_of_a_sequence) {
    struct sessions_relay_scanner s;
    sessions_relay_scanner_init(&s, alloc_heap());
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK_PUSH("ab\x1b[3", "ab");
    CHECK_PUSH("1m", "\x1b[31m");
    CHECK_PUSH("\x1b]8;;http://x\x07z", "\x1b]8;;http://x\x07z");
    CHECK_PUSH("\x1bP1;2q#0", "");
    CHECK_PUSH("~\x1b\\", "\x1bP1;2q#0~\x1b\\");
    // An ESC in a string that isn't ST starts a sequence.
    CHECK_PUSH("\x1b_Gx\x1b[1m", "\x1b_Gx\x1b[1m");
    // A cancel ends any sequence.
    CHECK_PUSH("\x1b[12\x18", "\x1b[12\x18");
    CHECK_PUSH("\x1b(B", "\x1b(B");
    CHECK_PUSH("\x1b", "");
    buf_clear(&out);
    sessions_relay_scanner_flush(&s, &out);
    bool same = str_eq(buf_str(&out), STR("\x1b"));
    EXPECT_STR_EQ(buf_str(&out), STR("\x1b"));
    buf_drop(&out);
    sessions_relay_scanner_drop(&s);
    CHECK(same);
}

// The message for a reason, compared with what it should be.
static bool says(enum sessions_cli_exit_reason reason, const str *session, str message, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_cli_exit_message(reason, session, message, &out);
    EXPECT_STR_EQ(buf_str(&out), want);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

TEST(exit_messages) {
    str main_session = STR("main");
    CHECK(says(SESSIONS_CLI_EXIT_DETACHED, &main_session, STR(""), STR("detached (from session main)")));
    CHECK(says(SESSIONS_CLI_EXIT_DETACHED_HUP, nullptr, STR(""), STR("detached and SIGHUP")));
    CHECK(says(SESSIONS_CLI_EXIT_LOST_SERVER, nullptr, STR(""), STR("server exited unexpectedly")));
    CHECK(says(SESSIONS_CLI_EXIT_MESSAGE, nullptr, STR("x"), STR("x")));
}
