// Starting a pane's program (objects/spawn.rs's and needs.rs's tests): the folder it starts in, its
// words as a role call, and the platform's command lines and absolute paths spawn relies on.
#include <ammon_test.h>

#include "sessions/core.h"
#include "sessions/spawn.h"
#include "sessions/world_shell.h"

#include "platform.h"

// Whether the words are want's.
static bool words_are(const struct sessions_words *w, const str *want, size_t n) {
    if (w->count != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!str_eq(buf_str(&w->words[i]), want[i])) {
            return false;
        }
    }
    return true;
}

// Whether two lists of words are the same.
static bool same_words(const struct sessions_words *a, const struct sessions_words *b) {
    if (a->count != b->count) {
        return false;
    }
    for (size_t i = 0; i < a->count; i++) {
        if (!str_eq(buf_str(&a->words[i]), buf_str(&b->words[i]))) {
            return false;
        }
    }
    return true;
}

TEST(a_gone_folder_starts_elsewhere) {
    struct allocator *a = alloc_heap();
    struct buf here;
    buf_init(&here, a);
    struct error err;
    CHECK(platform_current_dir(&here, &err) == status_ok);
    struct buf out;
    buf_init(&out, a);
    str h = buf_str(&here);
    sessions_spawn_start_folder(&h, &out);
    CHECK_STR_EQ(buf_str(&out), h);
    buf_clear(&out);
    str gone = STR("/no/such/folder/at/all");
    sessions_spawn_start_folder(&gone, &out);
    CHECK(out.len != 0);
#ifndef _WIN32
    CHECK(!str_eq(buf_str(&out), gone));
#endif
    buf_drop(&out);
    buf_drop(&here);
}

// The Rust's unix_words_exec_from_the_worlds_shell is here too: every program is a role call now,
// on Unix as on Windows, so there is no exec of a program's own to check.
TEST(a_pane_with_no_program_runs_the_worlds_shell) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    struct allocator *a = c->a;
    struct sessions_words got;
    struct sessions_words want;

    sessions_spawn_program_words(c, nullptr, 0, &got);
    sessions_shell_words(a, &want);
    CHECK(same_words(&got, &want));
    sessions_words_drop(&got);
    sessions_words_drop(&want);

    str line = STR("ls -l; echo done");
    sessions_spawn_program_words(c, &line, 1, &got);
    sessions_shell_line_words(a, line, &want);
    CHECK(same_words(&got, &want));
    sessions_words_drop(&got);
    sessions_words_drop(&want);

    // A lone program of no role's is a line for the world's shell (no direct start).
    str lone = STR("/bin/some-program");
    sessions_spawn_program_words(c, &lone, 1, &got);
    sessions_shell_line_words(a, lone, &want);
    CHECK(same_words(&got, &want));
    sessions_words_drop(&got);
    sessions_words_drop(&want);

    // Several words are joined into the world's shell's line, unless the world's file is first.
    str several[] = {STR("ping"), STR("-t"), STR("localhost")};
    sessions_spawn_program_words(c, several, 3, &got);
    sessions_shell_line_words(a, STR("ping -t localhost"), &want);
    CHECK(same_words(&got, &want));
    sessions_words_drop(&got);
    sessions_words_drop(&want);

    struct buf file;
    buf_init(&file, a);
    sessions_shell_file(&file);
    str own[] = {buf_str(&file), STR("shell"), STR("-c"), STR("x")};
    sessions_spawn_program_words(c, own, 4, &got);
    CHECK(words_are(&got, own, 4));
    CHECK_STR_EQ(sessions_words_build(&got), platform_path_parent(buf_str(&file)));
    sessions_words_drop(&got);

    // Another build's file first (an update's new build) is a role call too, started from that
    // build's folder, never a line for the world's shell (kb c-world-move-not-through-sessions).
    struct buf next;
    buf_init(&next, a);
    struct buf folder;
    buf_init(&folder, a);
    platform_temp_dir(&folder);
    platform_path_join(&next, buf_str(&folder), platform_path_file_name(buf_str(&file)));
    str other[] = {buf_str(&next), STR("zoxide"), STR("--serve")};
    sessions_spawn_program_words(c, other, 3, &got);
    CHECK(words_are(&got, other, 3));
    CHECK_STR_EQ(sessions_words_build(&got), buf_str(&folder));
    sessions_words_drop(&got);
    // A person's line runs in this build's shell.
    sessions_spawn_program_words(c, several, 3, &got);
    CHECK_STR_EQ(sessions_words_build(&got), platform_path_parent(buf_str(&file)));
    sessions_words_drop(&got);
    buf_drop(&folder);
    buf_drop(&next);
    buf_drop(&file);
    sessions_core_drop(c);
}

// needs.rs's argv_to_cmdline is the platform's platform_quote_args.
TEST(command_lines_quote_as_windows_splits) {
    struct buf b;
    buf_init(&b, alloc_heap());
    str ab[] = {STR("a"), STR("b")};
    platform_quote_args(ab, 2, &b);
    CHECK_STR_EQ(buf_str(&b), STR("a b"));
    buf_clear(&b);
    str spaced = STR("a b");
    platform_quote_args(&spaced, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("\"a b\""));
    buf_clear(&b);
    str empty = STR("");
    platform_quote_args(&empty, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("\"\""));
    buf_clear(&b);
    str quote = STR("a\"b");
    platform_quote_args(&quote, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("\"a\\\"b\""));
    buf_clear(&b);
    str trailing = STR("c:\\x y\\");
    platform_quote_args(&trailing, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("\"c:\\x y\\\\\""));
    buf_clear(&b);
    str plain = STR("c:\\x\\y");
    platform_quote_args(&plain, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("c:\\x\\y"));
    buf_drop(&b);
}

// needs.rs's path_is_absolute is the platform's platform_path_is_absolute.
TEST(absolute_paths) {
    CHECK(platform_path_is_absolute(STR("/x")));
    CHECK(!platform_path_is_absolute(STR("x")));
#ifdef _WIN32
    CHECK(platform_path_is_absolute(STR("C:\\x")));
    CHECK(platform_path_is_absolute(STR("\\x")));
    CHECK(!platform_path_is_absolute(STR("C:x")));
#endif
}
