// The core's door (ORD-565): an app's World in process posts through it from its own thread, the
// post wakes the loop, and the loop hands the envelope to the registry's handler; with no handler
// the envelope is freed unanswered, and the core's end ends a call still waiting.
#include <ammon_test.h>

#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/registry.h"

#include "platform.h"

// A call an app makes on its own thread, its result kept for the test.
struct app_call {
    struct lang_world *w;
    enum status status;
    struct lang_world_error err;
    struct lang_new_pane_answer *answer;
};

static void app_split(void *arg) {
    struct app_call *c = arg;
    struct lang_pane_split split = {.direction = lang_split_below};
    c->status = lang_world_pane_split(c->w, &split, &c->answer, &c->err);
}

static struct platform_thread *app_started(struct app_call *c) {
    struct platform_thread *t = nullptr;
    struct error err;
    EXPECT(platform_thread_start(app_split, c, 0, "app", &t, &err) == status_ok);
    return t;
}

// The loop's next input, which the post must have woken it with.
static void loop_woken(struct sessions_core *core) {
    struct platform_input in = platform_reactor_next(core->reactor);
    EXPECT(in.kind == platform_input_wake);
    platform_input_free(&in);
}

// What the test's handler saw.
static uint32_t handled;
static uint32_t handled_pane;

// The handler requests will be: here it answers a split with a new pane, from the app's heap.
static void answer_split(struct sessions_core *core, struct lang_envelope *e) {
    (void)core;
    handled++;
    const struct lang_request *r = lang_envelope_request(e);
    if (r == nullptr) {
        lang_envelope_free(e); // the World has gone
        return;
    }
    handled_pane = lang_envelope_caller(e)->pane;
    const struct lang_pane_split *split = lang_request_get_pane_split(r);
    EXPECT(split != nullptr && split->direction == lang_split_below);
    struct allocator *a = lang_envelope_allocator(e);
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_new_pane_answer *body = lang_new(a, &lang_new_pane_answer_desc);
    body->pane = lang_new(a, &lang_pane_id_desc);
    body->pane->id = 12;
    lang_answer_set_new_pane(answer, body);
    lang_envelope_answer(e, answer);
    lang_envelope_free(e);
}

static const struct lang_app_caller in_pane_3 = {.has_pane = true, .pane = 3};

// A request is posted from the app's thread, wakes the loop, and is answered on it.
TEST(a_request_through_the_door) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    core->registry->envelope = answer_split;
    handled = 0;
    struct lang_door *door = sessions_door(core);
    CHECK(sessions_door(core) == door); // made once
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, door, &in_pane_3, &w, &werr) == status_ok);
    struct app_call call = {.w = w};
    struct platform_thread *t = app_started(&call);
    loop_woken(core);
    sessions_door_run(core);
    platform_thread_join(t);
    CHECK(call.status == status_ok && call.answer != nullptr && call.answer->pane->id == 12);
    CHECK(handled == 1 && handled_pane == 3);
    lang_free(a, &lang_new_pane_answer_desc, call.answer);

    // Its end comes the same way, as its last envelope.
    lang_world_free(w);
    loop_woken(core);
    sessions_door_run(core);
    CHECK(handled == 2);
    sessions_core_drop(core);
}

// With no handler, the envelope is freed and the call ends unanswered.
TEST(no_handler_frees_it) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), nullptr, &w, &werr) == status_ok);
    struct app_call call = {.w = w};
    struct platform_thread *t = app_started(&call);
    loop_woken(core);
    sessions_door_run(core);
    platform_thread_join(t);
    CHECK(call.status != status_ok && call.err.kind == lang_world_error_closed);
    lang_world_free(w);
    sessions_core_drop(core); // the World's last envelope, still in the inbox, freed
}

// The core's end ends a call still waiting, and the World can't be used after.
TEST(the_cores_end_ends_a_waiting_call) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    core->registry->envelope = answer_split;
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), &in_pane_3, &w, &werr) == status_ok);
    struct app_call call = {.w = w};
    struct platform_thread *t = app_started(&call);
    loop_woken(core);
    sessions_core_drop(core); // before the loop ran it
    platform_thread_join(t);
    CHECK(call.status != status_ok && call.err.kind == lang_world_error_closed);
    CHECK_STR_EQ(error_text(&call.err.text), STR("at: the connection to the world ended: the world ended"));
    struct lang_pane_split split = {0};
    struct lang_new_pane_answer *answer = nullptr;
    CHECK(lang_world_pane_split(w, &split, &answer, &werr) != status_ok && werr.kind == lang_world_error_closed);
    lang_world_free(w);
}
