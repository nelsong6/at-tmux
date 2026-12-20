// sound: play. A sound is played from the server without waiting for it, and each call is
// recorded in the world's log, played or not, so whether a sound played can be read back
// (TMUX-168).
//
// The agent sounds' mute is the server user option `@agent-sounds-muted` (the integrator's ruling
// for E1's toggle-agent-sounds): while it is set, every sound is held back however it is asked
// for. The toggle itself is E1's compiled handler, which sets and unsets the option; this only
// reads it.
//
// From tmux's cmd-play-sound.c:
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdio.h>

#include "platform/file.h"
#include "platform/system.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/job.h"
#include "sessions/log.h"
#include "sessions/options.h"
#include "sessions/tab.h"

bool sessions_sound_muted(const struct sessions_core *core) {
    return sessions_options_get_only(core->global_options, STR(SESSIONS_SOUND_MUTED_OPTION)) != nullptr;
}

// cmd_play_sound_record: a sound played, or why not, with the tab it was for, at info.
static void sound_record(const struct sessions_core *core, bool has_tab, uint32_t tab, str path, const str *why) {
    char id[16];
    int n = has_tab ? snprintf(id, sizeof id, "%" PRIu32, tab) : 0;
    const struct sessions_tab *t = has_tab ? sessions_core_tab(core, tab) : nullptr;
    struct sessions_log_field fields[4] = {
        {.key = STR("path"), .value = path},
        {.key = STR("window"), .value = {.ptr = id, .len = n < 0 ? 0 : (size_t)n}, .absent = !has_tab},
        {.key = STR("window_name"), .value = t == nullptr ? STR("") : buf_str(&t->name), .absent = t == nullptr},
        {.key = STR("why"), .value = why == nullptr ? STR("") : *why},
    };
    if (why == nullptr) {
        sessions_log_event(STR("sound played"), fields, 3);
    } else {
        sessions_log_event(STR("sound not played"), fields, 4);
    }
}

bool sessions_sound_decide(const struct sessions_core *core, const struct sessions_sink *sink, const str *reason,
                           bool has_tab, uint32_t tab, bool (*seen)(const struct sessions_core *, uint32_t),
                           struct buf *why) {
    if (reason != nullptr) {
        sessions_commands_expand_from_target(core, sink, *reason, why);
        return false;
    }
    if (sessions_sound_muted(core)) {
        buf_put(why, STR("muted"));
        return false;
    }
    // A sound for a tab being looked at has nothing to tell.
    if (has_tab && seen(core, tab)) {
        buf_put(why, STR("the window is being looked at"));
        return false;
    }
    return true;
}

// The players tried, in order (cmd_play_sound_players).
#ifdef __APPLE__
static const char *const sound_players[] = {"afplay"};
#else
static const char *const sound_players[] = {"pw-play", "paplay", "aplay"};
#endif

bool sessions_sound_find_player(str path, bool (*executable)(str), str *out) {
    for (size_t p = 0; p < sizeof sound_players / sizeof sound_players[0]; p++) {
        str player = str_from(sound_players[p]);
        size_t at = 0;
        while (at <= path.len) {
            size_t end = at;
            while (end < path.len && path.ptr[end] != ':') {
                end++;
            }
            if (end > at) {
                str dir = str_slice(path, at, end - at);
                char full[1024];
                int n = snprintf(full, sizeof full, "%.*s/%.*s", (int)dir.len, dir.ptr, (int)player.len, player.ptr);
                if (n > 0 && (size_t)n < sizeof full && executable((str){.ptr = full, .len = (size_t)n})) {
                    *out = player;
                    return true;
                }
            }
            at = end + 1;
        }
    }
    return false;
}

void sessions_sound_job_ended(struct sessions_core *core, uint32_t job) {
    struct sessions_commands_state *st = core->commands;
    if (st->has_sound_job && st->sound_job == job) {
        st->has_sound_job = false;
    }
}

#ifdef _WIN32
// Plays the file without waiting: Windows' PlaySound.
static bool sound_start(struct sessions_core *core, str path, struct buf *cause) {
    (void)core;
    struct error err;
    if (platform_play_sound(path, &err) != status_ok) {
        buf_format(cause, "can't play %.*s", (int)path.len, path.ptr);
        return false;
    }
    return true;
}
#else
// _PATH_DEFPATH.
#define SOUND_DEFAULT_PATH "/usr/bin:/bin"

// A player is a file there: the platform has no execute-bit check, and a player that won't run
// fails to start as a job anyway.
static bool sound_executable(str path) {
    return platform_is_file(path);
}

static void sound_job_complete(struct sessions_core *core, uint32_t job, void *data) {
    (void)data;
    sessions_sound_job_ended(core, job);
}

// Plays the file without waiting: the first player found on the global PATH, as a job; one still
// playing is ended first.
static bool sound_start(struct sessions_core *core, str path, struct buf *cause) {
    str path_var = STR(SOUND_DEFAULT_PATH);
    const struct sessions_environment_entry *e = sessions_environment_find(core->environment, STR("PATH"));
    if (e != nullptr && e->has_value) {
        path_var = buf_str(&e->value);
    }
    str player;
    if (!sessions_sound_find_player(path_var, sound_executable, &player)) {
        buf_format(cause, "no sound player found to play %.*s", (int)path.len, path.ptr);
        return false;
    }
    struct sessions_commands_state *st = core->commands;
    if (st->has_sound_job) {
        st->has_sound_job = false;
        sessions_job_free(core, st->sound_job);
    }
    const str argv[2] = {player, path};
    const struct sessions_job_callbacks cb = {.complete = sound_job_complete};
    uint32_t job;
    if (!sessions_job_start(core, argv, 2, nullptr, &cb, SESSIONS_JOB_NOWAIT, 0, 0, &job)) {
        buf_format(cause, "can't start %.*s", (int)player.len, player.ptr);
        return false;
    }
    st->has_sound_job = true;
    st->sound_job = job;
    return true;
}
#endif

static bool sound_readable(str path) {
    struct platform_file f;
    struct error err;
    if (platform_file_open(path, platform_open_read, &f, &err) != status_ok) {
        return false;
    }
    platform_file_close(&f);
    return true;
}

enum sessions_cmd_result sessions_commands_sound_play(struct sessions_core *core, struct sessions_sink *sink,
                                                      const struct lang_sound_play *r) {
    str path = r->sound;
    bool has_tab = r->target != nullptr && sink->target.has_tab;
    uint32_t tab = has_tab ? sink->target.tab : 0;

    struct buf why;
    buf_init(&why, sink->a);
    bool play = sessions_sound_decide(core, sink, r->has_reason ? &r->reason : nullptr, has_tab, tab,
                                      sessions_session_tab_seen, &why);
    if (!play) {
        str w = buf_str(&why);
        sound_record(core, has_tab, tab, path, &w);
        buf_drop(&why);
        return SESSIONS_CMD_NORMAL;
    }
    buf_drop(&why);

    if (!sound_readable(path)) {
        sessions_sink_failf(sink, "can't read %.*s", (int)path.len, path.ptr);
        return SESSIONS_CMD_ERROR;
    }
    struct buf cause;
    buf_init(&cause, sink->a);
    enum sessions_cmd_result result = SESSIONS_CMD_NORMAL;
    if (sound_start(core, path, &cause)) {
        sound_record(core, has_tab, tab, path, nullptr);
    } else {
        sessions_sink_fail(sink, buf_str(&cause));
        result = SESSIONS_CMD_ERROR;
    }
    buf_drop(&cause);
    return result;
}

enum status sessions_sound_play_for(struct sessions_core *core, bool has_tab, uint32_t tab, str path, const str *reason,
                                   struct error *err) {
    struct buf why;
    buf_init(&why, core->a);
    bool play = reason == nullptr && sessions_sound_decide(core, nullptr, nullptr, has_tab, tab,
                                                           sessions_session_tab_seen, &why);
    if (reason != nullptr) {
        buf_put(&why, *reason);
    }
    if (!play) {
        str w = buf_str(&why);
        sound_record(core, has_tab, tab, path, &w);
        buf_drop(&why);
        return status_ok;
    }
    buf_drop(&why);
    if (!sound_readable(path)) {
        error_set(err, "can't read %.*s", (int)path.len, path.ptr);
        return status_failed;
    }
    struct buf cause;
    buf_init(&cause, core->a);
    enum status st = status_ok;
    if (sound_start(core, path, &cause)) {
        sound_record(core, has_tab, tab, path, nullptr);
    } else {
        error_set(err, "%.*s", (int)cause.len, cause.ptr);
        st = status_failed;
    }
    buf_drop(&cause);
    return st;
}

static enum sessions_cmd_result sound_cmd_play(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    const struct lang_sound_play *r = lang_request_get_sound_play(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_sound_play(core, sink, r);
}

const struct sessions_command_entry sessions_cmd_sound_play = {
    .piece = "sessions",
    .noun = "sound",
    .verb = "play",
    .old_name = "play-sound",
    .usage = "[-s reason] [-t target-pane] path",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = sound_cmd_play,
};
