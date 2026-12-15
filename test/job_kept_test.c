// A kept job (sessions_job_start_kept, roles' residents): started for real, as the world starts a
// role, with no terminal and its output going nowhere; its process's end is its end.
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/job.h"

// The job the world starts: this test program as the world's file, its first words naming the child.
CHILD(kept_writes_to_nowhere) {
    struct error err;
    (void)platform_stdout_write(STR("nobody reads this\n"), &err);
}

struct kept_seen {
    uint32_t updates;
    uint32_t completes;
    bool has_status;
    struct platform_exit_status status;
    bool freed;
};

static void kept_update(struct sessions_core *core, uint32_t id, void *data) {
    (void)core;
    (void)id;
    struct kept_seen *seen = data;
    seen->updates++;
}

static void kept_complete(struct sessions_core *core, uint32_t id, void *data) {
    struct kept_seen *seen = data;
    seen->completes++;
    seen->has_status = sessions_job_status(core, id, &seen->status);
}

static void kept_free(struct allocator *a, void *data) {
    (void)a;
    struct kept_seen *seen = data;
    seen->freed = true;
}

// The loop's inputs until the job's process has ended and been told, or a minute has gone.
#define KEPT_GIVE_UP 9001U
#define KEPT_WAIT_MS 60000U

// A core whose global environment is this process's, as a server's is (server_init).
static struct sessions_core *kept_core(void) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct platform_env_snapshot env;
    platform_env_snapshot(core->a, &env);
    for (size_t i = 0; i < env.len; i++) {
        sessions_environment_set(core->environment, env.vars[i].name, 0, env.vars[i].value);
    }
    platform_env_snapshot_drop(&env);
    return core;
}

TEST(a_kept_job_starts_with_no_terminal_and_its_end_is_its_end) {
    struct sessions_core *core = kept_core();
    struct buf world;
    buf_init(&world, alloc_heap());
    platform_world_file(&world);
    str words[] = {buf_str(&world), STR("--child"), STR("kept_writes_to_nowhere")};
    struct kept_seen seen = {0};
    struct sessions_job_callbacks cb = {
        .update = kept_update, .complete = kept_complete, .free = kept_free, .data = &seen};
    uint32_t id = 0;
    CHECK(sessions_job_start_kept(core, words, 3, nullptr, &cb, &id));
    uint32_t pid = 0;
    CHECK(sessions_job_pid(core, id, &pid));
    CHECK(pid != 0);
    platform_reactor_timer(core->reactor, KEPT_GIVE_UP, KEPT_WAIT_MS);
    bool gave_up = false;
    while (seen.completes == 0 && !gave_up) {
        struct platform_input in = platform_reactor_next(core->reactor);
        if (in.kind == platform_input_exited) {
            (void)sessions_job_died(core, platform_input_exited_pid(&in), platform_input_exit_status(&in));
        } else if (in.kind == platform_input_timer && platform_input_timer_id(&in) == KEPT_GIVE_UP) {
            gave_up = true;
        }
        platform_input_free(&in);
    }
    platform_reactor_cancel_timer(core->reactor, KEPT_GIVE_UP);
    EXPECT(!gave_up);
    EXPECT_EQ(seen.completes, (uint32_t)1);
    EXPECT_EQ(seen.updates, (uint32_t)0);
    EXPECT(seen.has_status);
    EXPECT_EQ((int)seen.status.kind, (int)platform_exit_code);
    EXPECT_EQ(seen.status.code, 0);
    // Freed once told: the job is gone.
    EXPECT(seen.freed);
    EXPECT(sessions_job_get(core, id) == nullptr);
    buf_drop(&world);
    sessions_core_drop(core);
    // Windows: the thread that names the jobs' processes stops, and gives its records back.
#ifdef _WIN32
    platform_jobs_finish();
#endif
}
