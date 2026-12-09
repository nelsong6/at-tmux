// The pane, tab, layout and bar commands (commands/s7a_run_tests.rs and the unit tests of
// commands/tab.rs, layout.rs and pane.rs): each command run by its entry, as the queue runs it, on
// a test world with no programs, its output and the core's state checked against the C's.
#include <ammon_test.h>

#include "command_world.h"
#include "sessions/commands.h"
#include "sessions/server.h"

// One session "one" ($1) with tab @1 at index 1 (%1 %2 %3, 26 wide at 0, 27 and 54) and tab @2
// at 2 (%4); the current tab is 2.
static struct sessions_core *s7a_world(void) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "one", 0);
    world_tab(core, s, 1, 1, "first", 1, 3);
    world_tab(core, s, 2, 2, "second", 4, 1);
    const uint32_t xoff[3] = {0, 27, 54};
    for (uint32_t p = 1; p <= 3; p++) {
        struct sessions_pane *wp = sessions_core_pane(core, p);
        wp->xoff = xoff[p - 1];
        wp->sx = 26;
    }
    return core;
}

static struct lang_target *tab_target(uint32_t t) {
    struct allocator *a = alloc_heap();
    struct lang_target *target = lang_new(a, &lang_target_desc);
    struct lang_tab_id *id = lang_new(a, &lang_tab_id_desc);
    id->id = t;
    lang_target_set_tab(target, id);
    return target;
}

static struct lang_target *session_target(uint32_t s) {
    struct allocator *a = alloc_heap();
    struct lang_target *target = lang_new(a, &lang_target_desc);
    struct lang_session_id *id = lang_new(a, &lang_session_id_desc);
    id->id = s;
    lang_target_set_session(target, id);
    return target;
}

static struct lang_request *new_request(void) {
    return lang_new(alloc_heap(), &lang_request_desc);
}

// Runs a request (taken) by its entry, as cmdq_fire_command calls exec; the item, with what it
// gave, freed by the caller.
static struct sessions_item *run(struct sessions_core *core, const struct sessions_command_entry *entry,
                                 struct lang_request *request, enum sessions_cmd_result *result) {
    struct sessions_item *item = sessions_item_with_entry(core, entry, request);
    *result = entry->exec(core, item);
    return item;
}

// Runs a request and frees its item; its result.
static enum sessions_cmd_result run_only(struct sessions_core *core, const struct sessions_command_entry *entry,
                                         struct lang_request *request) {
    enum sessions_cmd_result result;
    sessions_item_free(run(core, entry, request, &result));
    return result;
}

// Whether the item gave exactly these lines (an error as "error: ...").
static bool out_is(const struct sessions_item *item, const char *const *want, size_t count) {
    if (item->nout != count) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        const struct sessions_out *o = &item->out[i];
        str text = buf_str(&o->text);
        str w = str_from(want[i]);
        switch (o->kind) {
        case SESSIONS_OUT_PRINT:
            if (!str_eq(text, w)) {
                return false;
            }
            break;
        case SESSIONS_OUT_ERROR:
            if (!str_starts_with(w, STR("error: ")) || !str_eq(text, str_slice(w, 7, w.len - 7))) {
                return false;
            }
            break;
        case SESSIONS_OUT_NOT_FOUND:
        case SESSIONS_OUT_ANSWER:
            return false;
        }
    }
    return true;
}

static int64_t number(const struct sessions_core *core, struct sessions_place place, const char *name) {
    return sessions_options_get_number(core, place, str_from(name));
}

static bool panes_are(const struct sessions_core *core, uint32_t t, uint32_t a, uint32_t b, uint32_t c) {
    const struct sessions_tab *w = sessions_core_tab(core, t);
    return w->panes.len == 3 && w->panes.items[0] == a && w->panes.items[1] == b && w->panes.items[2] == c;
}

static bool xoffs_are_in_order(const struct sessions_core *core, uint32_t t) {
    const struct sessions_tab *w = sessions_core_tab(core, t);
    const uint32_t want[3] = {0, 27, 54};
    for (size_t i = 0; i < 3; i++) {
        if (sessions_core_pane(core, w->panes.items[i])->xoff != want[i]) {
            return false;
        }
    }
    return true;
}

static uint32_t current_of(const struct sessions_core *core, uint32_t s) {
    const struct sessions_session *ss = sessions_core_session(core, s);
    return ss->has_current ? ss->current : UINT32_MAX;
}

TEST(tab_rename_names_it_and_stops_automatic_rename) {
    struct sessions_core *core = s7a_world();
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_tab_rename *m = lang_new(a, &lang_tab_rename_desc);
    m->target = tab_target(1);
    m->name = lang_str_copy(a, STR("work"));
    lang_request_set_tab_rename(r, m);
    CHECK(run_only(core, &sessions_cmd_tab_rename, r) == SESSIONS_CMD_NORMAL);
    CHECK_STR_EQ(buf_str(&sessions_core_tab(core, 1)->name), STR("work"));
    struct sessions_place place = {.kind = SESSIONS_PLACE_TAB, .id = 1};
    CHECK_EQ(number(core, place, "automatic-rename"), 0);
    sessions_core_drop(core);
}

static struct lang_request *swap_request(uint32_t source, uint32_t target) {
    struct lang_request *r = new_request();
    struct lang_tab_swap *m = lang_new(alloc_heap(), &lang_tab_swap_desc);
    m->source = tab_target(source);
    m->target = tab_target(target);
    lang_request_set_tab_swap(r, m);
    return r;
}

TEST(tab_swap_trades_winlinks_and_the_mark_follows_its_pane) {
    struct sessions_core *core = s7a_world();
    uint32_t two = world_session(core, 2, "two", 0);
    world_tab(core, two, 5, 3, "third", 5, 1);
    sessions_server_set_marked(core, 1, 1, 1);
    CHECK(run_only(core, &sessions_cmd_tab_swap, swap_request(1, 3)) == SESSIONS_CMD_NORMAL);
    CHECK_EQ(sessions_session_winlink(sessions_core_session(core, 1), 1)->tab, 3);
    CHECK_EQ(sessions_session_winlink(sessions_core_session(core, two), 5)->tab, 1);
    const struct sessions_tab *w1 = sessions_core_tab(core, 1);
    CHECK(w1->nwinlinks == 1 && w1->winlinks[0].session == two && w1->winlinks[0].idx == 5);
    const struct sessions_tab *w3 = sessions_core_tab(core, 3);
    CHECK(w3->nwinlinks == 1 && w3->winlinks[0].session == 1 && w3->winlinks[0].idx == 1);
    const struct sessions_server_state *sv = core->server;
    CHECK(sv->has_marked);
    CHECK(sv->marked.session == two && sv->marked.index == 5 && sv->marked.pane == 1);
    sessions_core_drop(core);
}

TEST(tab_swap_with_itself_changes_nothing) {
    struct sessions_core *core = s7a_world();
    CHECK(run_only(core, &sessions_cmd_tab_swap, swap_request(1, 1)) == SESSIONS_CMD_NORMAL);
    CHECK_EQ(sessions_session_winlink(sessions_core_session(core, 1), 1)->tab, 1);
    sessions_core_drop(core);
}

static struct lang_request *rotate_request(bool down) {
    struct lang_request *r = new_request();
    struct lang_tab_rotate *m = lang_new(alloc_heap(), &lang_tab_rotate_desc);
    m->down = down;
    m->up = !down;
    m->target = tab_target(1);
    lang_request_set_tab_rotate(r, m);
    return r;
}

TEST(tab_rotate_moves_each_pane_to_the_next_place) {
    struct sessions_core *core = s7a_world();
    CHECK(run_only(core, &sessions_cmd_tab_rotate, rotate_request(true)) == SESSIONS_CMD_NORMAL);
    // Down: the last pane first, each taking the next one's place.
    CHECK(panes_are(core, 1, 3, 1, 2));
    CHECK(xoffs_are_in_order(core, 1));
    // The active pane is the one before the old active (%1) in the new order: %3.
    CHECK_EQ(sessions_core_tab(core, 1)->active, 3);

    (void)run_only(core, &sessions_cmd_tab_rotate, rotate_request(false));
    CHECK(panes_are(core, 1, 1, 2, 3));
    // Up: the one after the old active (%3), none, so the first: %1.
    CHECK_EQ(sessions_core_tab(core, 1)->active, 1);
    CHECK(xoffs_are_in_order(core, 1));
    sessions_core_drop(core);
}

TEST(tab_next_previous_and_last_move_the_current_tab) {
    struct sessions_core *core = s7a_world();
    struct allocator *a = alloc_heap();
    // The current tab is the last made (2); next wraps to 1.
    struct lang_request *r = new_request();
    struct lang_tab_next *next = lang_new(a, &lang_tab_next_desc);
    next->target = session_target(1);
    lang_request_set_tab_next(r, next);
    CHECK(run_only(core, &sessions_cmd_tab_next, r) == SESSIONS_CMD_NORMAL);
    CHECK_EQ(current_of(core, 1), 1);

    r = new_request();
    struct lang_tab_previous *previous = lang_new(a, &lang_tab_previous_desc);
    previous->target = session_target(1);
    lang_request_set_tab_previous(r, previous);
    (void)run_only(core, &sessions_cmd_tab_previous, r);
    CHECK_EQ(current_of(core, 1), 2);

    r = new_request();
    struct lang_tab_last *last = lang_new(a, &lang_tab_last_desc);
    last->target = session_target(1);
    lang_request_set_tab_last(r, last);
    (void)run_only(core, &sessions_cmd_tab_last, r);
    CHECK_EQ(current_of(core, 1), 1);
    sessions_core_drop(core);
}

static struct lang_request *select_existing_request(void) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_tab_new *m = lang_new(a, &lang_tab_new_desc);
    m->target = session_target(1);
    m->has_name = true;
    m->name = lang_str_copy(a, STR("first"));
    m->select_existing = true;
    lang_request_set_tab_new(r, m);
    return r;
}

TEST(tab_new_dash_s_selects_the_one_tab_of_that_name) {
    struct sessions_core *core = s7a_world();
    CHECK(run_only(core, &sessions_cmd_tab_new, select_existing_request()) == SESSIONS_CMD_NORMAL);
    CHECK_EQ(current_of(core, 1), 1);

    world_tab(core, 1, 3, 3, "first", 5, 1);
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_tab_new, select_existing_request(), &result);
    CHECK(result == SESSIONS_CMD_ERROR);
    CHECK(out_is(item, (const char *const[]){"error: multiple windows named first"}, 1));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(tab_new_refuses_a_bad_app_name_and_option) {
    struct sessions_core *core = s7a_world();
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_tab_new *m = lang_new(a, &lang_tab_new_desc);
    m->target = session_target(1);
    m->has_app = true;
    m->app = lang_str_copy(a, STR("a.b"));
    lang_request_set_tab_new(r, m);
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_tab_new, r, &result);
    CHECK(out_is(item, (const char *const[]){"error: bad app name: a.b"}, 1));
    sessions_item_free(item);

    r = new_request();
    m = lang_new(a, &lang_tab_new_desc);
    m->target = session_target(1);
    lang_pairs_set(a, &m->options, STR("status"), STR("on"));
    lang_request_set_tab_new(r, m);
    item = run(core, &sessions_cmd_tab_new, r, &result);
    CHECK(out_is(item, (const char *const[]){"error: not a window option: status"}, 1));
    sessions_item_free(item);
    sessions_core_drop(core);
}

static struct lang_request *bar_toggle_request(void) {
    struct lang_request *r = new_request();
    struct lang_bar_toggle *m = lang_new(alloc_heap(), &lang_bar_toggle_desc);
    m->target = session_target(1);
    lang_request_set_bar_toggle(r, m);
    return r;
}

TEST(bar_toggle_turns_the_status_line_off_and_on) {
    struct sessions_core *core = s7a_world();
    struct sessions_place place = {.kind = SESSIONS_PLACE_SESSION, .id = 1};
    sessions_core_session(core, 1)->statuslines = 1;
    (void)run_only(core, &sessions_cmd_bar_toggle, bar_toggle_request());
    CHECK_EQ(number(core, place, "status"), 0);
    sessions_core_session(core, 1)->statuslines = 0;
    (void)run_only(core, &sessions_cmd_bar_toggle, bar_toggle_request());
    CHECK_EQ(number(core, place, "status"), 1);
    CHECK_EQ(number(core, place, "status-tab-bar"), 1);
    sessions_core_drop(core);
}

TEST(lists_print_a_line_per_object) {
    struct sessions_core *core = s7a_world();
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_list *m = lang_new(a, &lang_list_desc);
    m->kind = lang_list_tabs;
    m->target = session_target(1);
    m->has_format = true;
    m->format = lang_str_copy(a, STR("#{tab_index}:#{tab_name}:#{line}"));
    lang_request_set_list(r, m);
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_tab_list, r, &result);
    CHECK(result == SESSIONS_CMD_NORMAL);
    CHECK(out_is(item, (const char *const[]){"1:first:2", "2:second:2"}, 2));
    sessions_item_free(item);

    r = new_request();
    m = lang_new(a, &lang_list_desc);
    m->kind = lang_list_panes;
    m->target = tab_target(1);
    m->has_format = true;
    m->format = lang_str_copy(a, STR("#{pane_id}"));
    // -r reverses a sort; with no -O there is none (SORT_END), as in the C.
    m->order = lang_str_copy(a, STR("index"));
    m->reverse = true;
    lang_request_set_list(r, m);
    item = run(core, &sessions_cmd_pane_list, r, &result);
    CHECK(out_is(item, (const char *const[]){"%3", "%2", "%1"}, 3));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(program_names_drop_the_path_and_exe) {
    CHECK_STR_EQ(sessions_tab_program_name(STR("/usr/bin/fzt")), STR("fzt"));
    CHECK_STR_EQ(sessions_tab_program_name(STR("fzt")), STR("fzt"));
#ifdef _WIN32
    CHECK_STR_EQ(sessions_tab_program_name(STR("C:\\Program Files\\x\\Fzt.EXE")), STR("Fzt"));
    CHECK_STR_EQ(sessions_tab_program_name(STR(".exe")), STR(".exe"));
#else
    CHECK_STR_EQ(sessions_tab_program_name(STR("a\\b.exe")), STR("a\\b.exe"));
#endif
}

static bool sets_are(const struct sessions_bar_set *set, size_t n, const char *const *names, const int64_t *values,
                     size_t count) {
    if (n != count) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!str_eq(str_from(set[i].name), str_from(names[i])) || set[i].value != values[i]) {
            return false;
        }
    }
    return true;
}

TEST(toggles_set_what_the_c_sets) {
    struct sessions_bar_set set[3];
    // Both bars: off with a status line, on (with both bars) without.
    size_t n = sessions_bar_toggle(SESSIONS_BAR_BOTH, 1, 1, 1, 1, set);
    CHECK(sets_are(set, n, (const char *const[]){"status"}, (const int64_t[]){0}, 1));
    n = sessions_bar_toggle(SESSIONS_BAR_BOTH, 0, 0, 0, 1, set);
    CHECK(sets_are(set, n, (const char *const[]){"status", "status-tab-bar", "status-session-bar"},
                   (const int64_t[]){1, 1, 1}, 3));
    // The tab bar shown hides; hidden shows.
    n = sessions_bar_toggle(SESSIONS_BAR_TAB, 2, 1, 1, 1, set);
    CHECK(sets_are(set, n, (const char *const[]){"status-tab-bar", "status"}, (const int64_t[]){0, 1}, 2));
    n = sessions_bar_toggle(SESSIONS_BAR_TAB, 1, 1, 0, 1, set);
    CHECK(sets_are(set, n, (const char *const[]){"status-tab-bar", "status"}, (const int64_t[]){1, 1}, 2));
    // With the status line off, the bar alone comes on: the other goes off first.
    n = sessions_bar_toggle(SESSIONS_BAR_SESSION, 0, 0, 1, 1, set);
    CHECK(sets_are(set, n, (const char *const[]){"status-tab-bar", "status-session-bar", "status"},
                   (const int64_t[]){0, 1, 1}, 3));
}

// The percentage's value, or its error's text in why.
static bool percentage(const char *s, int64_t min, int64_t max, int64_t curval, int64_t *out, struct buf *why) {
    struct error err;
    buf_clear(why);
    if (sessions_string_percentage(str_from(s), min, max, curval, out, &err) != status_ok) {
        buf_put(why, error_text(&err));
        return false;
    }
    return true;
}

TEST(percentage_reads_cells_and_percent_as_args_string_percentage) {
    struct buf why;
    buf_init(&why, alloc_heap());
    int64_t n;
    CHECK(percentage("10", 0, 100, 50, &n, &why) && n == 10);
    CHECK(percentage("50%", 0, 1000, 80, &n, &why) && n == 40);
    CHECK(!percentage("", 0, 10, 10, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("empty"));
    CHECK(!percentage("101%", 0, 1000, 80, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("too large"));
    CHECK(!percentage("100%", 0, 10, 80, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("too large"));
    CHECK(!percentage("0%", 1, 10, 80, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("too small"));
    CHECK(!percentage("x", 0, 10, 80, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("invalid"));
    CHECK(!percentage("11", 0, 10, 80, &n, &why));
    CHECK_STR_EQ(buf_str(&why), STR("too large"));
    buf_drop(&why);
}

TEST(a_program_keep_is_remain_on_exit) {
    struct allocator *a = alloc_heap();
    struct lang_program *program = lang_new(a, &lang_program_desc);
    lang_strs_push(a, &program->argv, STR("pwsh"));
    program->working_directory = lang_str_copy(a, STR("C:\\x"));
    program->keep = lang_keep_relaunch;
    struct sessions_command_program p;
    sessions_command_program_from(a, program, nullptr, &p);
    CHECK_EQ(p.argc, 1);
    CHECK_STR_EQ(p.argv[0], STR("pwsh"));
    CHECK(p.has_cwd);
    CHECK_STR_EQ(p.cwd, STR("C:\\x"));
    CHECK_EQ(p.noptions, 1);
    CHECK_STR_EQ(p.options[0].name, STR("remain-on-exit"));
    CHECK_STR_EQ(p.options[0].value, STR("relaunch"));
    sessions_command_program_drop(a, &p);
    lang_free(a, &lang_program_desc, program);
}
