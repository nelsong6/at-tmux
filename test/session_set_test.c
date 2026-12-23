// session-set.c's behaviour that doesn't need a running server (set/tests.rs): the files' format,
// both ways and across versions, the programs a pane comes back with, and the typed requests a
// restore and a reopen make.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include "save.h"
#include "save/save.h"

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

TEST(closed_windows_read) {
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
}

static void argv_tail_is(const struct lang_program *p, size_t from, const char *const *want, size_t n) {
    CHECK_EQ(p->argv.len, from + n);
    for (size_t i = 0; i < n && from + i < p->argv.len; i++) {
        CHECK_STR_EQ(p->argv.items[from + i], str_from(want[i]));
    }
}

TEST(agents_resume_by_their_ids) {
    struct allocator *a = alloc_heap();
    // A Claude session's: claude-harness's window, typed, resuming it in its folder; no words.
    struct lang_program *p = sessions_set_resume_program(a, STR("abc"));
    CHECK_EQ(p->argv.len, 0);
    lang_free(a, &lang_program_desc, p);
    struct lang_app_run *run = sessions_set_resume_run(a, STR("/w"), STR("abc"));
    const struct lang_claude_harness_window *window = run != nullptr ? lang_app_run_get_claude_harness_window(run) : nullptr;
    CHECK(window != nullptr);
    if (window != nullptr) {
        CHECK_STR_EQ(window->resume, STR("abc"));
        CHECK_STR_EQ(window->dir, STR("/w"));
    }
    lang_free(a, &lang_app_run_desc, run);
    CHECK(sessions_set_resume_run(a, STR("/w"), STR("codex:xyz")) == nullptr);
    CHECK(sessions_set_resume_run(a, STR("/w"), STR("")) == nullptr);
    p = sessions_set_resume_program(a, STR("codex:xyz"));
    const char *const codex[] = {"--no-daemon", "resume", "xyz"};
    argv_tail_is(p, 1, codex, 3);
    CHECK(str_starts_with(p->argv.items[0], STR("codex")));
    lang_free(a, &lang_program_desc, p);
    CHECK(sessions_set_resume_program(a, STR("")) == nullptr);
    // The world's shell's: the shell, typed, taking up its save (ShellResume); no words.
    p = sessions_set_resume_program(a, STR(SESSIONS_SET_SHELL_ID "s1"));
    CHECK(p != nullptr && p->argv.len == 0);
    lang_free(a, &lang_program_desc, p);
    run = sessions_set_resume_run(a, STR("/w"), STR(SESSIONS_SET_SHELL_ID "s1"));
    const struct lang_shell_resume *shell = run != nullptr ? lang_app_run_get_shell_resume(run) : nullptr;
    CHECK(shell != nullptr);
    if (shell != nullptr) {
        CHECK_STR_EQ(shell->id, STR("s1"));
    }
    lang_free(a, &lang_app_run_desc, run);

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

// A pane holding its app's run typed (pane.h's run) saves it as its start command, run: and its encoding, and comes
// back holding the same run and no words; a run with no values (Active alerts' FeedView, tuimail's window) too. One
// that can't be read comes back as a shell.
TEST(a_typed_runs_start_command_brings_the_same_run_back) {
    struct allocator *a = alloc_heap();
    struct lang_feed_view alerts = {.feed = lang_feed_shown_alerts};
    struct lang_feed_view activity = {.feed = lang_feed_shown_activity};
    struct lang_tuimail_window mail = {};
    struct lang_app_run runs[3] = {0};
    lang_app_run_set_feed_view(&runs[0], &alerts);
    lang_app_run_set_feed_view(&runs[1], &activity);
    lang_app_run_set_tuimail_window(&runs[2], &mail);
    struct buf start;
    buf_init(&start, a);
    for (size_t i = 0; i < 3; i++) {
        buf_clear(&start);
        sessions_set_run_start(&runs[i], &start);
        CHECK(str_starts_with(buf_str(&start), STR(SESSIONS_SET_RUN)));
        struct lang_app_run *back = sessions_set_pane_run(a, buf_str(&start));
        CHECK(back != nullptr);
        EXPECT(lang_equal(&lang_app_run_desc, back, &runs[i]));
        lang_free(a, &lang_app_run_desc, back);
        bool rerun = false;
        struct lang_program *p = sessions_set_pane_program(a, STR("/w"), STR(""), buf_str(&start), &rerun);
        EXPECT(rerun && p->argv.len == 0);
        CHECK_STR_EQ(p->working_directory, STR("/w"));
        lang_free(a, &lang_program_desc, p);
    }
    // Words are no run, and a run that can't be read is a shell's.
    EXPECT(sessions_set_pane_run(a, STR("feed alerts view")) == nullptr);
    EXPECT(sessions_set_pane_run(a, STR(SESSIONS_SET_RUN "!!")) == nullptr);
    bool rerun = true;
    struct lang_program *p = sessions_set_pane_program(a, STR("/w"), STR(""), STR(SESSIONS_SET_RUN "!!"), &rerun);
    EXPECT(!rerun && p->argv.len == 0);
    lang_free(a, &lang_program_desc, p);
    buf_drop(&start);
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

// Each split halves the newest pane, so a tab of 50 rows has no room for a sixth unless they are tiled between.
TEST(a_tab_of_many_panes_is_tiled_as_it_is_split) {
    struct allocator *a = alloc_heap();
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    CHECK(sessions_set_parse_snap(
        STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\tw\nsocket\t/x\n"
            "window\t1\t100\t50\tw\t/w\t1\t1\tone\tSAVED\t0\t\t"
            "\t/w\t\tbash\t\t\t/w\t\tbash\t\t\t/w\t\tbash\t\t\t/w\t\tbash\t\t"
            "\t/w\t\tbash\t\t\t/w\t\tbash\t\t\t/w\t\tbash\t\t\t/w\t\tbash\t\t\n"),
        &snap));
    struct sessions_set_plan p;
    sessions_set_plan_make(a, &snap, 1, taken_none, nullptr, nullptr, STR("restoring-1"), nullptr, 0, &p);
    size_t splits = 0;
    size_t since = 0;
    str layout = STR("");
    for (size_t i = 0; i < p.steps.len; i++) {
        for (size_t j = 0; j < p.steps.items[i].dos.len; j++) {
            const struct sessions_set_do *d = &p.steps.items[i].dos.items[j];
            if (d->kind == SESSIONS_SET_DO_PANE_SPLIT) {
                splits++;
                since++;
                CHECK(since <= 3);
            } else if (d->kind == SESSIONS_SET_DO_LAYOUT) {
                since = 0;
                layout = buf_str(&d->text);
            }
        }
    }
    CHECK_EQ(splits, 7);
    CHECK_STR_EQ(layout, STR("SAVED"));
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

static void set_test_file(str dir, const char *name, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/%s", (int)dir.len, dir.ptr, name);
    struct error err;
    CHECK(platform_file_write(buf_str(&path), text, &err) == status_ok);
    buf_drop(&path);
}

static bool set_test_file_is(str dir, const char *name, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/%s", (int)dir.len, dir.ptr, name);
    struct buf got;
    buf_init(&got, alloc_heap());
    struct error err;
    bool is = platform_file_read(buf_str(&path), &got, &err) == status_ok && str_eq(buf_str(&got), text);
    buf_drop(&got);
    buf_drop(&path);
    return is;
}

// Nelson's set, tabs closed, archive and history were files before the save: the first start reads them in, whole,
// and leaves every one as it was (nothing of his is lost, nothing of his is written).
TEST(the_old_files_are_carried_into_the_save_once_and_left) {
    struct allocator *a = alloc_heap();
    struct buf dir;
    buf_init(&dir, a);
    set_test_dir("set-carry", &dir);
    str d = buf_str(&dir);
    struct error err;
    struct buf sub;
    buf_init(&sub, a);
    buf_format(&sub, "%.*s/live", (int)d.len, d.ptr);
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    buf_clear(&sub);
    buf_format(&sub, "%.*s/archive", (int)d.len, d.ptr);
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    // A tab's line: "window", its name, then as many fields as a tab with one pane has.
    struct buf rest;
    buf_init(&rest, a);
    for (unsigned i = 0; i < SESSIONS_SET_WINDOW_MARKS + SESSIONS_SET_PANE_FIELDS; i++) {
        buf_put(&rest, STR("\tx"));
    }
    struct buf texts[3];
    const char *starts[] = {"200\nattached\tmain", "100\nattached\tmain", "50"};
    const char *tabs[] = {"live-tab", "previous-tab", "old-tab"};
    for (size_t i = 0; i < 3; i++) {
        buf_init(&texts[i], a);
        buf_format(&texts[i], SESSIONS_SET_VERSION "\nstart\t%s\nsocket\tx-at\nwindow\t%s%.*s\n", starts[i], tabs[i],
                   (int)rest.len, rest.ptr);
    }
    str live = buf_str(&texts[0]);
    str previous = buf_str(&texts[1]);
    str old = buf_str(&texts[2]);
    str rust = STR("tmux-session-set 4\nstart\t40\n");
    str closed = STR(SESSIONS_SET_VERSION "\n30\tnewest\tf\n20\tolder\n");
    str history = STR("command:kill-server\nsearch:needle\nbare\n");
    set_test_file(d, "live/x-at.set", live);
    set_test_file(d, "live/x-at-previous.set", previous);
    set_test_file(d, "live/x-at-previous.tried", STR("1\n"));
    set_test_file(d, "archive/x-at-50.set", old);
    set_test_file(d, "archive/rust.set", rust);
    set_test_file(d, "closed-windows", closed);
    set_test_file(d, "history", history);

    struct buf save_path;
    buf_init(&save_path, a);
    buf_format(&save_path, "%.*s/sessions.save", (int)d.len, d.ptr);
    struct buf history_path;
    buf_init(&history_path, a);
    buf_format(&history_path, "%.*s/history", (int)d.len, d.ptr);
    str h = buf_str(&history_path);
    struct save_file f = {0};
    bool held = false;
    CHECK(save_open_at(buf_str(&save_path), sessions_save_save_declaration, &f, &held, &err) == status_ok);
    CHECK(sessions_set_carry(a, &f, &d, STR("x-at"), &h, &err) == status_ok);

    struct sessions_save_save m = {0};
    enum save_got got;
    CHECK(save_read(&f, a, &sessions_save_save_desc, &m, &got, &err) == status_ok);
    CHECK(m.carried);
    CHECK(m.tried);
    CHECK(m.set != nullptr && m.set->start == 200 && str_eq(m.set->attached, STR("main")));
    CHECK(m.set != nullptr && m.set->windows.len == 1 &&
          str_eq(m.set->windows.items[0].fields.items[1], STR("live-tab")));
    CHECK_EQ(m.closed.len, 2);
    CHECK(m.closed.len == 2 && str_eq(m.closed.items[0].fields.items[1], STR("newest")) &&
          str_eq(m.closed.items[1].fields.items[0], STR("20")));
    CHECK_EQ(m.answered.len, 3);
    CHECK(m.answered.len == 3 && str_eq(m.answered.items[0].kind, STR("command")) &&
          str_eq(m.answered.items[0].line, STR("kill-server")) && m.answered.items[2].kind.len == 0 &&
          str_eq(m.answered.items[2].line, STR("bare")));
    lang_clear(a, &sessions_save_save_desc, &m);
    struct sessions_save_set aside = {0};
    bool found = false;
    CHECK(save_aside_read(&f, a, &sessions_save_set_desc, &aside, &found, &err) == status_ok);
    CHECK(found && aside.start == 100);
    lang_clear(a, &sessions_save_set_desc, &aside);
    // The Rust's archived file isn't this world's: passed over, as it always was.
    struct platform_buf_list names;
    platform_buf_list_init(&names, a);
    CHECK(save_archive_names(&f, &names, &err) == status_ok);
    CHECK_EQ(names.len, 1);
    CHECK(names.len == 1 && str_eq(at(&names, 0), STR("x-at-50.set")));
    platform_buf_list_drop(&names);
    save_close(&f);

    CHECK(set_test_file_is(d, "live/x-at.set", live));
    CHECK(set_test_file_is(d, "live/x-at-previous.set", previous));
    CHECK(set_test_file_is(d, "live/x-at-previous.tried", STR("1\n")));
    CHECK(set_test_file_is(d, "archive/x-at-50.set", old));
    CHECK(set_test_file_is(d, "archive/rust.set", rust));
    CHECK(set_test_file_is(d, "closed-windows", closed));
    CHECK(set_test_file_is(d, "history", history));
    (void)platform_dir_remove_all(d, &err);
    for (size_t i = 0; i < 3; i++) {
        buf_drop(&texts[i]);
    }
    buf_drop(&rest);
    buf_drop(&history_path);
    buf_drop(&save_path);
    buf_drop(&sub);
    buf_drop(&dir);
}

// Home was out of reach as ix started (backend 4.4): the server opened at once with its own sessions, and the set home
// kept comes later. It goes in the archive by its name, its tabs are rebuilt beside the sessions there (none taken
// over), its tabs closed go after this server's; the same set coming again brings nothing.
TEST(the_set_home_kept_comes_back_beside_the_sessions_opened_meanwhile) {
    struct allocator *a = alloc_heap();
    struct error err;
    platform_saves_dir_for_test();
    // What home kept: a set of two sessions and three tabs, with a tab closed, made as Nelson's files were carried.
    struct buf home;
    buf_init(&home, a);
    set_test_dir("set-came-home", &home);
    str h = buf_str(&home);
    struct buf sub;
    buf_init(&sub, a);
    buf_format(&sub, "%.*s/live", (int)h.len, h.ptr);
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    set_test_file(h, "live/at.set",
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\t\n"
                                           "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim "
                                           "x\t\t/b\tid9\tnode\t\t\n"
                                           "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\t\n"));
    set_test_file(h, "closed-windows", STR(SESSIONS_SET_VERSION "\n8\tkept-closed\n"));
    buf_clear(&sub);
    buf_format(&sub, "%.*s/sessions.save", (int)h.len, h.ptr);
    struct save_file f = {0};
    bool held = false;
    CHECK(save_open_at(buf_str(&sub), sessions_save_save_declaration, &f, &held, &err) == status_ok);
    CHECK(sessions_set_carry(a, &f, &h, STR("at"), nullptr, &err) == status_ok);
    struct sessions_save_save m = {0};
    enum save_got got;
    CHECK(save_read(&f, a, &sessions_save_save_desc, &m, &got, &err) == status_ok);
    struct buf kept;
    buf_init(&kept, a);
    lang_encode(&sessions_save_save_desc, &m, &kept);
    lang_clear(a, &sessions_save_save_desc, &m);
    save_close(&f);

    // This PC's server, started with home away: its own sessions, and a folder for its set.
    struct buf dir;
    buf_init(&dir, a);
    set_test_dir("set-came", &dir);
    struct sessions_core *core = world();
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    CHECK(!sessions_restore_set_restoring(core));

    CHECK(sessions_restore_set_came_back(core, buf_str(&kept), &err) == status_ok);
    // Rebuilt beside: a restore of its three tabs runs, and this server's sessions stay as they were.
    CHECK(sessions_restore_set_restoring(core));
    struct buf status;
    buf_init(&status, a);
    sessions_restore_set_status(core, &status);
    CHECK_STR_EQ(buf_str(&status), STR("restoring 0 of 3 windows"));
    uint32_t s;
    CHECK(sessions_session_find(core, STR("main"), &s));
    CHECK(sessions_session_find(core, STR("other"), &s));
    struct buf closed;
    buf_init(&closed, a);
    sessions_restore_set_closed_text(core, &closed);
    CHECK_STR_EQ(buf_str(&closed), STR("8\tkept-closed\n"));

    // The server ends that restore; the same set coming again is in the archive already, and brings nothing.
    sessions_restore_set_stop(core);
    CHECK(!sessions_restore_set_restoring(core));
    CHECK(sessions_restore_set_came_back(core, buf_str(&kept), &err) == status_ok);
    CHECK(!sessions_restore_set_restoring(core));
    buf_clear(&closed);
    sessions_restore_set_closed_text(core, &closed);
    CHECK_STR_EQ(buf_str(&closed), STR("8\tkept-closed\n"));
    // It is there by its name, for `session restore`.
    str name = STR("archive/at-9.set");
    CHECK(sessions_restore_set_restore(core, &name, 1, nullptr, nullptr, nullptr, &err) == status_ok);
    CHECK(sessions_restore_set_restoring(core));

    // Bytes that aren't a save are refused, saying so.
    CHECK(sessions_restore_set_came_back(core, STR("\xff\xff\xff"), &err) != status_ok);

    sessions_core_drop(core);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    (void)platform_dir_remove_all(h, &err);
    buf_drop(&closed);
    buf_drop(&status);
    buf_drop(&dir);
    buf_drop(&kept);
    buf_drop(&sub);
    buf_drop(&home);
}
