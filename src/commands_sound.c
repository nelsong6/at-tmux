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
    struct error err;
    if (platform_play_sound(path, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    sound_record(core, has_tab, tab, path, nullptr);
    return SESSIONS_CMD_NORMAL;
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
    if (platform_play_sound(path, err) != status_ok) {
        return status_failed;
    }
    sound_record(core, has_tab, tab, path, nullptr);
    return status_ok;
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
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = sound_cmd_play,
};
