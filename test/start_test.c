// tmux.c's command line and paths (start.rs's tests).
#include <test_harness.h>

#include "sessions/server.h"
#include "sessions/start.h"

// The words of s, split at spaces, into out (views of s).
static size_t words(const char *s, str *out, size_t cap) {
    str all = str_from(s);
    size_t n = 0, from = 0;
    for (size_t i = 0; i <= all.len && n < cap; i++) {
        if (i == all.len || all.ptr[i] == ' ') {
            if (i > from) {
                out[n++] = str_slice(all, from, i - from);
            }
            from = i + 1;
        }
    }
    return n;
}

// Parses s into o (made here, dropped by the caller): whether it parsed.
static bool parsed(const char *s, struct sessions_start_options *o) {
    str w[16];
    size_t n = words(s, w, 16);
    sessions_start_options_init(o, alloc_heap());
    struct error err;
    return sessions_start_parse(w, n, o, &err) == status_ok;
}

static bool refused(const char *s) {
    struct sessions_start_options o;
    bool ok = parsed(s, &o);
    sessions_start_options_drop(&o);
    return !ok;
}

TEST(options_come_before_the_command) {
    struct sessions_start_options o;
    CHECK(parsed("-L t1 -f a.conf -f b.conf -vv pane list -a", &o));
    CHECK(o.has_label);
    CHECK_STR_EQ(buf_str(&o.label), STR("t1"));
    CHECK_EQ(o.config_files.len, 2);
    CHECK_STR_EQ(buf_str(&o.config_files.items[0]), STR("a.conf"));
    CHECK_STR_EQ(buf_str(&o.config_files.items[1]), STR("b.conf"));
    CHECK(o.config_named);
    CHECK_EQ(o.verbose, 2);
    CHECK_EQ(o.words.len, 3);
    CHECK_STR_EQ(buf_str(&o.words.items[0]), STR("pane"));
    CHECK_STR_EQ(buf_str(&o.words.items[2]), STR("-a"));
    sessions_start_options_drop(&o);
    CHECK(parsed("-Lt2 -CC", &o));
    CHECK_STR_EQ(buf_str(&o.label), STR("t2"));
    CHECK_EQ(o.flags & (SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_CONTROLCONTROL),
             SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_CONTROLCONTROL);
    sessions_start_options_drop(&o);
}

TEST(bad_option_combinations_are_the_usage) {
    CHECK(refused("-x"));
    CHECK(refused("-c"));
    CHECK(refused("-c ls pane list"));
    CHECK(refused("-D pane list"));
    struct sessions_start_options o;
    CHECK(parsed("-D -L w", &o));
    CHECK(o.keep_empty);
    sessions_start_options_drop(&o);
    CHECK(parsed("-D -L w -S x", &o));
    CHECK(!o.keep_empty);
    sessions_start_options_drop(&o);
    CHECK(parsed("-V", &o));
    CHECK(o.has_exit && o.exit_status == 0);
    sessions_start_options_drop(&o);
}

// The world's pieces tell a server what they hand it on its command line (ORD-166).
TEST(the_worlds_facts_come_on_the_command_line) {
    struct sessions_start_options o;
    CHECK(parsed("-v --listening 1234 -D -S w -f a.conf", &o));
    CHECK(o.has_listening && o.listening == 1234);
    CHECK((o.flags & SESSIONS_CLIENT_NOFORK) != 0);
    CHECK_STR_EQ(buf_str(&o.path), STR("w"));
    CHECK_EQ(o.verbose, 1);
    sessions_start_options_drop(&o);
    CHECK(parsed("--upgrade 3,4 --launched -D -S w", &o));
    CHECK(o.has_upgrade && o.launched);
    CHECK_STR_EQ(buf_str(&o.upgrade), STR("3,4"));
    sessions_start_options_drop(&o);
    CHECK(refused("--listening"));
    CHECK(refused("--listening x1 -D"));
}

static bool test_environ(void *data, str name, struct buf *out) {
    (void)data;
    if (!str_eq(name, STR("XDG"))) {
        return false;
    }
    buf_put(out, STR("/x"));
    return true;
}

static bool expands_to(const char *path, const str *home, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    bool ok = sessions_expand_path(str_from(path), home, test_environ, nullptr, &out);
    bool same = want == nullptr ? !ok : ok && str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return same;
}

TEST(paths_expand_from_home_and_the_environment) {
    str home = STR("/h");
    CHECK(expands_to("~/a", &home, "/h/a"));
    CHECK(expands_to("$XDG/t.conf", &home, "/x/t.conf"));
    CHECK(expands_to("$XDG", &home, "/x"));
    CHECK(expands_to("$NO/t", &home, nullptr));
    CHECK(expands_to("~/a", nullptr, nullptr));
    struct platform_buf_list v;
    platform_buf_list_init(&v, alloc_heap());
    sessions_expand_paths(STR("/a:/b:/a"), true, test_environ, nullptr, &v);
    CHECK_EQ(v.len, 2);
    CHECK_STR_EQ(buf_str(&v.items[0]), STR("/a"));
    CHECK_STR_EQ(buf_str(&v.items[1]), STR("/b"));
    platform_buf_list_drop(&v);
}

TEST(a_label_from_a_socket_path) {
    CHECK_STR_EQ(sessions_socket_label(STR("/run/user/1/ix/t1")), STR("t1"));
#ifdef _WIN32
    struct buf made;
    buf_init(&made, alloc_heap());
    struct error err;
    CHECK(sessions_make_label(STR("t9"), &made, &err) == status_ok);
    CHECK_STR_EQ(sessions_socket_label(buf_str(&made)), STR("t9"));
    CHECK(sessions_make_label(STR("a b"), &made, &err) == status_failed);
    CHECK(str_find(str_from(err.text), STR("bad label character ' '")) != strlen(err.text));
    buf_drop(&made);
#endif
}
