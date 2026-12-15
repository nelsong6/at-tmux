// A tab's automatic name (objects/names.rs's tests): names from command lines and paths, and the
// interval that holds a name.
#include <test_harness.h>

#include "sessions/names.h"

// The name parsed from line, into b (cleared first).
static str parsed(struct buf *b, const char *line) {
    buf_clear(b);
    sessions_names_parse(str_from(line), b);
    return buf_str(b);
}

TEST(names_from_command_lines) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(parsed(&b, "vim file.txt"), STR("vim"));
    CHECK_STR_EQ(parsed(&b, "exec top"), STR("top"));
    CHECK_STR_EQ(parsed(&b, "\"htop\" -d 5"), STR("htop"));
    CHECK_STR_EQ(parsed(&b, "--login"), STR("login"));
    CHECK_STR_EQ(parsed(&b, ""), STR(""));
    CHECK_STR_EQ(parsed(&b, "bash\x01\x02"), STR("bash"));
    buf_drop(&b);
}

#ifndef _WIN32
TEST(unix_paths_are_their_last_part) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(parsed(&b, "/usr/bin/zsh"), STR("zsh"));
    CHECK_STR_EQ(parsed(&b, "/usr/bin/"), STR("bin"));
    CHECK_STR_EQ(parsed(&b, "bin/zsh"), STR("bin/zsh"));
    buf_drop(&b);
}
#else
TEST(windows_paths_are_their_last_part) {
    struct buf b;
    buf_init(&b, alloc_heap());
    // Cut at the space, then the part after the leading backslash.
    CHECK_STR_EQ(parsed(&b, "\\Program Files\\pwsh.exe"), STR("Program"));
    CHECK_STR_EQ(parsed(&b, "\"\\Windows\\cmd.exe\" /c x"), STR("cmd.exe"));
    CHECK_STR_EQ(parsed(&b, "/c/x/y"), STR("y"));
    CHECK_STR_EQ(parsed(&b, "C:\\x\\y.exe"), STR("C:\\x\\y.exe"));
    buf_drop(&b);
}
#endif

TEST(the_interval_holds_a_name) {
    uint64_t now = 1000;
    uint64_t left;
    CHECK(!sessions_names_time_left(false, 0, now, &left));
    CHECK(sessions_names_time_left(true, now, now + 100, &left));
    CHECK(!sessions_names_time_left(true, now, now + 600, &left));
}
