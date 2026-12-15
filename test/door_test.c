// The core's door (ORD-565): an app's World in process posts through it from its own thread, the
// post wakes the loop, and the loop hands the envelope to the registry's handler; with no handler
// the envelope is freed unanswered, and the core's end ends a call still waiting. A channel's
// envelopes go to its kind's handler, and one no piece handles is ended as it opens. A line posts a
// call from any thread, run on the loop, and posts nothing once the core has ended.
#include <test_harness.h>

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

// ------------------------------------------------------------ a line's calls

static uint32_t calls_run;
static uint32_t calls_sum;

static void count_call(struct sessions_core *core, void *data) {
    (void)core;
    calls_run++;
    calls_sum += *(uint32_t *)data;
}

struct line_post {
    struct sessions_door_line *line;
    uint32_t *values;
    bool posted;
};

static void post_from_thread(void *arg) {
    struct line_post *p = arg;
    p->posted = sessions_door_line_call(p->line, count_call, &p->values[0]) &&
                sessions_door_line_call(p->line, count_call, &p->values[1]);
}

// A call posted on another thread wakes the loop and runs on it, in the order posted; one left at
// the core's end is run then; after it, a post says no and the line is still freed safely.
TEST(a_line_posts_calls_from_another_thread) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    calls_run = 0;
    calls_sum = 0;
    struct sessions_door_line *line = sessions_door_line(core, a);
    uint32_t values[] = {3, 4};
    struct line_post post = {.line = line, .values = values};
    struct platform_thread *t = nullptr;
    struct error err;
    CHECK(platform_thread_start(post_from_thread, &post, 0, "app", &t, &err) == status_ok);
    platform_thread_join(t);
    CHECK(post.posted);
    EXPECT(calls_run == 0); // nothing runs off the loop
    loop_woken(core);
    sessions_door_run(core);
    CHECK(calls_run == 2 && calls_sum == 7);

    uint32_t last = 10;
    CHECK(sessions_door_line_call(line, count_call, &last));
    sessions_core_drop(core); // run at the door's close
    CHECK(calls_run == 3 && calls_sum == 17);
    CHECK(!sessions_door_line_call(line, count_call, &last));
    CHECK(calls_run == 3);
    sessions_door_line_free(line);
}

// ------------------------------------------------------------ channels

// What the test's window handler kept: the outlet, and the steps it saw.
static struct lang_outlet *window_outlet;
static uint32_t window_records;
static bool window_closed;

static void window_channel(struct sessions_core *core, struct lang_envelope *e) {
    (void)core;
    switch (lang_envelope_step(e)) {
    case lang_channel_opened:
        window_outlet = lang_envelope_outlet(e);
        break;
    case lang_channel_record:
        EXPECT(lang_from_window_get_focus(lang_envelope_record(e)) != nullptr);
        window_records++;
        break;
    case lang_channel_closed:
        window_closed = true;
        break;
    case lang_channel_frame:
        break;
    }
    lang_envelope_free(e);
}

// A channel's envelopes go to its kind's handler, never to requests'; the core's records reach the
// app without the loop waiting.
TEST(a_channel_through_the_door) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    core->registry->envelope = answer_split;
    sessions_registry_channel(core->registry,
                              (struct sessions_registry_channel){.kind = lang_channel_window, .envelope = window_channel});
    handled = 0;
    window_outlet = nullptr;
    window_records = 0;
    window_closed = false;
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), nullptr, &w, &werr) == status_ok);
    struct lang_channel *ch = nullptr;
    CHECK(lang_world_channel(w, lang_channel_window, &ch, &werr) == status_ok);
    struct lang_focus focus = {.focused = true};
    struct lang_from_window m = {0};
    lang_from_window_set_focus(&m, &focus);
    CHECK(lang_channel_send(ch, &m));
    loop_woken(core);
    sessions_door_run(core);
    CHECK(window_outlet != nullptr && window_records == 1 && handled == 0);

    struct lang_to_window *bell = lang_new(lang_outlet_allocator(window_outlet), &lang_to_window_desc);
    lang_to_window_set_bell(bell, lang_new(lang_outlet_allocator(window_outlet), &lang_bell_desc));
    CHECK(lang_outlet_send(window_outlet, bell));
    void *got = nullptr;
    CHECK(lang_channel_recv(ch, &got));
    CHECK(lang_to_window_get_bell(got) != nullptr);
    lang_free(a, &lang_to_window_desc, got);

    lang_channel_free(ch);
    loop_woken(core);
    sessions_door_run(core);
    CHECK(window_closed && handled == 0);
    lang_outlet_free(window_outlet);
    lang_world_free(w);
    sessions_core_drop(core);
}

// A kind no piece handles is ended as it opens: the app's recv ends instead of waiting.
TEST(a_channel_no_piece_handles) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), nullptr, &w, &werr) == status_ok);
    struct lang_channel *ch = nullptr;
    // The window's: its handler is ix/window's, and native panes handle the pane's.
    CHECK(lang_world_channel(w, lang_channel_window, &ch, &werr) == status_ok);
    loop_woken(core);
    sessions_door_run(core);
    void *got = nullptr;
    CHECK(!lang_channel_recv(ch, &got));
    lang_channel_free(ch);
    lang_world_free(w);
    sessions_core_drop(core);
}
