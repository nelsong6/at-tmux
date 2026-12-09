// Options (options/tests.rs): names and indexes, the table's types read from text with their
// errors, inheritance through places, arrays, unset returning to the default, change reports and
// what the move carries.
#include <ammon_test.h>

#include <string.h>

#include "sessions/colour.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/format.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/session.h"
#include "sessions/wire.h"

static const struct sessions_place G = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
static const struct sessions_place GW = {.kind = SESSIONS_PLACE_GLOBAL_TAB};
static const struct sessions_place SERVER = {.kind = SESSIONS_PLACE_SERVER};

// The globals at their defaults, but for command options (their text needs the command parser,
// chunk 6).
static struct sessions_core *filled(void) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    for (size_t i = 0; i < sessions_options_table_count(c); i++) {
        const struct sessions_option_entry *e = sessions_options_table_at(c, i);
        if (e->kind == SESSIONS_OPTION_COMMAND) {
            continue;
        }
        if ((e->scope & SESSIONS_SCOPE_SERVER) != 0) {
            sessions_options_default(c, SERVER, e);
        }
        if ((e->scope & SESSIONS_SCOPE_SESSION) != 0) {
            sessions_options_default(c, G, e);
        }
        if ((e->scope & SESSIONS_SCOPE_TAB) != 0) {
            sessions_options_default(c, GW, e);
        }
    }
    return c;
}

// A session with no options of its own.
static uint32_t add_session(struct sessions_core *c, const char *name) {
    str n = str_from(name);
    return sessions_session_create(c, nullptr, &n, STR(""), nullptr, nullptr, nullptr);
}

// An option set from text, as option set does; its error's text into why (empty when set).
static bool set(struct sessions_core *c, struct sessions_place place, const char *name, const char *value,
                struct buf *why) {
    str n = str_from(name);
    const struct sessions_option_entry *e = name[0] == '@' ? nullptr : sessions_options_table_find(c, n);
    str v = value == nullptr ? STR("") : str_from(value);
    struct error err;
    buf_clear(why);
    if (sessions_options_from_string(c, place, e, n, value == nullptr ? nullptr : &v, false, &err) != status_ok) {
        buf_put(why, error_text(&err));
        return false;
    }
    return true;
}

// An option as text, into b.
static str text_of(struct buf *b, const struct sessions_core *c, struct sessions_place place, const char *name,
                   const uint32_t *idx) {
    struct sessions_place found;
    const struct sessions_option_item *o = sessions_options_get_item(c, place, str_from(name), &found);
    buf_clear(b);
    if (o != nullptr) {
        sessions_options_to_string(b, o, idx, false);
    }
    return buf_str(b);
}

static int64_t number(const struct sessions_core *c, struct sessions_place place, const char *name) {
    return sessions_options_get_number(c, place, str_from(name));
}

static str string(const struct sessions_core *c, struct sessions_place place, const char *name) {
    return sessions_options_get_string(c, place, str_from(name));
}

TEST(names_and_indexes) {
    str name;
    bool has_idx;
    uint32_t idx;
    CHECK(sessions_options_parse(STR("status-format[2]"), &name, &has_idx, &idx));
    CHECK_STR_EQ(name, STR("status-format"));
    CHECK(has_idx);
    CHECK_EQ(idx, 2u);
    CHECK(sessions_options_parse(STR("status"), &name, &has_idx, &idx));
    CHECK_STR_EQ(name, STR("status"));
    CHECK(!has_idx);
    CHECK(!sessions_options_parse(STR(""), &name, &has_idx, &idx));
    CHECK(!sessions_options_parse(STR("a[x]"), &name, &has_idx, &idx));
    CHECK(!sessions_options_parse(STR("a[1]x"), &name, &has_idx, &idx));
    CHECK(!sessions_options_parse(STR("a[-1]"), &name, &has_idx, &idx));
    CHECK_STR_EQ(sessions_options_map_name(STR("cursor-color")), STR("cursor-colour"));
    struct sessions_core *c = sessions_core_new(alloc_heap());
    CHECK_EQ(sessions_options_match_name(c, STR("status-left-l"), &name, &has_idx, &idx), SESSIONS_OPTION_MATCH_FOUND);
    CHECK_STR_EQ(name, STR("status-left-length"));
    CHECK(!has_idx);
    CHECK_EQ(sessions_options_match_name(c, STR("status-left"), &name, &has_idx, &idx), SESSIONS_OPTION_MATCH_FOUND);
    CHECK_STR_EQ(name, STR("status-left"));
    CHECK_EQ(sessions_options_match_name(c, STR("status-l"), &name, &has_idx, &idx), SESSIONS_OPTION_MATCH_AMBIGUOUS);
    CHECK_EQ(sessions_options_match_name(c, STR("nothing"), &name, &has_idx, &idx), SESSIONS_OPTION_MATCH_NONE);
    CHECK_EQ(sessions_options_match_name(c, STR("@mine[3]"), &name, &has_idx, &idx), SESSIONS_OPTION_MATCH_FOUND);
    CHECK_STR_EQ(name, STR("@mine"));
    CHECK(has_idx);
    CHECK_EQ(idx, 3u);
    sessions_core_drop(c);
}

// strtonum's answer as text: the number, or its error.
static str strtonum_of(struct buf *b, const char *s, int64_t min, int64_t max) {
    int64_t n;
    struct error err;
    buf_clear(b);
    if (sessions_strtonum(str_from(s), min, max, &n, &err) != status_ok) {
        buf_put(b, error_text(&err));
    } else {
        buf_format(b, "%lld", (long long)n);
    }
    return buf_str(b);
}

TEST(strtonum_reads_as_openbsd) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(strtonum_of(&b, "10", 0, 20), STR("10"));
    CHECK_STR_EQ(strtonum_of(&b, " -3", -5, 5), STR("-3"));
    CHECK_STR_EQ(strtonum_of(&b, "30", 0, 20), STR("too large"));
    CHECK_STR_EQ(strtonum_of(&b, "-1", 0, 20), STR("too small"));
    CHECK_STR_EQ(strtonum_of(&b, "1x", 0, 20), STR("invalid"));
    CHECK_STR_EQ(strtonum_of(&b, "", 0, 20), STR("invalid"));
    CHECK_STR_EQ(strtonum_of(&b, "99999999999999999999", 0, 20), STR("too large"));
    buf_drop(&b);
}

TEST(the_table_is_whole) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    size_t n = sessions_options_table_count(c);
    for (size_t i = 0; i < n; i++) {
        for (size_t k = i + 1; k < n; k++) {
            if (strcmp(sessions_options_table_at(c, i)->name, sessions_options_table_at(c, k)->name) == 0) {
                FAIL("a name twice: %s", sessions_options_table_at(c, i)->name);
            }
        }
    }
    for (size_t i = 0; i < sessions_options_other_name_count; i++) {
        if (sessions_options_table_find(c, str_from(sessions_options_other_names[i].to)) == nullptr) {
            FAIL("%s maps to %s, which isn't an option", sessions_options_other_names[i].from,
                 sessions_options_other_names[i].to);
        }
    }
    for (size_t i = 0; i < sessions_options_builtin_count; i++) {
        const struct sessions_option_entry *e = &sessions_options_builtin[i];
        if (e->kind == SESSIONS_OPTION_CHOICE && (e->default_num < 0 || (size_t)e->default_num >= e->choice_count)) {
            FAIL("%s", e->name);
        }
        if (e->kind == SESSIONS_OPTION_NUMBER && (e->default_num < e->minimum || e->default_num > e->maximum)) {
            FAIL("%s", e->name);
        }
    }
    struct sessions_option_default_texts texts;
    sessions_options_default_texts(alloc_heap(), &texts);
    bool format2 = false;
    bool client_command = false;
    for (size_t i = 0; i < texts.len; i++) {
        const struct sessions_option_default_text *t = &texts.items[i];
        if (str_eq(buf_str(&t->name), STR("status-format[2]")) && t->kind == 'o') {
            format2 = true;
        }
        if (str_eq(buf_str(&t->name), STR("default-client-command")) && t->kind == 'c' &&
            strcmp(t->text, "session new") == 0) {
            client_command = true;
        }
    }
    sessions_options_default_texts_drop(alloc_heap(), &texts);
    sessions_core_drop(c);
    CHECK(format2);
    CHECK(client_command);
}

TEST(defaults_read_as_text) {
    struct sessions_core *c = filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(text_of(&b, c, G, "status", nullptr), STR("on"));
    CHECK_STR_EQ(text_of(&b, c, G, "status-justify", nullptr), STR("absolute-centre"));
    CHECK_STR_EQ(text_of(&b, c, G, "mouse", nullptr), STR("off"));
    CHECK_STR_EQ(text_of(&b, c, G, "history-limit", nullptr), STR("2000"));
    CHECK_STR_EQ(text_of(&b, c, GW, "tab-size", nullptr), STR("latest"));
    CHECK_STR_EQ(text_of(&b, c, SERVER, "command-alias", nullptr),
                 STR("split-pane=pane split splitp=pane split server-info=message list -JT info=message list -JT "
                     "choose-window=session choose -w choose-session=session choose -s"));
    str env = text_of(&b, c, G, "update-environment", nullptr);
    size_t words = 1;
    for (size_t i = 0; i < env.len; i++) {
        if (env.ptr[i] == ' ') {
            words++;
        }
    }
    CHECK_EQ(words, 9u);
    uint32_t one = 1;
    uint32_t seven = 7;
    CHECK_GT(text_of(&b, c, G, "status-format", &one).len, 10u);
    CHECK_STR_EQ(text_of(&b, c, G, "status-format", &seven), STR(""));
    CHECK_EQ(number(c, G, "display-panes-colour"), 4);
    CHECK_STR_EQ(string(c, GW, "tab-status-separator"), STR("\xe2\x80\xa2"));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(values_from_text) {
    struct sessions_core *c = filled();
    struct buf why;
    buf_init(&why, alloc_heap());
    CHECK(set(c, G, "history-limit", "5000", &why));
    CHECK_EQ(number(c, G, "history-limit"), 5000);
    CHECK(!set(c, G, "history-limit", "-1", &why));
    CHECK_STR_EQ(buf_str(&why), STR("value is too small: -1"));
    CHECK(!set(c, G, "history-limit", nullptr, &why));
    CHECK_STR_EQ(buf_str(&why), STR("empty value"));
    CHECK(set(c, G, "mouse", "ON", &why));
    CHECK_EQ(number(c, G, "mouse"), 1);
    CHECK(set(c, G, "mouse", nullptr, &why));
    CHECK_EQ(number(c, G, "mouse"), 0);
    CHECK(!set(c, G, "mouse", "maybe", &why));
    CHECK_STR_EQ(buf_str(&why), STR("bad value: maybe"));
    CHECK(set(c, G, "status", "3", &why));
    CHECK_EQ(number(c, G, "status"), 3);
    CHECK(set(c, G, "status", nullptr, &why));
    // A choice past the first two doesn't toggle.
    CHECK_EQ(number(c, G, "status"), 3);
    CHECK(set(c, G, "status", "on", &why));
    CHECK(set(c, G, "status", nullptr, &why));
    CHECK_EQ(number(c, G, "status"), 0);
    CHECK(!set(c, G, "status", "7", &why));
    CHECK_STR_EQ(buf_str(&why), STR("unknown value: 7"));
    CHECK(set(c, G, "display-panes-colour", "red", &why));
    CHECK_EQ(number(c, G, "display-panes-colour"), 1);
    CHECK(!set(c, G, "display-panes-colour", "nope", &why));
    CHECK_STR_EQ(buf_str(&why), STR("bad colour: nope"));
    CHECK(set(c, G, "default-size", "100x30", &why));
    CHECK(!set(c, G, "default-size", "big", &why));
    CHECK_STR_EQ(buf_str(&why), STR("value is invalid: big"));
    // A refused value leaves the old one.
    CHECK_STR_EQ(string(c, G, "default-size"), STR("100x30"));
    CHECK(set(c, G, "status-style", "fg=red,bold", &why));
    CHECK(!set(c, G, "status-style", "fg=nocolour", &why));
    CHECK_STR_EQ(buf_str(&why), STR("invalid style: fg=nocolour"));
    // A format isn't checked.
    CHECK(set(c, G, "status-style", "#{?x,fg=red,}", &why));
    // A user option is set as a string (option set does), never read as text: missing, the C was
    // fatal.
    sessions_options_set_string(c, G, STR("@mine"), false, STR("x"));
    CHECK_STR_EQ(string(c, G, "@mine"), STR("x"));
    str x = STR("x");
    struct error err;
    CHECK_EQ(sessions_options_from_string(c, G, nullptr, STR("nope"), &x, false, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("bad option name"));
    buf_drop(&why);
    sessions_core_drop(c);
}

TEST(appending) {
    struct sessions_core *c = filled();
    sessions_options_set_string(c, G, STR("status-left"), false, STR("a"));
    sessions_options_set_string(c, G, STR("status-left"), true, STR("b"));
    CHECK_STR_EQ(string(c, G, "status-left"), STR("ab"));
    sessions_options_set_string(c, G, STR("status-left-style"), false, STR("fg=red"));
    sessions_options_set_string(c, G, STR("status-left-style"), true, STR("bold"));
    // A style's separator is a comma.
    CHECK_STR_EQ(string(c, G, "status-left-style"), STR("fg=red,bold"));
    sessions_options_set_string(c, G, STR("@u"), true, STR("x"));
    sessions_options_set_string(c, G, STR("@u"), true, STR("y"));
    CHECK_STR_EQ(string(c, G, "@u"), STR("xy"));
    sessions_core_drop(c);
}

TEST(places_inherit) {
    struct sessions_core *c = filled();
    struct error err;
    uint32_t s = add_session(c, "one");
    struct sessions_place at = {.kind = SESSIONS_PLACE_SESSION, .id = s};
    CHECK_EQ(number(c, at, "history-limit"), 2000);
    struct sessions_place found;
    CHECK(sessions_options_get_item(c, at, STR("history-limit"), &found) != nullptr);
    CHECK(sessions_place_eq(found, G));
    sessions_options_set_number(c, at, STR("history-limit"), 10);
    CHECK_EQ(number(c, at, "history-limit"), 10);
    CHECK_EQ(number(c, G, "history-limit"), 2000);
    CHECK(sessions_options_get_only(sessions_options_at(c, at), STR("history-limit")) != nullptr);
    // Unset at an object removes its own; at a global returns to the default.
    CHECK_EQ(sessions_options_remove_or_default(c, at, STR("history-limit"), nullptr, &err), status_ok);
    CHECK(sessions_options_get_only(sessions_options_at(c, at), STR("history-limit")) == nullptr);
    sessions_options_set_number(c, G, STR("history-limit"), 7);
    CHECK_EQ(sessions_options_remove_or_default(c, G, STR("history-limit"), nullptr, &err), status_ok);
    CHECK_EQ(number(c, G, "history-limit"), 2000);
    struct sessions_place parent;
    CHECK(sessions_options_parent(c, at, &parent));
    CHECK(sessions_place_eq(parent, G));
    CHECK(sessions_options_parent(c, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = 3}, &parent));
    CHECK(sessions_place_eq(parent, GW));
    CHECK(!sessions_options_parent(c, GW, &parent));
    // Another spelling reaches the same option.
    CHECK_EQ(number(c, GW, "cursor-color"), -1);
    sessions_core_drop(c);
}

TEST(arrays) {
    struct sessions_core *c = filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    struct error err;
    sessions_options_array_clear(c, G, STR("update-environment"));
    CHECK_EQ(sessions_options_array_assign(c, G, STR("update-environment"), STR("A,B C"), &err), status_ok);
    CHECK_STR_EQ(text_of(&b, c, G, "update-environment", nullptr), STR("A B C"));
    str z = STR("Z");
    str y = STR("Y");
    CHECK_EQ(sessions_options_array_set(c, G, STR("update-environment"), 5, &z, false, &err), status_ok);
    CHECK_EQ(sessions_options_array_set(c, G, STR("update-environment"), 5, &y, true, &err), status_ok);
    CHECK_EQ(sessions_options_array_assign(c, G, STR("update-environment"), STR("D"), &err), status_ok);
    uint32_t five = 5;
    uint32_t three = 3;
    CHECK_STR_EQ(text_of(&b, c, G, "update-environment", &five), STR("ZY"));
    // The first free index.
    CHECK_STR_EQ(text_of(&b, c, G, "update-environment", &three), STR("D"));
    CHECK_EQ(sessions_options_array_set(c, G, STR("update-environment"), 0, nullptr, false, &err), status_ok);
    CHECK_STR_EQ(text_of(&b, c, G, "update-environment", nullptr), STR("B C D ZY"));
    str x = STR("x");
    CHECK_EQ(sessions_options_array_set(c, G, STR("status-left"), 0, &x, false, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("not an array"));
    // An empty separator takes the whole text as one item.
    CHECK_EQ(sessions_options_array_assign(c, GW, STR("pane-hidden-text"), STR("a, b"), &err), status_ok);
    uint32_t zero = 0;
    CHECK_STR_EQ(text_of(&b, c, GW, "pane-hidden-text", &zero), STR("a, b"));
    str red = STR("red");
    CHECK_EQ(sessions_options_array_set(c, GW, STR("pane-colours"), 1, &red, false, &err), status_ok);
    CHECK_EQ(sessions_options_array_set(c, GW, STR("pane-colours"), 2, &x, false, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("bad colour: x"));
    CHECK_EQ(sessions_options_remove_or_default(c, G, STR("update-environment"), nullptr, &err), status_ok);
    CHECK(str_starts_with(text_of(&b, c, G, "update-environment", nullptr), STR("DISPLAY ")));
    buf_drop(&b);
    sessions_core_drop(c);
}

// The names OPTION_CHANGED told, space-separated.
static void heard(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)core;
    struct buf *seen = data;
    if (e->kind != SESSIONS_EVENT_OPTION_CHANGED) {
        return;
    }
    if (seen->len != 0) {
        buf_put_byte(seen, ' ');
    }
    buf_put(seen, e->option_changed.name);
}

TEST(changes_are_told_once_per_set) {
    struct sessions_core *c = filled();
    struct buf seen;
    buf_init(&seen, alloc_heap());
    sessions_registry_listen(c->registry, (struct sessions_listener){.fn = heard, .data = &seen});
    sessions_options_set_number(c, G, STR("history-limit"), 1);
    CHECK_STR_EQ(buf_str(&seen), STR("history-limit"));
    buf_clear(&seen);
    sessions_options_change_begin(c);
    sessions_options_set_number(c, G, STR("history-limit"), 2);
    sessions_options_set_number(c, G, STR("history-limit"), 3);
    sessions_options_change_begin(c);
    sessions_options_set_string(c, G, STR("@a"), false, STR("x"));
    sessions_options_change_end(c);
    // Held while a set is open.
    CHECK_EQ(seen.len, 0u);
    sessions_options_change_end(c);
    CHECK_STR_EQ(buf_str(&seen), STR("history-limit @a"));
    sessions_core_drop(c);
    buf_drop(&seen);
}

// A scope's answer as text: its place and scope, or its error.
static str scope_of(struct buf *b, enum status st, struct sessions_place place, uint8_t scope, struct error *err) {
    buf_clear(b);
    if (st != status_ok) {
        buf_put(b, error_text(err));
    } else {
        buf_format(b, "%d %u %u", (int)place.kind, place.id, scope);
    }
    return buf_str(b);
}

TEST(scopes_from_flags_and_names) {
    struct sessions_core *c = filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    struct buf want;
    buf_init(&want, alloc_heap());
    struct sessions_found none = {0};
    struct sessions_scope_flags flags = {0};
    struct sessions_scope_flags g = {.global = true};
    struct sessions_scope_flags pane = {.pane = true};
    struct sessions_place place = {0};
    uint8_t scope = 0;
    struct error err;
    str x = STR("x");
#define SCOPE_NAME(f, name, target)                                                                                    \
    scope_of(&b, sessions_options_scope_from_name(c, (f), STR(name), &none, (target), &place, &scope, &err), place,    \
             scope, &err)
#define WANT(kind, id, s) (buf_clear(&want), buf_format(&want, "%d %u %u", (int)(kind), (id), (s)), buf_str(&want))
    CHECK_STR_EQ(SCOPE_NAME(flags, "history-limit", nullptr), STR("no current session"));
    CHECK_STR_EQ(SCOPE_NAME(flags, "history-limit", &x), STR("no such session: x"));
    CHECK_STR_EQ(SCOPE_NAME(g, "history-limit", nullptr),
                 WANT(SESSIONS_PLACE_GLOBAL_SESSION, 0u, SESSIONS_SCOPE_SESSION));
    CHECK_STR_EQ(SCOPE_NAME(flags, "escape-time", nullptr), WANT(SESSIONS_PLACE_SERVER, 0u, SESSIONS_SCOPE_SERVER));
    CHECK_STR_EQ(SCOPE_NAME(pane, "remain-on-exit", nullptr), STR("no current pane"));
    CHECK_STR_EQ(SCOPE_NAME(g, "remain-on-exit", nullptr), WANT(SESSIONS_PLACE_GLOBAL_TAB, 0u, SESSIONS_SCOPE_TAB));
    CHECK_STR_EQ(SCOPE_NAME(flags, "nope", nullptr), STR("unknown option: nope"));
    struct sessions_found found = {
        .has_session = true,
        .session = 1,
        .has_tab = true,
        .tab = 2,
        .has_tab_index = true,
        .tab_index = 0,
        .has_pane = true,
        .pane = 3,
    };
#define SCOPE_FLAGS(f)                                                                                                 \
    scope_of(&b, sessions_options_scope_from_flags((f), &found, nullptr, &place, &scope, &err), place, scope, &err)
    CHECK_STR_EQ(SCOPE_FLAGS(((struct sessions_scope_flags){.window = true})),
                 WANT(SESSIONS_PLACE_TAB, 2u, SESSIONS_SCOPE_TAB));
    CHECK_STR_EQ(SCOPE_FLAGS(flags), WANT(SESSIONS_PLACE_SESSION, 1u, SESSIONS_SCOPE_SESSION));
    CHECK_STR_EQ(SCOPE_FLAGS(((struct sessions_scope_flags){.server = true})),
                 WANT(SESSIONS_PLACE_SERVER, 0u, SESSIONS_SCOPE_SERVER));
#undef SCOPE_FLAGS
#undef WANT
#undef SCOPE_NAME
    buf_drop(&want);
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(outside_panes_names) {
    CHECK(sessions_options_outside_panes(STR("@claude")));
    CHECK(sessions_options_outside_panes(STR("status-right")));
    CHECK(!sessions_options_outside_panes(STR("tab-style")));
}

TEST(styles_from_options) {
    struct sessions_core *c = filled();
    sessions_options_set_string(c, G, STR("status-style"), false, STR("fg=red"));
    struct sessions_style sy;
    CHECK(sessions_options_string_to_style(c, G, STR("status-style"), nullptr, &sy));
    CHECK_EQ(sy.gc.fg, 1);
    CHECK(!sessions_options_string_to_style(c, G, STR("history-limit"), nullptr, &sy));
    // With a format tree, the style is expanded first.
    sessions_options_set_string(c, G, STR("@c"), false, STR("blue"));
    sessions_options_set_string(c, G, STR("status-style"), false, STR("fg=#{@c}"));
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, c, nullptr, nullptr, SESSIONS_FORMAT_TAG_NONE, 0);
    CHECK(sessions_options_string_to_style(c, G, STR("status-style"), &ft, &sy));
    CHECK_EQ(sy.gc.fg, 4);
    sessions_format_tree_drop(&ft);
    sessions_core_drop(c);
}

TEST(the_move_carries_what_changed) {
    struct sessions_core *c = filled();
    struct buf b;
    buf_init(&b, alloc_heap());
    struct error err;
    sessions_options_upgrade_baseline(c);
    sessions_options_set_number(c, G, STR("history-limit"), 9000);
    sessions_options_set_string(c, G, STR("status-left"), false, STR("#{window_index} left"));
    sessions_options_set_string(c, G, STR("@keep"), false, STR("kept"));
    sessions_options_set_string(c, G, STR("@other"), false, STR("also"));
    CHECK_EQ(sessions_options_array_assign(c, G, STR("update-environment"), STR("EXTRA"), &err), status_ok);
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_options_upgrade_save(c, G, &w);

    // The next build: its own defaults, then what the stream carries.
    struct sessions_core *next = filled();
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    CHECK_EQ(sessions_options_upgrade_restore(next, G, &r, &err), status_ok);
    CHECK_EQ(number(next, G, "history-limit"), 9000);
    CHECK_STR_EQ(string(next, G, "status-left"), STR("#{window_index} left"));
    CHECK_STR_EQ(string(next, G, "@keep"), STR("kept"));
    CHECK_STR_EQ(string(next, G, "@other"), STR("also"));
    CHECK(str_ends_with(text_of(&b, next, G, "update-environment", nullptr), STR(" EXTRA")));
    // One left at its start isn't carried: the count is only what changed.
    r = sessions_wire_reader_init(buf_str(&w));
    struct sessions_wire_reader o = sessions_wire_get_obj(&r);
    CHECK_EQ(sessions_wire_get_u32(&o), 5u);
    buf_drop(&w);
    buf_drop(&b);
    sessions_core_drop(next);
    sessions_core_drop(c);
}

TEST(typed_values) {
    struct sessions_core *c = filled();
    struct sessions_format_value v;
    CHECK(sessions_options_typed(alloc_heap(), c, G, STR("history-limit"), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_NUMBER);
    CHECK(v.has);
    CHECK_EQ(v.number, 2000);
    buf_drop(&v.text);
    CHECK(sessions_options_typed(alloc_heap(), c, G, STR("mouse"), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_FLAG);
    CHECK(!v.flag);
    buf_drop(&v.text);
    CHECK(sessions_options_typed(alloc_heap(), c, G, STR("status"), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_TEXT);
    CHECK_STR_EQ(buf_str(&v.text), STR("on"));
    buf_drop(&v.text);
    sessions_options_set_string(c, G, STR("@x"), false, STR("y"));
    CHECK(sessions_options_typed(alloc_heap(), c, G, STR("@x"), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_TEXT);
    CHECK_STR_EQ(buf_str(&v.text), STR("y"));
    buf_drop(&v.text);
    // Only its own.
    uint32_t s = add_session(c, "one");
    CHECK(!sessions_options_typed(alloc_heap(), c, (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = s},
                                  STR("history-limit"), &v));
    sessions_core_drop(c);
}
