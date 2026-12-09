// The registry (registry.rs's tests): a noun is its first piece's, a shared one takes any, and
// listeners run in order, one added meanwhile from the next event on.
#include <ammon_test.h>

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/registry.h"

static enum sessions_cmd_result noop(struct sessions_core *core, struct sessions_item *item) {
    (void)core;
    (void)item;
    return SESSIONS_CMD_NORMAL;
}

static const struct sessions_command_entry SPLIT = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "split",
    .usage = "",
    .target = SESSIONS_TARGET_PANE,
    .exec = noop,
};

static const struct sessions_command_entry FOREIGN = {
    .piece = "roles",
    .noun = "pane",
    .verb = "start",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .exec = noop,
};

static const struct sessions_command_entry MOVE = {
    .piece = "move",
    .noun = "ordos",
    .verb = "move",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .exec = noop,
};

TEST(a_noun_belongs_to_the_first_piece) {
    struct sessions_registry r;
    sessions_registry_init(&r, alloc_heap());
    struct error err;
    CHECK_EQ(sessions_registry_command(&r, STR("sessions"), &SPLIT, &err), status_ok);
    CHECK_EQ(sessions_registry_command(&r, STR("roles"), &FOREIGN, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("roles registers pane start, but the noun pane is sessions's"));
    // Twice.
    CHECK_EQ(sessions_registry_command(&r, STR("sessions"), &SPLIT, &err), status_failed);
    CHECK_STR_EQ(error_text(&err), STR("pane split is registered twice"));
    CHECK(sessions_registry_find(&r, STR("pane"), STR("split")) == &SPLIT);
    sessions_registry_drop(&r);
}

TEST(a_shared_noun_takes_any_piece) {
    struct sessions_registry r;
    sessions_registry_init(&r, alloc_heap());
    struct error err;
    sessions_registry_share_noun(&r, STR("ordos"));
    CHECK_EQ(sessions_registry_command(&r, STR("move"), &MOVE, &err), status_ok);
    sessions_registry_drop(&r);
}

// What the listeners saw, in order.
struct seen {
    int order[8];
    size_t len;
};

static void saw(struct seen *s, int n) {
    if (s->len < 8) {
        s->order[s->len] = n;
    }
    s->len++;
}

static void listener_2(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)core;
    (void)e;
    saw(data, 2);
}

static void listener_0(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)core;
    (void)e;
    saw(data, 0);
}

static void listener_1(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)e;
    saw(data, 1);
    if (core->registry->listeners.len == 0) {
        sessions_registry_listen(core->registry, (struct sessions_listener){.fn = listener_2, .data = data});
    }
}

TEST(listeners_run_in_order_and_one_added_meanwhile_runs_next_time) {
    struct seen s = {0};
    struct sessions_core *core = sessions_core_new(alloc_heap());
    sessions_registry_listen(core->registry, (struct sessions_listener){.fn = listener_0, .data = &s});
    sessions_registry_listen(core->registry, (struct sessions_listener){.fn = listener_1, .data = &s});
    struct sessions_event pass = {.kind = SESSIONS_EVENT_LOOP_PASS};
    sessions_core_raise(core, &pass);
    CHECK_EQ(s.len, 2u);
    CHECK_EQ(s.order[0], 0);
    CHECK_EQ(s.order[1], 1);
    sessions_core_raise(core, &pass);
    CHECK_EQ(s.len, 5u);
    CHECK_EQ(s.order[2], 0);
    CHECK_EQ(s.order[3], 1);
    CHECK_EQ(s.order[4], 2);
    sessions_core_drop(core);
}
