// ix: end; the noun is shared (other pieces add verbs). start-server, which did nothing on the
// server, is gone, and so is access (server-access): it said which of the PC's users a command
// client could connect as, and the command clients went with the command line's wire.
//
// From tmux's cmd-kill-server.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "sessions/core.h"
#include "sessions/server.h"

// cmd_kill_server_exec: the server ends as on SIGTERM (server_signal's SIGTERM arm).
enum sessions_cmd_result sessions_commands_ix_end(struct sessions_core *core) {
    core->server->exit = true;
    sessions_server_send_exit(core);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result ix_cmd_end(struct sessions_core *core, struct sessions_sink *sink,
                                           const struct lang_request *request) {
    (void)sink, (void)request;
    return sessions_commands_ix_end(core);
}

const struct sessions_command_entry sessions_cmd_ix_end = {
    .piece = "sessions",
    .noun = "ix",
    .verb = "end",
    .old_name = "kill-server",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = 0,
    .call = ix_cmd_end,
};
