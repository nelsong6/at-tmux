// Key tables (keys/bindings.rs's tests): the built-ins are kept as defaults and a reset returns to
// them; a note alone changes only the note, and a table goes when it empties. Dispatching a
// binding runs the queue, chunk 6's, and moves there.
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/key_bindings.h"
#include "sessions/registry.h"

static platform_key_code k(const char *name) {
    platform_key_code key = PLATFORM_KEYC_NONE;
    if (!sessions_key_from_name(str_from(name), &key)) {
        fault("no key %s", name);
    }
    return key;
}

// The handler a key runs in a table, or "" for none.
static str name_of(const struct sessions_core *core, const char *table, const char *key) {
    const struct sessions_binding *b = sessions_key_bindings_get(core, str_from(table), k(key));
    if (b == nullptr || b->action.kind != SESSIONS_ACTION_HANDLER) {
        return STR("");
    }
    return str_from(b->action.handler);
}

static void add(struct sessions_core *core, const char *table, const char *key, const char *note, bool repeat,
                const char *handler) {
    str n = note == nullptr ? STR("") : str_from(note);
    struct sessions_action action = sessions_action_handler(handler);
    sessions_key_bindings_add(core, str_from(table), k(key), note == nullptr ? nullptr : &n, repeat,
                              handler == nullptr ? nullptr : &action);
}

TEST(defaults_are_kept_and_reset_returns_to_them) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    sessions_registry_default_binding(core->registry, (struct sessions_default_binding){
                                                          .table = "root",
                                                          .key = "C-b",
                                                          .note = "the at menu",
                                                          .repeat = false,
                                                          .action = sessions_action_handler("at-menu"),
                                                      });
    sessions_key_bindings_init(core, false);
    CHECK_STR_EQ(name_of(core, "root", "C-b"), STR("at-menu"));
    CHECK(sessions_key_bindings_get_default(core, STR("root"), k("C-b")) != nullptr);

    add(core, "root", "C-b", nullptr, false, "mine");
    add(core, "root", "C-x", "x", false, "x");
    CHECK_STR_EQ(name_of(core, "root", "C-b"), STR("mine"));
    sessions_key_bindings_reset(core, STR("root"), k("C-b"));
    CHECK_STR_EQ(name_of(core, "root", "C-b"), STR("at-menu"));
    const struct sessions_binding *b = sessions_key_bindings_get(core, STR("root"), k("C-b"));
    CHECK(b->has_note);
    CHECK_STR_EQ(buf_str(&b->note), STR("the at menu"));
    // A key with no default is unbound by a reset.
    sessions_key_bindings_reset(core, STR("root"), k("C-x"));
    CHECK(sessions_key_bindings_get(core, STR("root"), k("C-x")) == nullptr);
    sessions_core_drop(core);
}

TEST(a_note_alone_changes_only_the_note_and_tables_go_when_empty) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    add(core, "mine", "a", nullptr, false, "a");
    add(core, "mine", "a", "noted", true, nullptr);
    const struct sessions_binding *b = sessions_key_bindings_get(core, STR("mine"), k("a"));
    CHECK(b != nullptr);
    CHECK(b->has_note);
    CHECK_STR_EQ(buf_str(&b->note), STR("noted"));
    CHECK(b->repeat);
    // Flags on a key are not part of how a table holds it.
    CHECK(sessions_key_bindings_get(core, STR("mine"), k("a") | PLATFORM_KEYC_LITERAL) != nullptr);
    sessions_key_bindings_remove(core, STR("mine"), k("a"));
    CHECK(sessions_key_bindings_table(core, STR("mine"), false) == nullptr);
    // A note for a key not bound binds nothing.
    add(core, "other", "b", "n", false, nullptr);
    CHECK(sessions_key_bindings_get(core, STR("other"), k("b")) == nullptr);
    sessions_core_drop(core);
}
