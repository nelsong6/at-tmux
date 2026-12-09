// The pane, tab, layout and bar commands (commands/s7a_run_tests.rs, mod.rs's registration test and
// the unit tests of commands/tab.rs, layout.rs and pane.rs): each command run by its entry, as the
// queue runs it, on a test world with no programs, its output and the core's state checked against
// the C's.
#include <ammon_test.h>

#include "command_world.h"
#include "sessions/commands.h"
#include "sessions/grid.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/screen.h"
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

// --- The pane commands ---------------------------------------------------------------------------------

static struct lang_target *pane_target(uint32_t p) {
    struct allocator *a = alloc_heap();
    struct lang_target *target = lang_new(a, &lang_target_desc);
    struct lang_pane_id *id = lang_new(a, &lang_pane_id_desc);
    id->id = p;
    lang_target_set_pane(target, id);
    return target;
}

TEST(pane_swap_down_trades_with_the_next_pane) {
    struct sessions_core *core = s7a_world();
    struct lang_request *r = new_request();
    struct lang_pane_swap *m = lang_new(alloc_heap(), &lang_pane_swap_desc);
    m->detached = true;
    m->down = true;
    m->target = pane_target(1);
    lang_request_set_pane_swap(r, m);
    CHECK(run_only(core, &sessions_cmd_pane_swap, r) == SESSIONS_CMD_NORMAL);
    CHECK(panes_are(core, 1, 2, 1, 3));
    CHECK_EQ(sessions_core_pane(core, 1)->xoff, 27);
    CHECK_EQ(sessions_core_pane(core, 2)->xoff, 0);
    // -d: the active pane's place is taken by the other, which becomes active.
    const struct sessions_tab *w = sessions_core_tab(core, 1);
    CHECK(w->has_active);
    CHECK_EQ(w->active, 2);
    sessions_core_drop(core);
}

TEST(pane_capture_puts_the_screen_in_a_buffer) {
    struct sessions_core *core = s7a_world();
    struct allocator *a = alloc_heap();
    struct sessions_pane *wp = sessions_core_pane(core, 1);
    sessions_screen_drop(&wp->base);
    sessions_screen_init(&wp->base, wp->a, 10, 2, 0);
    sessions_grid_set_cells(&wp->base.grid, 0, 0, &sessions_grid_default_cell, STR("hello   "));

    struct lang_request *r = new_request();
    struct lang_pane_capture *m = lang_new(a, &lang_pane_capture_desc);
    m->target = pane_target(1);
    m->has_buffer = true;
    m->buffer = lang_str_copy(a, STR("cap"));
    lang_request_set_pane_capture(r, m);
    CHECK(run_only(core, &sessions_cmd_pane_capture, r) == SESSIONS_CMD_NORMAL);
    // Each line trimmed, ending in a newline.
    const struct sessions_paste_buffer *pb = sessions_paste_get(core->buffers, STR("cap"));
    CHECK(pb != nullptr);
    if (pb != nullptr) {
        CHECK_STR_EQ(buf_str(&pb->data), STR("hello\n\n"));
    }

    r = new_request();
    m = lang_new(a, &lang_pane_capture_desc);
    m->target = pane_target(1);
    m->alternate = true;
    lang_request_set_pane_capture(r, m);
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_pane_capture, r, &result);
    CHECK(result == SESSIONS_CMD_ERROR);
    const char *const want[] = {"error: no alternate screen"};
    CHECK(out_is(item, want, 1));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(pane_join_refuses_the_same_pane) {
    struct sessions_core *core = s7a_world();
    struct lang_request *r = new_request();
    struct lang_pane_join *m = lang_new(alloc_heap(), &lang_pane_join_desc);
    m->source = pane_target(1);
    m->target = pane_target(1);
    lang_request_set_pane_join(r, m);
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_pane_join, r, &result);
    CHECK(result == SESSIONS_CMD_ERROR);
    const char *const want[] = {"error: source and target panes must be different"};
    CHECK(out_is(item, want, 1));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(pane_select_marks_and_clears_the_mark) {
    struct sessions_core *core = s7a_world();
    sessions_server_set_marked(core, 1, 1, 1);
    uint32_t marked;
    CHECK(sessions_server_marked_pane(core, &marked));
    struct lang_request *r = new_request();
    struct lang_pane_select *m = lang_new(alloc_heap(), &lang_pane_select_desc);
    m->target = pane_target(1);
    m->clear_mark = true;
    lang_request_set_pane_select(r, m);
    CHECK(run_only(core, &sessions_cmd_pane_select, r) == SESSIONS_CMD_NORMAL);
    CHECK(!sessions_server_marked_pane(core, &marked));
    sessions_core_drop(core);
}

static struct lang_request *input_request(uint32_t p, bool disable) {
    struct lang_request *r = new_request();
    struct lang_pane_select *m = lang_new(alloc_heap(), &lang_pane_select_desc);
    m->target = pane_target(p);
    m->disable_input = disable;
    m->enable_input = !disable;
    lang_request_set_pane_select(r, m);
    return r;
}

TEST(pane_select_disables_and_enables_input) {
    struct sessions_core *core = s7a_world();
    (void)run_only(core, &sessions_cmd_pane_select, input_request(2, true));
    CHECK((sessions_core_pane(core, 2)->flags & SESSIONS_PANE_INPUTOFF) != 0);
    (void)run_only(core, &sessions_cmd_pane_select, input_request(2, false));
    CHECK((sessions_core_pane(core, 2)->flags & SESSIONS_PANE_INPUTOFF) == 0);
    sessions_core_drop(core);
}

static struct lang_request *last_request(uint32_t t) {
    struct lang_request *r = new_request();
    struct lang_pane_last *m = lang_new(alloc_heap(), &lang_pane_last_desc);
    m->target = tab_target(t);
    lang_request_set_pane_last(r, m);
    return r;
}

TEST(pane_last_with_two_panes_and_no_history_takes_the_other) {
    struct sessions_core *core = s7a_world();
    world_tab(core, 1, 3, 3, "pair", 7, 2);
    CHECK(run_only(core, &sessions_cmd_pane_last, last_request(3)) == SESSIONS_CMD_NORMAL);
    const struct sessions_tab *w = sessions_core_tab(core, 3);
    CHECK(w->has_active);
    CHECK_EQ(w->active, 8);
    // With three and no history there is none.
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, &sessions_cmd_pane_last, last_request(1), &result);
    const char *const want[] = {"error: no last pane"};
    CHECK(out_is(item, want, 1));
    sessions_item_free(item);
    sessions_core_drop(core);
}

static void range_is(const struct sessions_capture_lines *l, uint32_t top, uint32_t bottom) {
    uint32_t t;
    uint32_t b;
    sessions_capture_range(l, 100, 24, &t, &b);
    CHECK_EQ(t, top);
    CHECK_EQ(b, bottom);
}

TEST(capture_range_is_capture_panes) {
    // No -S/-E: the visible screen.
    range_is(&(struct sessions_capture_lines){0}, 100, 123);
    range_is(&(struct sessions_capture_lines){.has_start = true, .start = -10, .has_end = true, .end = 5}, 90, 105);
    // Further back than the history is its start; past the screen its end.
    range_is(&(struct sessions_capture_lines){.has_start = true, .start = -1000, .has_end = true, .end = 1000}, 0,
             123);
    // -S - and -E -, and a range given backwards.
    range_is(&(struct sessions_capture_lines){.start_all = true, .end_all = true}, 0, 123);
    range_is(&(struct sessions_capture_lines){.has_start = true, .start = 5, .has_end = true, .end = -5}, 95, 105);
}

static void pending_is(str in, bool escape, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_capture_pending(in, escape, &out);
    CHECK_STR_EQ(buf_str(&out), want);
    buf_drop(&out);
}

TEST(pending_bytes_escape_as_octal) {
    pending_is(STR(""), true, STR(""));
    pending_is(STR("a\x1b[1m\\"), false, STR("a\x1b[1m\\"));
    pending_is(STR("a\x1b[\\\xe9"), true, STR("a\\033[\\134\\351"));
}

TEST(display_keys_pick_digits_and_letters) {
    uint32_t index;
    CHECK(sessions_display_key_index('0', &index));
    CHECK_EQ(index, 0);
    CHECK(sessions_display_key_index('9', &index));
    CHECK_EQ(index, 9);
    CHECK(sessions_display_key_index('a', &index));
    CHECK_EQ(index, 10);
    CHECK(sessions_display_key_index('z', &index));
    CHECK_EQ(index, 35);
    CHECK(!sessions_display_key_index('A', &index));
    // A modifier (Meta, the platform's bit) takes the key away.
    CHECK(!sessions_display_key_index(PLATFORM_KEYC_META | 'a', &index));
}

static bool pane_numbers_eight(uint32_t digit, uint32_t row, uint32_t col) {
    (void)digit;
    (void)row;
    (void)col;
    return true;
}

static bool number_is(const struct sessions_pane_number *n, bool block, uint32_t x, uint32_t y, const char *text) {
    return n->block == block && n->x == x && n->y == y && str_eq((str){n->text, n->len}, str_from(text));
}

TEST(pane_numbers_lay_out_as_the_c_draws_them) {
    struct allocator *a = alloc_heap();
    struct sessions_pane_view view = {.sx = 80, .sy = 24, .statuslines = 1};
    struct sessions_pane_numbers ops = {0};
    // A small pane: the number and its letter in text at the middle.
    sessions_pane_number_cells(a, 12, 0, 0, 8, 4, &view, pane_numbers_eight, &ops);
    CHECK(ops.len == 1 && number_is(&ops.items[0], false, 4 - 4 / 2, 2, "12 c"));
    sessions_pane_numbers_drop(a, &ops);
    // Too narrow even for the number.
    sessions_pane_number_cells(a, 123, 0, 0, 2, 4, &view, pane_numbers_eight, &ops);
    CHECK_EQ(ops.len, 0);
    sessions_pane_numbers_drop(a, &ops);
    // A big pane: 5x5 blocks per digit, the size top right, no letter for pane 3.
    sessions_pane_number_cells(a, 3, 0, 0, 40, 12, &view, pane_numbers_eight, &ops);
    size_t blocks = 0;
    for (size_t i = 0; i < ops.len; i++) {
        blocks += ops.items[i].block ? 1 : 0;
    }
    CHECK_EQ(blocks, 25);
    CHECK(ops.len != 0 && number_is(&ops.items[ops.len - 1], false, 40 - 5, 0, "40x12"));
    sessions_pane_numbers_drop(a, &ops);
    // A status line on top moves it down; a pane out of view draws nothing. The C counts the space
    // before a letter even with none: "1 " starts a cell left.
    struct sessions_pane_view top = view;
    top.statustop = true;
    sessions_pane_number_cells(a, 1, 0, 0, 8, 4, &top, pane_numbers_eight, &ops);
    CHECK(ops.len == 1 && number_is(&ops.items[0], false, 3, 3, "1 "));
    sessions_pane_numbers_drop(a, &ops);
    sessions_pane_number_cells(a, 1, 100, 0, 8, 4, &view, pane_numbers_eight, &ops);
    CHECK_EQ(ops.len, 0);
    sessions_pane_numbers_drop(a, &ops);
}

static void part_is(uint32_t off, uint32_t size, uint32_t view_off, uint32_t view_size, uint32_t want_o,
                    uint32_t want_n) {
    uint32_t o = 0;
    uint32_t n = 0;
    CHECK(sessions_visible_part(off, size, view_off, view_size, &o, &n));
    CHECK_EQ(o, want_o);
    CHECK_EQ(n, want_n);
}

TEST(visible_parts_clip_to_the_view) {
    part_is(10, 5, 0, 80, 10, 5);
    part_is(0, 100, 10, 80, 0, 80);
    part_is(5, 20, 10, 80, 0, 15);
    part_is(85, 20, 10, 80, 75, 5);
    uint32_t o;
    uint32_t n;
    CHECK(!sessions_visible_part(90, 5, 10, 80, &o, &n));
}

TEST(adopted_screens_end_lines_in_cr_lf) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_adopt_screen_bytes(STR("a\nb\n"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("a\r\nb\r\n"));
    buf_drop(&out);
}

TEST(templates_name_select_or_a_handler) {
    str name;
    CHECK(!sessions_display_handler(STR(""), &name));
    CHECK(!sessions_display_handler(STR("pane select -t %%"), &name));
    CHECK(sessions_display_handler(STR("handler swap-with"), &name));
    CHECK_STR_EQ(name, STR("swap-with"));
}

// Whether s7a registers a language command: every pane, tab, layout and bar command but `tab find`
// and `tab set-status`, and session close and copy-name.
static bool s7a_wants(str name) {
    if (str_eq(name, STR("tab find")) || str_eq(name, STR("tab set-status"))) {
        return false;
    }
    if (str_eq(name, STR("session close")) || str_eq(name, STR("session copy-name"))) {
        return true;
    }
    return str_starts_with(name, STR("pane ")) || str_starts_with(name, STR("tab ")) ||
           str_starts_with(name, STR("layout ")) || str_starts_with(name, STR("bar "));
}

TEST(s7a_registers_the_languages_pane_tab_layout_and_bar_commands) {
    struct allocator *a = alloc_heap();
    struct sessions_registry r;
    sessions_registry_init(&r, a);
    struct error err;
    CHECK(sessions_commands_register_s7a(&r, &err) == status_ok);
    size_t wanted = 0;
    struct buf have;
    buf_init(&have, a);
    for (size_t i = 0; i < lang_command_count; i++) {
        str name = str_from(lang_commands[i].name);
        if (!s7a_wants(name)) {
            continue;
        }
        wanted++;
        bool found = false;
        for (size_t k = 0; k < r.commands.len && !found; k++) {
            const struct sessions_command_entry *e = r.commands.items[k];
            buf_clear(&have);
            buf_format(&have, "%s %s", e->noun, e->verb);
            if (str_eq(buf_str(&have), name)) {
                found = true;
                // Each with the language's usage.
                CHECK_STR_EQ(str_from(e->usage), str_from(lang_commands[i].usage));
            }
        }
        CHECK(found);
    }
    buf_drop(&have);
    CHECK_EQ(r.commands.len, wanted);
    sessions_registry_drop(&r);
}
