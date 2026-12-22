// A channel that tells a ready (calls_pane.h): an app holds one ready, any number of channels tell it as each is
// signalled, and one retry_ready_wait is over them all, with no thread a channel. A tell forgotten at its end leaves
// a later signal for the next wait; and the core's end tells too.
#include <test_harness.h>

#include "sessions/calls.h"
#include "sessions/calls_pane.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"

#include "platform.h"

#include <retry.h>

#include <stdatomic.h>

// The app's thread: its calls through the line while the test runs the core's loop.
struct app {
    struct sessions_door_line *line;
    void (*run)(struct app *app);
    atomic_bool done;
    // What it saw, checked on the test's thread.
    enum status told[2];
    enum status waited;
    bool signalled[2];
    bool told_before_wait;
    bool gone;
};

// A call that runs nothing: it wakes the loop for the app's end.
static void nothing(struct sessions_core *core, void *data) {
    (void)core;
    (void)data;
}

static void app_runs(void *arg) {
    struct app *app = arg;
    app->run(app);
    atomic_store(&app->done, true);
    (void)sessions_door_line_call(app->line, nothing, nullptr);
}

// The core's loop until the app has ended.
static void loop_until_done(struct sessions_core *core, struct app *app) {
    struct platform_thread *t = nullptr;
    struct error err;
    CHECK(platform_thread_start(app_runs, app, 0, "app", &t, &err) == status_ok);
    while (!atomic_load(&app->done)) {
        struct platform_input in = platform_reactor_next(core->reactor);
        platform_input_free(&in);
        sessions_door_run(core);
    }
    platform_thread_join(t);
}

static bool both_told(void *tells) {
    struct sessions_channel_tell **t = tells;
    return sessions_channel_told(t[0], nullptr) && sessions_channel_told(t[1], nullptr);
}

// A third thread, which signals the two channels once the app waits.
static void signals_both(void *arg) {
    struct sessions_door_line *line = arg;
    struct sessions_call_error err;
    (void)sessions_call_channel_signal(line, STR("named-1"), &err);
    (void)sessions_call_channel_signal(line, STR("started-1"), &err);
}

static void waits_on_two(struct app *app) {
    struct retry_ready *ready = retry_ready_new();
    struct sessions_channel_tell *tells[2] = {nullptr, nullptr};
    struct sessions_call_error err;
    app->told[0] = sessions_call_channel_tell(app->line, STR("named-1"), ready, &tells[0], &err);
    app->told[1] = sessions_call_channel_tell(app->line, STR("started-1"), ready, &tells[1], &err);
    app->told_before_wait = both_told(tells);
    struct platform_thread *t = nullptr;
    struct error e;
    if (platform_thread_start(signals_both, app->line, 0, "signals", &t, &e) != status_ok) {
        fault("%s", "no thread");
    }
    app->waited = retry_ready_wait(ready, STR("both channels"), 5000, nullptr, both_told, tells, &e);
    platform_thread_join(t);
    app->signalled[0] = sessions_call_channel_tell_end(app->line, tells[0]);
    app->signalled[1] = sessions_call_channel_tell_end(app->line, tells[1]);
    retry_ready_free(ready);
}

// One ready, told by two channels each signalled from another thread: one wait ends once both have.
TEST(one_wait_over_two_channels) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct app app = {.line = sessions_door_line(core, a), .run = waits_on_two};
    loop_until_done(core, &app);
    CHECK(app.told[0] == status_ok && app.told[1] == status_ok);
    EXPECT(!app.told_before_wait);
    EXPECT(app.waited == status_ok);
    EXPECT(app.signalled[0] && app.signalled[1]);
    // Each signal taken by its tell: nothing left woken for a later wait, and nobody waiting.
    const str names[] = {STR("named-1"), STR("started-1")};
    for (size_t i = 0; i < 2; i++) {
        const struct sessions_channel *ch = sessions_channel_find(core, names[i]);
        EXPECT(ch == nullptr || (!ch->woken && ch->waiters.len == 0));
    }
    sessions_core_drop(core);
    sessions_door_line_free(app.line);
}

static bool one_told(void *tell) {
    return sessions_channel_told(tell, nullptr);
}

static void tells_after_a_signal(struct app *app) {
    struct sessions_call_error err;
    (void)sessions_call_channel_signal(app->line, STR("early"), &err);
    struct retry_ready *ready = retry_ready_new();
    struct sessions_channel_tell *t = nullptr;
    app->told[0] = sessions_call_channel_tell(app->line, STR("early"), ready, &t, &err);
    app->told_before_wait = sessions_channel_told(t, &app->signalled[1]);
    struct error e;
    app->waited = retry_ready_wait(ready, STR("early"), 0, nullptr, one_told, t, &e);
    app->signalled[0] = sessions_call_channel_tell_end(app->line, t);
    retry_ready_free(ready);
}

// A channel signalled before its tell is told at once, its signal taken.
TEST(a_signal_before_the_tell_is_told_at_once) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct app app = {.line = sessions_door_line(core, a), .run = tells_after_a_signal};
    loop_until_done(core, &app);
    CHECK(app.told[0] == status_ok);
    EXPECT(app.told_before_wait && app.signalled[1]);
    EXPECT(app.waited == status_ok); // one look
    EXPECT(app.signalled[0]);
    EXPECT(sessions_channel_find(core, STR("early")) == nullptr);
    sessions_core_drop(core);
    sessions_door_line_free(app.line);
}

static void gives_up(struct app *app) {
    struct retry_ready *ready = retry_ready_new();
    struct sessions_channel_tell *t = nullptr;
    struct sessions_call_error err;
    app->told[0] = sessions_call_channel_tell(app->line, STR("late"), ready, &t, &err);
    struct error e;
    app->waited = retry_ready_wait(ready, STR("late"), 20, nullptr, one_told, t, &e);
    app->signalled[0] = sessions_call_channel_tell_end(app->line, t);
    retry_ready_free(ready);
    // Signalled after: nobody waits, so the next wait takes it.
    (void)sessions_call_channel_signal(app->line, STR("late"), &err);
}

// A tell whose wait ran out is forgotten at its end: the core tells nobody after, and keeps the later signal.
TEST(a_tell_ended_unheard_is_forgotten) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct app app = {.line = sessions_door_line(core, a), .run = gives_up};
    loop_until_done(core, &app);
    CHECK(app.told[0] == status_ok);
    EXPECT(app.waited != status_ok);
    EXPECT(!app.signalled[0]);
    const struct sessions_channel *ch = sessions_channel_find(core, STR("late"));
    CHECK(ch != nullptr);
    EXPECT(ch->woken && ch->waiters.len == 0);
    sessions_core_drop(core);
    sessions_door_line_free(app.line);
}

// On the core: its channels flushed, as the server ends.
static void flush(struct sessions_core *core, void *data) {
    (void)data;
    sessions_channel_flush(core);
}

static void hears_the_end(struct app *app) {
    struct retry_ready *ready = retry_ready_new();
    struct sessions_channel_tell *t = nullptr;
    struct sessions_call_error err;
    app->told[0] = sessions_call_channel_tell(app->line, STR("never"), ready, &t, &err);
    (void)sessions_door_line_run(app->line, flush, nullptr);
    struct error e;
    app->waited = retry_ready_wait(ready, STR("never"), 5000, nullptr, one_told, t, &e);
    app->told_before_wait = sessions_channel_told(t, &app->signalled[1]);
    app->signalled[0] = sessions_call_channel_tell_end(app->line, t);
    retry_ready_free(ready);
}

static void waits_called(struct app *app, const struct sessions_call_function *how) {
    struct buf out;
    buf_init(&out, alloc_heap_runtime());
    struct sessions_call_error err = {0};
    app->waited = sessions_call_function(app->line, how, &out, &err);
    app->gone = app->waited != status_ok && err.kind == sessions_call_no_core;
    buf_drop(&out);
}

// `channel wait moved` typed in the shell: it waits in its run, until the core ends.
static void waits_typed(struct app *app) {
    str words[] = {STR("channel"), STR("wait"), STR("moved")};
    struct sessions_call_function how = {.words = words, .count = 3};
    struct error e;
    if (sessions_function_find(words, 3, &how.function, &e) != status_ok) {
        app->waited = status_failed;
        return;
    }
    waits_called(app, &how);
}

// The same, asked by its typed request (a replicant's world, asked by another ix).
static void waits_asked(struct app *app) {
    struct lang_channel_wait wait = {.channel = STR("moved")};
    struct lang_request request = {0};
    lang_request_set_channel_wait(&request, &wait);
    waits_called(app, &(struct sessions_call_function){.request = &request});
}

// A move while a function waits: the old build's core ends with its run waiting, and the caller is told the core
// ended (the shell says so), nothing left hanging.
static void wait_ends_with_the_core(void (*run)(struct app *app)) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct error err;
    CHECK(sessions_commands_register(core->registry, &err) == status_ok);
    struct app app = {.line = sessions_door_line(core, a), .run = run};
    struct platform_thread *t = nullptr;
    CHECK(platform_thread_start(app_runs, &app, 0, "app", &t, &err) == status_ok);
    while (!sessions_runs_waiting(core)) {
        struct platform_input in = platform_reactor_next(core->reactor);
        platform_input_free(&in);
        sessions_door_run(core);
        (void)sessions_runs_pass(core);
    }
    const struct sessions_channel *ch = sessions_channel_find(core, STR("moved"));
    CHECK(ch != nullptr);
    EXPECT_EQ(ch->waiters.len, 1U);
    EXPECT(!atomic_load(&app.done));
    sessions_core_drop(core);
    platform_thread_join(t);
    EXPECT(app.gone);
    sessions_door_line_free(app.line);
}

TEST(a_waiting_function_is_told_the_core_ended_as_it_moves) {
    wait_ends_with_the_core(waits_typed);
    wait_ends_with_the_core(waits_asked);
}

// The core's end tells the ready too, as not signalled.
TEST(the_cores_end_tells) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = sessions_core_new(a);
    struct app app = {.line = sessions_door_line(core, a), .run = hears_the_end};
    loop_until_done(core, &app);
    CHECK(app.told[0] == status_ok);
    EXPECT(app.waited == status_ok);
    EXPECT(app.told_before_wait && !app.signalled[1]);
    EXPECT(!app.signalled[0]);
    sessions_core_drop(core);
    sessions_door_line_free(app.line);
}
