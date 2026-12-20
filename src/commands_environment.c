// environment: set, show. Every change goes through sessions_environment_change, the one way the
// world's environments change: the session's or the global table, never the process's own.
//
// From tmux's cmd-set-environment.c and cmd-show-environment.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "sessions/answer.h"
#include "sessions/core.h"
#include "sessions/environment.h"

// The environment -g or -t names, or the error the C gives for neither.
static bool env_cmd_which(struct sessions_sink *sink, bool global, bool has_text, str text,
                          struct sessions_environment_which *out) {
    if (global) {
        *out = (struct sessions_environment_which){0};
        return true;
    }
    if (sink->target.has_session) {
        *out = (struct sessions_environment_which){.has_session = true, .session = sink->target.session};
        return true;
    }
    if (has_text) {
        sessions_sink_failf(sink, "no such session: %.*s", (int)text.len, text.ptr);
    } else {
        sessions_sink_fail(sink, STR("no current session"));
    }
    return false;
}

static enum sessions_cmd_result env_cmd_set_with(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_environment_set *r, struct buf *value,
                                                 struct buf *text) {
    str name = r->name;
    if (name.len == 0) {
        sessions_sink_fail(sink, STR("empty variable name"));
        return SESSIONS_CMD_ERROR;
    }
    if (str_find(name, STR("=")) != name.len) {
        sessions_sink_fail(sink, STR("variable name contains ="));
        return SESSIONS_CMD_ERROR;
    }
    if (r->has_value && r->expand_format) {
        sessions_commands_expand_from_target(core, sink, r->value, value);
    } else if (r->has_value) {
        buf_put(value, r->value);
    }
    bool has_text = r->session != nullptr && sessions_find_target_text(r->session, text);
    struct sessions_environment_which which;
    if (!env_cmd_which(sink, r->global, has_text, buf_str(text), &which)) {
        return SESSIONS_CMD_ERROR;
    }

    if (r->unset) {
        if (r->has_value) {
            sessions_sink_fail(sink, STR("can't specify a value with -u"));
            return SESSIONS_CMD_ERROR;
        }
        sessions_environment_change(core, which, name, SESSIONS_ENVIRONMENT_UNSET, 0, STR(""));
    } else if (r->remove) {
        if (r->has_value) {
            sessions_sink_fail(sink, STR("can't specify a value with -r"));
            return SESSIONS_CMD_ERROR;
        }
        sessions_environment_change(core, which, name, SESSIONS_ENVIRONMENT_REMOVE, 0, STR(""));
    } else {
        if (!r->has_value) {
            sessions_sink_fail(sink, STR("no value specified"));
            return SESSIONS_CMD_ERROR;
        }
        uint32_t flags = r->hidden ? SESSIONS_ENVIRON_HIDDEN : 0;
        sessions_environment_change(core, which, name, SESSIONS_ENVIRONMENT_SET, flags, buf_str(value));
    }
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_environment_set(struct sessions_core *core, struct sessions_sink *sink,
                                                           const struct lang_environment_set *r) {
    struct buf value;
    struct buf text;
    buf_init(&value, sink->a);
    buf_init(&text, sink->a);
    enum sessions_cmd_result result = env_cmd_set_with(core, sink, r, &value, &text);
    buf_drop(&text);
    buf_drop(&value);
    return result;
}

void sessions_commands_shell_escape(str value, struct buf *out) {
    for (size_t i = 0; i < value.len; i++) {
        char c = value.ptr[i];
        if (c == '$' || c == '`' || c == '"' || c == '\\') {
            buf_put_byte(out, '\\');
        }
        buf_put_byte(out, c);
    }
}

// One variable as show prints it (cmd_show_environment_print), or false when -h and its
// hiddenness don't match.
static bool env_cmd_line(const struct sessions_environment_entry *e, bool hidden, bool shell, struct buf *out) {
    if (hidden != ((e->flags & SESSIONS_ENVIRON_HIDDEN) != 0)) {
        return false;
    }
    str name = buf_str(&e->name);
    str value = buf_str(&e->value);
    if (!shell && e->has_value) {
        buf_format(out, "%.*s=%.*s", (int)name.len, name.ptr, (int)value.len, value.ptr);
    } else if (!shell) {
        buf_format(out, "-%.*s", (int)name.len, name.ptr);
    } else if (e->has_value) {
        buf_format(out, "%.*s=\"", (int)name.len, name.ptr);
        sessions_commands_shell_escape(value, out);
        buf_format(out, "\"; export %.*s;", (int)name.len, name.ptr);
    } else {
        buf_format(out, "unset %.*s;", (int)name.len, name.ptr);
    }
    return true;
}

static enum sessions_cmd_result env_cmd_show_with(const struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_environment_show *r, struct buf *text) {
    bool has_text = r->session != nullptr && sessions_find_target_text(r->session, text);
    if (has_text && !sink->target.has_session) {
        str t = buf_str(text);
        sessions_sink_failf(sink, "no such session: %.*s", (int)t.len, t.ptr);
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_environment_which which;
    if (!env_cmd_which(sink, r->global, has_text, buf_str(text), &which)) {
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_environment *environment = sessions_environment_get(core, which);
    if (environment == nullptr) {
        return SESSIONS_CMD_ERROR;
    }

    const struct sessions_environment_entry *one = nullptr;
    if (r->has_name) {
        one = sessions_environment_find(environment, r->name);
        if (one == nullptr) {
            sessions_sink_failf(sink, "unknown variable: %.*s", (int)r->name.len, r->name.ptr);
            return SESSIONS_CMD_ERROR;
        }
    }
    size_t n = one != nullptr ? 1 : sessions_environment_count(environment);

    struct buf line;
    buf_init(&line, sink->a);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_environment_entry *e = one != nullptr ? one : sessions_environment_at(environment, i);
        buf_clear(&line);
        if (env_cmd_line(e, r->hidden, r->shell_form, &line)) {
            sessions_sink_print(sink, buf_str(&line));
        }
    }
    buf_drop(&line);
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_environment_show(const struct sessions_core *core,
                                                            struct sessions_sink *sink,
                                                            const struct lang_environment_show *r) {
    struct buf text;
    buf_init(&text, sink->a);
    enum sessions_cmd_result result = env_cmd_show_with(core, sink, r, &text);
    buf_drop(&text);
    return result;
}

static enum sessions_cmd_result env_cmd_set(struct sessions_core *core, struct sessions_sink *sink,
                                            const struct lang_request *request) {
    const struct lang_environment_set *r = lang_request_get_environment_set(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, sink, r->session, SESSIONS_TARGET_SESSION, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_environment_set(core, sink, r);
}

static enum sessions_cmd_result env_cmd_show(struct sessions_core *core, struct sessions_sink *sink,
                                             const struct lang_request *request) {
    const struct lang_environment_show *r = lang_request_get_environment_show(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, sink, r->session, SESSIONS_TARGET_SESSION, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_environment_show(core, sink, r);
}

const struct sessions_command_entry sessions_cmd_environment_set = {
    .piece = "sessions",
    .noun = "environment",
    .verb = "set",
    .old_name = "set-environment",
    .alias = "setenv",
    .usage = "[-Fhgru] [-t target-session] variable [value]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = env_cmd_set,
};

const struct sessions_command_entry sessions_cmd_environment_show = {
    .piece = "sessions",
    .noun = "environment",
    .verb = "show",
    .old_name = "show-environment",
    .alias = "showenv",
    .usage = "[-hgs] [-t target-session] [variable]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = env_cmd_show,
};
