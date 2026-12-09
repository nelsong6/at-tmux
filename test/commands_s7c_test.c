// The key, option, hook, environment, config, channel, command, ix and sound commands, and their
// registration (the unit tests of commands/key.rs, option.rs, hook.rs, environment.rs, config.rs,
// channel.rs, command.rs, ix.rs, sound.rs and mod.rs): each command's body run on a test world
// with no programs, as the Rust's tests ran it with a collecting runner, and a tool's typed
// answers through the queue.
#include <ammon_test.h>

#include <errno.h>
#include <string.h>

#include "command_world.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/text.h"
#include "sessions/commands.h"
#include "sessions/keys.h"
#include "sessions/prompt.h"
#include "sessions/registry.h"

// --- What an item gave ----------------------------------------------------------------------------

// Whether the item gave exactly these lines of kind, in order.
static bool gave_strs(const struct sessions_item *item, enum sessions_out_kind kind, const str *want, size_t n) {
    size_t at = 0;
    for (size_t i = 0; i < item->nout; i++) {
        if (item->out[i].kind != kind) {
            continue;
        }
        if (at == n || !str_eq(buf_str(&item->out[i].text), want[at])) {
            return false;
        }
        at++;
    }
    return at == n;
}

static bool gave(const struct sessions_item *item, enum sessions_out_kind kind, const char *const *want, size_t n) {
    str lines[8];
    if (n > 8) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        lines[i] = str_from(want[i]);
    }
    return gave_strs(item, kind, lines, n);
}

static bool errors_are(const struct sessions_item *item, const char *const *want, size_t n) {
    return gave(item, SESSIONS_OUT_ERROR, want, n);
}

static bool printed_are(const struct sessions_item *item, const char *const *want, size_t n) {
    return gave(item, SESSIONS_OUT_PRINT, want, n);
}

static bool one_error(const struct sessions_item *item, const char *want) {
    return errors_are(item, (const char *const[]){want}, 1);
}

static bool no_errors(const struct sessions_item *item) {
    return errors_are(item, nullptr, 0);
}

// The typed answer a tool gets for one request run by its entry through the queue (taken).
static const struct lang_answer *tool_answer(struct sessions_core *core, const struct sessions_command_entry *entry,
                                             struct lang_request *request) {
    struct sessions_item *items[1] = {sessions_item_with_entry(core, entry, request)};
    struct sessions_origin o = {.has_answer = true, .answer = 1};
    sessions_queue_append_with(core, nullptr, nullptr, &o, items, 1);
    sessions_queue_run(core);
    if (core->queue->nanswered != 1) {
        return nullptr;
    }
    return core->queue->answered[0].answer;
}

// --- key (key.rs) ---------------------------------------------------------------------------------

static void key_add(struct sessions_core *core, const char *table, const char *key, struct sessions_action action,
                    const char *note, bool repeat) {
    platform_key_code k;
    CHECK(sessions_key_from_name(str_from(key), &k));
    str n = note == nullptr ? STR("") : str_from(note);
    sessions_key_bindings_add(core, str_from(table), k, note == nullptr ? nullptr : &n, repeat, &action);
}

static struct sessions_action key_kill(void) {
    struct lang_request *r = lang_new(alloc_heap(), &lang_request_desc);
    lang_request_set_kill(r, lang_new(alloc_heap(), &lang_kill_desc));
    return sessions_action_request(r);
}

// The kill action's text, as list prints it.
static void key_kill_text(struct buf *out) {
    struct sessions_action kill = key_kill();
    sessions_commands_action_text(alloc_heap(), &kill, out);
    sessions_action_drop(alloc_heap(), &kill);
}

TEST(an_unknown_key_is_refused) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_key_bind r = {.key = STR("NoSuchKey")};
    CHECK(sessions_commands_key_bind(core, item, &r) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown key: NoSuchKey"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(an_unknown_handler_is_refused) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_action action = {0};
    lang_action_set_handler(&action, STR("no-such"));
    struct lang_key_bind r = {.key = STR("C-x"), .action = &action};
    CHECK(sessions_commands_key_bind(core, item, &r) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown handler: no-such"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(unbind_says_why_unless_quiet) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_key_unbind all_with_key = {.all = true, .key = STR("a"), .has_key = true};
    sessions_commands_key_unbind(core, item, &all_with_key);
    struct lang_key_unbind no_key = {0};
    sessions_commands_key_unbind(core, item, &no_key);
    struct lang_key_unbind no_table = {.all = true, .key_table = STR("nope"), .has_key_table = true};
    sessions_commands_key_unbind(core, item, &no_table);
    struct lang_key_unbind bad = {.key = STR("NoSuchKey"), .has_key = true};
    sessions_commands_key_unbind(core, item, &bad);
    CHECK(errors_are(item,
                     (const char *const[]){"key given with -a", "missing key", "table nope doesn't exist",
                                           "unknown key: NoSuchKey"},
                     4));
    sessions_item_free(item);

    struct sessions_item *quiet = world_item(core);
    struct lang_key_unbind r = {.quiet = true};
    CHECK(sessions_commands_key_unbind(core, quiet, &r) == SESSIONS_CMD_ERROR);
    CHECK(no_errors(quiet));
    sessions_item_free(quiet);
    sessions_core_drop(core);
}

TEST(list_pads_tables_and_keys_and_marks_repeats) {
    struct sessions_core *core = world_core();
    key_add(core, "root", "C-b", sessions_action_handler("at-menu"), nullptr, false);
    key_add(core, "copy-mode", "Up", key_kill(), nullptr, true);
    struct sessions_item *item = world_item(core);
    struct lang_key_list r = {0};
    CHECK(sessions_commands_key_list(core, item, &r) == SESSIONS_CMD_NORMAL);
    struct buf first;
    buf_init(&first, alloc_heap());
    buf_put(&first, STR("key bind -r -T copy-mode Up  "));
    key_kill_text(&first);
    const str want[2] = {buf_str(&first), STR("key bind    -T root      C-b handler at-menu")};
    CHECK(gave_strs(item, SESSIONS_OUT_PRINT, want, 2));
    buf_drop(&first);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(list_of_one_key_not_bound_is_unknown) {
    struct sessions_core *core = world_core();
    key_add(core, "root", "C-b", sessions_action_handler("at-menu"), nullptr, false);
    struct sessions_item *item = world_item(core);
    struct lang_key_list r = {.key = STR("C-x"), .has_key = true};
    CHECK(sessions_commands_key_list(core, item, &r) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown key: C-x"));
    sessions_item_free(item);
    item = world_item(core);
    struct lang_key_list t = {.table = STR("nope"), .has_table = true};
    sessions_commands_key_list(core, item, &t);
    CHECK(one_error(item, "table nope doesn't exist"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(notes_list_root_then_prefix_with_their_prefix) {
    struct sessions_core *core = world_core();
    key_add(core, "root", "C-b", sessions_action_handler("at-menu"), "Open the at menu", false);
    key_add(core, "root", "C-w", key_kill(), nullptr, false);
    key_add(core, "prefix", "x", key_kill(), "Kill", false);
    struct sessions_item *item = world_item(core);
    struct lang_key_list r = {.notes_only = true, .prefix = STR("P "), .has_prefix = true};
    sessions_commands_key_list(core, item, &r);
    // The prefix option decides whether the prefix table is listed; -P only its text.
    int64_t prefix =
        sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, STR("prefix"));
    if ((uint64_t)prefix != PLATFORM_KEYC_NONE) {
        CHECK(printed_are(item, (const char *const[]){"  C-b Open the at menu", "P x   Kill"}, 2));
    } else {
        CHECK(printed_are(item, (const char *const[]){"  C-b Open the at menu"}, 1));
    }
    sessions_item_free(item);

    // -a lists a key with no note by its action.
    item = world_item(core);
    struct lang_key_list a = {.notes_only = true, .include_unnoted = true, .table = STR("root"), .has_table = true};
    sessions_commands_key_list(core, item, &a);
    struct buf second;
    buf_init(&second, alloc_heap());
    buf_put(&second, STR("C-w "));
    key_kill_text(&second);
    const str want[2] = {STR("C-b Open the at menu"), buf_str(&second)};
    CHECK(gave_strs(item, SESSIONS_OUT_PRINT, want, 2));
    buf_drop(&second);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(a_sequence_prints_its_parts_between_escaped_semicolons) {
    struct allocator *a = alloc_heap();
    struct sessions_action seq = {.kind = SESSIONS_ACTION_SEQUENCE};
    sessions_actions_init(&seq.sequence);
    sessions_actions_push(a, &seq.sequence, sessions_action_handler("a"));
    sessions_actions_push(a, &seq.sequence, sessions_action_handler("b"));
    struct buf text;
    buf_init(&text, a);
    sessions_commands_action_text(a, &seq, &text);
    CHECK_STR_EQ(buf_str(&text), STR("handler a \\; handler b"));
    buf_drop(&text);
    sessions_action_drop(a, &seq);
}

// --- option (option.rs) ---------------------------------------------------------------------------

static void option_set_args(struct sessions_option_set_args *args, const char *name, const char *value) {
    sessions_option_set_args_init(alloc_heap(), args);
    args->name = str_from(name);
    if (value != nullptr) {
        args->has_value = true;
        buf_put(&args->value, str_from(value));
    }
    args->flags = (struct sessions_scope_flags){.server = true};
}

// Sets with args (dropped), on a new item whose errors are checked against want (none for nullptr),
// its result against result unless any.
static void option_set_check(struct sessions_core *core, enum sessions_options_of of,
                             struct sessions_option_set_args *args, const char *want, bool any,
                             enum sessions_cmd_result result) {
    struct sessions_item *item = world_item(core);
    enum sessions_cmd_result got = sessions_commands_option_set(core, item, of, args);
    bool said = want == nullptr ? no_errors(item) : one_error(item, want);
    sessions_item_free(item);
    sessions_option_set_args_drop(alloc_heap(), args);
    CHECK(said);
    CHECK(any || got == result);
}

TEST(an_unknown_option_is_invalid_and_quiet_says_nothing) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    option_set_args(&args, "no-such-thing", "1");
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "invalid option: no-such-thing", false, SESSIONS_CMD_ERROR);
    option_set_args(&args, "no-such-thing", "1");
    args.quiet = true;
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, nullptr, false, SESSIONS_CMD_NORMAL);
    sessions_core_drop(core);
}

TEST(a_prefix_of_two_options_is_ambiguous) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    // "status-" starts status-left, status-right, ...
    option_set_args(&args, "status-", "x");
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "ambiguous option: status-", true, SESSIONS_CMD_NORMAL);
    sessions_core_drop(core);
}

TEST(an_index_on_a_user_option_is_not_an_array) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    option_set_args(&args, "@x[1]", "v");
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "not an array: @x[1]", true, SESSIONS_CMD_NORMAL);
    sessions_core_drop(core);
}

TEST(a_user_option_needs_a_value) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    option_set_args(&args, "@x", nullptr);
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "empty value", false, SESSIONS_CMD_ERROR);
    sessions_core_drop(core);
}

TEST(a_session_option_with_no_session_says_so) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    option_set_args(&args, "base-index", "1");
    args.flags = (struct sessions_scope_flags){0};
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "no current session", true, SESSIONS_CMD_NORMAL);
    option_set_args(&args, "base-index", "1");
    args.flags = (struct sessions_scope_flags){0};
    struct lang_target target = {0};
    lang_target_set_spec(&target, STR("nosuch"));
    args.target = &target;
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, "no such session: nosuch", true, SESSIONS_CMD_NORMAL);
    sessions_core_drop(core);
}

TEST(unsetting_what_is_not_held_does_nothing) {
    struct sessions_core *core = world_core();
    struct sessions_option_set_args args;
    option_set_args(&args, "@never", nullptr);
    args.unset = true;
    option_set_check(core, SESSIONS_OF_OPTIONS, &args, nullptr, false, SESSIONS_CMD_NORMAL);
    sessions_core_drop(core);
}

static bool value_text_is(const struct lang_value *v, const char *want) {
    struct buf text;
    buf_init(&text, alloc_heap());
    bool has = sessions_commands_value_text(v, &text);
    bool ok = want == nullptr ? !has : has && str_eq(buf_str(&text), str_from(want));
    buf_drop(&text);
    return ok;
}

TEST(values_read_as_their_text) {
    struct lang_value flag = {0};
    lang_value_set_flag(&flag, true);
    CHECK(value_text_is(&flag, "on"));
    struct lang_value number = {0};
    lang_value_set_number(&number, -3);
    CHECK(value_text_is(&number, "-3"));
    struct lang_unset nothing = {0};
    struct lang_value unset = {0};
    lang_value_set_unset(&unset, &nothing);
    CHECK(value_text_is(&unset, nullptr));
    struct lang_option_set r = {.name = STR("@a"), .value = &unset, .scope = lang_option_scope_server};
    struct sessions_option_set_args s;
    sessions_option_set_args_init(alloc_heap(), &s);
    sessions_commands_option_read_set(&r, &s);
    CHECK(s.unset && s.flags.server && !s.has_value);
    sessions_option_set_args_drop(alloc_heap(), &s);
}

TEST(show_of_an_unknown_user_option_is_invalid) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct sessions_option_show_args args = {
        .has_name = true, .name = STR("@nope"), .flags = {.server = true}};
    CHECK(sessions_commands_option_show(core, item, SESSIONS_OF_OPTIONS, &args) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "invalid option: @nope"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(show_prints_a_number_and_a_flag_as_the_c_does) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct sessions_option_show_args base = {.has_name = true, .name = STR("base-index"), .flags = {.global = true}};
    struct sessions_option_show_args mouse = {.has_name = true, .name = STR("mouse"), .flags = {.global = true}};
    sessions_commands_option_show(core, item, SESSIONS_OF_OPTIONS, &base);
    sessions_commands_option_show(core, item, SESSIONS_OF_OPTIONS, &mouse);
    mouse.value_only = true;
    sessions_commands_option_show(core, item, SESSIONS_OF_OPTIONS, &mouse);
    CHECK(no_errors(item));
    struct sessions_place global = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    int64_t b = sessions_options_get_number(core, global, STR("base-index"));
    const char *m = sessions_options_get_number(core, global, STR("mouse")) != 0 ? "on" : "off";
    struct buf l0;
    struct buf l1;
    buf_init(&l0, alloc_heap());
    buf_init(&l1, alloc_heap());
    buf_format(&l0, "base-index %lld", (long long)b);
    buf_format(&l1, "mouse %s", m);
    const str want[3] = {buf_str(&l0), buf_str(&l1), str_from(m)};
    CHECK(gave_strs(item, SESSIONS_OUT_PRINT, want, 3));
    buf_drop(&l1);
    buf_drop(&l0);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(a_tool_gets_options_typed) {
    struct sessions_core *core = world_core();
    struct allocator *a = alloc_heap();
    struct lang_option_show *m = lang_new(a, &lang_option_show_desc);
    m->name = lang_str_copy(a, STR("mouse"));
    m->has_name = true;
    m->global = true;
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_option_show(r, m);
    const struct lang_answer *answer = tool_answer(core, &sessions_cmd_option_show, r);
    CHECK(answer != nullptr && answer->answer_case == lang_answer_is_options);
    if (answer != nullptr && answer->answer_case == lang_answer_is_options) {
        const struct lang_options *o = lang_answer_get_options(answer);
        CHECK(o->options.len >= 1);
        CHECK_STR_EQ(o->options.items[0].name, STR("mouse"));
        CHECK(o->options.items[0].value->value_case == lang_value_is_flag);
    }
    sessions_core_drop(core);
}

TEST(show_all_lists_hooks_only_for_hook_show) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct sessions_option_show_args args = {.flags = {.global = true}};
    sessions_commands_option_show(core, item, SESSIONS_OF_HOOKS, &args);
    CHECK(item->nout != 0);
    for (size_t i = 0; i < item->nout; i++) {
        CHECK(item->out[i].kind == SESSIONS_OUT_PRINT);
        str line = buf_str(&item->out[i].text);
        size_t end = 0;
        while (end < line.len && line.ptr[end] != '[' && line.ptr[end] != ' ') {
            end++;
        }
        str name = str_slice(line, 0, end);
        bool hook = false;
        for (size_t k = 0; k < sessions_options_table_count(core) && !hook; k++) {
            const struct sessions_option_entry *e = sessions_options_table_at(core, k);
            hook = (e->flags & SESSIONS_OPTION_IS_HOOK) != 0 && str_eq(str_from(e->name), name);
        }
        CHECK(hook);
    }
    sessions_item_free(item);
    sessions_core_drop(core);
}

// --- hook (hook.rs) -------------------------------------------------------------------------------

TEST(a_hook_set_with_an_unknown_handler_is_refused) {
    struct sessions_core *core = world_core();
    struct lang_action action = {0};
    lang_action_set_handler(&action, STR("nope"));
    struct lang_hook_set r = {.hook = STR("after-new-window"), .action = &action};
    struct sessions_option_set_args args;
    sessions_option_set_args_init(alloc_heap(), &args);
    struct error err;
    CHECK(sessions_commands_hook_read_set(core, &r, &args, &err) == status_failed);
    CHECK_STR_EQ(error_text(&err), STR("unknown handler: nope"));
    sessions_option_set_args_drop(alloc_heap(), &args);
    sessions_core_drop(core);
}

TEST(a_global_hook_with_a_request_is_held_typed) {
    struct sessions_core *core = world_core();
    struct allocator *a = alloc_heap();
    const char *hook = nullptr;
    for (size_t k = 0; k < sessions_options_table_count(core) && hook == nullptr; k++) {
        const struct sessions_option_entry *e = sessions_options_table_at(core, k);
        if ((e->flags & SESSIONS_OPTION_IS_HOOK) != 0 && (e->scope & SESSIONS_SCOPE_SESSION) != 0) {
            hook = e->name;
        }
    }
    CHECK(hook != nullptr);
    struct lang_request *request = lang_new(a, &lang_request_desc);
    lang_request_set_kill(request, lang_new(a, &lang_kill_desc));
    struct lang_action action = {0};
    lang_action_set_request(&action, request);
    struct lang_hook_set r = {.hook = str_from(hook), .global = true, .action = &action};
    struct sessions_option_set_args args;
    sessions_option_set_args_init(a, &args);
    struct error err;
    CHECK(sessions_commands_hook_read_set(core, &r, &args, &err) == status_ok);
    lang_free(a, &lang_request_desc, request);
    struct sessions_item *item = world_item(core);
    sessions_commands_option_set(core, item, SESSIONS_OF_HOOKS, &args);
    CHECK(no_errors(item));
    sessions_item_free(item);
    sessions_option_set_args_drop(a, &args);

    const struct sessions_option_item *o = sessions_options_get_item(
        core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, str_from(hook), nullptr);
    CHECK(o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY);
    if (o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY) {
        uint32_t zero = 0;
        const struct sessions_option_array_item *it = sessions_map_find(&o->value.array, &zero);
        CHECK(it != nullptr && it->value.kind == SESSIONS_VALUE_COMMANDS && it->value.commands.len == 1);
        if (it != nullptr && it->value.commands.len == 1) {
            const struct sessions_action *held = &it->value.commands.items[0];
            CHECK(held->kind == SESSIONS_ACTION_REQUEST && held->request->request_case == lang_request_is_kill);
        }
    }
    sessions_core_drop(core);
}

// --- environment (environment.rs) -----------------------------------------------------------------

// Sets a global variable on a new item, which is returned (freed by the caller).
static struct sessions_item *env_set_global(struct sessions_core *core, const char *name, const char *value,
                                            bool hidden) {
    struct sessions_item *item = world_item(core);
    struct lang_environment_set r = {.name = str_from(name),
                                     .value = value == nullptr ? STR("") : str_from(value),
                                     .has_value = value != nullptr,
                                     .global = true,
                                     .hidden = hidden};
    sessions_commands_environment_set(core, item, &r);
    return item;
}

static bool env_set_error(struct sessions_core *core, const char *name, const char *value, const char *want) {
    struct sessions_item *item = env_set_global(core, name, value, false);
    bool ok = one_error(item, want);
    sessions_item_free(item);
    return ok;
}

TEST(names_are_checked_before_anything_else) {
    struct sessions_core *core = world_core();
    CHECK(env_set_error(core, "", "v", "empty variable name"));
    CHECK(env_set_error(core, "A=B", "v", "variable name contains ="));
    CHECK(env_set_error(core, "A", nullptr, "no value specified"));
    sessions_core_drop(core);
}

TEST(without_g_a_session_is_needed) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_environment_set r = {.name = STR("A"), .value = STR("1"), .has_value = true};
    CHECK(sessions_commands_environment_set(core, item, &r) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "no current session"));
    sessions_item_free(item);
    item = world_item(core);
    struct lang_target target = {0};
    lang_target_set_spec(&target, STR("nope"));
    struct lang_environment_show s = {.session = &target};
    CHECK(sessions_commands_environment_show(core, item, &s) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "no such session: nope"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

static bool env_show_all_is(const struct sessions_core *core, bool hidden, bool shell, const char *const *want,
                            size_t n) {
    struct sessions_item *item = world_item((struct sessions_core *)core);
    struct lang_environment_show r = {.global = true, .hidden = hidden, .shell_form = shell};
    sessions_commands_environment_show(core, item, &r);
    bool ok = printed_are(item, want, n);
    sessions_item_free(item);
    return ok;
}

TEST(set_show_unset_and_remove_as_the_c) {
    struct sessions_core *core = world_core();
    sessions_item_free(env_set_global(core, "ZED", "a \"$b\"", false));
    sessions_item_free(env_set_global(core, "SECRET", "s", true));
    struct sessions_item *item = world_item(core);
    struct lang_environment_set gone = {.name = STR("GONE"), .global = true, .remove = true};
    sessions_commands_environment_set(core, item, &gone);
    struct lang_environment_set x = {
        .name = STR("X"), .value = STR("v"), .has_value = true, .global = true, .unset = true};
    sessions_commands_environment_set(core, item, &x);
    CHECK(one_error(item, "can't specify a value with -u"));
    sessions_item_free(item);

    CHECK(env_show_all_is(core, false, false, (const char *const[]){"-GONE", "ZED=a \"$b\""}, 2));
    CHECK(env_show_all_is(core, false, true,
                          (const char *const[]){"unset GONE;", "ZED=\"a \\\"\\$b\\\"\"; export ZED;"}, 2));
    CHECK(env_show_all_is(core, true, false, (const char *const[]){"SECRET=s"}, 1));

    item = world_item(core);
    struct lang_environment_show nope = {.global = true, .name = STR("NOPE"), .has_name = true};
    sessions_commands_environment_show(core, item, &nope);
    CHECK(one_error(item, "unknown variable: NOPE"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(a_tool_gets_variables_typed) {
    struct sessions_core *core = world_core();
    sessions_item_free(env_set_global(core, "A", "1", false));
    struct allocator *a = alloc_heap();
    struct lang_environment_show *m = lang_new(a, &lang_environment_show_desc);
    m->global = true;
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_environment_show(r, m);
    const struct lang_answer *answer = tool_answer(core, &sessions_cmd_environment_show, r);
    CHECK(answer != nullptr && answer->answer_case == lang_answer_is_environment);
    if (answer != nullptr && answer->answer_case == lang_answer_is_environment) {
        const struct lang_environment *e = lang_answer_get_environment(answer);
        CHECK(e->variables.len >= 1);
        CHECK_STR_EQ(e->variables.items[0].name, STR("A"));
        CHECK(e->variables.items[0].has_value);
        CHECK_STR_EQ(e->variables.items[0].value, STR("1"));
    }
    sessions_core_drop(core);
}

// --- channel (channel.rs) -------------------------------------------------------------------------

// An item of command client 1.
static struct sessions_item *client_item(struct sessions_core *core) {
    struct sessions_item *item = world_item(core);
    item->has_client = true;
    item->client = 1;
    return item;
}

// What the tool callbacks were woken with, in order.
struct channel_seen {
    bool done[8];
    size_t n;
};

static void channel_test_wake(struct sessions_core *core, uint64_t token, void *data, bool done) {
    (void)core;
    (void)token;
    struct channel_seen *seen = data;
    if (seen->n < 8) {
        seen->done[seen->n++] = done;
    }
}

static bool seen_is(const struct channel_seen *seen, const bool *want, size_t n) {
    if (seen->n != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (seen->done[i] != want[i]) {
            return false;
        }
    }
    return true;
}

static bool woken_is(const struct sessions_core *core, const char *const *want, size_t n) {
    if (sessions_channel_woken_count(core) != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!str_eq(sessions_channel_woken_at(core, i), str_from(want[i]))) {
            return false;
        }
    }
    return true;
}

TEST(a_wait_with_no_client_or_lock_is_refused) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    CHECK(sessions_channel_wait(core, item, STR("c")) == SESSIONS_CMD_ERROR);
    CHECK(sessions_channel_lock(core, item, STR("c")) == SESSIONS_CMD_ERROR);
    CHECK(sessions_channel_unlock(core, item, STR("c")) == SESSIONS_CMD_ERROR);
    CHECK(errors_are(item, (const char *const[]){"not able to wait", "not able to lock", "channel c not locked"}, 3));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(a_signal_nobody_waits_for_is_kept_for_the_next_wait_then_goes) {
    struct sessions_core *core = world_core();
    CHECK(sessions_channel_signal(core, STR("c")) == SESSIONS_CMD_NORMAL);
    CHECK(woken_is(core, (const char *const[]){"c"}, 1));
    struct sessions_item *first = client_item(core);
    CHECK(sessions_channel_wait(core, first, STR("c")) == SESSIONS_CMD_NORMAL);
    CHECK_EQ(sessions_channel_count(core), 0);
    struct sessions_item *second = client_item(core);
    CHECK(sessions_channel_wait(core, second, STR("c")) == SESSIONS_CMD_WAIT);
    sessions_item_free(second);
    sessions_item_free(first);
    sessions_core_drop(core);
}

TEST(a_signal_wakes_every_tool_waiting) {
    struct sessions_core *core = world_core();
    struct channel_seen seen = {0};
    CHECK(!sessions_channel_tool(core, STR("c"), false, 7, channel_test_wake, &seen));
    CHECK(!sessions_channel_tool(core, STR("c"), false, 8, channel_test_wake, &seen));
    sessions_channel_signal(core, STR("c"));
    CHECK(seen_is(&seen, (const bool[]){true, true}, 2));
    // As the C: a channel whose waiters were woken was never "woken" itself, so it stays, and the
    // next wait waits.
    const struct sessions_channel *ch = sessions_channel_find(core, STR("c"));
    CHECK(ch != nullptr && ch->waiters.len == 0 && !ch->woken);
    sessions_core_drop(core);
}

TEST(a_lock_passes_to_the_next_locker_in_order) {
    struct sessions_core *core = world_core();
    struct channel_seen seen = {0};
    struct sessions_item *one = client_item(core);
    CHECK(sessions_channel_lock(core, one, STR("l")) == SESSIONS_CMD_NORMAL);
    CHECK(!sessions_channel_tool(core, STR("l"), true, 5, channel_test_wake, &seen));
    struct sessions_item *two = client_item(core);
    CHECK(sessions_channel_unlock(core, two, STR("l")) == SESSIONS_CMD_NORMAL);
    CHECK(seen_is(&seen, (const bool[]){true}, 1));
    // The locker holds it.
    CHECK(sessions_channel_find(core, STR("l"))->locked);
    struct sessions_item *three = client_item(core);
    sessions_channel_unlock(core, three, STR("l"));
    // Unlocked; kept, as the C keeps it.
    CHECK(!sessions_channel_find(core, STR("l"))->locked);
    sessions_item_free(three);
    sessions_item_free(two);
    sessions_item_free(one);
    sessions_core_drop(core);
}

TEST(a_latch_wakes_waiters_and_every_later_wait_until_off) {
    struct sessions_core *core = world_core();
    struct channel_seen seen = {0};
    sessions_channel_tool(core, STR("r"), false, 1, channel_test_wake, &seen);
    sessions_channel_latch(core, STR("r"), true);
    CHECK(seen_is(&seen, (const bool[]){true}, 1));
    CHECK(sessions_channel_tool(core, STR("r"), false, 2, channel_test_wake, &seen));
    CHECK(sessions_channel_tool(core, STR("r"), false, 3, channel_test_wake, &seen));
    // A latched channel is its owner's.
    CHECK(woken_is(core, nullptr, 0));
    sessions_channel_latch(core, STR("r"), false);
    CHECK(!sessions_channel_tool(core, STR("r"), false, 4, channel_test_wake, &seen));
    sessions_core_drop(core);
}

TEST(cancel_and_flush) {
    struct sessions_core *core = world_core();
    struct channel_seen seen = {0};
    sessions_channel_tool(core, STR("a"), false, 1, channel_test_wake, &seen);
    sessions_channel_tool(core, STR("a"), false, 2, channel_test_wake, &seen);
    CHECK_EQ(sessions_channel_cancel(core, 1), 1);
    sessions_channel_flush(core);
    CHECK(seen_is(&seen, (const bool[]){false}, 1));
    CHECK_EQ(sessions_channel_count(core), 0);
    sessions_core_drop(core);
}

TEST(carried_woken_channels_wait_for_the_next_wait) {
    struct sessions_core *core = world_core();
    sessions_channel_carry_woken(core, STR("x"));
    CHECK(woken_is(core, (const char *const[]){"x"}, 1));
    sessions_core_drop(core);
}

// --- ix (ix.rs) -----------------------------------------------------------------------------------

TEST(access_needs_a_user) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_ix_access r = {0};
    CHECK(sessions_commands_ix_access(core, item, &r) == SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "missing user argument"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

static enum sessions_cmd_result ix_test_nothing(struct sessions_core *core, struct sessions_item *item) {
    (void)core;
    (void)item;
    return SESSIONS_CMD_NORMAL;
}

TEST(ix_is_a_shared_noun) {
    struct sessions_registry r;
    sessions_registry_init(&r, alloc_heap());
    struct error err;
    CHECK(sessions_commands_register_s7c(&r, &err) == status_ok);
    static const struct sessions_command_entry move = {
        .piece = "move", .noun = "ix", .verb = "move", .usage = "", .exec = ix_test_nothing};
    CHECK(sessions_registry_command(&r, STR("move"), &move, &err) == status_ok);
    CHECK(sessions_registry_find(&r, STR("ix"), STR("move")) == &move);
    CHECK(sessions_registry_find(&r, STR("ix"), STR("end")) == &sessions_cmd_ix_end);
    sessions_registry_drop(&r);
}

// --- sound (sound.rs) -----------------------------------------------------------------------------

static bool sound_seen_never(const struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    return false;
}

static bool sound_seen_always(const struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    return true;
}

// Whether decide plays (want nullptr) or holds back with this why.
static bool sound_decides(const struct sessions_core *core, bool has_tab,
                          bool (*seen)(const struct sessions_core *, uint32_t), const char *want) {
    struct sessions_item *item = world_item((struct sessions_core *)core);
    struct buf why;
    buf_init(&why, alloc_heap());
    bool play = sessions_sound_decide(core, item, nullptr, has_tab, 1, seen, &why);
    bool ok = want == nullptr ? play : !play && str_eq(buf_str(&why), str_from(want));
    buf_drop(&why);
    sessions_item_free(item);
    return ok;
}

TEST(the_mute_holds_a_sound_back_and_unsetting_it_lets_it_through) {
    struct sessions_core *core = world_core();
    struct sessions_place server = {.kind = SESSIONS_PLACE_SERVER};
    CHECK(sound_decides(core, false, sound_seen_never, nullptr));
    sessions_options_set_string(core, server, STR(SESSIONS_SOUND_MUTED_OPTION), false, STR("1"));
    CHECK(sound_decides(core, false, sound_seen_never, "muted"));
    struct error err;
    CHECK(sessions_options_remove_or_default(core, server, STR(SESSIONS_SOUND_MUTED_OPTION), nullptr, &err) ==
          status_ok);
    CHECK(sound_decides(core, false, sound_seen_never, nullptr));
    sessions_core_drop(core);
}

TEST(a_tab_being_looked_at_holds_its_sound) {
    struct sessions_core *core = world_core();
    CHECK(sound_decides(core, true, sound_seen_always, "the window is being looked at"));
    // No -t, no tab.
    CHECK(sound_decides(core, false, sound_seen_always, nullptr));
    sessions_core_drop(core);
}

#ifndef __APPLE__
static bool sound_test_have(str p) {
    return str_eq(p, STR("/b/paplay")) || str_eq(p, STR("/c/aplay"));
}

TEST(the_first_player_on_the_path_plays) {
    str player;
    CHECK(sessions_sound_find_player(STR("/a::/b:/c"), sound_test_have, &player));
    CHECK_STR_EQ(player, STR("paplay"));
    CHECK(!sessions_sound_find_player(STR("/a"), sound_test_have, &player));
}
#endif

// --- config (config.rs) ---------------------------------------------------------------------------

static bool config_pattern_is(const char *cwd, const char *path, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_config_pattern(str_from(cwd), str_from(path), &out);
    bool ok = str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return ok;
}

TEST(a_relative_path_is_from_the_client_folder) {
    CHECK(config_pattern_is("/home/n", "a.conf", "/home/n/a.conf"));
    CHECK(config_pattern_is("/home/n", "/etc/a.conf", "/etc/a.conf"));
}

#ifdef _WIN32
TEST(a_drive_path_is_absolute_and_msys_escapes_go) {
    CHECK(sessions_config_is_absolute(STR("C:/x")));
    CHECK(sessions_config_is_absolute(STR("C\\:/x")));
    CHECK(config_pattern_is("D:/w", "C\\:/foo", "C:/foo"));
    CHECK(config_pattern_is("D:/w", "x.conf", "D:/w/x.conf"));
}
#else
// Whether glob gives exactly these files (each base/name), or ENOENT for want nullptr.
static bool config_glob_is(str base, const char *typed, const char *const *want, size_t n) {
    struct platform_buf_list found;
    platform_buf_list_init(&found, alloc_heap());
    int32_t error = 0;
    bool ok;
    if (sessions_config_glob(base, str_from(typed), &found, &error) != status_ok) {
        ok = want == nullptr && error == ENOENT;
    } else {
        ok = want != nullptr && found.len == n;
        struct buf path;
        buf_init(&path, alloc_heap());
        for (size_t i = 0; ok && i < n; i++) {
            buf_clear(&path);
            buf_format(&path, "%.*s/%s", (int)base.len, base.ptr, want[i]);
            ok = str_eq(buf_str(&found.items[i]), buf_str(&path));
        }
        buf_drop(&path);
    }
    platform_buf_list_drop(&found);
    return ok;
}

TEST(glob_matches_files_in_order_and_none_is_enoent) {
    struct buf dir;
    buf_init(&dir, alloc_heap());
    platform_temp_dir(&dir);
    buf_format(&dir, "/s7c-glob-%u", platform_process_id());
    struct buf sub;
    buf_init(&sub, alloc_heap());
    buf_format(&sub, "%.*s/conf.d", (int)dir.len, buf_str(&dir).ptr);
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    struct buf file;
    buf_init(&file, alloc_heap());
    const char *const files[] = {"b.conf", "a.conf", "c.txt", ".hidden.conf"};
    for (size_t i = 0; i < 4; i++) {
        buf_clear(&file);
        buf_format(&file, "%.*s/%s", (int)sub.len, buf_str(&sub).ptr, files[i]);
        CHECK(platform_file_write(buf_str(&file), STR(""), &err) == status_ok);
    }
    str base = buf_str(&dir);
    CHECK(config_glob_is(base, "conf.d/*.conf", (const char *const[]){"conf.d/a.conf", "conf.d/b.conf"}, 2));
    CHECK(config_glob_is(base, "conf.d/none*.conf", nullptr, 0));
    CHECK(config_glob_is(base, "missing.conf", nullptr, 0));
    CHECK(config_glob_is(base, "conf.d/c.txt", (const char *const[]){"conf.d/c.txt"}, 1));
    CHECK(platform_dir_remove_all(base, &err) == status_ok);
    buf_drop(&file);
    buf_drop(&sub);
    buf_drop(&dir);
}
#endif

// --- command (command.rs) -------------------------------------------------------------------------

// Whether the prompts (and their inputs) are these, in order.
static bool prompts_are(const struct lang_command_prompt *r, const char *const *prompts, const char *const *inputs,
                        size_t n) {
    struct platform_buf_list p;
    struct platform_buf_list in;
    platform_buf_list_init(&p, alloc_heap());
    platform_buf_list_init(&in, alloc_heap());
    sessions_commands_prompts(alloc_heap(), r, &p, &in);
    bool ok = p.len == n && in.len == n;
    for (size_t i = 0; ok && i < n; i++) {
        ok = str_eq(buf_str(&p.items[i]), str_from(prompts[i])) && str_eq(buf_str(&in.items[i]), str_from(inputs[i]));
    }
    platform_buf_list_drop(&in);
    platform_buf_list_drop(&p);
    return ok;
}

TEST(prompts_split_with_their_inputs) {
    struct lang_command_prompt r = {
        .prompts = STR("Name,Index"), .has_prompts = true, .inputs = STR("a"), .has_inputs = true};
    CHECK(prompts_are(&r, (const char *const[]){"Name ", "Index "}, (const char *const[]){"a", ""}, 2));
    struct lang_command_prompt none = {0};
    CHECK(prompts_are(&none, (const char *const[]){":"}, (const char *const[]){""}, 1));
    struct lang_command_prompt literal = {.prompts = STR("a,b"),
                                          .has_prompts = true,
                                          .inputs = STR("x,y"),
                                          .has_inputs = true,
                                          .literal_inputs = true};
    CHECK(prompts_are(&literal, (const char *const[]){"a,b"}, (const char *const[]){"x,y"}, 1));
}

TEST(a_template_prompts_with_its_command_name) {
    struct lang_command_prompt r = {.template = STR("tab rename '%%'")};
    CHECK(prompts_are(&r, (const char *const[]){"(tab rename) "}, (const char *const[]){""}, 1));
}

TEST(the_first_flag_given_is_the_prompts_kind) {
    struct lang_command_prompt r = {.one_key = true, .numeric = true};
    CHECK_EQ(sessions_commands_prompt_flags(&r), SESSIONS_PROMPT_SINGLE);
    struct lang_command_prompt k = {.key_name = true, .on_change = true};
    CHECK_EQ(sessions_commands_prompt_flags(&k), SESSIONS_PROMPT_KEY);
}

TEST(confirm_keys_and_answers) {
    char key = 0;
    CHECK(sessions_commands_confirm_key(nullptr, &key) && key == 'y');
    str q = STR("q");
    CHECK(sessions_commands_confirm_key(&q, &key) && key == 'q');
    str qq = STR("qq");
    CHECK(!sessions_commands_confirm_key(&qq, &key));
    str tab = STR("\t");
    CHECK(!sessions_commands_confirm_key(&tab, &key));
    CHECK(sessions_commands_confirms(STR("y"), 'y', false));
    CHECK(!sessions_commands_confirms(STR("n"), 'y', true));
    CHECK(sessions_commands_confirms(STR("\r"), 'y', true));
    CHECK(!sessions_commands_confirms(STR("\r"), 'y', false));
    CHECK(!sessions_commands_confirms(STR(""), 'y', true));
}

TEST(a_confirm_of_an_unknown_handler_is_refused) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_action *action = lang_new(alloc_heap(), &lang_action_desc);
    lang_action_set_handler(action, lang_str_copy(alloc_heap(), STR("nope")));
    struct lang_command_confirm r = {.action = action};
    CHECK_EQ(sessions_commands_command_confirm(core, item, 1, &r), SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown handler: nope"));
    lang_free(alloc_heap(), &lang_action_desc, action);
    sessions_item_free(item);
    sessions_core_drop(core);
}

// The command entries registered as command.rs's register did.
static void command_register(struct sessions_core *core) {
    const struct sessions_command_entry *const entries[] = {
        &sessions_cmd_command_prompt, &sessions_cmd_command_confirm, &sessions_cmd_command_list,
        &sessions_cmd_command_history, &sessions_cmd_command_clear_history};
    struct error err;
    for (size_t i = 0; i < sizeof entries / sizeof entries[0]; i++) {
        CHECK(sessions_registry_command(core->registry, STR("sessions"), entries[i], &err) == status_ok);
    }
}

// A list request of these words (the caller's).
static struct lang_command_list command_list_of(str *words, size_t n) {
    return (struct lang_command_list){.command = {.items = words, .len = n}};
}

TEST(list_names_each_command_with_its_old_names_and_usage) {
    struct sessions_core *core = world_core();
    command_register(core);
    struct sessions_item *item = world_item(core);
    str words[] = {STR("command"), STR("list")};
    struct lang_command_list r = command_list_of(words, 2);
    CHECK_EQ(sessions_commands_command_list(core, item, &r), SESSIONS_CMD_NORMAL);
    const struct lang_command *list = lang_command_named(STR("command list"));
    CHECK(list != nullptr);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "command list (list-commands, lscm) %s", list->usage);
    str line = buf_str(&want);
    CHECK(gave_strs(item, SESSIONS_OUT_PRINT, &line, 1));
    buf_drop(&want);
    sessions_item_free(item);

    item = world_item(core);
    struct lang_command_list all = {0};
    CHECK_EQ(sessions_commands_command_list(core, item, &all), SESSIONS_CMD_NORMAL);
    size_t printed = 0;
    bool spelling = false;
    for (size_t i = 0; i < item->nout; i++) {
        if (item->out[i].kind != SESSIONS_OUT_PRINT) {
            continue;
        }
        printed++;
        str text = buf_str(&item->out[i].text);
        spelling = spelling || (text.len >= 15 && memcmp(text.ptr, "channel signal ", 15) == 0);
    }
    CHECK(printed >= lang_command_count);
    // Spellings are listed.
    CHECK(spelling);
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(list_of_unknown_or_extra_words_is_an_error) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    str nosuch[] = {STR("nosuch")};
    struct lang_command_list r = command_list_of(nosuch, 1);
    CHECK_EQ(sessions_commands_command_list(core, item, &r), SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown command: nosuch"));
    sessions_item_free(item);
    item = world_item(core);
    str extra[] = {STR("command"), STR("list"), STR("extra")};
    r = command_list_of(extra, 3);
    CHECK_EQ(sessions_commands_command_list(core, item, &r), SESSIONS_CMD_ERROR);
    CHECK(one_error(item, "unknown command: command"));
    sessions_item_free(item);
    sessions_core_drop(core);
}

TEST(an_unknown_history_type_is_invalid) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = world_item(core);
    struct lang_command_history h = {.prompt_type = STR("nope"), .has_prompt_type = true};
    CHECK_EQ(sessions_commands_command_history(core, item, &h), SESSIONS_CMD_ERROR);
    struct lang_command_clear_history c = {.prompt_type = STR("nope"), .has_prompt_type = true};
    CHECK_EQ(sessions_commands_command_clear_history(core, item, &c), SESSIONS_CMD_ERROR);
    CHECK(errors_are(item, (const char *const[]){"invalid type: nope", "invalid type: nope"}, 2));
    sessions_item_free(item);
    sessions_core_drop(core);
}

// --- Registration (mod.rs) ------------------------------------------------------------------------

// Every area's commands register together with no noun or verb twice.
TEST(every_command_registers_once) {
    struct sessions_registry r;
    sessions_registry_init(&r, alloc_heap());
    struct error err;
    CHECK(sessions_commands_register(&r, &err) == status_ok);
    CHECK(sessions_registry_find(&r, STR("pane"), STR("split")) != nullptr);
    CHECK(sessions_registry_find(&r, STR("session"), STR("close")) != nullptr);
    CHECK(sessions_registry_find(&r, STR("config"), STR("load")) == &sessions_cmd_config_load);
    CHECK(sessions_registry_find(&r, STR("command"), STR("prompt")) == &sessions_cmd_command_prompt);
    sessions_registry_drop(&r);
}
