// session-set.c's behaviour that doesn't need a running server (set/tests.rs): the files' format,
// both ways and across versions, the programs a pane comes back with, and the typed requests a
// restore and a reopen make.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

static str at(const struct platform_buf_list *l, size_t i) {
    return buf_str(&l->items[i]);
}

TEST(fields_escape_and_split_back) {
    struct buf out;
    buf_init(&out, alloc_heap());
    str x = STR("a\tb\nc\rd\\e");
    str plain = STR("plain");
    sessions_set_field(&out, &x);
    sessions_set_field(&out, nullptr);
    sessions_set_field(&out, &plain);
    CHECK_STR_EQ(buf_str(&out), STR("\ta\\tb\\nc\\rd\\\\e\t\tplain"));
    struct platform_buf_list f;
    platform_buf_list_init(&f, alloc_heap());
    sessions_set_split(str_slice(buf_str(&out), 1, out.len - 1), &f);
    CHECK_EQ(f.len, 3);
    CHECK_STR_EQ(at(&f, 0), x);
    CHECK_STR_EQ(at(&f, 1), STR(""));
    CHECK_STR_EQ(at(&f, 2), plain);
    // A backslash before anything else is that thing; a trailing one is kept.
    buf_clear(&out);
    sessions_set_unfield(STR("x\\qy\\"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("xqy\\"));
    platform_buf_list_drop(&f);
    buf_drop(&out);
}

TEST(strtoll_reads_leading_digits) {
    CHECK_EQ(sessions_set_strtoll(STR("12ab")), 12);
    CHECK_EQ(sessions_set_strtoll(STR(" -3")), -3);
    CHECK_EQ(sessions_set_strtoll(STR("x")), 0);
    CHECK_EQ(sessions_set_strtoll(STR("")), 0);
}

static bool parses(const char *text) {
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, alloc_heap());
    bool ok = sessions_set_parse_snap(str_from(text), &snap);
    sessions_set_snap_drop(&snap);
    return ok;
}

TEST(refuses_what_is_not_a_snapshot) {
    CHECK(!parses(""));
    CHECK(!parses("tmux-session-set 4\nstart\t1\n"));
    // No start time.
    CHECK(!parses(SESSIONS_SET_VERSION "\npid\t4\n"));
    // A window line with a bad field count.
    CHECK(!parses(SESSIONS_SET_VERSION "\nstart\t1\nwindow\t1\t2\n"));
}

// The lines of text, without their newlines.
static void lines_of(str text, struct platform_buf_list *out) {
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') {
            platform_buf_list_push(out, str_slice(text, start, i - start));
            start = i + 1;
        }
    }
    if (start < text.len) {
        platform_buf_list_push(out, str_slice(text, start, text.len - start));
    }
}

TEST(closed_windows_read_and_push) {
    struct allocator *a = alloc_heap();
    struct buf body;
    buf_init(&body, a);
    struct platform_buf_list lines;
    platform_buf_list_init(&lines, a);
    // One the Rust wrote holds nothing for this world.
    sessions_set_parse_closed(STR("tmux-session-set 4\nX\n"), &body);
    CHECK_EQ(body.len, 0);
    // Today's reads as is.
    buf_clear(&body);
    sessions_set_parse_closed(STR(SESSIONS_SET_VERSION "\nX\n"), &body);
    CHECK_STR_EQ(buf_str(&body), STR("X\n"));

    buf_clear(&body);
    struct buf next;
    buf_init(&next, a);
    struct buf line;
    buf_init(&line, a);
    for (int i = 0; i < 30; i++) {
        buf_clear(&line);
        buf_format(&line, "\tline%d", i);
        buf_clear(&next);
        sessions_set_closed_push(buf_str(&body), i, buf_str(&line), &next);
        buf_clear(&body);
        buf_put(&body, buf_str(&next));
    }
    platform_buf_list_drop(&lines);
    platform_buf_list_init(&lines, a);
    lines_of(buf_str(&body), &lines);
    CHECK_EQ(lines.len, SESSIONS_SET_CLOSED_MAX);
    CHECK_STR_EQ(at(&lines, 0), STR("29\tline29"));
    CHECK_STR_EQ(at(&lines, SESSIONS_SET_CLOSED_MAX - 1), STR("5\tline5"));
    buf_drop(&line);
    buf_drop(&next);
    platform_buf_list_drop(&lines);
    buf_drop(&body);
}

static void name_is(void (*f)(str, struct buf *), const char *in, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    f(str_from(in), &out);
    CHECK_STR_EQ(buf_str(&out), str_from(want));
    buf_drop(&out);
}

TEST(program_names) {
    name_is(sessions_set_program_name, "C:\\Program Files\\Git\\bin\\bash.EXE", "bash");
    name_is(sessions_set_program_name, "/usr/bin/zsh", "zsh");
    name_is(sessions_set_program_name, "a.b.exe", "a.b");
    name_is(sessions_set_line_program, "\"C:/x y/claude.exe\" --resume", "claude");
    name_is(sessions_set_line_program, "codex --no-daemon", "codex");
    name_is(sessions_set_line_program, "'/opt/a b/z' q", "z");
}

static void argv_tail_is(const struct lang_program *p, size_t from, const char *const *want, size_t n) {
    CHECK_EQ(p->argv.len, from + n);
    for (size_t i = 0; i < n && from + i < p->argv.len; i++) {
        CHECK_STR_EQ(p->argv.items[from + i], str_from(want[i]));
    }
}

TEST(agents_resume_by_their_ids) {
    struct allocator *a = alloc_heap();
    struct lang_program *p = sessions_set_resume_program(a, STR("abc"));
    const char *const claude[] = {"fzt-automate", "resume-claude", "abc"};
    argv_tail_is(p, 0, claude, 3);
    lang_free(a, &lang_program_desc, p);
    p = sessions_set_resume_program(a, STR("codex:xyz"));
    const char *const codex[] = {"--no-daemon", "resume", "xyz"};
    argv_tail_is(p, 1, codex, 3);
    CHECK(str_starts_with(p->argv.items[0], STR("codex")));
    lang_free(a, &lang_program_desc, p);
    CHECK(sessions_set_resume_program(a, STR("")) == nullptr);

    bool rerun = true;
    p = sessions_set_pane_program(a, STR("/w"), STR("abc"), STR("ignored"), &rerun);
    CHECK_STR_EQ(p->working_directory, STR("/w"));
    CHECK(!rerun);
    lang_free(a, &lang_program_desc, p);
    p = sessions_set_pane_program(a, STR("/w"), STR(""), STR("vim 'a b'"), &rerun);
    const char *const vim[] = {"vim", "a b"};
    argv_tail_is(p, 0, vim, 2);
    CHECK(rerun);
    lang_free(a, &lang_program_desc, p);
    // A line today's build saved: ix.exe's token first, then the app; read once, the token goes.
    p = sessions_set_pane_program(a, STR("/w"), STR(""), STR("ix work-items 'SES-1'"), &rerun);
    const char *const typed[] = {"work-items", "SES-1"};
    argv_tail_is(p, 0, typed, 2);
    CHECK(rerun);
    lang_free(a, &lang_program_desc, p);
    p = sessions_set_pane_program(a, STR("/w"), STR(""), STR("ix shell -c 'vim a'"), &rerun);
    const char *const line[] = {"shell", "-c", "vim a"};
    argv_tail_is(p, 0, line, 3);
    lang_free(a, &lang_program_desc, p);
    p = sessions_set_pane_program(a, STR("/w"), STR(""), STR(""), &rerun);
    CHECK_EQ(p->argv.len, 0);
    CHECK(!rerun);
    lang_free(a, &lang_program_desc, p);
}

TEST(marks_become_options) {
    struct allocator *a = alloc_heap();
    struct lang_tab_new *t = lang_new(a, &lang_tab_new_desc);
    sessions_set_tab_options(a, STR("@a-window=1\nremain-on-exit=relaunch"), STR("aurora"), &t->options);
    str v;
    CHECK(lang_pairs_get(&t->options, STR("@a-window"), &v));
    CHECK_STR_EQ(v, STR("1"));
    CHECK(lang_pairs_get(&t->options, STR("remain-on-exit"), &v));
    CHECK_STR_EQ(v, STR("relaunch"));
    CHECK(lang_pairs_get(&t->options, STR(SESSIONS_SET_AMBIENCE_EFFECT_OPTION), &v));
    CHECK_STR_EQ(v, STR("aurora"));
    lang_free(a, &lang_tab_new_desc, t);
    t = lang_new(a, &lang_tab_new_desc);
    sessions_set_tab_options(a, STR(""), STR(""), &t->options);
    CHECK_EQ(t->options.len, 0);
    lang_free(a, &lang_tab_new_desc, t);
    CHECK(sessions_set_marks_relaunch(STR("@a-window=1\nremain-on-exit=relaunch")));
    CHECK(!sessions_set_marks_relaunch(STR("x-remain-on-exit=relaunch")));
    CHECK(!sessions_set_marks_relaunch(STR("remain-on-exit=relaunch2")));
}

// A snapshot of two sessions: work (two tabs, the second current, its first pane a rerun
// program, a split resuming Claude) and primary (one tab, zoomed).
static void two_sessions(struct sessions_set_snap *snap) {
    sessions_set_snap_init(snap, alloc_heap());
    bool ok = sessions_set_parse_snap(
        STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\nsocket\t/"
            "tmp/x/at\n"
            "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\t\n"
            "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim x\t\t/b\tid9\tnode\t\t\n"
            "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\t\n"),
        snap);
    if (!ok) {
        fault("two_sessions: not a snapshot");
    }
}

static bool taken_work(const void *arg, str name) {
    (void)arg;
    return str_eq(name, STR("work"));
}

static bool taken_primary(const void *arg, str name) {
    (void)arg;
    return str_eq(name, STR("primary"));
}

static bool taken_none(const void *arg, str name) {
    (void)arg;
    (void)name;
    return false;
}

TEST(a_restore_makes_each_tab_in_a_step_of_its_own) {
    struct allocator *a = alloc_heap();
    struct sessions_set_snap snap;
    two_sessions(&snap);
    struct platform_buf_list names;
    platform_buf_list_init(&names, a);
    sessions_set_snap_sessions(&snap, &names);
    CHECK_EQ(names.len, 2);
    CHECK_STR_EQ(at(&names, 0), STR("primary"));
    CHECK_STR_EQ(at(&names, 1), STR("work"));
    platform_buf_list_drop(&names);
    str client = STR("client-7");
    struct sessions_set_plan p;
    sessions_set_plan_make(a, &snap, 1, taken_work, nullptr, nullptr, STR("restoring-1"), &client, 0, &p);
    CHECK_EQ(p.made.len, 2);
    CHECK_STR_EQ(at(&p.made, 0), STR("primary"));
    CHECK_STR_EQ(at(&p.made, 1), STR("work-2"));
    // attached was work, which came back as work-2.
    CHECK(p.has_show);
    CHECK_STR_EQ(buf_str(&p.show), STR("work-2"));

    const struct sessions_set_step_window *windows[3] = {0};
    size_t nwindows = 0;
    for (size_t i = 0; i < p.steps.len; i++) {
        if (!p.steps.items[i].has_window) {
            continue;
        }
        if (nwindows < 3) {
            windows[nwindows] = &p.steps.items[i].window;
        }
        nwindows++;
    }
    CHECK_EQ(nwindows, 3);
    CHECK_STR_EQ(buf_str(&windows[0]->session), STR("primary"));
    CHECK_EQ(windows[0]->idx, 1);
    CHECK_EQ(windows[0]->panes, 1);
    CHECK_STR_EQ(buf_str(&windows[1]->session), STR("work-2"));
    CHECK_EQ(windows[1]->idx, 1);
    CHECK_STR_EQ(buf_str(&windows[2]->name), STR("two"));
    CHECK_EQ(windows[2]->idx, 2);
    CHECK_EQ(windows[2]->panes, 2);

    sessions_set_plan_drop(a, &p);
    sessions_set_snap_drop(&snap);
}

TEST(a_replaced_session_steps_aside_and_primary_stays_when_the_set_has_none) {
    struct allocator *a = alloc_heap();
    struct sessions_set_snap snap;
    two_sessions(&snap);
    // Without primary's window.
    platform_buf_list_drop(&snap.windows[2]);
    snap.nwindows = 2;
    str primary = STR("primary");
    struct sessions_set_plan p;
    sessions_set_plan_make(a, &snap, 1, taken_primary, nullptr, &primary, STR("restoring-1"), nullptr, 1, &p);
    CHECK_EQ(p.made.len, 1);
    CHECK_STR_EQ(at(&p.made, 0), STR("work"));
    CHECK(p.has_show);
    CHECK_STR_EQ(buf_str(&p.show), STR("work"));
    sessions_set_plan_drop(a, &p);
    sessions_set_snap_drop(&snap);

    // With a primary in the set.
    two_sessions(&snap);
    sessions_set_plan_make(a, &snap, 1, taken_none, nullptr, &primary, STR("restoring-1"), nullptr, 1, &p);
    // A name the replace has is free to take.
    CHECK_EQ(p.made.len, 2);
    CHECK_STR_EQ(at(&p.made, 0), STR("primary"));
    CHECK_STR_EQ(at(&p.made, 1), STR("work"));
    sessions_set_plan_drop(a, &p);
    sessions_set_snap_drop(&snap);
}

TEST(the_offer_says_how_the_server_ended_and_what_comes_back) {
    struct allocator *a = alloc_heap();
    struct sessions_set_ended e;
    str report = STR("r#1");
    str crash = STR("boom #2");
    sessions_set_ended_make(a, SESSIONS_ENDING_CRASHED, &report, &crash, 0, &e);
    CHECK_STR_EQ(str_from(e.title), STR(" Server crashed "));
    CHECK(e.has_line);
    CHECK_STR_EQ(buf_str(&e.line), STR("-The tmux server crashed: boom ##2"));
    CHECK(e.has_report);
    CHECK_STR_EQ(buf_str(&e.report), STR("-Report: r##1"));
    sessions_set_ended_drop(&e);
    sessions_set_ended_make(a, SESSIONS_ENDING_UNKNOWN, nullptr, nullptr, 5, &e);
    CHECK_STR_EQ(str_from(e.title), STR(" Server shut down "));
    CHECK(!e.has_report);
    sessions_set_ended_drop(&e);
    sessions_set_ended_make(a, SESSIONS_ENDING_UNKNOWN, nullptr, nullptr, 0, &e);
    CHECK_STR_EQ(str_from(e.logged), STR("after a stop with no report"));

    struct sessions_set_snap snap;
    two_sessions(&snap);
    struct platform_buf_list lines;
    platform_buf_list_init(&lines, a);
    sessions_set_offer_lines(&snap, &e, STR("09:05 AM"), STR("today"), &lines);
    CHECK(lines.len >= 5);
    CHECK_STR_EQ(at(&lines, 1), STR("-Last saved 9:05 AM today"));
    CHECK_STR_EQ(at(&lines, 2), STR(""));
    CHECK_STR_EQ(at(&lines, 3), STR("-work                2 windows, 1 Claude"));
    CHECK_STR_EQ(at(&lines, 4), STR("-primary             1 window"));
    platform_buf_list_drop(&lines);
    sessions_set_snap_drop(&snap);
    sessions_set_ended_drop(&e);
}

// A folder of the test's own in the temp folder, made empty.
static void set_test_dir(const char *name, struct buf *dir) {
    platform_temp_dir(dir);
    buf_format(dir, "/%s-%u", name, platform_process_id());
    struct error err;
    if (platform_is_dir(buf_str(dir))) {
        (void)platform_dir_remove_all(buf_str(dir), &err);
    }
    if (platform_dir_create_all(buf_str(dir), &err) != status_ok) {
        fault("set_test_dir: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
}

TEST(prune_keeps_the_newest) {
    struct allocator *a = alloc_heap();
    struct buf dir;
    buf_init(&dir, a);
    set_test_dir("s17-prune", &dir);
    struct buf path;
    buf_init(&path, a);
    struct error err;
    for (unsigned i = 0; i < SESSIONS_SET_ARCHIVE_MAX + 3; i++) {
        buf_clear(&path);
        buf_format(&path, "%.*s/a-%03u.set", (int)dir.len, dir.ptr, i);
        CHECK(platform_file_write(buf_str(&path), STR("x"), &err) == status_ok);
    }
    buf_clear(&path);
    buf_format(&path, "%.*s/other.txt", (int)dir.len, dir.ptr);
    CHECK(platform_file_write(buf_str(&path), STR("x"), &err) == status_ok);
    sessions_set_prune(buf_str(&dir));
    struct platform_buf_list left;
    platform_buf_list_init(&left, a);
    CHECK(platform_dir_list(buf_str(&dir), &left, &err) == status_ok);
    CHECK_EQ(left.len, SESSIONS_SET_ARCHIVE_MAX + 1);
    // Same second: the names last in order stay.
    bool newest = false;
    bool oldest = false;
    for (size_t i = 0; i < left.len; i++) {
        newest = newest || str_eq(at(&left, i), STR("a-052.set"));
        oldest = oldest || str_eq(at(&left, i), STR("a-000.set"));
    }
    CHECK(newest);
    CHECK(!oldest);
    platform_buf_list_drop(&left);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    buf_drop(&path);
    buf_drop(&dir);
}
