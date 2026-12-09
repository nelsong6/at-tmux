// The numbers and the source numbering (ids.rs).
#include <ammon_test.h>

#include "sessions/ids.h"
#include "sessions/world_shell.h"

#include "platform.h"

TEST(a_source_round_trips) {
    struct sessions_source sources[] = {
        {.kind = SESSIONS_SOURCE_PANE, .n = 7},
        {.kind = SESSIONS_SOURCE_JOB, .n = UINT32_MAX},
        {.kind = SESSIONS_SOURCE_CLIENT, .n = 0},
        {.kind = SESSIONS_SOURCE_TIMER, .timer_kind = 9, .n = 3},
    };
    for (size_t i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        struct sessions_source back;
        CHECK(sessions_source_decode(sessions_source_encode(sources[i]), &back));
        CHECK_EQ(back.kind, sources[i].kind);
        CHECK_EQ(back.timer_kind, sources[i].timer_kind);
        CHECK_EQ(back.n, sources[i].n);
    }
    struct sessions_source none;
    CHECK(!sessions_source_decode(0, &none));
}

TEST(ids_print_as_tmux_prints_them) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_session_id_put(&b, 1);
    sessions_tab_id_put(&b, 22);
    sessions_pane_id_put(&b, 333);
    CHECK_STR_EQ(buf_str(&b), STR("$1@22%333"));
    buf_drop(&b);
}

// world_shell.rs's tests.

TEST(the_shell_is_the_worlds_file_with_the_role_first) {
    struct buf file;
    buf_init(&file, alloc_heap());
    sessions_shell_file(&file);
    struct sessions_words w;
    sessions_shell_words(alloc_heap(), &w);
    CHECK_EQ(w.count, 2);
    CHECK_STR_EQ(buf_str(&w.words[0]), buf_str(&file));
    CHECK_STR_EQ(buf_str(&w.words[1]), STR("shell"));
    sessions_words_drop(&w);
    sessions_shell_line_words(alloc_heap(), STR("echo hi; exit 3"), &w);
    CHECK_EQ(w.count, 4);
    CHECK_STR_EQ(buf_str(&w.words[0]), buf_str(&file));
    CHECK_STR_EQ(buf_str(&w.words[1]), STR("shell"));
    CHECK_STR_EQ(buf_str(&w.words[2]), STR("-c"));
    CHECK_STR_EQ(buf_str(&w.words[3]), STR("echo hi; exit 3"));
    sessions_words_drop(&w);
    buf_drop(&file);
}

TEST(the_link_sits_beside_the_worlds_file) {
    struct buf link;
    struct buf file;
    buf_init(&link, alloc_heap());
    buf_init(&file, alloc_heap());
    sessions_shell_link(&link);
    platform_world_file(&file);
    CHECK_STR_EQ(platform_path_parent(buf_str(&link)), platform_path_parent(buf_str(&file)));
#ifdef _WIN32
    CHECK_STR_EQ(platform_path_file_name(buf_str(&link)), STR("shell.exe"));
#else
    CHECK_STR_EQ(platform_path_file_name(buf_str(&link)), STR("shell"));
#endif
    buf_drop(&link);
    buf_drop(&file);
}
