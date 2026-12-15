// The command queue (command/queue.rs's tests): order, groups, waits, the current target, handlers,
// sequences, tools' answers, after- and notified hooks and batches. The tests with clients wait for clients
// (chunk 10).
#include <test_harness.h>

#include "command_world.h"
#include "sessions/keys.h"
#include "sessions/notify.h"
#include "sessions/options.h"
#include "sessions/registry.h"

// What ran, each joined by `|`.
static struct buf ran_text;

static void note(str s) {
    if (ran_text.a == nullptr) {
        buf_init(&ran_text, alloc_heap());
    }
    if (ran_text.len != 0) {
        buf_put_byte(&ran_text, '|');
    }
    buf_put(&ran_text, s);
}

// Whether what ran is want; clears it.
static bool ran_is(const char *want) {
    bool same = str_eq(ran_text.a == nullptr ? (str){0} : buf_str(&ran_text), str_from(want));
    if (ran_text.a != nullptr) {
        buf_drop(&ran_text);
    }
    ran_text = (struct buf){0};
    return same;
}

// A request whose message names the test command it is.
static struct lang_request *req(const char *text) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = lang_new(a, &lang_request_desc);
    struct lang_message_show *m = lang_new(a, &lang_message_show_desc);
    m->text = lang_str_copy(a, str_from(text));
    lang_request_set_message_show(r, m);
    return r;
}

static str text_of(const struct sessions_item *item) {
    const struct lang_message_show *m =
        item->request == nullptr ? nullptr : lang_request_get_message_show(item->request);
    return m == nullptr ? (str){0} : m->text;
}

static enum sessions_cmd_result run_ok(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_pane_split *split = lang_request_get_pane_split(item->request);
    if (split != nullptr) {
        struct buf b;
        buf_init(&b, alloc_heap());
        for (size_t i = 0; i < split->program->argv.len; i++) {
            if (i != 0) {
                buf_put_byte(&b, ',');
            }
            buf_put(&b, split->program->argv.items[i]);
        }
        note(buf_str(&b));
        buf_drop(&b);
        return SESSIONS_CMD_NORMAL;
    }
    str t = text_of(item);
    note(t);
    if (str_eq(t, STR("fail"))) {
        sessions_item_error(item, STR("it failed"));
        return SESSIONS_CMD_ERROR;
    }
    if (str_eq(t, STR("wait"))) {
        return SESSIONS_CMD_WAIT;
    }
    if (str_eq(t, STR("print"))) {
        sessions_item_print(item, STR("printed"));
        return SESSIONS_CMD_NORMAL;
    }
    if (str_eq(t, STR("failed answer"))) {
        // An error, then an answer: the error stays.
        sessions_item_error(item, STR("x"));
        sessions_item_answer(item, sessions_answer_error(core->a, lang_error_failed, STR("y")));
        struct lang_answer *done = lang_new(core->a, &lang_answer_desc);
        lang_answer_set_done(done, lang_new(core->a, &lang_done_desc));
        sessions_item_answer(item, done);
        return SESSIONS_CMD_NORMAL;
    }
    if (str_eq(t, STR("mark"))) {
        item->current.has_pane = true;
        item->current.pane = 9;
        return SESSIONS_CMD_NORMAL;
    }
    if (str_eq(t, STR("seen"))) {
        struct buf b;
        buf_init(&b, alloc_heap());
        if (item->current.has_pane) {
            buf_format(&b, "current %u", item->current.pane);
        } else {
            buf_put(&b, STR("current none"));
        }
        note(buf_str(&b));
        buf_drop(&b);
        return SESSIONS_CMD_NORMAL;
    }
    if (str_eq(t, STR("handler"))) {
        struct sessions_actions actions;
        sessions_actions_init(&actions);
        sessions_actions_push(core->a, &actions, sessions_action_handler("h1"));
        sessions_actions_push(core->a, &actions, sessions_action_handler("h2"));
        sessions_queue_insert_actions_after(core, item, &actions);
        return SESSIONS_CMD_NORMAL;
    }
    return SESSIONS_CMD_NORMAL;
}

static const struct sessions_command_entry CMD = {
    .piece = "sessions",
    .noun = "message",
    .verb = "show",
    .old_name = "display-message",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .exec = run_ok,
};

static const struct sessions_command_entry HOOKED = {
    .piece = "sessions",
    .noun = "key",
    .verb = "bind",
    .old_name = "bind-key",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = run_ok,
};

static const struct sessions_command_entry SPLIT = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "split",
    .old_name = "split-window",
    .usage = "",
    .target = SESSIONS_TARGET_PANE,
    .exec = run_ok,
};

// Appends items of CMD running each text, as one group, with origin (taken).
static void append(struct sessions_core *core, struct sessions_origin *origin, const char *const *texts, size_t count) {
    struct sessions_item *items[8];
    for (size_t i = 0; i < count; i++) {
        items[i] = sessions_item_with_entry(core, &CMD, req(texts[i]));
    }
    sessions_queue_append_with(core, nullptr, nullptr, origin, items, count);
}

static enum sessions_cmd_result handler(struct sessions_core *core, struct sessions_item *item) {
    (void)core;
    note(str_from(item->handler));
    return SESSIONS_CMD_NORMAL;
}

static void add_handler(struct sessions_core *core, const char *name) {
    sessions_registry_handler(core->registry,
                              (struct sessions_handler){.name = name, .note = "", .tags = "", .run = handler});
}

static bool undelivered_is(const struct sessions_queue *q, size_t at, enum sessions_undelivered_kind kind,
                           const char *text) {
    return at < q->nundelivered && q->undelivered[at].kind == kind &&
           str_eq(buf_str(&q->undelivered[at].text), str_from(text));
}

TEST(items_run_in_order_and_an_error_drops_the_rest_of_its_group) {
    struct sessions_core *core = world_core();
    struct sessions_origin o = {0};
    append(core, &o, (const char *const[]){"a", "fail", "b"}, 3);
    append(core, &o, (const char *const[]){"c"}, 1);
    CHECK_EQ(sessions_queue_run(core), 3);
    CHECK(ran_is("a|fail|c"));
    CHECK(sessions_queue_is_empty(core, nullptr));
    // No client: the message log and the config's errors.
    CHECK_EQ(core->queue->nundelivered, 2);
    CHECK(undelivered_is(core->queue, 0, SESSIONS_UNDELIVERED_MESSAGE, "command error: it failed"));
    CHECK(undelivered_is(core->queue, 1, SESSIONS_UNDELIVERED_CONFIG_CAUSE, ":0: it failed"));
    sessions_core_drop(core);
}

TEST(a_waiting_item_holds_its_queue_until_continued) {
    struct sessions_core *core = world_core();
    struct sessions_origin o = {0};
    append(core, &o, (const char *const[]){"wait", "after"}, 2);
    sessions_queue_run(core);
    CHECK(ran_is("wait"));
    uint64_t id = sessions_queue_id_at(core, nullptr, 0);
    sessions_queue_run(core);
    // Still waiting.
    CHECK(ran_is(""));
    sessions_queue_continue(core, id);
    sessions_queue_run(core);
    // The waiting item is not run again.
    CHECK(ran_is("after"));
    CHECK(sessions_queue_is_empty(core, nullptr));
    sessions_core_drop(core);
}

// What a waiting item is told before it is continued reaches whoever asked: a tool its answer, a
// person its lines.
TEST(a_waiting_item_s_answer_and_lines_are_delivered_once_continued) {
    struct sessions_core *core = world_core();
    struct sessions_origin tool = {.has_answer = true, .answer = 1};
    append(core, &tool, (const char *const[]){"wait"}, 1);
    sessions_queue_run(core);
    (void)ran_is("");
    uint64_t id = sessions_queue_id_at(core, nullptr, 0);
    struct sessions_item *waiting = sessions_queue_find(core, id);
    CHECK(waiting != nullptr);
    struct lang_answer *told = lang_new(core->a, &lang_answer_desc);
    struct lang_output *o = lang_new(core->a, &lang_output_desc);
    lang_strs_push(core->a, &o->lines, STR("told"));
    lang_answer_set_output(told, o);
    sessions_item_answer(waiting, told);
    sessions_queue_continue(core, id);
    sessions_queue_run(core);
    const struct sessions_queue *q = core->queue;
    CHECK_EQ(q->nanswered, 1);
    CHECK(q->answered[0].answer->answer_case == lang_answer_is_output);
    CHECK_STR_EQ(lang_answer_get_output(q->answered[0].answer)->lines.items[0], STR("told"));

    struct sessions_origin person = {0};
    append(core, &person, (const char *const[]){"wait"}, 1);
    sessions_queue_run(core);
    (void)ran_is("");
    id = sessions_queue_id_at(core, nullptr, 0);
    waiting = sessions_queue_find(core, id);
    CHECK(waiting != nullptr);
    sessions_item_print(waiting, STR("ended"));
    sessions_queue_continue(core, id);
    sessions_queue_run(core);
    // No outlet: a person's line waits for one.
    CHECK_EQ(q->nundelivered, 1);
    CHECK_STR_EQ(buf_str(&q->undelivered[0].text), STR("ended"));
    CHECK(sessions_queue_is_empty(core, nullptr));
    sessions_core_drop(core);
}

TEST(a_command_moves_the_current_target_for_those_after_it) {
    struct sessions_core *core = world_core();
    struct sessions_origin o = {0};
    append(core, &o, (const char *const[]){"mark", "seen"}, 2);
    append(core, &o, (const char *const[]){"seen"}, 1);
    sessions_queue_run(core);
    CHECK(ran_is("mark|seen|current 9|seen|current none"));
    sessions_core_drop(core);
}

TEST(handlers_inserted_after_run_next_in_order) {
    struct sessions_core *core = world_core();
    add_handler(core, "h1");
    add_handler(core, "h2");
    struct sessions_origin o = {0};
    append(core, &o, (const char *const[]){"handler", "last"}, 2);
    sessions_queue_run(core);
    CHECK(ran_is("handler|h1|h2|last"));
    sessions_core_drop(core);
}

TEST(a_sequence_runs_each_action) {
    struct sessions_core *core = world_core();
    add_handler(core, "h1");
    struct sessions_action seq = sessions_action_sequence();
    sessions_actions_push(core->a, &seq.sequence, sessions_action_handler("h1"));
    sessions_actions_push(core->a, &seq.sequence, sessions_action_handler("h1"));
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(core->a, &actions, seq);
    struct sessions_origin o = {0};
    sessions_queue_run_actions(core, nullptr, &o, &actions);
    sessions_queue_run(core);
    CHECK(ran_is("h1|h1"));
    sessions_core_drop(core);
}

TEST(a_tool_is_answered_once_its_commands_are_done) {
    struct sessions_core *core = world_core();
    struct sessions_origin o1 = {.has_answer = true, .answer = 1};
    append(core, &o1, (const char *const[]){"print", "print"}, 2);
    struct sessions_origin o2 = {.has_answer = true, .answer = 2};
    append(core, &o2, (const char *const[]){"a"}, 1);
    struct sessions_origin o3 = {.has_answer = true, .answer = 3};
    append(core, &o3, (const char *const[]){"fail"}, 1);
    sessions_queue_run(core);
    (void)ran_is("");
    const struct sessions_queue *q = core->queue;
    CHECK_EQ(q->nanswered, 3);
    CHECK_EQ(q->answered[0].request, 1);
    const struct lang_answer *a = q->answered[0].answer;
    CHECK(a->answer_case == lang_answer_is_output);
    CHECK_EQ(lang_answer_get_output(a)->lines.len, 2);
    CHECK_STR_EQ(lang_answer_get_output(a)->lines.items[0], STR("printed"));
    CHECK_STR_EQ(lang_answer_get_output(a)->lines.items[1], STR("printed"));
    CHECK_EQ(q->answered[1].request, 2);
    CHECK(q->answered[1].answer->answer_case == lang_answer_is_done);
    CHECK_EQ(q->answered[2].request, 3);
    a = q->answered[2].answer;
    CHECK(a->answer_case == lang_answer_is_error);
    CHECK(lang_answer_get_error(a)->kind == lang_error_failed);
    CHECK_STR_EQ(lang_answer_get_error(a)->message, STR("it failed"));
    // A tool's errors go only to it.
    CHECK_EQ(q->nundelivered, 0);
    sessions_core_drop(core);
}

TEST(an_error_answer_stays) {
    struct sessions_core *core = world_core();
    struct sessions_origin o = {.has_answer = true, .answer = 1};
    append(core, &o, (const char *const[]){"failed answer"}, 1);
    sessions_queue_run(core);
    (void)ran_is("");
    CHECK_EQ(core->queue->nanswered, 1);
    const struct lang_answer *a = core->queue->answered[0].answer;
    CHECK(a->answer_case == lang_answer_is_error);
    CHECK_STR_EQ(lang_answer_get_error(a)->message, STR("y"));
    sessions_core_drop(core);
}

TEST(an_after_hook_runs_its_option_s_actions_with_the_event_filled) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 1, 1, "edit", 3, 1);
    // What linking the tab told (tab-linked's notify item) is not this test's.
    for (struct sessions_item *told; (told = sessions_queue_pop_front(core, nullptr)) != nullptr;) {
        sessions_item_free(told);
    }

    struct lang_request *split = lang_new(a, &lang_request_desc);
    struct lang_pane_split *ps = lang_new(a, &lang_pane_split_desc);
    ps->program = lang_new(a, &lang_program_desc);
    lang_strs_push(a, &ps->program->argv, STR("tool"));
    lang_strs_push(a, &ps->program->argv, STR(""));
    struct lang_arg_from_event *arg = lang_list_push(a, &lang_arg_from_event_desc, &ps->program->from_event);
    arg->index = 1;
    arg->field = lang_field_pane_id;
    lang_request_set_pane_split(split, ps);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(a, &actions, sessions_action_request(split));
    struct sessions_place global = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    struct error err;
    CHECK(sessions_options_array_add_commands(core, global, STR("after-key-bind"), nullptr, &actions, &err) ==
          status_ok);

    struct sessions_item *item = sessions_item_with_entry(core, &HOOKED, req("bound"));
    sessions_find_from_session(core, s, &item->target);
    struct sessions_origin o = {0};
    sessions_queue_append_with(core, nullptr, nullptr, &o, &item, 1);
    // Run only the command: its hook is then queued after it.
    struct sessions_item *first = sessions_queue_pop_front(core, nullptr);
    CHECK(sessions_queue_fire_command(core, first) == SESSIONS_CMD_NORMAL);
    CHECK(ran_is("bound"));
    sessions_item_free(first);
    struct sessions_item *hook = sessions_queue_pop_front(core, nullptr);
    CHECK(hook != nullptr);
    CHECK(hook->hook != nullptr);
    CHECK_STR_EQ(buf_str(&hook->hook->hook), STR("after-key-bind"));
    CHECK(hook->hook->has_pane && hook->hook->pane == 3);
    // The hook's item is given its entry here; in the server it is found by the request's command
    // name.
    hook->entry = &SPLIT;
    sessions_queue_fire_command(core, hook);
    CHECK(ran_is("tool,%3"));
    sessions_item_free(hook);
    // A hook's own commands run no hooks.
    CHECK_EQ(sessions_queue_count(core, nullptr), 0);
    sessions_core_drop(core);
}

TEST(a_notified_hook_s_actions_have_the_event_filled) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 1, 1, "edit", 3, 1);
    for (struct sessions_item *told; (told = sessions_queue_pop_front(core, nullptr)) != nullptr;) {
        sessions_item_free(told);
    }

    struct lang_request *split = lang_new(a, &lang_request_desc);
    struct lang_pane_split *ps = lang_new(a, &lang_pane_split_desc);
    ps->program = lang_new(a, &lang_program_desc);
    lang_strs_push(a, &ps->program->argv, STR("tool"));
    lang_strs_push(a, &ps->program->argv, STR(""));
    struct lang_arg_from_event *arg = lang_list_push(a, &lang_arg_from_event_desc, &ps->program->from_event);
    arg->index = 1;
    arg->field = lang_field_pane_id;
    lang_request_set_pane_split(split, ps);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(a, &actions, sessions_action_request(split));
    // pane-died is a tab's and pane's hook.
    struct sessions_place global = {.kind = SESSIONS_PLACE_GLOBAL_TAB};
    struct error err;
    CHECK(sessions_options_array_add_commands(core, global, STR("pane-died"), nullptr, &actions, &err) ==
          status_ok);

    // What notify queued for the pane's change, as the queue reaches it.
    struct sessions_found pane;
    sessions_find_from_pane(core, 3, &pane);
    struct sessions_item *notified = sessions_item_with_entry(core, &CMD, req("notified"));
    struct sessions_origin o = {.flags = SESSIONS_STATE_NO_HOOKS};
    sessions_queue_append_with(core, nullptr, nullptr, &o, &notified, 1);
    struct sessions_item *first = sessions_queue_pop_front(core, nullptr);
    sessions_notify_run_hook(core, first, STR("pane-died"), &pane);
    sessions_item_free(first);
    struct sessions_item *hook = sessions_queue_pop_front(core, nullptr);
    CHECK(hook != nullptr);
    CHECK(hook->hook != nullptr);
    CHECK_STR_EQ(buf_str(&hook->hook->hook), STR("pane-died"));
    CHECK(hook->hook->has_pane && hook->hook->pane == 3);
    hook->entry = &SPLIT;
    sessions_queue_fire_command(core, hook);
    CHECK(ran_is("tool,%3"));
    sessions_item_free(hook);
    CHECK_EQ(sessions_queue_count(core, nullptr), 0);
    sessions_core_drop(core);
}

TEST(a_batch_runs_its_requests_in_order_by_their_names) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    struct error err;
    CHECK(sessions_registry_command(core->registry, STR("sessions"), &CMD, &err) == status_ok);
    struct lang_request *batch = lang_new(a, &lang_request_desc);
    struct lang_batch *b = lang_new(a, &lang_batch_desc);
    const char *const texts[] = {"one", "two"};
    for (size_t i = 0; i < 2; i++) {
        struct lang_request *one = req(texts[i]);
        struct lang_request *item = lang_list_push(a, &lang_request_desc, &b->requests);
        *item = *one;
        *one = (struct lang_request){0};
        lang_free(a, &lang_request_desc, one);
    }
    lang_request_set_batch(batch, b);
    struct sessions_item *items[] = {sessions_item_command(core, batch), sessions_item_command(core, req("three"))};
    struct sessions_origin o = {0};
    sessions_queue_append_with(core, nullptr, nullptr, &o, items, 2);
    sessions_queue_run(core);
    CHECK(ran_is("one|two|three"));
    sessions_core_drop(core);
}
