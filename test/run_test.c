// Runs (run.c): a hook a change raises runs on the loop's next pass, its function given the facts of the event it
// runs for.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/key_bindings.h"
#include "sessions/notify.h"
#include "sessions/registry.h"

// The words the hook's function was given, joined by spaces.
static struct buf split_given;

static enum sessions_cmd_result split_call(struct sessions_core *core, struct sessions_sink *sink,
                                           const struct lang_request *request) {
    (void)core;
    (void)sink;
    const struct lang_pane_split *r = lang_request_get_pane_split(request);
    for (size_t i = 0; r != nullptr && r->program != nullptr && i < r->program->argv.len; i++) {
        if (i != 0) {
            buf_put_byte(&split_given, ' ');
        }
        buf_put(&split_given, r->program->argv.items[i]);
    }
    return SESSIONS_CMD_NORMAL;
}

// pane split's place in the table, its call the test's.
static const struct sessions_command_entry split_entry = {
    .piece = "test", .noun = "pane", .verb = "split", .old_name = "split-window", .usage = "", .call = split_call};

// A program's word i from the event's field.
static void from_event(struct allocator *a, struct lang_program *program, uint32_t i, enum lang_field field) {
    struct lang_arg_from_event *arg = lang_list_push(a, &lang_arg_from_event_desc, &program->from_event);
    arg->index = i;
    arg->field = field;
}

// pane-focus-in on %2 (main's edit @1): the hook's pane split is given the pane's id and its tab's name, filled from
// the event (cmd_fill_event_args), once the loop's pass gets to it.
TEST(a_hooks_function_is_given_its_events_facts_on_the_next_pass) {
    struct sessions_core *core = world();
    struct allocator *a = core->a;
    struct error err;
    CHECK(sessions_registry_command(core->registry, STR("test"), &split_entry, &err) == status_ok);
    buf_init(&split_given, a);

    struct lang_request *r = lang_new(a, &lang_request_desc);
    struct lang_pane_split *m = lang_new(a, &lang_pane_split_desc);
    m->program = lang_new(a, &lang_program_desc);
    lang_strs_push(a, &m->program->argv, STR("show"));
    lang_strs_push(a, &m->program->argv, STR(""));
    lang_strs_push(a, &m->program->argv, STR(""));
    from_event(a, m->program, 1, lang_field_pane_id);
    from_event(a, m->program, 2, lang_field_tab_name);
    lang_request_set_pane_split(r, m);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    struct sessions_action action;
    CHECK(sessions_action_function(a, r, &action, &err) == status_ok);
    sessions_actions_push(a, &actions, action);
    struct sessions_place place = {.kind = SESSIONS_PLACE_GLOBAL_TAB};
    CHECK(sessions_options_array_add_commands(core, place, STR("pane-focus-in"), nullptr, &actions, &err) ==
          status_ok);
    sessions_actions_drop(a, &actions);

    sessions_notify_pane(core, "pane-focus-in", 2);
    EXPECT_EQ(split_given.len, 0U);
    (void)sessions_runs_pass(core);
    EXPECT_STR_EQ(buf_str(&split_given), STR("show %2 edit"));
    EXPECT(!sessions_runs_waiting(core));
    buf_drop(&split_given);
    sessions_core_drop(core);
}
