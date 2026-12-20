// message: show, list. A tool's Query is message show's typed form: the target's fields as a
// record.
//
// Stated differences from the C (nothing reads them):
// - Control mode is gone, so message show has no `%message` line for a control client.
// - -I's input arrives with the request (the command role reads its standard input first), so the
//   command doesn't wait for it.
//
// From tmux's cmd-display-message.c:
// Copyright (c) 2009 Tiago Cunha <me@tiagocunha.org>
// From tmux's cmd-show-messages.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/core.h"
#include "sessions/draw.h"
#include "sessions/format.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/status.h"
#include "sessions/tty.h"

#define MESSAGE_CMD_SHOW_TEMPLATE                                                                                      \
    "[#{session_name}] #{tab_index}:#{tab_name}, current pane #{pane_index} - (%H:%M %d-%b-%y)"
#define MESSAGE_CMD_LIST_TEMPLATE "#{t/p:message_time}: #{message_text}"

// --- message show -----------------------------------------------------------------------------------

// -I: the input drawn in an empty pane (window_pane_start_input and its callback).
static enum sessions_cmd_result message_cmd_input(struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_message_show *r, const struct sessions_found *t) {
    if (!t->has_pane) {
        return SESSIONS_CMD_NORMAL;
    }
    const struct sessions_pane *wp = sessions_core_pane(core, t->pane);
    if (wp == nullptr || (wp->flags & SESSIONS_PANE_EMPTY) == 0) {
        sessions_sink_fail(sink, STR("pane is not empty"));
        return SESSIONS_CMD_ERROR;
    }
    sessions_input_parse(core, t->pane, r->input);
    return SESSIONS_CMD_NORMAL;
}

static void message_cmd_each(void *arg, str key, str value) {
    struct sessions_sink *sink = arg;
    struct buf line;
    buf_init(&line, sink->a);
    buf_format(&line, "%.*s=%.*s", (int)key.len, key.ptr, (int)value.len, value.ptr);
    sessions_sink_print(sink, buf_str(&line));
    buf_drop(&line);
}

static enum sessions_cmd_result message_cmd_show(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_message_show *r = lang_request_get_message_show(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, sink, r->client, true, &has_tc, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->input_from_stdin || r->input.len != 0) {
        return message_cmd_input(core, sink, r, &target);
    }
    if (r->has_format && r->text.len != 0) {
        sessions_sink_fail(sink, STR("only one of -F or argument must be given"));
        return SESSIONS_CMD_ERROR;
    }
    int64_t delay = r->has_duration_ms ? (int32_t)r->duration_ms : -1;
    str template = r->text.len != 0 ? r->text : r->has_format ? r->format : STR(MESSAGE_CMD_SHOW_TEMPLATE);

    // -c names the client the message shows on; it is the formats' client too if it shows the
    // target's session, else the session's best client is.
    const struct sessions_client *tcl = has_tc ? sessions_core_client(core, tc) : nullptr;
    bool same = tcl != nullptr && tcl->has_session == target.has_session &&
                (!target.has_session || tcl->session == target.session);
    uint32_t c = tc;
    bool has_c = same;
    if (!same) {
        has_c = target.has_session && sessions_find_best_client(core, &target.session, &c);
    }
    struct sessions_format_context ctx = {.has_client = has_c,
                                          .client = c,
                                          .has_session = target.has_session,
                                          .session = target.session,
                                          .has_tab = target.has_tab,
                                          .tab = target.tab,
                                          .has_pane = target.has_pane,
                                          .pane = target.pane};

    if (r->all) {
        struct sessions_format_tree ft;
        sessions_commands_format_tree(&ft, core, &ctx, nullptr, 0, r->verbose);
        sessions_format_each(&ft, message_cmd_each, sink);
        sessions_format_tree_drop(&ft);
        return SESSIONS_CMD_NORMAL;
    }

    struct buf msg;
    buf_init(&msg, core->a);
    if (r->literal) {
        buf_put(&msg, template);
    } else {
        sessions_commands_expand(core, &ctx, nullptr, 0, template, true, r->verbose, &msg);
    }
    if (r->print && sink->typed) {
        // Typed in ix's shell, which shows what it prints.
        sessions_sink_print(sink, buf_str(&msg));
    } else if (!sink->has_client) {
        sessions_sink_fail(sink, buf_str(&msg));
    } else if (r->print) {
        sessions_sink_print(sink, buf_str(&msg));
    } else if (has_tc) {
        // No styles ignored; -N lets keys through, -C keeps the panes drawing.
        sessions_status_message_set_for(core, &tc, delay, false, r->ignore_keys, r->keep_updating, buf_str(&msg));
    }
    buf_drop(&msg);
    return SESSIONS_CMD_NORMAL;
}

// --- message list -------------------------------------------------------------------------------------

static enum sessions_cmd_result message_cmd_list(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_message_list *r = lang_request_get_message_list(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, sink, r->target, true, &has_tc, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->jobs) {
        struct buf *lines;
        size_t count;
        sessions_job_summary(core, false, &lines, &count);
        for (size_t i = 0; i < count; i++) {
            sessions_sink_print(sink, buf_str(&lines[i]));
            buf_drop(&lines[i]);
        }
        if (lines != nullptr) {
            ALLOC_DROP(core->a, lines, count);
        }
        return SESSIONS_CMD_NORMAL;
    }

    const struct sessions_found *t = &sink->target;
    struct sessions_format_context ctx = {.has_client = sink->has_target_client,
                                          .client = sink->target_client,
                                          .has_session = t->has_session,
                                          .session = t->session,
                                          .has_tab = t->has_tab,
                                          .tab = t->tab,
                                          .has_pane = t->has_pane,
                                          .pane = t->pane};
    struct buf line;
    buf_init(&line, core->a);
    for (size_t i = core->server->messages_len; i-- > 0;) {
        const struct sessions_server_message *m = &core->server->messages[i];
        char number[16];
        int nn = snprintf(number, sizeof number, "%" PRIu32, m->num);
        char time[24];
        int64_t secs = m->time < 0 ? 0 : m->time / 1000000000;
        int nt = snprintf(time, sizeof time, "%" PRId64, secs);
        struct sessions_format_extra vars[] = {
            {.key = STR("message_text"), .value = buf_str(&m->text)},
            {.key = STR("message_number"), .value = {number, (size_t)nn}},
            {.key = STR("message_time"), .value = {time, (size_t)nt}},
        };
        buf_clear(&line);
        sessions_commands_expand(core, &ctx, vars, sizeof vars / sizeof vars[0], STR(MESSAGE_CMD_LIST_TEMPLATE), false,
                                 false, &line);
        sessions_sink_print(sink, buf_str(&line));
    }
    buf_drop(&line);
    return SESSIONS_CMD_NORMAL;
}

// --- The entries -----------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_message_show = {
    .piece = "sessions",
    .noun = "message",
    .verb = "show",
    .old_name = "display-message",
    .alias = "display",
    .usage = "[-aCIlNpv] [-c target-client] [-d delay] [-F format] [-t target-pane] [message]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = message_cmd_show,
};

const struct sessions_command_entry sessions_cmd_message_list = {
    .piece = "sessions",
    .noun = "message",
    .verb = "list",
    .old_name = "show-messages",
    .alias = "showmsgs",
    .usage = "[-J] [-t target-client]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = message_cmd_list,
};

const struct sessions_command_entry *const sessions_cmd_message_entries[] = {
    &sessions_cmd_message_show,
    &sessions_cmd_message_list,
};
const size_t sessions_cmd_message_entries_count =
    sizeof sessions_cmd_message_entries / sizeof sessions_cmd_message_entries[0];
