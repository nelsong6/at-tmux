// palette open: the main menu's `tmux` folder (fzt-automate grafts it in), its rows for a picker (fzt -tiered) in a
// menu drawn in a tab of its own (menus.h): the world's own functions, which the aliases were, and the root and
// prefix tables' bindings that call one. A row's pick calls its function as the menu closes, for the tab the menu was
// opened from, with nothing queued or printed (kb ix-is-functions-commands-only-in-the-shell). A function that opens a
// menu (reorder's places, the sessions to send a tab to) is a folder of that menu's entries.
//
// The commands aren't rows: a command exists to be typed in the shell, and nothing a pick runs prints over a tab
// (Nelson, 2026-12-17). A person's own binding that runs a command isn't one either, for the same reason.
//
// A row is depth, name, description, the hint of a row that asks for text (none now), id and tags, separated by
// tabs. A top-level row's tags are its function's own. The picker is a program that stays running (a resident): the
// copy already running draws the palette, and the rows go with the menu, typed, and the pick comes back as the
// menu's output.
//
// From tmux's cmd-display-palette.c (no copyright line).
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdlib.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/menu.h"
#include "sessions/menus.h"
#include "sessions/registry.h"

// A prefix binding with no note is named by its action, cut to this many bytes.
#define SESSIONS_PALETTE_NAME_MAX 48

static bool palette_is_sep(char c, const char *seps) {
    for (size_t i = 0; seps[i] != '\0'; i++) {
        if (seps[i] == c) {
            return true;
        }
    }
    return false;
}

// The next word of s from *at, split at any of seps, empty ones skipped; false at the end.
static bool palette_next_word(str s, const char *seps, size_t *at, str *word) {
    size_t i = *at;
    while (i < s.len && palette_is_sep(s.ptr[i], seps)) {
        i++;
    }
    if (i == s.len) {
        *at = i;
        return false;
    }
    size_t start = i;
    while (i < s.len && !palette_is_sep(s.ptr[i], seps)) {
        i++;
    }
    *word = str_slice(s, start, i - start);
    *at = i;
    return true;
}

// A field with the tabs and newlines that would split the row made spaces.
static void palette_field(struct buf *out, str s) {
    buf_put_byte(out, '\t');
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        buf_put_byte(out, c == '\t' || c == '\n' || c == '\r' ? ' ' : c);
    }
}

void sessions_palette_add_tags(struct buf *tags, str s, const char *seps) {
    str word;
    for (size_t at = 0; palette_next_word(s, seps, &at, &word);) {
        bool have = false;
        str t;
        str all = buf_str(tags);
        for (size_t k = 0; !have && palette_next_word(all, " ", &k, &t);) {
            have = str_eq(t, word);
        }
        if (have) {
            continue;
        }
        if (tags->len != 0) {
            buf_put_byte(tags, ' ');
        }
        buf_put(tags, word);
    }
}

void sessions_palette_strip_styles(str s, struct buf *out) {
    size_t i = 0;
    while (i < s.len) {
        str rest = str_slice(s, i, s.len - i);
        if (str_starts_with(rest, STR("#["))) {
            size_t end = str_find(rest, STR("]"));
            if (end != rest.len) {
                i += end + 1;
                continue;
            }
        }
        buf_put_byte(out, s.ptr[i]);
        i++;
    }
}

void sessions_palette_cut_name(str command, struct buf *out) {
    if (command.len <= SESSIONS_PALETTE_NAME_MAX) {
        buf_put(out, command);
        return;
    }
    size_t cut = SESSIONS_PALETTE_NAME_MAX - 1;
    while (cut != 0 && ((unsigned char)command.ptr[cut] & 0xc0u) == 0x80u) {
        cut--;
    }
    buf_put(out, str_slice(command, 0, cut));
    buf_put(out, STR("\xe2\x80\xa6"));
}

bool sessions_palette_read_pick(str out, size_t count, size_t *id, struct buf *typed) {
    size_t end = 0;
    while (end < out.len && out.ptr[end] != '\r' && out.ptr[end] != '\n') {
        end++;
    }
    str line = str_slice(out, 0, end);
    size_t tab = str_find(line, STR("\t"));
    str digits = str_slice(line, 0, tab);
    if (digits.len == 0) {
        return false;
    }
    for (size_t i = 0; i < digits.len; i++) {
        if (digits.ptr[i] < '0' || digits.ptr[i] > '9') {
            return false;
        }
    }
    // Past count it names no row, however many digits follow.
    size_t n = 0;
    for (size_t i = 0; i < digits.len; i++) {
        n = n * 10 + (size_t)(digits.ptr[i] - '0');
        if (n >= count) {
            return false;
        }
    }
    *id = n;
    buf_clear(typed);
    if (tab != line.len) {
        buf_put(typed, str_slice(line, tab + 1, line.len - tab - 1));
    }
    return true;
}

static void palette_pick_drop(struct allocator *a, struct sessions_palette_pick *pick) {
    switch (pick->kind) {
    case SESSIONS_PALETTE_PICK_NOTHING:
        break;
    case SESSIONS_PALETTE_PICK_ACTION:
        sessions_action_drop(a, &pick->action);
        break;
    }
}

static struct sessions_palette_pick palette_pick_nothing(void) {
    return (struct sessions_palette_pick){.kind = SESSIONS_PALETTE_PICK_NOTHING};
}

// A pick running a copy of an action.
static struct sessions_palette_pick palette_pick_action(struct allocator *a, const struct sessions_action *action) {
    struct sessions_palette_pick pick = {.kind = SESSIONS_PALETTE_PICK_ACTION};
    sessions_action_clone(a, &pick.action, action);
    return pick;
}

void sessions_palette_init(struct sessions_palette *p, struct allocator *a) {
    *p = (struct sessions_palette){.a = a};
    buf_init(&p->rows, a);
    buf_init(&p->tags, a);
}

void sessions_palette_drop(struct sessions_palette *p) {
    for (size_t i = 0; i < p->count; i++) {
        palette_pick_drop(p->a, &p->picks[i]);
    }
    if (p->cap != 0) {
        ALLOC_DROP(p->a, p->picks, p->cap);
    }
    buf_drop(&p->rows);
    buf_drop(&p->tags);
    p->picks = nullptr;
    p->count = 0;
    p->cap = 0;
}

void sessions_palette_add(struct sessions_palette *p, uint32_t depth, str name, str desc, const str *hint,
                          struct sessions_palette_pick pick) {
    buf_format(&p->rows, "%" PRIu32, depth);
    palette_field(&p->rows, name);
    palette_field(&p->rows, desc);
    palette_field(&p->rows, hint == nullptr ? STR("") : *hint);
    buf_format(&p->rows, "\t%zu", p->count);
    palette_field(&p->rows, depth == 0 ? buf_str(&p->tags) : STR(""));
    buf_put_byte(&p->rows, '\n');
    if (p->count == p->cap) {
        size_t cap = p->cap == 0 ? 64 : p->cap * 2;
        p->picks = p->cap == 0 ? ALLOC(p->a, struct sessions_palette_pick, cap)
                               : ALLOC_RESIZE(p->a, p->picks, p->cap, cap);
        p->cap = cap;
    }
    p->picks[p->count++] = pick;
}

// A menu's entry for a folder: its label and action, both owned.
struct palette_entry {
    struct buf label;
    struct sessions_action action;
};

static void palette_node(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                         const struct sessions_action *action);

// A folder of a menu's entries (taken), empty when it offers none.
static void palette_folder(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                           struct palette_entry *entries, size_t count) {
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_nothing());
    for (size_t i = 0; i < count; i++) {
        palette_node(core, p, depth + 1, buf_str(&entries[i].label), STR(""), &entries[i].action);
    }
    for (size_t i = 0; i < count; i++) {
        buf_drop(&entries[i].label);
        sessions_action_drop(core->a, &entries[i].action);
    }
}

// A row for a handler that opens a menu: a folder of that menu's entries; false for one that
// opens none.
static bool palette_handler_menu(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name,
                                 str desc, const char *handler) {
    const struct sessions_registry *r = core->registry;
    struct sessions_menu *m = nullptr;
    for (size_t i = 0; i < r->handler_menus.len && m == nullptr; i++) {
        if (str_eq(str_from(r->handler_menus.items[i].handler), str_from(handler))) {
            m = r->handler_menus.items[i].build(core);
        }
    }
    if (m == nullptr) {
        return false;
    }
    struct palette_entry *entries = m->count == 0 ? nullptr : ALLOC(core->a, struct palette_entry, m->count);
    size_t count = 0;
    for (size_t i = 0; i < m->count; i++) {
        const struct sessions_menu_item *it = &m->items[i];
        if (!it->has_name || !it->has_action || it->name.len == 0 || it->name.ptr[0] == '-') {
            continue;
        }
        struct palette_entry *e = &entries[count++];
        buf_init(&e->label, core->a);
        sessions_palette_strip_styles(buf_str(&it->name), &e->label);
        sessions_action_clone(core->a, &e->action, &it->action);
    }
    palette_folder(core, p, depth, name, desc, entries, count);
    if (entries != nullptr) {
        ALLOC_DROP(core->a, entries, m->count);
    }
    struct allocator *ma = m->a;
    sessions_menu_drop(m);
    ALLOC_DROP(ma, m, 1);
    return true;
}

// Whether an action is a function's, called directly: a call, a handler, or a sequence of those.
static bool palette_calls(const struct sessions_action *action) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
        return false;
    case SESSIONS_ACTION_HANDLER:
    case SESSIONS_ACTION_CALL:
    case SESSIONS_ACTION_FUNCTION:
        return true;
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            if (!palette_calls(&action->sequence.items[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

// A row for a function: a folder of the menu it opens, or one that calls it. A command isn't one.
static void palette_node(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                         const struct sessions_action *action) {
    if (!palette_calls(action)) {
        return;
    }
    if (action->kind == SESSIONS_ACTION_HANDLER && palette_handler_menu(core, p, depth, name, desc, action->handler)) {
        return;
    }
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_action(p->a, action));
}

// The tags of the functions an action calls.
static void palette_set_tags(const struct sessions_core *core, struct sessions_palette *p,
                             const struct sessions_action *action) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
    case SESSIONS_ACTION_CALL:
    case SESSIONS_ACTION_FUNCTION:
        break;
    case SESSIONS_ACTION_HANDLER: {
        const struct sessions_handler *h = sessions_registry_find_handler(core->registry, str_from(action->handler));
        if (h != nullptr && h->tags != nullptr) {
            sessions_palette_add_tags(&p->tags, str_from(h->tags), " ,");
        }
        break;
    }
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            palette_set_tags(core, p, &action->sequence.items[i]);
        }
        break;
    }
}

static str palette_or_empty(const char *s) {
    return s == nullptr ? STR("") : str_from(s);
}

static int palette_handler_order(const void *x, const void *y) {
    const struct sessions_handler *const *a = (const struct sessions_handler *const *)x;
    const struct sessions_handler *const *b = (const struct sessions_handler *const *)y;
    int c = str_compare(palette_or_empty((*a)->name), palette_or_empty((*b)->name));
    if (c == 0) {
        c = str_compare(palette_or_empty((*a)->note), palette_or_empty((*b)->note));
    }
    if (c == 0) {
        c = str_compare(palette_or_empty((*a)->tags), palette_or_empty((*b)->tags));
    }
    return c;
}

// The world's listed handlers, by name: what the aliases were.
static void palette_add_handlers(struct sessions_core *core, struct sessions_palette *p) {
    size_t all = core->registry->handlers.len;
    const struct sessions_handler **handlers = all == 0 ? nullptr : ALLOC(p->a, const struct sessions_handler *, all);
    size_t n = 0;
    for (size_t i = 0; i < all; i++) {
        if (core->registry->handlers.items[i].listed) {
            handlers[n++] = &core->registry->handlers.items[i];
        }
    }
    if (n > 1) {
        qsort((void *)handlers, n, sizeof handlers[0], palette_handler_order);
    }
    for (size_t i = 0; i < n; i++) {
        const struct sessions_handler *h = handlers[i];
        buf_clear(&p->tags);
        sessions_palette_add_tags(&p->tags, palette_or_empty(h->tags), " ,");
        struct sessions_action act = sessions_action_handler(h->name);
        palette_node(core, p, 0, str_from(h->name), palette_or_empty(h->note), &act);
        sessions_action_drop(p->a, &act);
    }
    if (handlers != nullptr) {
        ALLOC_DROP(p->a, handlers, all);
    }
}

// An action as a person writes it (`pane split -h`, `handler <name>`), " ; " between a
// sequence's.
static void palette_action_text(struct allocator *a, const struct sessions_action *action, bool *first,
                                struct buf *out) {
    struct lang_action la = {0};
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
    case SESSIONS_ACTION_FUNCTION:
        lang_action_set_request(&la, action->request);
        break;
    case SESSIONS_ACTION_HANDLER:
        lang_action_set_handler(&la, str_from(action->handler));
        break;
    case SESSIONS_ACTION_CALL:
        lang_action_set_handler(&la, str_from(action->call_name));
        break;
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            palette_action_text(a, &action->sequence.items[i], first, out);
        }
        return;
    }
    if (!*first) {
        buf_put(out, STR(" ; "));
    }
    *first = false;
    lang_print_action_text(a, &la, out);
}

// A binding's row name and description: a root key by its key, a prefix binding by its note or
// what it does.
static void palette_binding_row(const struct sessions_binding *bd, bool root, str cmd, struct buf *name,
                                struct buf *desc) {
    if (root) {
        sessions_key_name(name, bd->key);
        if (bd->has_note) {
            buf_format(desc, "%.*s  (%.*s)", (int)bd->note.len, bd->note.ptr, (int)cmd.len, cmd.ptr);
        } else {
            buf_put(desc, cmd);
        }
    } else if (bd->has_note) {
        buf_put(name, buf_str(&bd->note));
        buf_put(desc, cmd);
    } else if (cmd.len > SESSIONS_PALETTE_NAME_MAX) {
        // The picker sizes the name column to the longest name, so a long action would push every
        // description out of the popup.
        sessions_palette_cut_name(cmd, name);
        buf_put(desc, cmd);
    } else {
        buf_put(name, cmd);
        buf_put(desc, STR("key binding"));
    }
}

// The bindings in the prefix and root tables that call a function. No key reaches the prefix table, so its bindings
// are named by what they do, not by their key.
static void palette_add_bindings(struct sessions_core *core, struct sessions_palette *p) {
    static const char *const tables[] = {"prefix", "root"};
    struct buf command;
    buf_init(&command, p->a);
    struct buf name;
    buf_init(&name, p->a);
    struct buf desc;
    buf_init(&desc, p->a);
    for (size_t i = 0; i < 2; i++) {
        const struct sessions_key_table *t = sessions_key_bindings_table(core, str_from(tables[i]), false);
        if (t == nullptr) {
            continue;
        }
        for (size_t k = 0; k < vt_map_count(&t->bindings); k++) {
            const struct sessions_binding *bd = vt_map_at(&t->bindings, k);
            buf_clear(&p->tags);
            palette_set_tags(core, p, &bd->action);
            buf_clear(&command);
            bool first = true;
            palette_action_text(p->a, &bd->action, &first, &command);
            buf_clear(&name);
            buf_clear(&desc);
            palette_binding_row(bd, i == 1, buf_str(&command), &name, &desc);
            palette_node(core, p, 0, buf_str(&name), buf_str(&desc), &bd->action);
        }
    }
    buf_drop(&command);
    buf_drop(&name);
    buf_drop(&desc);
}

// --- Running the pick ----------------------------------------------------------------------------

// Calls the pick, if there is one, once the menu has closed: the menu's output is what the picker printed.
static void palette_closed(struct sessions_core *core, int32_t status, const struct lang_picker_answer *answer,
                           str out, void *data) {
    (void)answer;
    const struct sessions_palette *p = data;
    if (status != 0) {
        return;
    }
    size_t id;
    struct buf typed;
    buf_init(&typed, core->a);
    bool picked = sessions_palette_read_pick(out, p->count, &id, &typed);
    buf_drop(&typed);
    if (!picked || p->picks[id].kind != SESSIONS_PALETTE_PICK_ACTION) {
        return;
    }
    struct sessions_action action;
    sessions_action_clone(core->a, &action, &p->picks[id].action);
    // For the tab it was opened from, which may have gone with the menu's tab.
    const struct sessions_found *current = sessions_find_valid(core, &p->target) ? &p->target : nullptr;
    sessions_action_run_now(core, &p->tc, current, nullptr, &action);
}

static void palette_free(struct allocator *a, void *data) {
    struct sessions_palette *p = data;
    sessions_palette_drop(p);
    ALLOC_DROP(a, p, 1);
}

// The palette's rows for a target and client.
static struct sessions_palette *palette_build(struct sessions_core *core, uint32_t tc,
                                              const struct sessions_found *target) {
    struct sessions_palette *p = ALLOC(core->a, struct sessions_palette, 1);
    sessions_palette_init(p, core->a);
    p->tc = tc;
    p->target = *target;
    palette_add_handlers(core, p);
    palette_add_bindings(core, p);
    return p;
}

STATUS enum status sessions_palette_open(struct sessions_core *core, uint32_t client, const struct sessions_found *target,
                                         const str *argv, size_t argc, struct error *err) {
    if (!target->has_session || sessions_core_client(core, client) == nullptr) {
        error_set(err, "the menu has no tab to open beside");
        return status_failed;
    }
    // From the main menu itself, it is again for the tab that one is for.
    struct sessions_found from = *target;
    if (target->has_tab) {
        (void)sessions_menus_target(core, target->tab, &from);
    }
    struct sessions_palette *p = palette_build(core, client, &from);
    struct buf cwd;
    buf_init(&cwd, core->a);
    uint32_t session = target->session;
    sessions_client_cwd(core, &client, &session, &cwd);
    str folder = buf_str(&cwd);
    struct lang_picker_open *rows = lang_new(core->a, &lang_picker_open_desc);
    sessions_answer_picker_parse_rows(core->a, buf_str(&p->rows), rows);
    buf_clear(&p->rows);
    struct sessions_menus_spec spec = {
        .argv = argv,
        .argc = argc,
        .cwd = &folder,
        .rows = rows->rows.items,
        .row_count = rows->rows.len,
    };
    struct sessions_menus_callback cb = {.closed = palette_closed, .drop = palette_free, .data = p};
    enum status st = sessions_menus_open_tab(core, target, client, &spec, &cb, err);
    lang_free(core->a, &lang_picker_open_desc, rows);
    buf_drop(&cwd);
    return st;
}

static enum sessions_cmd_result palette_cmd_open(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_palette_open *r = lang_request_get_palette_open(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has_tc, &tc) || !has_tc ||
        !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    if (sessions_palette_open(core, tc, &target, r->argv.items, r->argv.len, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

const struct sessions_command_entry sessions_cmd_palette_open = {
    .piece = "sessions",
    .noun = "palette",
    .verb = "open",
    .old_name = "display-palette",
    .usage = "[-c target-client] [-t target-pane] program [argument ...]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = palette_cmd_open,
};
