// What the pane, tab, layout and bar commands share (the Rust's commands/pane.rs helpers and
// mod.rs's register_s7a): their state, registration, targets, a typed program as the C's
// arguments, and args_string_percentage.
//
// From tmux's cmd.c and cmd-new-window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's arguments.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <stdlib.h>

#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/registry.h"
#include "sessions/server.h"

struct sessions_commands_state *sessions_commands_state_new(struct allocator *a) {
    struct sessions_commands_state *st = ALLOC_ZEROED(a, struct sessions_commands_state, 1);
    st->a = a;
    return st;
}

void sessions_commands_state_free(struct sessions_commands_state *st) {
    if (st == nullptr) {
        return;
    }
    struct allocator *a = st->a;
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
