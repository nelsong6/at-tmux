// command list: the commands a person types, each with its usage.
//
// From tmux's cmd-list-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <string.h>

#include "platform/text.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/registry.h"
#include "sessions/server.h"

// --- list ------------------------------------------------------------------------------------------

void sessions_commands_listed_init(struct sessions_commands_listed *l, struct allocator *a) {
    buf_init(&l->name, a);
    buf_init(&l->noun, a);
    buf_init(&l->verb, a);
    buf_init(&l->alias, a);
    buf_init(&l->old_names, a);
    buf_init(&l->usage, a);
}

void sessions_commands_listed_drop(struct sessions_commands_listed *l) {
    buf_drop(&l->name);
    buf_drop(&l->noun);
    buf_drop(&l->verb);
    buf_drop(&l->alias);
    buf_drop(&l->old_names);
    buf_drop(&l->usage);
}

void sessions_commands_listed(const struct sessions_core *core, const struct lang_command *command, str spoken,
                              struct sessions_commands_listed *out) {
    str name = str_from(command->name);
    size_t first_end = 0;
    while (first_end < name.len && name.ptr[first_end] != ' ') {
        first_end++;
    }
    str first = str_slice(name, 0, first_end);
    bool has_second = first_end < name.len;
    str second = STR("");
    if (has_second) {
        size_t at = first_end + 1;
        size_t end = at;
        while (end < name.len && name.ptr[end] != ' ') {
            end++;
        }
        second = str_slice(name, at, end - at);
        buf_put(&out->noun, first);
        buf_put(&out->verb, second);
    }
    size_t function = 0;
    bool named = has_second && core->registry != nullptr && sessions_function_named(name, &function);
    const struct sessions_command_entry *entry = named ? sessions_registry_function(core->registry, function) : nullptr;
    if (entry != nullptr && entry->alias != nullptr) {
        buf_put(&out->alias, str_from(entry->alias));
    }
    str alias = buf_str(&out->alias);
    if (entry == nullptr || entry->old_name == nullptr || str_eq(str_from(entry->old_name), spoken)) {
        buf_put(&out->old_names, alias);
    } else if (alias.len != 0) {
        buf_format(&out->old_names, "%s, %.*s", entry->old_name, (int)alias.len, alias.ptr);
    } else {
        buf_put(&out->old_names, str_from(entry->old_name));
    }
    buf_put(&out->name, spoken);
    buf_put(&out->usage, str_from(command->usage));
}

void sessions_commands_listed_line(const struct sessions_commands_listed *l, struct buf *out) {
    str name = buf_str(&l->name);
    str old = buf_str(&l->old_names);
    str usage = buf_str(&l->usage);
    if (old.len == 0) {
        buf_format(out, "%.*s %.*s", (int)name.len, name.ptr, (int)usage.len, usage.ptr);
    } else {
        buf_format(out, "%.*s (%.*s) %.*s", (int)name.len, name.ptr, (int)old.len, old.ptr, (int)usage.len,
                   usage.ptr);
    }
}

// One command's line, by -F or the default; printed unless empty.
static void command_list_print(const struct sessions_core *core, struct sessions_sink *sink,
                               const struct lang_command_list *r, const struct lang_command *command, str spoken) {
    struct sessions_commands_listed l;
    sessions_commands_listed_init(&l, core->a);
    sessions_commands_listed(core, command, spoken, &l);
    struct buf line;
    buf_init(&line, core->a);
    if (!r->has_format) {
        sessions_commands_listed_line(&l, &line);
    } else {
        const struct sessions_format_extra extra[] = {
            {.key = STR("command_list_name"), .value = buf_str(&l.name)},
            {.key = STR("command_list_noun"), .value = buf_str(&l.noun)},
            {.key = STR("command_list_verb"), .value = buf_str(&l.verb)},
            {.key = STR("command_list_alias"), .value = buf_str(&l.alias)},
            {.key = STR("command_list_old_names"), .value = buf_str(&l.old_names)},
            {.key = STR("command_list_usage"), .value = buf_str(&l.usage)},
        };
        const struct sessions_found *t = &sink->target;
        struct sessions_format_context ctx = {.has_client = sink->has_target_client,
                                              .client = sink->target_client,
                                              .has_session = t->has_session,
                                              .session = t->session,
                                              .has_tab = t->has_tab,
                                              .tab = t->tab,
                                              .has_pane = t->has_pane,
                                              .pane = t->pane};
        sessions_format_expand_with(core, &ctx, extra, sizeof extra / sizeof extra[0], r->format, &line);
    }
    if (line.len != 0) {
        sessions_sink_print(sink, buf_str(&line));
    }
    buf_drop(&line);
    sessions_commands_listed_drop(&l);
}

enum sessions_cmd_result sessions_commands_command_list(const struct sessions_core *core, struct sessions_sink *sink,
                                                        const struct lang_command_list *r) {
    if (r->command.len == 0) {
        for (size_t i = 0; i < lang_command_count; i++) {
            const struct lang_command *command = &lang_commands[i];
            command_list_print(core, sink, r, command, str_from(command->name));
            for (size_t k = 0; k < lang_spelling_count; k++) {
                const struct lang_spelling *s = &lang_spellings[k];
                if (strcmp(s->command, command->name) == 0 && strcmp(s->words, command->name) != 0) {
                    command_list_print(core, sink, r, command, str_from(s->words));
                }
            }
        }
        return SESSIONS_CMD_NORMAL;
    }

    struct buf joined;
    buf_init(&joined, core->a);
    for (size_t i = 0; i < r->command.len; i++) {
        if (i != 0) {
            buf_put(&joined, STR(" "));
        }
        buf_put(&joined, r->command.items[i]);
    }
    struct lang_strs words = {0};
    struct error err;
    if (lang_words_split(core->a, buf_str(&joined), &words, &err) != status_ok) {
        lang_strs_drop(core->a, &words);
        words = (struct lang_strs){0};
    }
    buf_drop(&joined);
    const struct lang_command *command = nullptr;
    size_t used = 0;
    char flag;
    size_t n = words.len < 3 ? words.len : 3;
    enum sessions_cmd_result result = SESSIONS_CMD_NORMAL;
    if (lang_words_find(words.items, n, &command, &used, &flag, &err) != status_ok) {
        sessions_sink_fail(sink, str_from(err.text));
        result = SESSIONS_CMD_ERROR;
    } else if (used != words.len) {
        str first = words.len == 0 ? STR("") : words.items[0];
        sessions_sink_failf(sink, "unknown command: %.*s", (int)first.len, first.ptr);
        result = SESSIONS_CMD_ERROR;
    } else if (used == 1) {
        command_list_print(core, sink, r, command, str_from(command->name));
    } else {
        struct buf spoken;
        buf_init(&spoken, core->a);
        for (size_t i = 0; i < used; i++) {
            if (i != 0) {
                buf_put(&spoken, STR(" "));
            }
            buf_put(&spoken, words.items[i]);
        }
        command_list_print(core, sink, r, command, buf_str(&spoken));
        buf_drop(&spoken);
    }
    lang_strs_drop(core->a, &words);
    return result;
}

// --- The entry -------------------------------------------------------------------------------------

static enum sessions_cmd_result command_cmd_list(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_command_list *r = lang_request_get_command_list(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    return sessions_commands_command_list(core, sink, r);
}

const struct sessions_command_entry sessions_cmd_command_list = {
    .piece = "sessions",
    .noun = "command",
    .verb = "list",
    .old_name = "list-commands",
    .alias = "lscm",
    .usage = "[-F format] [command]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_START_SERVER | SESSIONS_COMMAND_AFTER_HOOK,
    .call = command_cmd_list,
};

