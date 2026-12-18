// A popup closed by an app's call (calls_popup.h).
#include "sessions/calls_popup.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/server.h"

struct popup_call {
    bool failed;
    str client;
};

static void popup_close_work(struct sessions_core *core, void *data) {
    struct popup_call *c = data;
    uint32_t tc;
    bool found = c->client.len > 0 ? sessions_find_client_by_name(core, c->client, &tc)
                                   : sessions_find_best_client(core, nullptr, &tc);
    if (!found) {
        c->failed = true;
        return;
    }
    sessions_client_clear_overlay(core, tc);
}

enum status sessions_call_popup_close(struct sessions_door_line *line, str client, struct sessions_call_error *err) {
    struct popup_call c = {.client = client};
    if (line == nullptr || !sessions_door_line_run(line, popup_close_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (c.failed) {
        err->kind = sessions_call_not_found;
        error_set(&err->error, "no client %.*s shows ix here", (int)client.len, client.ptr);
        return status_failed;
    }
    return status_ok;
}
