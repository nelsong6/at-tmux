// command: prompt, confirm, list, history and clear-history.
//
// `command prompt` is a person's: its template is text a person typed, the answers put in for `%%`
// or `%1` (sessions_template_replace) and the result read as their command line. A built-in never
// asks this way (it uses sessions_status_ask with compiled answer code). `command confirm` runs a
// typed action, never text.
//
// Stated differences from the C (nothing reads them):
// - confirm's default prompt names the command as the world types it (`Confirm 'pane kill'?`), or
//   a handler by its name; the C named its old command (`kill-pane`).
// - With no -p, prompt shows the template's command as the world names it.
//
// From tmux's cmd-command-prompt.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-confirm-before.c:
// Copyright (c) 2009 Tiago Cunha <me@tiagocunha.org>
// From tmux's cmd-show-prompt-history.c:
// Copyright (c) 2021 Anindya Mukherjee <anindya49@hotmail.com>
// From tmux's cmd-list-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <string.h>

#include "platform/text.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/parse.h"
#include "sessions/prompt.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/status.h"
#include "sessions/ui.h"

// --- prompt ----------------------------------------------------------------------------------------

void sessions_commands_template_command(struct allocator *a, str template, struct buf *out) {
    struct lang_strs words = {0};
    struct error err;
    if (lang_words_split(a, template, &words, &err) != status_ok) {
        lang_strs_drop(a, &words);
        return;
    }
    const struct lang_command *command;
    size_t used;
    char flag;
    if (lang_words_find(words.items, words.len, &command, &used, &flag, &err) == status_ok) {
        buf_put(out, str_from(command->name));
    } else if (words.len != 0) {
        buf_put(out, words.items[0]);
    }
    lang_strs_drop(a, &words);
}

void sessions_commands_prompts(struct allocator *a, const struct lang_command_prompt *r,
                               struct platform_buf_list *prompts, struct platform_buf_list *inputs) {
    struct buf text;
    buf_init(&text, a);
    bool space = true;
    if (r->has_prompts) {
        buf_put(&text, r->prompts);
    } else if (r->template.len != 0) {
        buf_put(&text, STR("("));
        sessions_commands_template_command(a, r->template, &text);
        buf_put(&text, STR(")"));
    } else {
        buf_put(&text, STR(":"));
        space = false;
    }
    str input = r->has_inputs ? r->inputs : STR("");
    if (r->literal_inputs) {
        platform_buf_list_push(prompts, buf_str(&text));
        platform_buf_list_push(inputs, input);
        buf_drop(&text);
        return;
    }
    str all = buf_str(&text);
    struct buf one;
    buf_init(&one, a);
    size_t at = 0;
    size_t in = 0;
    bool inputs_left = r->has_inputs;
    while (at <= all.len) {
        size_t end = at;
        while (end < all.len && all.ptr[end] != ',') {
            end++;
        }
        buf_clear(&one);
        buf_put(&one, str_slice(all, at, end - at));
        if (space) {
            buf_put(&one, STR(" "));
        }
        platform_buf_list_push(prompts, buf_str(&one));
        // The next of the inputs, split at commas likewise; "" once they run out.
        str next = STR("");
        if (inputs_left) {
            size_t stop = in;
            while (stop < input.len && input.ptr[stop] != ',') {
                stop++;
            }
            next = str_slice(input, in, stop - in);
            inputs_left = stop < input.len;
            in = stop + 1;
        }
        platform_buf_list_push(inputs, next);
        at = end + 1;
    }
    buf_drop(&one);
    buf_drop(&text);
}

STATUS enum status sessions_commands_make_commands(struct allocator *a, const str *template, const str *answers,
                                                   size_t count, struct sessions_actions *out, struct error *err) {
    struct buf line;
    struct buf next;
    buf_init(&line, a);
    buf_init(&next, a);
    buf_put(&line, template == nullptr ? STR("%1") : *template);
    for (size_t i = 0; i < count; i++) {
        buf_clear(&next);
        sessions_template_replace(buf_str(&line), answers[i], (uint32_t)(i + 1), &next);
        struct buf swap = line;
        line = next;
        next = swap;
    }
    struct lang_request **requests = nullptr;
    size_t n = 0;
    enum status s = sessions_parse_config_to_requests(a, buf_str(&line), &requests, &n, err);
    if (s == status_ok) {
        for (size_t i = 0; i < n; i++) {
            sessions_actions_push(a, out, sessions_action_request(requests[i]));
        }
        if (requests != nullptr) {
            ALLOC_DROP(a, requests, n);
        }
    }
    buf_drop(&next);
    buf_drop(&line);
    return s;
}

uint32_t sessions_commands_prompt_flags(const struct lang_command_prompt *r) {
    if (r->one_key) {
        return SESSIONS_PROMPT_SINGLE;
    }
    if (r->numeric) {
        return SESSIONS_PROMPT_NUMERIC;
    }
    if (r->incremental) {
        return SESSIONS_PROMPT_INCREMENTAL;
    }
    if (r->key_name) {
        return SESSIONS_PROMPT_KEY;
    }
    if (r->on_change) {
        return SESSIONS_PROMPT_BSPACE_EXIT;
    }
    return 0;
}

// What a prompt keeps while it is open (struct cmd_command_prompt_cdata).
struct command_asking {
    // The item waiting for the answers, unless -b or -i.
    bool has_item;
    uint64_t item;
    bool has_template;
    struct buf template;
    bool expand;
    struct sessions_found target;
    uint32_t flags;
    struct platform_buf_list prompts;
    struct platform_buf_list inputs;
    size_t current;
    struct platform_buf_list answers;
};

static void command_asking_drop(struct allocator *a, void *data) {
    struct command_asking *ask = data;
    buf_drop(&ask->template);
    platform_buf_list_drop(&ask->prompts);
    platform_buf_list_drop(&ask->inputs);
    platform_buf_list_drop(&ask->answers);
    ALLOC_DROP(a, ask, 1);
}

static enum sessions_prompt_next command_asking_close(struct sessions_core *core, struct command_asking *ask) {
    if (ask->has_item) {
        ask->has_item = false;
        sessions_queue_continue(core, ask->item);
    }
    return SESSIONS_PROMPT_NEXT_CLOSE;
}

// The actions the answers make run: after the waiting item, else on the client's queue; an error
// as an item there.
static void command_asking_run(struct sessions_core *core, uint32_t client, struct command_asking *ask,
                               const str *answers, size_t count) {
    struct buf expanded;
    buf_init(&expanded, core->a);
    str template = buf_str(&ask->template);
    if (ask->has_template && ask->expand) {
        struct sessions_format_context ctx = {.has_client = true,
                                              .client = client,
                                              .has_session = ask->target.has_session,
                                              .session = ask->target.session,
                                              .has_tab = ask->target.has_tab,
                                              .tab = ask->target.tab,
                                              .has_pane = ask->target.has_pane,
                                              .pane = ask->target.pane};
        sessions_format_expand(core, &ctx, template, &expanded);
        template = buf_str(&expanded);
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    struct error err;
    if (sessions_commands_make_commands(core->a, ask->has_template ? &template : nullptr, answers, count, &actions,
                                        &err) != status_ok) {
        sessions_actions_drop(core->a, &actions);
        sessions_queue_append(core, &client, sessions_item_error_item(core, str_from(err.text)));
    } else if (!ask->has_item) {
        struct sessions_origin origin = {0};
        sessions_queue_run_actions(core, &client, &origin, &actions);
    } else {
        uint64_t last;
        sessions_queue_insert_after_id(core, ask->item, &actions, &last);
    }
    buf_drop(&expanded);
}

// cmd_command_prompt_callback.
static enum sessions_prompt_next command_asking_input(struct sessions_core *core, uint32_t client, void *data,
                                                      const str *text, bool done, struct buf *next_prompt,
                                                      struct buf *next_input) {
    struct command_asking *ask = data;
    if (text == nullptr) {
        return command_asking_close(core, ask);
    }
    if (done) {
        if ((ask->flags & SESSIONS_PROMPT_INCREMENTAL) != 0) {
            return command_asking_close(core, ask);
        }
        platform_buf_list_push(&ask->answers, *text);
        ask->current++;
        if (ask->current < ask->prompts.len) {
            buf_put(next_prompt, buf_str(&ask->prompts.items[ask->current]));
            buf_put(next_input, buf_str(&ask->inputs.items[ask->current]));
            return SESSIONS_PROMPT_NEXT_UPDATE;
        }
    }
    size_t count = ask->answers.len + (done ? 0 : 1);
    str *answers = ALLOC(core->a, str, count == 0 ? 1 : count);
    for (size_t i = 0; i < ask->answers.len; i++) {
        answers[i] = buf_str(&ask->answers.items[i]);
    }
    if (!done) {
        answers[ask->answers.len] = *text;
    }
    command_asking_run(core, client, ask, answers, count);
    ALLOC_DROP(core->a, answers, count == 0 ? 1 : count);
    if (!done) {
        return SESSIONS_PROMPT_NEXT_KEEP;
    }
    return command_asking_close(core, ask);
}

enum sessions_cmd_result sessions_commands_command_prompt(struct sessions_core *core, struct sessions_item *item,
                                                          uint32_t client, const struct lang_command_prompt *r) {
    if (sessions_status_prompt_active(core, client)) {
        return SESSIONS_CMD_NORMAL;
    }
    bool wait = !r->background && !r->incremental;
    enum sessions_prompt_kind kind = SESSIONS_PROMPT_COMMAND;
    if (r->has_prompt_type && !sessions_prompt_kind_from_name(r->prompt_type, &kind)) {
        sessions_item_errorf(item, "unknown type: %.*s", (int)r->prompt_type.len, r->prompt_type.ptr);
        return SESSIONS_CMD_ERROR;
    }
    struct command_asking *ask = ALLOC_ZEROED(core->a, struct command_asking, 1);
    ask->has_item = wait;
    ask->item = item->id;
    ask->has_template = r->template.len != 0;
    buf_init(&ask->template, core->a);
    buf_put(&ask->template, r->template);
    ask->expand = r->template_is_format;
    ask->target = item->target;
    ask->flags = sessions_commands_prompt_flags(r);
    platform_buf_list_init(&ask->prompts, core->a);
    platform_buf_list_init(&ask->inputs, core->a);
    platform_buf_list_init(&ask->answers, core->a);
    sessions_commands_prompts(core->a, r, &ask->prompts, &ask->inputs);
    sessions_status_prompt_set(core, client, &item->target, buf_str(&ask->prompts.items[0]),
                               buf_str(&ask->inputs.items[0]), ask->flags, kind, command_asking_input, ask,
                               command_asking_drop);
    return wait ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

// --- confirm ---------------------------------------------------------------------------------------

void sessions_commands_action_name(const struct sessions_action *action, struct buf *out) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
    case SESSIONS_ACTION_FUNCTION: {
        const char *name = action->request == nullptr ? nullptr : lang_command_name(action->request);
        if (name != nullptr) {
            buf_put(out, str_from(name));
        }
        break;
    }
    case SESSIONS_ACTION_HANDLER:
        buf_put(out, str_from(action->handler));
        break;
    case SESSIONS_ACTION_CALL:
        buf_put(out, str_from(action->call_name));
        break;
    case SESSIONS_ACTION_SEQUENCE:
        if (action->sequence.len != 0) {
            sessions_commands_action_name(&action->sequence.items[0], out);
        }
        break;
    }
}

bool sessions_commands_confirm_key(const str *given, char *out) {
    if (given == nullptr) {
        *out = 'y';
        return true;
    }
    if (given->len == 1 && given->ptr[0] > 31 && given->ptr[0] < 127) {
        *out = given->ptr[0];
        return true;
    }
    return false;
}

bool sessions_commands_confirms(str answer, char key, bool default_yes) {
    if (answer.len == 0) {
        return false;
    }
    if (answer.ptr[0] == key) {
        return true;
    }
    return answer.ptr[0] == '\r' && default_yes;
}

// What a confirm keeps while it asks (struct cmd_confirm_before_data).
struct command_confirming {
    bool has_item;
    uint64_t item;
    bool has_asker;
    uint32_t asker;
    char key;
    bool default_yes;
    bool has_action;
    struct sessions_action action;
};

static void command_confirming_drop(struct allocator *a, void *data) {
    struct command_confirming *cf = data;
    if (cf->has_action) {
        sessions_action_drop(a, &cf->action);
    }
    ALLOC_DROP(a, cf, 1);
}

// cmd_confirm_before_callback.
static enum sessions_prompt_next command_confirming_input(struct sessions_core *core, uint32_t client, void *data,
                                                          const str *text, bool done, struct buf *next_prompt,
                                                          struct buf *next_input) {
    (void)done;
    (void)next_prompt;
    (void)next_input;
    struct command_confirming *cf = data;
    const struct sessions_client *c = sessions_core_client(core, client);
    bool dead = c == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0;
    int32_t retcode = 1;
    if (!dead && text != nullptr && sessions_commands_confirms(*text, cf->key, cf->default_yes)) {
        retcode = 0;
        if (cf->has_action) {
            cf->has_action = false;
            struct sessions_actions actions;
            sessions_actions_init(&actions);
            sessions_actions_push(core->a, &actions, cf->action);
            if (cf->has_item) {
                uint64_t last;
                sessions_queue_insert_after_id(core, cf->item, &actions, &last);
            } else {
                struct sessions_origin origin = {0};
                sessions_queue_run_actions(core, &client, &origin, &actions);
            }
        }
    }
    if (cf->has_item) {
        cf->has_item = false;
        if (cf->has_asker) {
            struct sessions_client *asker = sessions_core_client(core, cf->asker);
            if (asker != nullptr && !asker->has_session) {
                asker->retval = retcode;
            }
        }
        sessions_queue_continue(core, cf->item);
    }
    return SESSIONS_PROMPT_NEXT_CLOSE;
}

enum sessions_cmd_result sessions_commands_command_confirm(struct sessions_core *core, struct sessions_item *item,
                                                           uint32_t client, const struct lang_command_confirm *r) {
    if (r->action == nullptr) {
        sessions_item_error(item, STR("no command"));
        return SESSIONS_CMD_ERROR;
    }
    bool has = false;
    struct sessions_action action;
    struct error err;
    if (sessions_commands_action_from(core, r->action, &has, &action, &err) != status_ok) {
        sessions_item_error(item, str_from(err.text));
        return SESSIONS_CMD_ERROR;
    }
    if (!has) {
        sessions_item_error(item, STR("no command"));
        return SESSIONS_CMD_ERROR;
    }
    char key;
    if (!sessions_commands_confirm_key(r->has_confirm_key ? &r->confirm_key : nullptr, &key)) {
        sessions_action_drop(core->a, &action);
        sessions_item_error(item, STR("invalid confirm key"));
        return SESSIONS_CMD_ERROR;
    }
    bool wait = !r->background;
    struct buf prompt;
    buf_init(&prompt, core->a);
    if (r->has_prompt) {
        buf_format(&prompt, "%.*s ", (int)r->prompt.len, r->prompt.ptr);
    } else {
        buf_put(&prompt, STR("Confirm '"));
        sessions_commands_action_name(&action, &prompt);
        buf_format(&prompt, "'? (%c/n) ", key);
    }
    struct command_confirming *cf = ALLOC_ZEROED(core->a, struct command_confirming, 1);
    cf->has_item = wait;
    cf->item = item->id;
    cf->has_asker = item->has_client;
    cf->asker = item->client;
    cf->key = key;
    cf->default_yes = r->default_yes;
    cf->has_action = true;
    cf->action = action;
    sessions_status_prompt_set(core, client, &item->target, buf_str(&prompt), STR(""), SESSIONS_PROMPT_SINGLE,
                               SESSIONS_PROMPT_COMMAND, command_confirming_input, cf, command_confirming_drop);
    buf_drop(&prompt);
    return wait ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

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
    const struct sessions_command_entry *entry =
        has_second && core->registry != nullptr ? sessions_registry_find(core->registry, first, second) : nullptr;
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
static void command_list_print(const struct sessions_core *core, struct sessions_item *item,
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
        const struct sessions_found *t = &item->target;
        struct sessions_format_context ctx = {.has_client = item->has_target_client,
                                              .client = item->target_client,
                                              .has_session = t->has_session,
                                              .session = t->session,
                                              .has_tab = t->has_tab,
                                              .tab = t->tab,
                                              .has_pane = t->has_pane,
                                              .pane = t->pane};
        sessions_format_expand_with(core, &ctx, extra, sizeof extra / sizeof extra[0], r->format, &line);
    }
    if (line.len != 0) {
        sessions_item_print(item, buf_str(&line));
    }
    buf_drop(&line);
    sessions_commands_listed_drop(&l);
}

enum sessions_cmd_result sessions_commands_command_list(const struct sessions_core *core, struct sessions_item *item,
                                                        const struct lang_command_list *r) {
    if (r->command.len == 0) {
        for (size_t i = 0; i < lang_command_count; i++) {
            const struct lang_command *command = &lang_commands[i];
            command_list_print(core, item, r, command, str_from(command->name));
            for (size_t k = 0; k < lang_spelling_count; k++) {
                const struct lang_spelling *s = &lang_spellings[k];
                if (strcmp(s->command, command->name) == 0 && strcmp(s->words, command->name) != 0) {
                    command_list_print(core, item, r, command, str_from(s->words));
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
        sessions_item_error(item, str_from(err.text));
        result = SESSIONS_CMD_ERROR;
    } else if (used != words.len) {
        str first = words.len == 0 ? STR("") : words.items[0];
        sessions_item_errorf(item, "unknown command: %.*s", (int)first.len, first.ptr);
        result = SESSIONS_CMD_ERROR;
    } else if (used == 1) {
        command_list_print(core, item, r, command, str_from(command->name));
    } else {
        struct buf spoken;
        buf_init(&spoken, core->a);
        for (size_t i = 0; i < used; i++) {
            if (i != 0) {
                buf_put(&spoken, STR(" "));
            }
            buf_put(&spoken, words.items[i]);
        }
        command_list_print(core, item, r, command, buf_str(&spoken));
        buf_drop(&spoken);
    }
    lang_strs_drop(core->a, &words);
    return result;
}

// --- history, clear-history --------------------------------------------------------------------------

// A prompt type's kind by -T: *has false for none; false (the item told) for one that isn't.
static bool command_history_kind(struct sessions_item *item, bool given, str name, bool *has,
                                 enum sessions_prompt_kind *kind) {
    *has = false;
    if (!given) {
        return true;
    }
    if (!sessions_prompt_kind_from_name(name, kind)) {
        sessions_item_errorf(item, "invalid type: %.*s", (int)name.len, name.ptr);
        return false;
    }
    *has = true;
    return true;
}

enum sessions_cmd_result sessions_commands_command_history(const struct sessions_core *core,
                                                           struct sessions_item *item,
                                                           const struct lang_command_history *r) {
    bool has;
    enum sessions_prompt_kind only;
    if (!command_history_kind(item, r->has_prompt_type, r->prompt_type, &has, &only)) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf line;
    buf_init(&line, core->a);
    for (uint32_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
        enum sessions_prompt_kind kind = (enum sessions_prompt_kind)k;
        if (has && kind != only) {
            continue;
        }
        str name = sessions_prompt_kind_name(kind);
        buf_clear(&line);
        buf_format(&line, "History for %.*s:\n", (int)name.len, name.ptr);
        sessions_item_print(item, buf_str(&line));
        const struct sessions_prompt_lines *lines = sessions_status_prompt_history(core, kind);
        for (size_t i = 0; lines != nullptr && i < lines->len; i++) {
            str text = buf_str(&lines->items[i]);
            buf_clear(&line);
            buf_format(&line, "%zu: %.*s", i + 1, (int)text.len, text.ptr);
            sessions_item_print(item, buf_str(&line));
        }
        sessions_item_print(item, STR(""));
    }
    buf_drop(&line);
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_command_clear_history(struct sessions_core *core,
                                                                 struct sessions_item *item,
                                                                 const struct lang_command_clear_history *r) {
    bool has;
    enum sessions_prompt_kind only;
    if (!command_history_kind(item, r->has_prompt_type, r->prompt_type, &has, &only)) {
        return SESSIONS_CMD_ERROR;
    }
    sessions_status_prompt_clear_history(core, has ? &only : nullptr);
    return SESSIONS_CMD_NORMAL;
}

// --- The entries -------------------------------------------------------------------------------------

static enum sessions_cmd_result command_cmd_prompt(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_command_prompt *r = lang_request_get_command_prompt(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    bool has = false;
    uint32_t client = 0;
    if (!sessions_commands_target_client(core, item, r->target, false, &has, &client) || !has) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_command_prompt(core, item, client, r);
}

static enum sessions_cmd_result command_cmd_confirm(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_command_confirm *r = lang_request_get_command_confirm(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    bool has = false;
    uint32_t client = 0;
    if (!sessions_commands_target_client(core, item, r->target, false, &has, &client) || !has) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_command_confirm(core, item, client, r);
}

static enum sessions_cmd_result command_cmd_list(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_command_list *r = lang_request_get_command_list(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    return sessions_commands_command_list(core, item, r);
}

static enum sessions_cmd_result command_cmd_history(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_command_history *r = lang_request_get_command_history(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    return sessions_commands_command_history(core, item, r);
}

static enum sessions_cmd_result command_cmd_clear_history(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_command_clear_history *r = lang_request_get_command_clear_history(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    return sessions_commands_command_clear_history(core, item, r);
}

const struct sessions_command_entry sessions_cmd_command_prompt = {
    .piece = "sessions",
    .noun = "command",
    .verb = "prompt",
    .old_name = "command-prompt",
    .usage = "[-1beFiklN] [-I inputs] [-p prompts] [-t target-client] [-T prompt-type] [template]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = 0,
    .exec = command_cmd_prompt,
};

const struct sessions_command_entry sessions_cmd_command_confirm = {
    .piece = "sessions",
    .noun = "command",
    .verb = "confirm",
    .old_name = "confirm-before",
    .alias = "confirm",
    .usage = "[-by] [-c confirm-key] [-p prompt] [-t target-client] command",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = 0,
    .exec = command_cmd_confirm,
};

const struct sessions_command_entry sessions_cmd_command_list = {
    .piece = "sessions",
    .noun = "command",
    .verb = "list",
    .old_name = "list-commands",
    .alias = "lscm",
    .usage = "[-F format] [command]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_START_SERVER | SESSIONS_COMMAND_AFTER_HOOK,
    .exec = command_cmd_list,
};

const struct sessions_command_entry sessions_cmd_command_history = {
    .piece = "sessions",
    .noun = "command",
    .verb = "history",
    .old_name = "show-prompt-history",
    .alias = "showphist",
    .usage = "[-T prompt-type]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = command_cmd_history,
};

const struct sessions_command_entry sessions_cmd_command_clear_history = {
    .piece = "sessions",
    .noun = "command",
    .verb = "clear-history",
    .old_name = "clear-prompt-history",
    .alias = "clearphist",
    .usage = "[-T prompt-type]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = command_cmd_clear_history,
};
