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

// win32-background-restore.sh's version 2 snapshot.
#define SET_V2                                                                                                         \
    "tmux-session-set 2\nstart\t1\npid\t1\nseen\t1\nclosed\t0\nrestoring\t0\nattached\tv2\nsocket\tv2\nwindow\t1\t60\t" \
    "20\tv2\tC:/\t1\t0\tone\tLAYOUT\t0\t@x-window=1\tC:/\t\t\t\n"

TEST(reads_a_version_2_snapshot_as_today) {
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, alloc_heap());
    CHECK(sessions_set_parse_snap(STR(SET_V2), &snap));
    CHECK_EQ(snap.start, 1);
    CHECK_STR_EQ(buf_str(&snap.attached), STR("v2"));
    CHECK_STR_EQ(buf_str(&snap.socket), STR("v2"));
    CHECK_EQ(snap.nwindows, 1);
    const struct platform_buf_list *w = &snap.windows[0];
    CHECK_EQ(w->len, SESSIONS_SET_WINDOW_PANES + SESSIONS_SET_PANE_FIELDS);
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_MARKS), STR("@x-window=1"));
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_EFFECT), STR(""));
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_PANES), STR("C:/"));
    sessions_set_snap_drop(&snap);
}

TEST(reads_a_version_1_snapshot_with_three_fields_a_pane) {
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, alloc_heap());
    CHECK(sessions_set_parse_snap(STR("tmux-session-set 1\r\nstart\t5\r\nwindow\t0\t80\t24\tmain\t/h\t1\t1\tsh\tL\t0\t/"
                                      "a\tid1\tclaude\t/b\t\tbash\r\n"),
                                  &snap));
    const struct platform_buf_list *w = &snap.windows[0];
    CHECK_EQ(w->len, SESSIONS_SET_WINDOW_PANES + 2 * SESSIONS_SET_PANE_FIELDS);
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_MARKS), STR(""));
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_EFFECT), STR(""));
    const char *want[] = {"/a", "id1", "claude", "", "", "/b", "", "bash", "", ""};
    for (size_t i = 0; i < 10; i++) {
        CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_PANES + i), str_from(want[i]));
    }
    CHECK_EQ(snap.attached.len, 0);
    sessions_set_snap_drop(&snap);
}

TEST(reads_a_version_3_snapshot_as_panes_that_arent_native) {
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, alloc_heap());
    CHECK(sessions_set_parse_snap(STR("tmux-session-set 3\nstart\t5\nwindow\t0\t80\t24\tmain\t/h\t1\t1\tsh\tL\t0\t\t\t/"
                                      "a\tid1\tclaude\tc a\t/b\t\tbash\t\n"),
                                  &snap));
    const struct platform_buf_list *w = &snap.windows[0];
    CHECK_EQ(w->len, SESSIONS_SET_WINDOW_PANES + 2 * SESSIONS_SET_PANE_FIELDS);
    const char *want[] = {"/a", "id1", "claude", "c a", "", "/b", "", "bash", "", ""};
    for (size_t i = 0; i < 10; i++) {
        CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_PANES + i), str_from(want[i]));
    }
    sessions_set_snap_drop(&snap);
    // Today's keeps a native pane's mark.
    sessions_set_snap_init(&snap, alloc_heap());
    CHECK(sessions_set_parse_snap(STR("tmux-session-set 4\nstart\t5\nwindow\t0\t80\t24\tmain\t/h\t1\t1\tsh\tL\t0\t\t\t/"
                                      "a\t\tfisch\tfisch\t1\n"),
                                  &snap));
    w = &snap.windows[0];
    CHECK_EQ(w->len, SESSIONS_SET_WINDOW_PANES + SESSIONS_SET_PANE_FIELDS);
    CHECK_STR_EQ(at(w, SESSIONS_SET_WINDOW_PANES + 4), STR("1"));
    sessions_set_snap_drop(&snap);
    // A version 3 line with today's field count is refused.
    CHECK(!sessions_set_fields_ok(SESSIONS_SET_WINDOW_PANES + SESSIONS_SET_PANE_FIELDS, SESSIONS_SET_WINDOW_MARKS, 3));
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
    CHECK(!parses("tmux-session-set 9\nstart\t1\n"));
    // No start time.
    CHECK(!parses("tmux-session-set 3\npid\t4\n"));
    // A window line with a bad field count.
    CHECK(!parses("tmux-session-set 3\nstart\t1\nwindow\t1\t2\n"));
}

TEST(field_counts) {
    CHECK(sessions_set_fields_ok(17, SESSIONS_SET_WINDOW_MARKS, 3));
    CHECK(sessions_set_fields_ok(21, SESSIONS_SET_WINDOW_MARKS, 3));
    CHECK(!sessions_set_fields_ok(18, SESSIONS_SET_WINDOW_MARKS, 3));
    CHECK(sessions_set_fields_ok(16, SESSIONS_SET_WINDOW_MARKS, 2));
    CHECK(sessions_set_fields_ok(14, SESSIONS_SET_WINDOW_MARKS, 1));
    CHECK(!sessions_set_fields_ok(15, SESSIONS_SET_WINDOW_MARKS, 1));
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

TEST(closed_windows_upgrade_and_push) {
    struct allocator *a = alloc_heap();
    // A version 1 closed-windows (no version line): marks at 8, three fields a pane.
    struct buf body;
    buf_init(&body, a);
    sessions_set_parse_closed(STR("100\tmain\t/h\t2\t1\tsh\tL\t0\t/a\t\tbash\nbad line\n"), &body);
    struct platform_buf_list lines;
    platform_buf_list_init(&lines, a);
    lines_of(buf_str(&body), &lines);
    CHECK_EQ(lines.len, 1);
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    sessions_set_split(at(&lines, 0), &f);
    CHECK_EQ(f.len, SESSIONS_SET_CLOSED_PANES + SESSIONS_SET_PANE_FIELDS);
    CHECK_STR_EQ(at(&f, 0), STR("100"));
    CHECK_STR_EQ(at(&f, SESSIONS_SET_CLOSED_PANES), STR("/a"));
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
    platform_buf_list_drop(&f);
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
    argv_tail_is(p, 1, claude, 3);
    struct buf world;
    buf_init(&world, a);
    platform_world_file(&world);
    CHECK_STR_EQ(p->argv.items[0], buf_str(&world));
    buf_drop(&world);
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

// A version 3 snapshot of two sessions: work (two tabs, the second current, its first pane a rerun
// program, a split resuming Claude) and primary (one tab, zoomed).
static void two_sessions(struct sessions_set_snap *snap) {
    sessions_set_snap_init(snap, alloc_heap());
    bool ok = sessions_set_parse_snap(
        STR("tmux-session-set 3\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\nsocket\t/"
            "tmp/x/at\n"
            "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\n"
            "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim x\t/b\tid9\tnode\t\n"
            "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\n"),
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

// Is t `=name:idx`?
static bool is_tab_in(const struct lang_target *t, const char *name, uint32_t idx) {
    const struct lang_tab_in *ti = t != nullptr ? lang_target_get_tab_in(t) : nullptr;
    const str *session = ti != nullptr ? lang_tab_in_get_session_name(ti) : nullptr;
    const uint32_t *index = ti != nullptr ? lang_tab_in_get_index(ti) : nullptr;
    return session != nullptr && str_eq(*session, str_from(name)) && index != nullptr && *index == idx;
}

// Is t `=name`?
static bool is_session_named(const struct lang_target *t, const char *name) {
    const str *named = t != nullptr ? lang_target_get_session_named(t) : nullptr;
    return named != nullptr && str_eq(*named, str_from(name));
}

// Action i's request; one of no kind (every getter answers nullptr) if it is none, which the
// caller's check then fails on.
static const struct lang_request *req(const struct sessions_actions *l, size_t i) {
    static const struct lang_request none = {0};
    if (i >= l->len || l->items[i].kind != SESSIONS_ACTION_REQUEST) {
        return &none;
    }
    return l->items[i].request;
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
    const struct sessions_set_step *two = nullptr;
    for (size_t i = 0; i < p.steps.len; i++) {
        if (!p.steps.items[i].has_window) {
            continue;
        }
        if (nwindows < 3) {
            windows[nwindows] = &p.steps.items[i].window;
        }
        nwindows++;
        if (str_eq(buf_str(&p.steps.items[i].window.name), STR("two"))) {
            two = &p.steps.items[i];
        }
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

    // The first step of a session makes it, at the saved size, in its folder.
    const struct lang_session_new *n = lang_request_get_session_new(req(&p.steps.items[0].requests, 0));
    CHECK(n != nullptr);
    CHECK(n->has_name);
    CHECK_STR_EQ(n->name, STR("primary"));
    CHECK(n->has_width && n->has_height);
    CHECK_STR_EQ(n->width, STR("80"));
    CHECK_STR_EQ(n->height, STR("20"));
    CHECK(n->detached);
    // Primary's tab is zoomed and named automatically (flags 3): no rename.
    CHECK(p.steps.items[0].has_select && p.steps.items[0].select.zoomed);
    for (size_t i = 0; i < p.steps.items[0].requests.len; i++) {
        CHECK(lang_request_get_tab_rename(req(&p.steps.items[0].requests, i)) == nullptr);
    }

    // work-2's second tab: a rerun program kept on failure, its marks and effect, a split resuming
    // Claude, its layout, its second pane active.
    CHECK(two != nullptr);
    const struct lang_tab_new *t = lang_request_get_tab_new(req(&two->requests, 0));
    CHECK(t != nullptr);
    const char *const vim[] = {"vim", "x"};
    argv_tail_is(t->program, 0, vim, 2);
    CHECK_STR_EQ(t->program->working_directory, STR("/a"));
    CHECK(t->keep_shell_on_failure && t->detached);
    str v;
    CHECK(lang_pairs_get(&t->options, STR("@m-window"), &v));
    CHECK_STR_EQ(v, STR("1"));
    CHECK(lang_pairs_get(&t->options, STR(SESSIONS_SET_AMBIENCE_EFFECT_OPTION), &v));
    CHECK_STR_EQ(v, STR("fx"));
    const struct lang_option_set *o = lang_request_get_option_set(req(&two->requests, 1));
    CHECK(o != nullptr && str_eq(o->name, STR("remain-on-exit")));
    const struct lang_pane_split *sp = lang_request_get_pane_split(req(&two->requests, 2));
    CHECK(sp != nullptr);
    const char *const claude[] = {"fzt-automate", "resume-claude", "id9"};
    argv_tail_is(sp->program, 1, claude, 3);
    const struct lang_layout_select *ls = lang_request_get_layout_select(req(&two->requests, 3));
    CHECK(ls != nullptr && ls->has_layout && str_eq(ls->layout, STR("L2")));
    CHECK_EQ(two->select.pane, 1);

    // Then work-2's last and current tab, the stand-in's end, and the client's switch.
    size_t end = p.steps.len;
    CHECK(end >= 4);
    const struct lang_client_switch *cs = lang_request_get_client_switch(req(&p.steps.items[end - 1].requests, 0));
    CHECK(cs != nullptr && is_session_named(cs->target, "work-2"));
    const struct lang_kill *k = lang_request_get_kill(req(&p.steps.items[end - 2].requests, 0));
    CHECK(k != nullptr && is_tab_in(k->target, "work-2", 0));
    const struct lang_tab_select *ts = lang_request_get_tab_select(req(&p.steps.items[end - 3].requests, 0));
    CHECK(ts != nullptr && is_tab_in(ts->target, "work-2", 2));
    ts = lang_request_get_tab_select(req(&p.steps.items[end - 4].requests, 0));
    CHECK(ts != nullptr && is_tab_in(ts->target, "work-2", 1));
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
    const struct lang_session_rename *r = lang_request_get_session_rename(req(&p.steps.items[0].requests, 0));
    CHECK(r != nullptr && str_eq(r->name, STR("restoring-1")));
    r = lang_request_get_session_rename(req(&p.steps.items[p.steps.len - 1].requests, 0));
    CHECK(r != nullptr && str_eq(r->name, STR("primary")) && is_session_named(r->target, "restoring-1"));
    sessions_set_plan_drop(a, &p);
    sessions_set_snap_drop(&snap);

    // With a primary in the set, the stand-in goes.
    two_sessions(&snap);
    sessions_set_plan_make(a, &snap, 1, taken_none, nullptr, &primary, STR("restoring-1"), nullptr, 1, &p);
    CHECK(lang_request_get_kill(req(&p.steps.items[p.steps.len - 1].requests, 0)) != nullptr);
    // A name the replace has is free to take.
    CHECK_EQ(p.made.len, 2);
    CHECK_STR_EQ(at(&p.made, 0), STR("primary"));
    CHECK_STR_EQ(at(&p.made, 1), STR("work"));
    sessions_set_plan_drop(a, &p);
    sessions_set_snap_drop(&snap);
}

TEST(a_reopen_brings_a_tab_back_in_its_place) {
    struct allocator *a = alloc_heap();
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    sessions_set_split(STR("7\twork\t/w\t2\t2\tname\tLAY\t1\t@m-window=1\t\t/a\t\tvim\tvim a\t\t/b\tcodex:q\tcodex\t\t1"), &f);
    CHECK(sessions_set_fields_ok(f.len, SESSIONS_SET_CLOSED_MARKS, 4));
    // The session is there, its tabs at 1 and 4: the tab goes after 1.
    const uint32_t indexes[] = {1, 4};
    struct sessions_actions l;
    sessions_actions_init(&l);
    sessions_set_reopen_requests(a, &f, indexes, 2, true, 0, true, &l);
    CHECK_EQ(l.len, 7);
    const struct lang_tab_new *t = lang_request_get_tab_new(req(&l, 0));
    CHECK(t != nullptr);
    CHECK(t->after && !t->detached && t->keep_shell_on_failure);
    // The first pane wasn't native; the second was, and comes back so.
    CHECK(!t->native);
    CHECK(is_tab_in(t->target, "work", 1));
    CHECK(lang_request_get_option_set(req(&l, 1)) != nullptr);
    const struct lang_pane_split *sp = lang_request_get_pane_split(req(&l, 2));
    CHECK(sp != nullptr);
    CHECK(sp->native);
    const char *const codex[] = {"--no-daemon", "resume", "q"};
    argv_tail_is(sp->program, 1, codex, 3);
    CHECK(lang_request_get_layout_select(req(&l, 3)) != nullptr);
    // Not automatically named: renamed.
    const struct lang_tab_rename *tr = lang_request_get_tab_rename(req(&l, 4));
    CHECK(tr != nullptr && str_eq(tr->name, STR("name")));
    CHECK_EQ(l.items[5].kind, SESSIONS_ACTION_HANDLER);
    CHECK(str_eq(str_from(l.items[5].handler), STR(SESSIONS_SET_REOPEN_SELECT)));
    CHECK(lang_request_get_client_switch(req(&l, 6)) != nullptr);
    sessions_actions_drop(a, &l);

    // The session has gone: it is made again, and its stand-in tab killed after.
    sessions_actions_init(&l);
    sessions_set_reopen_requests(a, &f, nullptr, 0, false, 1, false, &l);
    const struct lang_session_new *n = lang_request_get_session_new(req(&l, 0));
    CHECK(n != nullptr && n->has_name && str_eq(n->name, STR("work")));
    t = lang_request_get_tab_new(req(&l, 1));
    CHECK(t != nullptr && is_session_named(t->target, "work"));
    const struct lang_kill *k = lang_request_get_kill(req(&l, l.len - 1));
    CHECK(k != nullptr && is_tab_in(k->target, "work", 1));
    sessions_actions_drop(a, &l);
    platform_buf_list_drop(&f);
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

// A client named name attached to session s, with a terminal wide enough for a menu.
static uint32_t set_test_client(struct sessions_core *core, const char *name, uint32_t s) {
    uint32_t id = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, id);
    buf_clear(&c->name);
    buf_put(&c->name, str_from(name));
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;
    return id;
}

// ORD-114: a server that took over a running one lost nothing, so it offers the previous set to no
// client; the offer the old build was showing comes back on the client it was on.
TEST(an_upgraded_server_offers_only_the_offer_it_carried) {
    struct allocator *a = alloc_heap();
    struct buf folder;
    buf_init(&folder, a);
    set_test_dir("s17-carried", &folder);
    struct sessions_core *core = world_core();
    buf_clear(&core->server->socket_path);
    buf_put(&core->server->socket_path, STR("carried"));
    struct sessions_place g = {SESSIONS_PLACE_GLOBAL_SESSION, 0};
    sessions_options_set_string(core, g, STR("@session-set-dir"), false, buf_str(&folder));
    sessions_options_set_string(core, g, STR("@session-set-signin"), false, STR("9999999999"));
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 1, 1, "w", 1, 1);
    uint32_t ca = set_test_client(core, "client-1", s);
    uint32_t cb = set_test_client(core, "client-2", s);
    struct buf live;
    buf_init(&live, a);
    buf_format(&live, "%.*s/live", (int)folder.len, folder.ptr);
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&live), &err) == status_ok);
    struct buf previous;
    buf_init(&previous, a);
    buf_format(&previous, "%.*s/carried-previous.set", (int)live.len, live.ptr);
    CHECK(platform_file_write(buf_str(&previous), STR(SET_V2), &err) == status_ok);
    struct sessions_set_state *st = &core->restore->set;

    // Handed over with no offer open: a client attaching is offered nothing.
    sessions_restore_set_upgraded(core, nullptr);
    sessions_restore_set_offer_try(core);
    CHECK(!st->has_offer_client);
    CHECK(sessions_core_client(core, ca)->overlay == nullptr);
    CHECK(sessions_core_client(core, cb)->overlay == nullptr);

    // Handed over while the offer was open on client-2: it comes back there, and only there.
    str two = STR("client-2");
    sessions_restore_set_upgraded(core, &two);
    sessions_restore_set_offer_try(core);
    CHECK(st->has_offer_client);
    CHECK_EQ(st->offer_client, cb);
    CHECK(!st->has_offer_carried);
    CHECK(sessions_core_client(core, ca)->overlay == nullptr);
    CHECK(sessions_core_client(core, cb)->overlay != nullptr);

    // It is carried again by the next hand-over.
    str carried;
    CHECK(sessions_restore_set_offer_carry(core, &carried));
    CHECK_STR_EQ(carried, two);
    CHECK(platform_file_exists(buf_str(&previous)));

    // A carried offer whose client has gone is dropped.
    st->has_offer_client = false;
    str nine = STR("client-9");
    sessions_restore_set_upgraded(core, &nine);
    sessions_restore_set_offer_try(core);
    CHECK(!st->has_offer_carried);
    CHECK(!st->has_offer_client);

    sessions_core_drop(core);
    (void)platform_dir_remove_all(buf_str(&folder), &err);
    buf_drop(&previous);
    buf_drop(&live);
    buf_drop(&folder);
}
