// Menu channels (menu_channel.c): the core's own popup provider sends a popup's menu to the app in
// the one process that opened a menu channel for its program, by the app's name; the app's cells
// and end come back to the popup's job, and a channel's close loses the menus still open on it. One
// thread plays the app and the loop: nothing here waits but a recv the core has fed.
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/job.h"
#include "sessions/resident.h"

#include "platform.h"

#include "command_world.h"

// What the popup's job's owner was told.
struct told {
    size_t draws;
    bool completed;
    int32_t status;
    struct buf output;
    struct lang_picker_answer *pick;
};

static void told_draw(struct sessions_core *core, uint32_t job, const struct lang_draw *draw, void *data) {
    (void)core;
    (void)job;
    (void)draw;
    struct told *t = data;
    t->draws++;
}

static void told_complete(struct sessions_core *core, uint32_t job, void *data) {
    struct told *t = data;
    t->completed = true;
    struct platform_exit_status st;
    if (sessions_job_status(core, job, &st)) {
        t->status = st.code;
    }
    sessions_job_take_input(core, job, &t->output);
    t->pick = sessions_job_resident_take_pick(core, job);
}

// The app's next record from the core, which must be there.
static struct lang_to_resident *app_next(struct lang_channel *ch) {
    void *r = nullptr;
    EXPECT(lang_channel_recv(ch, &r));
    return r;
}

// The app sends from (on its stack) and the loop takes it.
static void app_says(struct sessions_core *core, struct lang_channel *ch, const struct lang_from_resident *from) {
    EXPECT(lang_channel_send(ch, from));
    sessions_door_run(core);
}

static void app_draws(struct sessions_core *core, struct lang_channel *ch, uint32_t menu) {
    struct lang_draw d = {0};
    struct lang_menu_draw md = {.menu = menu, .draw = &d};
    struct lang_from_resident from = {0};
    lang_from_resident_set_draw(&from, &md);
    app_says(core, ch, &from);
}

// The app the test plays, made once: apps last the process.
static struct platform_app *menu_app(void) {
    static struct platform_app *app;
    if (app == nullptr) {
        struct error err;
        EXPECT(platform_app_new("fzt-automate", (size_t)1 << 26, &app, &err) == status_ok);
    }
    return app;
}

TEST(a_popups_menu_goes_to_the_app_named_for_its_program) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world_core();
    struct told t = {0};
    buf_init(&t.output, a);
    struct sessions_job_callbacks cb = {.complete = told_complete, .draw = told_draw, .data = &t};
    str args[] = {STR("--popup")};
    uint32_t job = 0;

    // No app serves it yet: no menu.
    CHECK(!sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));

    // The app opens its channel: its World is the door's first.
    struct lang_app_caller caller = {.app = menu_app()};
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), &caller, &w, &werr) == status_ok);
    struct lang_channel *ch = nullptr;
    CHECK(lang_world_channel(w, lang_channel_menu, &ch, &werr) == status_ok);
    sessions_door_run(core);

    // A channel no app opened is ended: its recv doesn't wait.
    struct lang_world *nobody;
    CHECK(lang_world_in_process(a, sessions_door(core), nullptr, &nobody, &werr) == status_ok);
    struct lang_channel *refused = nullptr;
    CHECK(lang_world_channel(nobody, lang_channel_menu, &refused, &werr) == status_ok);
    sessions_door_run(core);
    void *none = nullptr;
    CHECK(!lang_channel_recv(refused, &none));
    lang_channel_free(refused);
    lang_world_free(nobody);
    sessions_door_run(core);

    // A popup naming the program by its file, in any case, opens a menu in the app.
    struct lang_row row = {.name = STR("one"), .id = 5};
    CHECK(sessions_job_run_resident(core, STR("C:\\ix\\FZT-Automate.exe"), args, 1, nullptr, &cb, 40, 10, &row, 1,
                                    &job));
    struct lang_to_resident *to = app_next(ch);
    const struct lang_menu_start *start = lang_to_resident_get_start(to);
    CHECK(start != nullptr && start->menu == job && start->cols == 40 && start->items.len == 1);
    CHECK_STR_EQ(start->args.items[0], STR("--popup"));
    lang_free(a, &lang_to_resident_desc, to);

    // Its input and a new size follow it.
    struct lang_menu_input *in = lang_new(a, &lang_menu_input_desc);
    struct lang_key *k = lang_new(a, &lang_key_desc);
    lang_key_set_named(k, lang_key_down);
    lang_menu_input_set_key(in, k);
    sessions_job_resident_input(core, job, in);
    to = app_next(ch);
    CHECK(lang_to_resident_get_input(to) != nullptr && lang_to_resident_get_input(to)->menu == job);
    lang_free(a, &lang_to_resident_desc, to);
    sessions_job_resize(core, job, 30, 8);
    to = app_next(ch);
    CHECK(lang_to_resident_get_resize(to) != nullptr && lang_to_resident_get_resize(to)->size->rows == 8);
    lang_free(a, &lang_to_resident_desc, to);

    // The pane it is over is what the app's World answers as.
    uint32_t over = 0;
    CHECK(!sessions_menu_over(core, 1, &over));
    sessions_job_set_pane(core, job, 4);
    CHECK(sessions_menu_over(core, 1, &over));
    CHECK_EQ(over, 3);
    CHECK(!sessions_menu_over(core, 2, &over));

    // Its cells reach the popup; another menu's are passed over.
    app_draws(core, ch, job);
    app_draws(core, ch, job + 1);
    CHECK_EQ(t.draws, 1);

    // Its end: the code, output and pick are the owner's.
    {
        struct lang_picker_answer pick = {.text = STR("one")};
        lang_picker_answer_set_row(&pick, 5);
        struct lang_menu_exit exit = {.menu = job, .code = 0, .output = STR("5\tone\n"), .pick = &pick};
        struct lang_from_resident from = {0};
        lang_from_resident_set_exit(&from, &exit);
        app_says(core, ch, &from);
    }
    CHECK(t.completed);
    CHECK_EQ(t.status, 0);
    CHECK_STR_EQ(buf_str(&t.output), STR("5\tone\n"));
    CHECK(t.pick != nullptr && lang_picker_answer_get_row(t.pick) != nullptr);
    lang_free(a, &lang_picker_answer_desc, t.pick);
    t.pick = nullptr;

    // A popup that goes first closes its menu, and the end the app sends after is passed over.
    t.completed = false;
    CHECK(sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));
    lang_free(a, &lang_to_resident_desc, app_next(ch));
    sessions_job_free(core, job);
    to = app_next(ch);
    CHECK(lang_to_resident_get_close(to) != nullptr && lang_to_resident_get_close(to)->menu == job);
    lang_free(a, &lang_to_resident_desc, to);
    {
        struct lang_menu_exit exit = {.menu = job, .code = 130};
        struct lang_from_resident from = {0};
        lang_from_resident_set_exit(&from, &exit);
        app_says(core, ch, &from);
    }
    CHECK(!t.completed);

    // The app closes its channel: a menu still open on it is lost, ending with code 1, and the
    // next popup finds no app.
    CHECK(sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));
    lang_free(a, &lang_to_resident_desc, app_next(ch));
    lang_channel_free(ch);
    sessions_door_run(core);
    CHECK(t.completed);
    CHECK_EQ(t.status, 1);
    CHECK(!sessions_menu_over(core, 1, &over));
    CHECK(!sessions_job_run_resident(core, STR("fzt-automate"), args, 1, nullptr, &cb, 40, 10, nullptr, 0, &job));

    lang_world_free(w);
    buf_drop(&t.output);
    sessions_core_drop(core);
}

// The core's end frees a channel still open, and the app's recv ends.
TEST(the_cores_end_lets_a_channel_go) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world_core();
    struct lang_app_caller caller = {.app = menu_app()};
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), &caller, &w, &werr) == status_ok);
    struct lang_channel *ch = nullptr;
    CHECK(lang_world_channel(w, lang_channel_menu, &ch, &werr) == status_ok);
    sessions_door_run(core);
    sessions_core_drop(core);
    void *none = nullptr;
    CHECK(!lang_channel_recv(ch, &none));
    lang_channel_free(ch);
    lang_world_free(w);
}
