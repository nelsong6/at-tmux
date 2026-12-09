// The model (objects/tests_model.rs): sessions, winlinks, groups, tabs, layouts, paste buffers, the
// environment's changes and a pane's pipe on a real core with the option table's defaults, no
// clients.
#include <ammon_test.h>

#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/job.h"
#include "sessions/layout.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/tab.h"

// A core with the option table's defaults (fill_globals), less the command options whose default
// text needs the command parser (chunk 6); nothing here reads them.
static struct sessions_core *core_filled(void) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    for (size_t i = 0; i < sessions_options_table_count(c); i++) {
        const struct sessions_option_entry *e = sessions_options_table_at(c, i);
        if (e->kind == SESSIONS_OPTION_COMMAND && e->default_str != nullptr && e->default_str[0] != '\0') {
            continue;
        }
        if ((e->scope & SESSIONS_SCOPE_SERVER) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, e);
        }
        if ((e->scope & SESSIONS_SCOPE_SESSION) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, e);
        }
        if ((e->scope & SESSIONS_SCOPE_TAB) != 0) {
            sessions_options_default(c, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, e);
        }
    }
    return c;
}

static uint32_t new_session(struct sessions_core *c, const char *name) {
    str n = str_from(name);
    return sessions_session_create(c, nullptr, &n, STR("/"), nullptr, nullptr, nullptr);
}

static uint32_t new_tab(struct sessions_core *c) {
    return sessions_tab_create(c, 80, 24, 0, 0);
}

static uint32_t attach(struct sessions_core *c, uint32_t s, uint32_t t, int32_t idx) {
    uint32_t out = 0;
    struct error err;
    if (sessions_session_attach(c, s, t, idx, &out, &err) != status_ok) {
        fault("attach: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
    return out;
}

// The session's tab indexes are want.
static bool indexes_are(const struct sessions_core *c, uint32_t s, const uint32_t *want, size_t n) {
    const struct sessions_session *ss = sessions_core_session(c, s);
    if (sessions_map_count(&ss->tabs) != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const struct sessions_winlink *wl = sessions_map_at(&ss->tabs, i);
        if (wl->idx != want[i]) {
            return false;
        }
    }
    return true;
}

static bool list_is(const struct sessions_id_list *l, const uint32_t *want, size_t n) {
    if (l->len != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (l->items[i] != want[i]) {
            return false;
        }
    }
    return true;
}

static struct sessions_session *session(const struct sessions_core *c, uint32_t s) {
    return sessions_core_session(c, s);
}

static struct sessions_winlink *winlink(const struct sessions_core *c, uint32_t s, uint32_t idx) {
    return sessions_session_winlink(sessions_core_session(c, s), idx);
}

TEST(sessions_are_numbered_and_named) {
    struct sessions_core *c = core_filled();
    uint32_t a = sessions_session_create(c, nullptr, nullptr, STR("/"), nullptr, nullptr, nullptr);
    str work = STR("work");
    uint32_t b = sessions_session_create(c, &work, nullptr, STR("/"), nullptr, nullptr, nullptr);
    CHECK_STR_EQ(buf_str(&session(c, a)->name), STR("0"));
    CHECK_STR_EQ(buf_str(&session(c, b)->name), STR("work-1"));
    uint32_t found;
    CHECK(sessions_session_find(c, STR("work-1"), &found));
    CHECK_EQ(found, b);
    CHECK(sessions_session_find_by_id_str(c, STR("$0"), &found));
    CHECK_EQ(found, a);
    CHECK(!sessions_session_find_by_id_str(c, STR("$9"), &found));
    // The sessions row's order follows creation.
    CHECK(session(c, a)->order < session(c, b)->order);
    // A name taken by number moves the number on.
    str three = STR("3");
    uint32_t s3 = sessions_session_create(c, nullptr, &three, STR("/"), nullptr, nullptr, nullptr);
    uint32_t d = sessions_session_create(c, nullptr, nullptr, STR("/"), nullptr, nullptr, nullptr);
    CHECK_EQ(session(c, s3)->id, 2);
    // 3 was taken.
    CHECK_STR_EQ(buf_str(&session(c, d)->name), STR("4"));
    sessions_core_drop(c);
}

TEST(names_are_checked) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sessions_session_check_name(STR("a:b.c"), &b));
    CHECK_STR_EQ(buf_str(&b), STR("a_b_c"));
    buf_clear(&b);
    CHECK(!sessions_session_check_name(STR(""), &b));
    buf_drop(&b);
}

TEST(attach_takes_free_indexes_and_refuses_used_ones) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    uint32_t t1 = new_tab(c);
    uint32_t t2 = new_tab(c);
    uint32_t t3 = new_tab(c);
    CHECK_EQ(attach(c, s, t1, -1), 0);
    CHECK_EQ(attach(c, s, t2, -1), 1);
    uint32_t idx;
    struct error err;
    CHECK(sessions_session_attach(c, s, t3, 0, &idx, &err) != status_ok);
    CHECK_STR_EQ(error_text(&err), STR("index in use: 0"));
    CHECK_EQ(attach(c, s, t3, 5), 5);
    CHECK(indexes_are(c, s, (const uint32_t[]){0, 1, 5}, 3));
    const struct sessions_tab *tab1 = sessions_core_tab(c, t1);
    CHECK_EQ(tab1->references, 1);
    CHECK_EQ(tab1->nwinlinks, 1);
    CHECK_EQ(tab1->winlinks[0].session, s);
    CHECK_EQ(tab1->winlinks[0].idx, 0);
    CHECK(sessions_session_has(c, s, t2));
    CHECK(!sessions_session_is_linked(c, s, t2));
    sessions_core_drop(c);
}

TEST(current_next_previous_and_last) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    for (int i = 0; i < 3; i++) {
        attach(c, s, new_tab(c), -1);
    }
    CHECK_EQ(sessions_session_select(c, s, 0), 0);
    // Already there.
    CHECK_EQ(sessions_session_select(c, s, 0), 1);
    // No such tab.
    CHECK_EQ(sessions_session_select(c, s, 9), -1);
    CHECK_EQ(sessions_session_next(c, s, false), 0);
    CHECK(session(c, s)->has_current);
    CHECK_EQ(session(c, s)->current, 1);
    CHECK(list_is(&session(c, s)->last, (const uint32_t[]){0}, 1));
    (void)sessions_session_next(c, s, false);
    (void)sessions_session_next(c, s, false);
    // Wraps.
    CHECK_EQ(session(c, s)->current, 0);
    (void)sessions_session_previous(c, s, false);
    // Wraps back.
    CHECK_EQ(session(c, s)->current, 2);
    CHECK_EQ(sessions_session_last(c, s), 0);
    CHECK_EQ(session(c, s)->current, 0);
    // Each index is on the stack once, flagged visited.
    CHECK(list_is(&session(c, s)->last, (const uint32_t[]){2, 1}, 2));
    CHECK((winlink(c, s, 2)->flags & SESSIONS_WINLINK_VISITED) != 0);
    CHECK((winlink(c, s, 0)->flags & SESSIONS_WINLINK_VISITED) == 0);
    sessions_core_drop(c);
}

TEST(next_with_an_alert_finds_the_alerted_tab) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    for (int i = 0; i < 3; i++) {
        attach(c, s, new_tab(c), -1);
    }
    (void)sessions_session_select(c, s, 0);
    // No alerts.
    CHECK_EQ(sessions_session_next(c, s, true), -1);
    winlink(c, s, 2)->flags |= SESSIONS_WINLINK_BELL;
    CHECK_EQ(sessions_session_next(c, s, true), 0);
    CHECK_EQ(session(c, s)->current, 2);
    // Selecting it cleared the alert.
    CHECK_EQ(winlink(c, s, 2)->flags & SESSIONS_WINLINK_BELL, 0);
    sessions_core_drop(c);
}

TEST(detaching_a_tab_destroys_it_when_nothing_else_shows_it) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    uint32_t t1 = new_tab(c);
    uint32_t t2 = new_tab(c);
    attach(c, s, t1, -1);
    attach(c, s, t2, -1);
    (void)sessions_session_select(c, s, 1);
    // One tab is left.
    CHECK(!sessions_session_detach(c, s, 1));
    // Destroyed.
    CHECK(sessions_core_tab(c, t2) == nullptr);
    // Moved to the last tab.
    CHECK_EQ(session(c, s)->current, 0);
    CHECK_EQ(session(c, s)->last.len, 0);
    sessions_core_drop(c);
}

TEST(a_group_shares_its_tabs) {
    struct sessions_core *c = core_filled();
    uint32_t a = new_session(c, "a");
    uint32_t b = new_session(c, "b");
    str g = STR("g");
    sessions_session_group_new(c, g);
    sessions_session_group_add(c, g, a);
    sessions_session_group_add(c, g, b);
    sessions_session_group_add(c, g, b);
    // Added once.
    CHECK_EQ(sessions_session_group_count(c, g), 2);
    uint32_t t1 = new_tab(c);
    attach(c, a, t1, -1);
    (void)sessions_session_select(c, a, 0);
    uint32_t t2 = new_tab(c);
    attach(c, a, t2, 3);
    CHECK(indexes_are(c, b, (const uint32_t[]){0, 3}, 2));
    CHECK_EQ(session(c, b)->current, 0);
    CHECK_EQ(sessions_core_tab(c, t2)->references, 2);
    // Only within its group.
    CHECK(!sessions_session_is_linked(c, a, t2));
    // Unlinking in one unlinks in the other; the tab goes with its last winlink.
    (void)sessions_session_detach(c, a, 3);
    CHECK(indexes_are(c, b, (const uint32_t[]){0}, 1));
    CHECK(sessions_core_tab(c, t2) == nullptr);
    // Destroying a session leaves the group with one and keeps the shared tab.
    sessions_session_destroy(c, a, false, "test");
    CHECK(!sessions_session_alive(c, a));
    CHECK_EQ(sessions_session_group_count(c, g), 1);
    CHECK_EQ(sessions_core_tab(c, t1)->references, 1);
    sessions_session_destroy(c, b, false, "test");
    CHECK_EQ(sessions_map_count(&c->tabs), 0);
    // An emptied group goes.
    CHECK(!sessions_session_group_find(c, g));
    sessions_core_drop(c);
}

TEST(renumbering_keeps_order_current_and_last) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    uint32_t tabs[3];
    const int32_t at[] = {3, 7, 9};
    for (size_t i = 0; i < 3; i++) {
        tabs[i] = new_tab(c);
        attach(c, s, tabs[i], at[i]);
    }
    (void)sessions_session_select(c, s, 7);
    (void)sessions_session_select(c, s, 9);
    sessions_session_renumber_windows(c, s);
    CHECK(indexes_are(c, s, (const uint32_t[]){0, 1, 2}, 3));
    CHECK_EQ(session(c, s)->current, 2);
    CHECK_EQ(winlink(c, s, 0)->tab, tabs[0]);
    CHECK(list_is(&session(c, s)->last, (const uint32_t[]){1}, 1));
    for (size_t i = 0; i < 3; i++) {
        CHECK_EQ(sessions_core_tab(c, tabs[i])->references, 1);
        CHECK_EQ(sessions_core_tab(c, tabs[i])->nwinlinks, 1);
    }
    sessions_core_drop(c);
}

TEST(shuffle_up_makes_room) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    uint32_t tabs[3];
    for (size_t i = 0; i < 3; i++) {
        tabs[i] = new_tab(c);
        attach(c, s, tabs[i], -1);
    }
    (void)sessions_session_select(c, s, 2);
    uint32_t zero = 0;
    uint32_t out;
    CHECK(sessions_winlink_shuffle_up(c, s, &zero, false, &out));
    CHECK_EQ(out, 1);
    CHECK(indexes_are(c, s, (const uint32_t[]){0, 2, 3}, 3));
    CHECK_EQ(winlink(c, s, 3)->tab, tabs[2]);
    // The current tab moved with it.
    CHECK_EQ(session(c, s)->current, 3);
    const struct sessions_tab *t = sessions_core_tab(c, tabs[2]);
    CHECK_EQ(t->nwinlinks, 1);
    CHECK_EQ(t->winlinks[0].session, s);
    CHECK_EQ(t->winlinks[0].idx, 3);
    CHECK(sessions_winlink_shuffle_up(c, s, &zero, true, &out));
    CHECK_EQ(out, 0);
    CHECK(indexes_are(c, s, (const uint32_t[]){1, 2, 3}, 3));
    sessions_core_drop(c);
}

TEST(printable_flags_say_current_and_last) {
    struct sessions_core *c = core_filled();
    uint32_t s = new_session(c, "s");
    for (int i = 0; i < 2; i++) {
        attach(c, s, new_tab(c), -1);
    }
    (void)sessions_session_select(c, s, 0);
    (void)sessions_session_select(c, s, 1);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_tab_printable_flags(c, s, 1, false, &b);
    CHECK_STR_EQ(buf_str(&b), STR("*"));
    buf_clear(&b);
    sessions_tab_printable_flags(c, s, 0, false, &b);
    CHECK_STR_EQ(buf_str(&b), STR("-"));
    buf_clear(&b);
    winlink(c, s, 0)->flags |= SESSIONS_WINLINK_ACTIVITY;
    sessions_tab_printable_flags(c, s, 0, true, &b);
    CHECK_STR_EQ(buf_str(&b), STR("##-"));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(next_session_passes_over_hidden_ones) {
    struct sessions_core *c = core_filled();
    uint32_t a = new_session(c, "a");
    uint32_t b = new_session(c, "b");
    uint32_t cc = new_session(c, "c");
    session(c, b)->flags |= SESSIONS_SESSION_HIDDEN;
    struct sessions_sort_criteria crit = sessions_sort_criteria(SESSIONS_SORT_INDEX, false);
    uint32_t out;
    CHECK(sessions_session_next_session(c, a, &crit, &out));
    CHECK_EQ(out, cc);
    CHECK(sessions_session_next_session(c, cc, &crit, &out));
    CHECK_EQ(out, a);
    CHECK(sessions_session_previous_session(c, a, &crit, &out));
    CHECK_EQ(out, cc);
    struct sessions_sort_criteria byname = sessions_sort_criteria(SESSIONS_SORT_NAME, true);
    struct sessions_id_list sorted = sessions_sort_sessions(c, &byname);
    CHECK(list_is(&sorted, (const uint32_t[]){cc, b, a}, 3));
    sessions_id_list_drop(c->a, &sorted);
    sessions_core_drop(c);
}

// A pane known to the core but not in its tab's list, so the layout code can split and place its
// cell while fix_panes skips it.
static uint32_t loose_pane(struct sessions_core *c, uint32_t t) {
    uint32_t id = c->next.pane;
    c->next.pane = id + 1;
    struct sessions_pane *p = sessions_pane_new(c, id, t, 80, 24, 0);
    bool added;
    struct sessions_core_pane_entry *e = sessions_map_put(&c->panes, &id, &added);
    *e = (struct sessions_core_pane_entry){.id = id, .pane = p};
    return id;
}

// The tab's layout string, into b.
static str dump(struct buf *b, const struct sessions_core *c, uint32_t t) {
    buf_clear(b);
    if (!sessions_layout_dump(c, t, sessions_core_tab(c, t)->layout.root, b)) {
        fault("dump: no layout");
    }
    return buf_str(b);
}

// Past the checksum and its comma.
static str body(str text) {
    return str_slice(text, 5, text.len);
}

TEST(a_split_halves_the_cell_and_closing_merges_it_back) {
    struct sessions_core *c = core_filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    uint32_t t = new_tab(c);
    uint32_t p0 = loose_pane(c, t);
    sessions_layout_init_pane(c, t, p0);
    CHECK_STR_EQ(dump(&b, c, t), STR("b25d,80x24,0,0,0"));

    sessions_cell_id lc = sessions_layout_split_pane(c, p0, SESSIONS_LAYOUT_LEFTRIGHT, false, 0, 0);
    CHECK(lc != SESSIONS_NO_CELL);
    uint32_t p1 = loose_pane(c, t);
    sessions_layout_assign_pane(c, t, lc, p1, false);
    // tmux splits 80 as 40, a border, 39.
    str text = dump(&b, c, t);
    CHECK_STR_EQ(body(text), STR("80x24,0,0{40x24,0,0,0,39x24,41,0,1}"));
    struct buf sum;
    buf_init(&sum, alloc_heap());
    buf_format(&sum, "%04x", sessions_layout_checksum(body(text)));
    CHECK_STR_EQ(str_slice(text, 0, 4), buf_str(&sum));
    buf_drop(&sum);

    // A split below the right pane nests a top-bottom cell: 24 rows as 12, a border, 11.
    sessions_cell_id lc2 = sessions_layout_split_pane(c, p1, SESSIONS_LAYOUT_TOPBOTTOM, false, 0, 0);
    CHECK(lc2 != SESSIONS_NO_CELL);
    uint32_t p2 = loose_pane(c, t);
    sessions_layout_assign_pane(c, t, lc2, p2, false);
    CHECK_STR_EQ(body(dump(&b, c, t)), STR("80x24,0,0{40x24,0,0,0,39x24,41,0[39x12,41,0,1,39x11,41,13,2]}"));

    // Closing the bottom pane gives its rows back; closing the right gives its columns.
    sessions_layout_close_pane(c, p2);
    CHECK_STR_EQ(body(dump(&b, c, t)), STR("80x24,0,0{40x24,0,0,0,39x24,41,0,1}"));
    sessions_layout_close_pane(c, p1);
    CHECK_STR_EQ(dump(&b, c, t), STR("b25d,80x24,0,0,0"));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(a_split_needs_room_and_takes_a_size) {
    struct sessions_core *c = core_filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    uint32_t t = sessions_tab_create(c, 2, 2, 0, 0);
    uint32_t p0 = loose_pane(c, t);
    sessions_layout_init_pane(c, t, p0);
    // 2 columns can't split.
    CHECK_EQ(sessions_layout_split_pane(c, p0, SESSIONS_LAYOUT_LEFTRIGHT, false, 0, 0), SESSIONS_NO_CELL);

    t = new_tab(c);
    p0 = loose_pane(c, t);
    sessions_layout_init_pane(c, t, p0);
    sessions_cell_id lc = sessions_layout_split_pane(c, p0, SESSIONS_LAYOUT_LEFTRIGHT, true, 10, 0);
    CHECK(lc != SESSIONS_NO_CELL);
    uint32_t p1 = loose_pane(c, t);
    sessions_layout_assign_pane(c, t, lc, p1, false);
    // Pane 0 went to the 2x2 tab, so these are 1 and 2.
    CHECK_STR_EQ(body(dump(&b, c, t)), STR("80x24,0,0{69x24,0,0,1,10x24,70,0,2}"));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(a_layout_string_round_trips_and_spreads_evenly) {
    struct sessions_core *c = core_filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    uint32_t t = new_tab(c);
    uint32_t p0 = loose_pane(c, t);
    sessions_layout_init_pane(c, t, p0);
    for (int i = 0; i < 2; i++) {
        sessions_cell_id lc = sessions_layout_split_pane(c, p0, SESSIONS_LAYOUT_LEFTRIGHT, false, 0, 0);
        CHECK(lc != SESSIONS_NO_CELL);
        uint32_t p = loose_pane(c, t);
        sessions_layout_assign_pane(c, t, lc, p, false);
    }
    sessions_cell_id root = sessions_core_tab(c, t)->layout.root;
    CHECK(sessions_layout_spread_cell(c, t, root));
    sessions_layout_fix_offsets(c, t);
    // The second split went beside pane 0 (20, 19, 39 wide); spread, 80 is three of 26 and two
    // borders.
    CHECK_STR_EQ(body(dump(&b, c, t)), STR("80x24,0,0{26x24,0,0,0,26x24,27,0,2,26x24,54,0,1}"));
    // Already even.
    CHECK(!sessions_layout_spread_cell(c, t, root));
    buf_drop(&b);
    sessions_core_drop(c);
}

// The buffers' names newest first, space-separated, into b.
static str buffer_names(struct buf *b, const struct sessions_core *c) {
    buf_clear(b);
    size_t n;
    const struct sessions_paste_buffer **l = sessions_paste_walk(c->buffers, &n);
    for (size_t i = 0; i < n; i++) {
        if (i != 0) {
            buf_put_byte(b, ' ');
        }
        buf_put(b, buf_str(&l[i]->name));
    }
    if (l != nullptr) {
        ALLOC_DROP(c->buffers->a, l, n);
    }
    return buf_str(b);
}

TEST(paste_buffers_name_limit_and_rename) {
    struct sessions_core *c = core_filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_options_set_number(c, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, STR("buffer-limit"), 2);
    sessions_paste_add(c, nullptr, STR("one"));
    sessions_paste_add(c, nullptr, STR("two"));
    sessions_paste_add(c, nullptr, STR(""));
    sessions_paste_add(c, nullptr, STR("three"));
    // The oldest automatic went.
    CHECK_STR_EQ(buffer_names(&b, c), STR("buffer2 buffer1"));

    struct error err;
    str b9 = STR("buffer9");
    str x = STR("x");
    CHECK(sessions_paste_rename(c, &b9, &x, &err) == status_failed);
    CHECK_STR_EQ(error_text(&err), STR("no buffer buffer9"));
    str b1 = STR("buffer1");
    str none = STR("");
    CHECK(sessions_paste_rename(c, &b1, &none, &err) == status_failed);
    CHECK_STR_EQ(error_text(&err), STR("new name is empty"));
    str kept = STR("kept");
    CHECK(sessions_paste_rename(c, &b1, &kept, &err) == status_ok);
    CHECK(!sessions_paste_get(c->buffers, kept)->automatic);
    CHECK_STR_EQ(buf_str(&sessions_paste_top(c->buffers)->name), STR("buffer2"));
    CHECK(sessions_paste_set(c, STR("v"), &none, &err) == status_failed);
    CHECK_STR_EQ(error_text(&err), STR("empty buffer name"));
    CHECK(sessions_paste_set(c, STR("v"), &kept, &err) == status_ok);
    CHECK_STR_EQ(buf_str(&sessions_paste_get(c->buffers, kept)->data), STR("v"));
    // Newest first.
    CHECK_STR_EQ(buffer_names(&b, c), STR("kept buffer2"));

    // The move carries them as they are.
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_paste_upgrade_save(c, &w);
    struct sessions_core *other = core_filled();
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    CHECK(sessions_paste_upgrade_restore(other, &r, &err) == status_ok);
    size_t n;
    size_t on;
    const struct sessions_paste_buffer **l = sessions_paste_walk(c->buffers, &n);
    const struct sessions_paste_buffer **ol = sessions_paste_walk(other->buffers, &on);
    CHECK_EQ(on, n);
    for (size_t i = 0; i < n && i < on; i++) {
        CHECK_STR_EQ(buf_str(&ol[i]->name), buf_str(&l[i]->name));
        CHECK_STR_EQ(buf_str(&ol[i]->data), buf_str(&l[i]->data));
        CHECK_EQ(ol[i]->created, l[i]->created);
        CHECK_EQ(ol[i]->automatic, l[i]->automatic);
        CHECK_EQ(ol[i]->order, l[i]->order);
    }
    ALLOC_DROP(c->buffers->a, l, n);
    ALLOC_DROP(other->buffers->a, ol, on);
    CHECK_EQ(other->buffers->next_index, c->buffers->next_index);
    CHECK_EQ(other->buffers->num_automatic, 1u);
    buf_drop(&w);
    buf_drop(&b);
    sessions_core_drop(other);
    sessions_core_drop(c);
}

// Each environment change told, as `name=value` (or `name` for one removed), space-separated.
static void environment_heard(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)core;
    struct buf *seen = data;
    if (e->kind != SESSIONS_EVENT_ENVIRONMENT_CHANGED) {
        return;
    }
    if (seen->len != 0) {
        buf_put_byte(seen, ' ');
    }
    buf_put(seen, e->environment_changed.name);
    if (e->environment_changed.has_value) {
        buf_put_byte(seen, '=');
        buf_put(seen, e->environment_changed.value);
    }
}

TEST(environment_changes_are_told_once_config_has_finished) {
    struct sessions_core *c = core_filled();
    struct buf seen;
    buf_init(&seen, alloc_heap());
    sessions_registry_listen(c->registry, (struct sessions_listener){.fn = environment_heard, .data = &seen});
    struct sessions_environment_which global = {0};
    sessions_environment_change(c, global, STR("A"), SESSIONS_ENVIRONMENT_SET, 0, STR("1"));
    // The startup config's are the start.
    CHECK_EQ(seen.len, 0u);
    c->config_finished = true;
    sessions_environment_change(c, global, STR("A"), SESSIONS_ENVIRONMENT_SET, 0, STR("1"));
    sessions_environment_change(c, global, STR("A"), SESSIONS_ENVIRONMENT_SET, 0, STR("2"));
    sessions_environment_change(c, global, STR("H"), SESSIONS_ENVIRONMENT_SET, SESSIONS_ENVIRON_HIDDEN, STR("x"));
    sessions_environment_change(c, global, STR("A"), SESSIONS_ENVIRONMENT_REMOVE, 0, STR(""));
    CHECK_STR_EQ(buf_str(&seen), STR("A=2 A"));
    buf_drop(&seen);
    sessions_core_drop(c);
}

// `pane pipe -I` alone: the pipe's job gets nothing of what the pane's program writes (the C gave
// it /dev/null for its input); with -O it gets every byte.
TEST(a_pipe_gets_the_panes_output_only_with_its_flag) {
    struct sessions_core *c = core_filled();
    new_session(c, "s");
    uint32_t t = new_tab(c);
    uint32_t p = loose_pane(c, t);
    uint32_t job = sessions_job_insert_recording(c);
    struct sessions_pane *wp = sessions_core_pane(c, p);
    wp->has_pipe = true;
    wp->pipe = job;

    wp->pipe_output = false;
    sessions_pane_pipe_output(c, p, STR("not for the pipe"));
    CHECK_STR_EQ(sessions_job_recorded(c, job), STR(""));

    sessions_core_pane(c, p)->pipe_output = true;
    sessions_pane_pipe_output(c, p, STR("for the pipe"));
    CHECK_STR_EQ(sessions_job_recorded(c, job), STR("for the pipe"));
    sessions_core_drop(c);
}
