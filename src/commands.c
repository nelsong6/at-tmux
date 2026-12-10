// What the pane, tab, layout and bar commands share (the Rust's commands/pane.rs helpers and
// mod.rs's register_s7a and register): their state, registration, targets, a typed program as the
// C's arguments, and args_string_percentage.
//
// From tmux's cmd.c and cmd-new-window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's arguments.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <stdlib.h>

#include "sessions/answer.h"
#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"

struct sessions_commands_state *sessions_commands_state_new(struct allocator *a) {
    struct sessions_commands_state *st = ALLOC_ZEROED(a, struct sessions_commands_state, 1);
    st->a = a;
    sessions_channels_init(st);
    return st;
}

void sessions_commands_state_free(struct sessions_commands_state *st) {
    if (st == nullptr) {
        return;
    }
    struct allocator *a = st->a;
    sessions_channels_drop(st);
    if (st->draws != nullptr) {
        ALLOC_DROP(a, st->draws, st->draws_cap);
    }
    ALLOC_DROP(a, st, 1);
}

STATUS static enum status commands_register_list(struct sessions_registry *r,
                                                 const struct sessions_command_entry *const *list, size_t count,
                                                 struct error *err) {
    for (size_t i = 0; i < count; i++) {
        if (sessions_registry_command(r, str_from(list[i]->piece), list[i], err) != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}

enum status sessions_commands_register_s7a(struct sessions_registry *r, struct error *err) {
    if (commands_register_list(r, sessions_cmd_pane_entries, sessions_cmd_pane_entries_count, err) != status_ok) {
        return status_failed;
    }
    if (commands_register_list(r, sessions_cmd_tab_entries, sessions_cmd_tab_entries_count, err) != status_ok) {
        return status_failed;
    }
    return commands_register_list(r, sessions_cmd_layout_entries, sessions_cmd_layout_entries_count, err);
}

enum status sessions_commands_register_s7b(struct sessions_registry *r, struct error *err) {
    if (commands_register_list(r, sessions_cmd_session_entries, sessions_cmd_session_entries_count, err) !=
        status_ok) {
        return status_failed;
    }
    // ix is a noun several pieces add verbs to.
    sessions_registry_share_noun(r, STR("ix"));
    if (commands_register_list(r, sessions_cmd_client_entries, sessions_cmd_client_entries_count, err) != status_ok) {
        return status_failed;
    }
    if (commands_register_list(r, sessions_cmd_buffer_entries, sessions_cmd_buffer_entries_count, err) != status_ok) {
        return status_failed;
    }
    if (commands_register_list(r, sessions_cmd_message_entries, sessions_cmd_message_entries_count, err) !=
        status_ok) {
        return status_failed;
    }
    if (commands_register_list(r, sessions_cmd_menu_entries, sessions_cmd_menu_entries_count, err) != status_ok) {
        return status_failed;
    }
    return sessions_registry_command(r, str_from(sessions_cmd_palette_open.piece), &sessions_cmd_palette_open, err);
}

static const struct sessions_command_entry *const commands_s7c_entries[] = {
    &sessions_cmd_key_bind,         &sessions_cmd_key_unbind,        &sessions_cmd_key_list,
    &sessions_cmd_option_set,       &sessions_cmd_option_show,       &sessions_cmd_hook_set,
    &sessions_cmd_hook_show,        &sessions_cmd_environment_set,   &sessions_cmd_environment_show,
    &sessions_cmd_channel_wait,     &sessions_cmd_ix_end,            &sessions_cmd_start_server,
    &sessions_cmd_ix_access,        &sessions_cmd_sound_play,        &sessions_cmd_config_load,
    &sessions_cmd_command_prompt,   &sessions_cmd_command_confirm,   &sessions_cmd_command_list,
    &sessions_cmd_command_history,  &sessions_cmd_command_clear_history,
};

enum status sessions_commands_register_s7c(struct sessions_registry *r, struct error *err) {
    // ix is a noun several pieces add verbs to.
    sessions_registry_share_noun(r, STR("ix"));
    sessions_channel_register_waiter(r);
    // The session set's menus and steps end in handlers of its own.
    sessions_restore_register(r);
    return commands_register_list(r, commands_s7c_entries, sizeof commands_s7c_entries / sizeof commands_s7c_entries[0],
                                  err);
}

enum status sessions_commands_register(struct sessions_registry *r, struct error *err) {
    // ix takes verbs from several pieces (kb ordos-command-names).
    sessions_registry_share_noun(r, STR("ix"));
    // roles adds `session system` (make-system-session) under sessions' noun (ORD-23).
    sessions_registry_allow_noun(r, STR("session"), STR("roles"));
    if (sessions_commands_register_s7a(r, err) != status_ok) {
        return status_failed;
    }
    if (sessions_commands_register_s7c(r, err) != status_ok) {
        return status_failed;
    }
    return sessions_commands_register_s7b(r, err);
}

// --- Targets -----------------------------------------------------------------------------------------

bool sessions_commands_resolve(const struct sessions_core *core, struct sessions_item *item,
                               const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                               struct sessions_found *out) {
    struct error err;
    return sessions_find_resolve(core, item, spec, kind, flags, out, &err) == status_ok;
}

// At::of: every level there.
static bool commands_at_of(const struct sessions_found *f, struct sessions_at *out) {
    if (!f->has_session || !f->has_tab_index || !f->has_tab || !f->has_pane) {
        return false;
    }
    *out = (struct sessions_at){.s = f->session, .idx = f->tab_index, .t = f->tab, .p = f->pane};
    return true;
}

bool sessions_commands_target_found(const struct sessions_core *core, struct sessions_item *item,
                                    const struct lang_target *spec, enum sessions_target_kind kind,
                                    struct sessions_found *out) {
    if (!sessions_commands_resolve(core, item, spec, kind, 0, out)) {
        return false;
    }
    item->target = *out;
    return true;
}

bool sessions_commands_target(const struct sessions_core *core, struct sessions_item *item,
                              const struct lang_target *spec, enum sessions_target_kind kind, struct sessions_at *out) {
    struct sessions_found f;
    return sessions_commands_target_found(core, item, spec, kind, &f) && commands_at_of(&f, out);
}

bool sessions_commands_source(const struct sessions_core *core, struct sessions_item *item,
                              const struct lang_target *spec, enum sessions_target_kind kind, bool default_marked,
                              struct sessions_at *out) {
    struct sessions_found f;
    if (!sessions_commands_resolve(core, item, spec, kind, default_marked ? SESSIONS_FIND_DEFAULT_MARKED : 0, &f)) {
        return false;
    }
    item->source = f;
    return commands_at_of(&f, out);
}

// --- A typed program ----------------------------------------------------------------------------------

static int commands_pair_compare(const void *x, const void *y) {
    const struct sessions_command_pair *a = x;
    const struct sessions_command_pair *b = y;
    int c = str_compare(a->name, b->name);
    return c != 0 ? c : str_compare(a->value, b->value);
}

void sessions_command_program_from(struct allocator *a, const struct lang_program *program,
                                   const struct lang_pairs *options, struct sessions_command_program *out) {
    *out = (struct sessions_command_program){0};
    const char *keep = nullptr;
    if (program != nullptr) {
        out->argv = program->argv.items;
        out->argc = program->argv.len;
        if (program->working_directory.len != 0) {
            out->has_cwd = true;
            out->cwd = program->working_directory;
        }
        if (program->environment.len != 0) {
            out->nenvironment = program->environment.len;
            out->environment = ALLOC(a, struct sessions_command_pair, out->nenvironment);
            for (size_t i = 0; i < out->nenvironment; i++) {
                out->environment[i] = (struct sessions_command_pair){.name = program->environment.items[i].key,
                                                                     .value = program->environment.items[i].value};
            }
        }
        switch (program->keep) {
        case lang_keep_failed:
            keep = "failed";
            break;
        case lang_keep_always:
            keep = "on";
            break;
        case lang_keep_relaunch:
            keep = "relaunch";
            break;
        case lang_keep_none:
            break;
        }
    }
    size_t given = options == nullptr ? 0 : options->len;
    out->noptions = given + (keep != nullptr ? 1 : 0);
    if (out->noptions == 0) {
        return;
    }
    out->options = ALLOC(a, struct sessions_command_pair, out->noptions);
    size_t n = 0;
    if (keep != nullptr) {
        out->options[n++] = (struct sessions_command_pair){.name = STR("remain-on-exit"), .value = str_from(keep)};
    }
    for (size_t i = 0; i < given; i++) {
        out->options[n + i] =
            (struct sessions_command_pair){.name = options->items[i].key, .value = options->items[i].value};
    }
    if (given > 1) {
        qsort(&out->options[n], given, sizeof out->options[0], commands_pair_compare);
    }
}

void sessions_command_program_drop(struct allocator *a, struct sessions_command_program *p) {
    if (p->environment != nullptr) {
        ALLOC_DROP(a, p->environment, p->nenvironment);
    }
    if (p->options != nullptr) {
        ALLOC_DROP(a, p->options, p->noptions);
    }
    *p = (struct sessions_command_program){0};
}

// --- args_string_percentage ---------------------------------------------------------------------------

enum status sessions_string_percentage(str s, int64_t min, int64_t max, int64_t curval, int64_t *out,
                                       struct error *err) {
    if (s.len == 0) {
        error_set(err, "empty");
        return status_failed;
    }
    if (s.ptr[s.len - 1] != '%') {
        return sessions_strtonum(s, min, max, out, err);
    }
    int64_t n;
    if (sessions_strtonum(str_slice(s, 0, s.len - 1), 0, 100, &n, err) != status_ok) {
        return status_failed;
    }
    n = curval * n / 100;
    if (n < min) {
        error_set(err, "too small");
        return status_failed;
    }
    if (n > max) {
        error_set(err, "too large");
        return status_failed;
    }
    *out = n;
    return status_ok;
}

// --- Printing and hooks ---------------------------------------------------------------------------------

void sessions_commands_print_format(const struct sessions_core *core, struct sessions_item *item, str template,
                                    const uint32_t *client, uint32_t session, uint32_t tab, const uint32_t *pane) {
    struct buf text;
    buf_init(&text, item->a);
    sessions_format_expand_context(core, client, &session, &tab, pane, template, &text);
    sessions_item_print(item, buf_str(&text));
    buf_drop(&text);
}

void sessions_commands_insert_hook(struct sessions_core *core, const struct sessions_item *item,
                                   const uint32_t *session, const struct sessions_found *found, const char *name) {
    struct sessions_hook_facts *facts = sessions_hook_facts_new(core->a, str_from(name));
    sessions_queue_insert_hook(core, item, session, found, facts);
}

// --- What chunk 15's commands share --------------------------------------------------------------------

bool sessions_commands_find(const struct sessions_core *core, struct sessions_item *item,
                            const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                            struct sessions_found *out) {
    if (!sessions_commands_resolve(core, item, spec, kind, flags, out)) {
        return false;
    }
    item->target = *out;
    return true;
}

bool sessions_commands_find_source(const struct sessions_core *core, struct sessions_item *item,
                                   const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                                   struct sessions_found *out) {
    if (!sessions_commands_resolve(core, item, spec, kind, flags, out)) {
        return false;
    }
    item->source = *out;
    return true;
}

bool sessions_commands_target_client(const struct sessions_core *core, struct sessions_item *item,
                                     const struct lang_target *spec, bool canfail, bool *has, uint32_t *client) {
    *has = sessions_find_client(core, item, spec, canfail, client);
    item->has_target_client = *has;
    item->target_client = *has ? *client : 0;
    return *has || canfail;
}

bool sessions_commands_repeating(const struct sessions_item *item) {
    struct sessions_origin origin;
    sessions_item_origin(item, &origin);
    bool repeat = (origin.flags & SESSIONS_STATE_REPEAT) != 0;
    sessions_origin_drop(item->a, &origin);
    return repeat;
}

bool sessions_commands_target_text(struct sessions_item *item, const struct lang_target *spec, bool *has,
                                   struct buf *out) {
    *has = spec != nullptr;
    if (spec == nullptr) {
        return true;
    }
    if (!sessions_find_target_text(spec, out)) {
        sessions_item_error(item, STR("a target names nothing"));
        return false;
    }
    return true;
}

void sessions_commands_format_tree(struct sessions_format_tree *ft, const struct sessions_core *core,
                                   const struct sessions_format_context *ctx, const struct sessions_format_extra *extra,
                                   size_t nextra, bool verbose) {
    struct sessions_winlink_ref wl = {.session = ctx->session};
    bool has_wl = false;
    if (ctx->has_session && ctx->has_tab) {
        const struct sessions_session *s = sessions_core_session(core, ctx->session);
        has_wl = s != nullptr && sessions_winlink_find_by_tab(s, ctx->tab, &wl.idx);
    }
    sessions_format_tree_init_defaults(ft, core, nullptr, ctx->has_client ? &ctx->client : nullptr,
                                       ctx->has_session ? &ctx->session : nullptr, has_wl ? &wl : nullptr,
                                       ctx->has_pane ? &ctx->pane : nullptr);
    if (verbose) {
        ft->flags |= SESSIONS_FORMAT_TREE_VERBOSE;
    }
    for (size_t i = 0; i < nextra; i++) {
        sessions_format_add(ft, extra[i].key, extra[i].value);
    }
}

void sessions_commands_expand(const struct sessions_core *core, const struct sessions_format_context *ctx,
                              const struct sessions_format_extra *extra, size_t nextra, str template, bool time,
                              bool verbose, struct buf *out) {
    if (nextra == 0 && !time && !verbose) {
        sessions_format_expand(core, ctx, template, out);
        return;
    }
    struct sessions_format_tree ft;
    sessions_commands_format_tree(&ft, core, ctx, extra, nextra, verbose);
    if (time) {
        sessions_format_tree_expand_time(&ft, template, out);
    } else {
        sessions_format_tree_expand(&ft, template, out);
    }
    sessions_format_tree_drop(&ft);
}

struct lang_record *sessions_commands_record(const struct sessions_core *core,
                                             const struct sessions_format_context *ctx,
                                             const struct lang_field_ref_list *fields) {
    struct sessions_format_tree ft;
    sessions_commands_format_tree(&ft, core, ctx, nullptr, 0, false);
    struct sessions_answer_fields af;
    sessions_format_answer_fields(&ft, &af);
    struct lang_record *record = sessions_answer_record_of(core->a, &af, fields->items, fields->len);
    sessions_format_tree_drop(&ft);
    return record;
}

void sessions_commands_expand_from_target(const struct sessions_core *core, const struct sessions_item *item,
                                          str template, struct buf *out) {
    const struct sessions_found *t = &item->target;
    struct sessions_format_context ctx = {.has_client = item->has_target_client,
                                          .client = item->target_client,
                                          .has_session = t->has_session,
                                          .session = t->session,
                                          .has_tab = t->has_tab,
                                          .tab = t->tab,
                                          .has_pane = t->has_pane,
                                          .pane = t->pane};
    sessions_format_expand(core, &ctx, template, out);
}

void sessions_commands_list_start(const struct sessions_core *core, const struct sessions_item *item,
                                  const struct lang_list *r, const char *template, struct sessions_commands_list *l) {
    *l = (struct sessions_commands_list){.r = r, .template = r->has_format ? r->format : str_from(template)};
    if (sessions_item_answer_wanted(item)) {
        l->records = sessions_answer_records(core->a);
    }
}

void sessions_commands_list_one(const struct sessions_core *core, struct sessions_item *item,
                                struct sessions_commands_list *l, const struct sessions_format_context *ctx,
                                const struct sessions_format_extra *extra, size_t nextra) {
    struct buf text;
    buf_init(&text, core->a);
    if (l->r->has_filter) {
        sessions_commands_expand(core, ctx, extra, nextra, l->r->filter, false, false, &text);
        bool keep = sessions_format_is_true(buf_str(&text));
        buf_clear(&text);
        if (!keep) {
            buf_drop(&text);
            return;
        }
    }
    if (l->records != nullptr) {
        sessions_answer_add_record(core->a, l->records, sessions_commands_record(core, ctx, &l->r->fields));
    } else {
        sessions_commands_expand(core, ctx, extra, nextra, l->template, false, false, &text);
        sessions_item_print(item, buf_str(&text));
    }
    buf_drop(&text);
}

void sessions_commands_list_end(struct sessions_item *item, struct sessions_commands_list *l) {
    if (l->records != nullptr) {
        sessions_item_answer(item, l->records);
        l->records = nullptr;
    }
}

enum sessions_cmd_result sessions_commands_wrong(struct sessions_item *item) {
    sessions_item_error(item, STR("the wrong request for this command"));
    return SESSIONS_CMD_ERROR;
}

bool sessions_commands_action(const struct sessions_core *core, const struct lang_action *action,
                              struct sessions_action *out, struct buf *why) {
    switch (action->action_case) {
    case lang_action_action_none:
        buf_put(why, STR("an empty action"));
        return false;
    case lang_action_is_request: {
        const struct lang_request *request = lang_action_get_request(action);
        if (request == nullptr || request->request_case == lang_request_request_none) {
            buf_put(why, STR("an action with no request"));
            return false;
        }
        break;
    }
    case lang_action_is_handler: {
        str name = *lang_action_get_handler(action);
        if (sessions_registry_find_handler(core->registry, name) == nullptr) {
            buf_format(why, "no handler: %.*s", (int)name.len, name.ptr);
            return false;
        }
        break;
    }
    }
    return sessions_key_bindings_from_language(core, action, out);
}
