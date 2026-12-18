// What an app does to draw the eye to a pane's tab (calls_attention.h): each on the core's thread through the app's line,
// never waiting.
#include "sessions/calls_attention.h"

#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/options.h"

#include <inttypes.h>

// The tab option a tab's work status is (commands_session.c's SESSIONS_SET_STATUS_OPTION).
#define ATTENTION_STATUS_OPTION "@claude"

struct attention_call {
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
    uint32_t pane;
    enum lang_work_status status;
};

STATUS static enum status attention_run(struct sessions_door_line *line, void (*work)(struct sessions_core *, void *),
                                        struct attention_call *c, struct sessions_call_error *err) {
    if (line == nullptr || !sessions_door_line_run(line, work, c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (c->failed) {
        err->kind = c->kind;
        err->error = c->error;
        return status_failed;
    }
    return status_ok;
}

// The tab pane is in; false (c told) for none.
static bool attention_tab(const struct sessions_core *core, struct attention_call *c, uint32_t *tab) {
    struct sessions_found at;
    sessions_find_from_pane(core, c->pane, &at);
    if (!at.has_tab) {
        c->failed = true;
        c->kind = sessions_call_not_found;
        error_set(&c->error, "no pane %%%" PRIu32, c->pane);
        return false;
    }
    *tab = at.tab;
    return true;
}

static void attention_status_work(struct sessions_core *core, void *data) {
    struct attention_call *c = data;
    uint32_t tab;
    if (!attention_tab(core, c, &tab)) {
        return;
    }
    const char *state = nullptr;
    if (!sessions_session_status_value(c->status, &state)) {
        c->failed = true;
        c->kind = sessions_call_failed;
        error_set(&c->error, "unknown status %d: working, waiting, attention or done", (int)c->status);
        return;
    }
    struct sessions_place place = {.kind = SESSIONS_PLACE_TAB, .id = tab};
    if (state != nullptr) {
        sessions_options_set_string(core, place, STR(ATTENTION_STATUS_OPTION), false, str_from(state));
    } else {
        struct error ignored;
        (void)sessions_options_remove_or_default(core, place, STR(ATTENTION_STATUS_OPTION), nullptr, &ignored);
    }
}

enum status sessions_call_tab_status(struct sessions_door_line *line, uint32_t pane, enum lang_work_status status,
                                     struct sessions_call_error *err) {
    struct attention_call c = {.pane = pane, .status = status};
    return attention_run(line, attention_status_work, &c, err);
}
