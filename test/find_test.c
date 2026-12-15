// Finding a target (command/find.rs's tests) on the small world of command_world.h. The test with
// an attached client waits for clients (chunk 10).
#include <test_harness.h>

#include "command_world.h"
#include "sessions/fnmatch.h"
#include "sessions/options.h"

// The found state's session, winlink index, tab and pane are these.
static bool at(struct sessions_found f, uint32_t s, uint32_t idx, uint32_t t, uint32_t p) {
    return f.has_session && f.session == s && f.has_tab_index && f.tab_index == idx && f.has_tab && f.tab == t &&
           f.has_pane && f.pane == p;
}

// Finds text (nullptr for none) for kind with flags on a fresh item; the error's text into msg.
STATUS static enum status find_with(struct sessions_core *core, const char *text, enum sessions_target_kind kind,
                                    uint32_t flags, struct sessions_found *out, struct buf *msg) {
    struct sessions_item *item = world_item(core);
    str t = text == nullptr ? (str){0} : str_from(text);
    struct error err;
    *out = (struct sessions_found){0};
    enum status s = sessions_find_target(core, item, text == nullptr ? nullptr : &t, kind, flags, out, &err);
    if (s != status_ok && msg != nullptr) {
        buf_put(msg, error_text(&err));
    }
    sessions_item_free(item);
    return s;
}

static struct sessions_found find(struct sessions_core *core, const char *text, enum sessions_target_kind kind) {
    struct sessions_found f;
    if (find_with(core, text, kind, 0, &f, nullptr) != status_ok) {
        fault("can't find %s", text == nullptr ? "nothing" : text);
    }
    return f;
}

// The error finding text gives.
static bool fails_with(struct sessions_core *core, const char *text, enum sessions_target_kind kind, uint32_t flags,
                       const char *want) {
    struct buf msg;
    buf_init(&msg, alloc_heap());
    struct sessions_found f;
    bool ok = find_with(core, text, kind, flags, &f, &msg) != status_ok && str_eq(buf_str(&msg), str_from(want));
    buf_drop(&msg);
    return ok;
}

TEST(fnmatch_as_c) {
    CHECK(sessions_fnmatch(STR("w*"), STR("work"), false));
    CHECK(sessions_fnmatch(STR("?ork"), STR("work"), false));
    CHECK(sessions_fnmatch(STR("[a-w]ork"), STR("work"), false));
    CHECK(!sessions_fnmatch(STR("[!w]ork"), STR("work"), false));
    CHECK(sessions_fnmatch(STR("\\*"), STR("*"), false));
    CHECK(!sessions_fnmatch(STR("w"), STR("work"), false));
    CHECK(sessions_fnmatch(STR("*"), STR(""), false));
}

// The language's typed targets as the text tmux reads (the glue's at_glue_target_text): the
// contract this file's resolve relies on.
TEST(typed_targets_read_as_the_glue_wrote_them) {
    struct allocator *a = alloc_heap();
    struct buf b;
    buf_init(&b, a);
    struct lang_target *t = lang_new(a, &lang_target_desc);
    struct lang_pane_id *p = lang_new(a, &lang_pane_id_desc);
    p->id = 3;
    lang_target_set_pane(t, p);
    CHECK(sessions_find_target_text(t, &b));
    CHECK_STR_EQ(buf_str(&b), STR("%3"));
    lang_free(a, &lang_target_desc, t);

    buf_clear(&b);
    t = lang_new(a, &lang_target_desc);
    lang_target_set_session_named(t, lang_str_copy(a, STR("main")));
    CHECK(sessions_find_target_text(t, &b));
    CHECK_STR_EQ(buf_str(&b), STR("=main:"));
    lang_free(a, &lang_target_desc, t);

    buf_clear(&b);
    t = lang_new(a, &lang_target_desc);
    struct lang_tab_in *in = lang_new(a, &lang_tab_in_desc);
    lang_tab_in_set_session_name(in, lang_str_copy(a, STR("main")));
    lang_tab_in_set_index(in, 2);
    lang_target_set_tab_in(t, in);
    CHECK(sessions_find_target_text(t, &b));
    CHECK_STR_EQ(buf_str(&b), STR("=main:2"));
    lang_free(a, &lang_target_desc, t);

    buf_clear(&b);
    t = lang_new(a, &lang_target_desc);
    CHECK(!sessions_find_target_text(t, &b));
    lang_free(a, &lang_target_desc, t);
    buf_drop(&b);
}

TEST(nothing_is_the_most_active_session_s_current) {
    struct sessions_core *core = world();
    CHECK(at(find(core, nullptr, SESSIONS_TARGET_PANE), 1, 2, 2, 3));
    sessions_core_drop(core);
}

TEST(sessions_by_number_name_prefix_and_pattern) {
    struct sessions_core *core = world();
    CHECK(at(find(core, "$2", SESSIONS_TARGET_SESSION), 2, 1, 3, 4));
    CHECK(at(find(core, "other", SESSIONS_TARGET_SESSION), 2, 1, 3, 4));
    CHECK(at(find(core, "oth", SESSIONS_TARGET_SESSION), 2, 1, 3, 4));
    CHECK(at(find(core, "o*r", SESSIONS_TARGET_SESSION), 2, 1, 3, 4));
    // =name is exact: no prefix.
    struct sessions_found f;
    CHECK(find_with(core, "=oth", SESSIONS_TARGET_SESSION, 0, &f, nullptr) != status_ok);

    struct sessions_item *item = world_item(core);
    str t = STR("nosuch");
    struct error err;
    CHECK(sessions_find_target(core, item, &t, SESSIONS_TARGET_SESSION, 0, &f, &err) != status_ok);
    CHECK_STR_EQ(error_text(&err), STR("can't find session: nosuch"));
    CHECK_EQ(item->nout, 1);
    CHECK(item->out[0].kind == SESSIONS_OUT_ERROR);
    CHECK_STR_EQ(buf_str(&item->out[0].text), STR("can't find session: nosuch"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(tabs_by_index_name_and_specials) {
    struct sessions_core *core = world();
    CHECK(at(find(core, "main:1", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, ":edit", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, ":ed", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, ":b*", SESSIONS_TARGET_TAB), 1, 2, 2, 3));
    CHECK(at(find(core, "{last}", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, "{start}", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, "{end}", SESSIONS_TARGET_TAB), 1, 2, 2, 3));
    // From the current (2), the next wraps to 1.
    CHECK(at(find(core, "+", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    // A tab in two sessions is found in the most active one holding it.
    CHECK(at(find(core, "@1", SESSIONS_TARGET_TAB), 1, 1, 1, 1));
    CHECK(at(find(core, "work:", SESSIONS_TARGET_TAB), 3, 4, 1, 1));
    CHECK(fails_with(core, ":nosuch", SESSIONS_TARGET_TAB, 0, "can't find window: nosuch"));
    sessions_core_drop(core);
}

TEST(an_index_may_name_no_tab_yet) {
    struct sessions_core *core = world();
    struct sessions_found f;
    CHECK(find_with(core, ":5", SESSIONS_TARGET_TAB_INDEX, SESSIONS_FIND_WINDOW_INDEX, &f, nullptr) == status_ok);
    CHECK(f.has_session && f.session == 1);
    CHECK(f.has_idx && f.idx == 5);
    // No index asked: tmux's -1.
    CHECK(find_with(core, nullptr, SESSIONS_TARGET_TAB_INDEX, SESSIONS_FIND_WINDOW_INDEX, &f, nullptr) == status_ok);
    CHECK(!f.has_idx);
    CHECK(fails_with(core, ":1.1", SESSIONS_TARGET_TAB_INDEX, SESSIONS_FIND_WINDOW_INDEX, "can't specify pane here"));
    sessions_core_drop(core);
}

TEST(panes_by_number_index_offset_and_last) {
    struct sessions_core *core = world();
    CHECK(at(find(core, "%4", SESSIONS_TARGET_PANE), 2, 1, 3, 4));
    // %2 is in @1, which main and work hold: main is more active.
    CHECK(at(find(core, "%2", SESSIONS_TARGET_PANE), 1, 1, 1, 2));
    const struct sessions_option_entry *base = sessions_options_table_find(core, STR("pane-base-index"));
    sessions_options_default(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, base);
    CHECK(at(find(core, "main:1.1", SESSIONS_TARGET_PANE), 1, 1, 1, 2));
    CHECK(at(find(core, "main:1.+", SESSIONS_TARGET_PANE), 1, 1, 1, 2));
    // Wraps.
    CHECK(at(find(core, "main:1.-", SESSIONS_TARGET_PANE), 1, 1, 1, 2));
    struct sessions_tab *t = sessions_core_tab(core, 1);
    sessions_id_list_clear(&t->last_panes);
    sessions_id_list_push(core->a, &t->last_panes, 2);
    CHECK(at(find(core, "main:1.{last}", SESSIONS_TARGET_PANE), 1, 1, 1, 2));
    CHECK(fails_with(core, "main:1.7", SESSIONS_TARGET_PANE, 0, "can't find pane: 7"));
    // A pane name that is a tab instead.
    CHECK(at(find(core, "edit", SESSIONS_TARGET_PANE), 1, 1, 1, 1));
    sessions_core_drop(core);
}

TEST(can_fail_is_quiet_and_finds_nothing) {
    struct sessions_core *core = world();
    struct sessions_item *item = world_item(core);
    str t = STR("nosuch:");
    struct sessions_found f;
    struct error err;
    CHECK(sessions_find_target(core, item, &t, SESSIONS_TARGET_TAB, SESSIONS_FIND_CANFAIL, &f, &err) == status_ok);
    CHECK(!f.has_session && !f.has_tab && !f.has_tab_index && !f.has_pane && !f.has_idx);
    CHECK_EQ(item->nout, 0);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(the_mouse_names_its_pane) {
    struct sessions_core *core = world();
    struct sessions_item *item = world_item(core);
    item->has_event = true;
    item->event = (struct sessions_key_event){
        .key = 0,
        .has_mouse = true,
        .mouse =
            {.valid = true, .has_session = true, .session = 1, .has_tab = true, .tab = 1, .has_pane = true, .pane = 2},
    };
    struct sessions_found f;
    struct error err;
    str mouse = STR("{mouse}");
    CHECK(sessions_find_target(core, item, &mouse, SESSIONS_TARGET_PANE, 0, &f, &err) == status_ok);
    CHECK(at(f, 1, 1, 1, 2));
    // For a tab, the tab's active pane.
    str eq = STR("=");
    CHECK(sessions_find_target(core, item, &eq, SESSIONS_TARGET_TAB, 0, &f, &err) == status_ok);
    CHECK(at(f, 1, 1, 1, 1));
    sessions_item_free(item);
    CHECK(find_with(core, "{mouse}", SESSIONS_TARGET_PANE, 0, &f, nullptr) != status_ok);
    sessions_core_drop(core);
}

TEST(typed_targets_resolve_as_their_text) {
    struct sessions_core *core = world();
    struct allocator *a = core->a;
    struct lang_target *t = lang_new(a, &lang_target_desc);
    struct lang_tab_in *in = lang_new(a, &lang_tab_in_desc);
    lang_tab_in_set_session_name(in, lang_str_copy(a, STR("other")));
    lang_tab_in_set_name(in, lang_str_copy(a, STR("logs")));
    lang_target_set_tab_in(t, in);
    struct sessions_item *item = world_item(core);
    struct sessions_found f;
    struct error err;
    CHECK(sessions_find_resolve(core, item, t, SESSIONS_TARGET_PANE, 0, &f, &err) == status_ok);
    CHECK(at(f, 2, 1, 3, 4));
    lang_free(a, &lang_target_desc, t);

    // Exact.
    t = lang_new(a, &lang_target_desc);
    lang_target_set_session_named(t, lang_str_copy(a, STR("ot")));
    CHECK(sessions_find_resolve(core, item, t, SESSIONS_TARGET_SESSION, 0, &f, &err) != status_ok);
    lang_free(a, &lang_target_desc, t);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(valid_states) {
    struct sessions_core *core = world();
    struct sessions_found f;
    sessions_find_from_session(core, 1, &f);
    CHECK(sessions_find_valid(core, &f));
    struct sessions_found g = f;
    g.pane = 4;
    // A pane not in the tab.
    CHECK(!sessions_find_valid(core, &g));
    sessions_find_from_pane(core, 2, &f);
    CHECK(at(f, 1, 1, 1, 2));
    sessions_find_from_tab(core, 3, &f);
    CHECK(at(f, 2, 1, 3, 4));
    CHECK(sessions_find_from_session_tab(core, 3, 1, &f));
    CHECK(at(f, 3, 4, 1, 1));
    sessions_core_drop(core);
}
