// Completion at the prompt (status.c's status_prompt_complete and its helpers; the Rust's
// ui/prompt/complete.rs): Tab completes the word at the cursor, as a command noun or verb, an
// alias, an option or a layout, or after -t or -s (or in a target prompt) as a session or window,
// showing a menu when more than one fits.
//
// From tmux's status.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/status.h"

#include "sessions/core.h"
#include "sessions/menu.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/utf8.h"

static const char *const complete_layouts[] = {
    "even-horizontal",
    "even-vertical",
    "main-horizontal",
    "main-horizontal-mirrored",
    "main-vertical",
    "main-vertical-mirrored",
    "tiled",
};

// A list of owned strings.
struct complete_list {
    struct allocator *a;
    struct buf *items;
    size_t len;
    size_t cap;
};

static void complete_list_init(struct complete_list *l, struct allocator *a) {
    *l = (struct complete_list){.a = a};
}

static void complete_list_drop(struct complete_list *l) {
    for (size_t i = 0; i < l->len; i++) {
        buf_drop(&l->items[i]);
    }
    if (l->cap != 0) {
        ALLOC_DROP(l->a, l->items, l->cap);
    }
    *l = (struct complete_list){0};
}

// Appends a new empty string and returns it.
static struct buf *complete_list_push(struct complete_list *l) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 16 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC(l->a, struct buf, cap) : ALLOC_RESIZE(l->a, l->items, l->cap, cap);
        l->cap = cap;
    }
    struct buf *b = &l->items[l->len++];
    buf_init(b, l->a);
    return b;
}

// Adds s unless it is there already.
static void complete_add(struct complete_list *l, str s) {
    for (size_t i = 0; i < l->len; i++) {
        if (str_eq(buf_str(&l->items[i]), s)) {
            return;
        }
    }
    buf_put(complete_list_push(l), s);
}

static void complete_sort(struct complete_list *l) {
    for (size_t i = 1; i < l->len; i++) {
        struct buf x = l->items[i];
        size_t j = i;
        while (j > 0 && str_compare(buf_str(&l->items[j - 1]), buf_str(&x)) > 0) {
            l->items[j] = l->items[j - 1];
            j--;
        }
        l->items[j] = x;
    }
}

// Whether word is a command's noun (cmd_is_noun).
static bool complete_is_noun(void *arg, str word) {
    const struct sessions_core *core = arg;
    for (size_t i = 0; i < lang_command_count; i++) {
        const struct sessions_command_entry *e = sessions_registry_function(core->registry, i);
        if (e != nullptr && str_eq(str_from(e->noun), word)) {
            return true;
        }
    }
    return false;
}

// What a word can complete to (status_prompt_complete_list): after a noun, its verbs; at the start,
// nouns and aliases; elsewhere options and layouts too.
static void complete_candidates(const struct sessions_core *core, str s, bool at_start, const str *noun,
                                struct complete_list *list) {
    const struct sessions_registry *r = core->registry;
    if (noun != nullptr) {
        for (size_t i = 0; i < lang_command_count; i++) {
            const struct sessions_command_entry *e = sessions_registry_function(r, i);
            if (e != nullptr && str_eq(str_from(e->noun), *noun) && str_starts_with(str_from(e->verb), s)) {
                complete_add(list, str_from(e->verb));
            }
        }
        return;
    }
    for (size_t i = 0; i < lang_command_count; i++) {
        const struct sessions_command_entry *e = sessions_registry_function(r, i);
        str n = e != nullptr ? str_from(e->noun) : (str){0};
        if (e != nullptr && str_starts_with(n, s)) {
            complete_add(list, n);
        }
    }
    const struct sessions_options *oo = sessions_options_at(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0});
    const struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only(oo, STR("command-alias"));
    if (o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY) {
        // The names command-alias defines (each item name=value), in index order.
        for (size_t i = 0; i < vt_map_count(&o->value.array); i++) {
            const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
            if (item->value.kind != SESSIONS_VALUE_STRING) {
                continue;
            }
            str v = buf_str(&item->value.string);
            size_t eq = str_find(v, STR("="));
            if (eq == v.len) {
                continue;
            }
            str name = str_slice(v, 0, eq);
            if (str_starts_with(name, s)) {
                complete_add(list, name);
            }
        }
    }
    if (at_start) {
        return;
    }
    for (size_t i = 0; i < sessions_options_table_count(core); i++) {
        str name = str_from(sessions_options_table_at(core, i)->name);
        if (str_starts_with(name, s)) {
            complete_add(list, name);
        }
    }
    for (size_t i = 0; i < sizeof complete_layouts / sizeof complete_layouts[0]; i++) {
        str layout = str_from(complete_layouts[i]);
        if (str_starts_with(layout, s)) {
            complete_add(list, layout);
        }
    }
}

bool sessions_prompt_complete_prefix(const struct buf *list, size_t count, struct buf *out) {
    if (count == 0) {
        return false;
    }
    str first = buf_str(&list[0]);
    size_t n = first.len;
    for (size_t i = 1; i < count; i++) {
        str other = buf_str(&list[i]);
        if (other.len < n) {
            n = other.len;
        }
        size_t k = 0;
        while (k < n && first.ptr[k] == other.ptr[k]) {
            k++;
        }
        n = k;
    }
    // Back to a character boundary: not inside a UTF-8 sequence.
    while (n > 0 && n < first.len && ((uint8_t)first.ptr[n] & 0xc0) == 0x80) {
        n--;
    }
    buf_put(out, str_slice(first, 0, n));
    return true;
}

// The shared start, after -<flag> if there is one, appended to out.
static bool complete_prefix_flag(const struct complete_list *list, char flag, struct buf *out) {
    struct buf p;
    buf_init(&p, list->a);
    bool found = sessions_prompt_complete_prefix(list->items, list->len, &p);
    if (found) {
        if (flag != 0) {
            buf_put_byte(out, '-');
            buf_put_byte(out, flag);
        }
        buf_put(out, buf_str(&p));
    }
    buf_drop(&p);
    return found;
}

// Sessions a word can be (status_prompt_complete_session): by name, or $N by number; each with its
// colon, and the start they share (after -<flag> if there is one).
static bool complete_sessions(const struct sessions_core *core, str s, char flag, struct complete_list *list,
                              struct buf *out) {
    size_t count = vt_map_count(&core->sessions);
    const struct sessions_session **sorted =
        count == 0 ? nullptr : ALLOC(list->a, const struct sessions_session *, count);
    for (size_t i = 0; i < count; i++) {
        const struct sessions_session *x =
            ((const struct sessions_core_session_entry *)vt_map_at(&core->sessions, i))->session;
        size_t j = i;
        while (j > 0 && str_compare(buf_str(&sorted[j - 1]->name), buf_str(&x->name)) > 0) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = x;
    }
    for (size_t i = 0; i < count; i++) {
        const struct sessions_session *session = sorted[i];
        if (s.len == 0 || str_starts_with(buf_str(&session->name), s)) {
            struct buf *b = complete_list_push(list);
            buf_put(b, buf_str(&session->name));
            buf_put_byte(b, ':');
        } else if (str_starts_with(s, STR("$"))) {
            struct buf id;
            buf_init(&id, list->a);
            buf_format(&id, "%u", session->id);
            if (str_starts_with(buf_str(&id), str_slice(s, 1, s.len))) {
                buf_format(complete_list_push(list), "$%u:", session->id);
            }
            buf_drop(&id);
        }
    }
    if (count != 0) {
        ALLOC_DROP(list->a, sorted, count);
    }
    return complete_prefix_flag(list, flag, out);
}

// Where a completion menu goes: below the status line at the top, above it at the bottom, its left
// edge under the word (less the border).
static void complete_menu_place(const struct sessions_core *core, uint32_t client, str prompt, size_t offset,
                                uint32_t height, uint32_t *px, uint32_t *py) {
    uint32_t lines = sessions_status_line_size(core, client);
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t sy = c == nullptr ? 0 : c->tty->sy;
    bool top = false;
    if (c != nullptr && c->has_session) {
        struct sessions_place place = {SESSIONS_PLACE_SESSION, c->session};
        top = sessions_options_get_number(core, place, STR("status-position")) == 0;
    }
    if (top) {
        *py = lines;
    } else {
        *py = sy > 3 + height ? sy - (3 + height) : 0;
    }
    uint32_t x = (uint32_t)offset + vt_utf8_cstrwidth(prompt);
    *px = x > 2 ? x - 2 : 0;
}

// What a completion menu's pick puts in place: its choices and the flag.
struct complete_pick {
    struct complete_list list;
    // The first choice the menu shows.
    size_t start;
    char flag;
};

static void complete_pick_drop(struct allocator *a, void *data) {
    struct complete_pick *p = data;
    complete_list_drop(&p->list);
    ALLOC_DROP(a, p, 1);
}

static bool complete_no_paste(void *self, struct buf *out) {
    (void)self;
    (void)out;
    return false;
}

static void complete_no_key_name(void *self, platform_key_code key, struct buf *out) {
    (void)self;
    (void)key;
    (void)out;
}

static bool complete_no_complete(void *self, const struct sessions_prompt_editor *e, str word, size_t offset,
                                 struct buf *out) {
    (void)self;
    (void)e;
    (void)word;
    (void)offset;
    (void)out;
    return false;
}

// A menu pick (status_prompt_menu_callback): a window target prompt takes it whole, any other in
// place of the word.
static void complete_put_choice(struct sessions_core *core, uint32_t client, str s, char flag) {
    struct buf text;
    buf_init(&text, core->a);
    if (flag != 0) {
        buf_put_byte(&text, '-');
        buf_put_byte(&text, flag);
    }
    buf_put(&text, s);
    struct sessions_client_status *st = sessions_status_of(core, client);
    struct sessions_status_prompt *p = st == nullptr ? nullptr : st->prompt;
    if (p == nullptr) {
        buf_drop(&text);
        return;
    }
    bool changed;
    if (p->editor.kind == SESSIONS_PROMPT_WINDOW_TARGET) {
        // The buffer and cursor only: the history's places stay.
        size_t hindex[SESSIONS_PROMPT_KINDS];
        for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
            hindex[k] = p->editor.hindex[k];
        }
        sessions_prompt_editor_set_text(&p->editor, buf_str(&text));
        for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
            p->editor.hindex[k] = hindex[k];
        }
        changed = true;
    } else {
        struct sessions_prompt_host host = {
            .self = nullptr,
            .paste_top = complete_no_paste,
            .key_name = complete_no_key_name,
            .complete = complete_no_complete,
        };
        str word = buf_str(&text);
        changed = sessions_prompt_editor_replace_word(&p->editor, &word, &host);
    }
    buf_drop(&text);
    if (changed) {
        struct sessions_client *c = sessions_core_client(core, client);
        if (c != nullptr) {
            c->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
        }
    }
}

static void complete_menu_choice(struct sessions_core *core, uint32_t client, void *data, bool picked, uint32_t line,
                                 platform_key_code key) {
    (void)key;
    const struct complete_pick *p = data;
    if (!picked || p->start + line >= p->list.len) {
        return;
    }
    complete_put_choice(core, client, buf_str(&p->list.items[p->start + line]), p->flag);
}

// The menu of a completion's choices (status_prompt_complete_list_menu): the last ten that fit,
// picked by 0 to 9. A pick puts the word in place. Takes the list.
static bool complete_list_menu(struct sessions_core *core, uint32_t client, str prompt, struct complete_list *list,
                               size_t offset, char flag) {
    uint32_t size = (uint32_t)list->len;
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t lines = sessions_status_line_size(core, client);
    uint32_t sx = c == nullptr ? 0 : c->tty->sx;
    uint32_t sy = c == nullptr ? 0 : c->tty->sy;
    if (size <= 1 || sy < lines || sy - lines < 3) {
        complete_list_drop(list);
        return false;
    }
    uint32_t height = sy - lines - 2;
    if (height > 10) {
        height = 10;
    }
    if (height > size) {
        height = size;
    }
    uint32_t start = size - height;

    struct sessions_menu m;
    sessions_menu_init(&m, core->a, STR(""));
    for (uint32_t i = start; i < size; i++) {
        str name = buf_str(&list->items[i]);
        sessions_menu_add(&m, &name, '0' + (i - start), nullptr, sx);
    }
    uint32_t px;
    uint32_t py;
    complete_menu_place(core, client, prompt, offset, height, &px, &py);
    struct complete_pick *p = ALLOC(core->a, struct complete_pick, 1);
    *p = (struct complete_pick){.list = *list, .start = start, .flag = flag};
    *list = (struct complete_list){0};
    return sessions_menu_display(core, client, &m, SESSIONS_MENU_NOMOUSE | SESSIONS_MENU_TAB, 0, nullptr, px, py,
                                 VT_BOX_LINES_DEFAULT, nullptr, nullptr, complete_menu_choice, p,
                                 complete_pick_drop);
}

// The menu of a session's windows (status_prompt_complete_window_menu): those whose index starts
// with word, at most ten; with one, it is the completion, appended to out.
static bool complete_window_menu(struct sessions_core *core, uint32_t client, str prompt,
                                 enum sessions_prompt_kind kind, uint32_t session, str word, size_t offset, char flag,
                                 struct buf *out) {
    uint32_t lines = sessions_status_line_size(core, client);
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t sx = c == nullptr ? 0 : c->tty->sx;
    uint32_t sy = c == nullptr ? 0 : c->tty->sy;
    if (sy < lines || sy - lines < 3) {
        return false;
    }
    uint32_t height = sy - lines - 2;
    if (height > 10) {
        height = 10;
    }
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return false;
    }

    struct sessions_menu m;
    sessions_menu_init(&m, core->a, STR(""));
    struct complete_pick *p = ALLOC(core->a, struct complete_pick, 1);
    *p = (struct complete_pick){.flag = flag};
    complete_list_init(&p->list, core->a);
    struct buf idx;
    buf_init(&idx, core->a);
    struct buf label;
    buf_init(&label, core->a);
    for (size_t i = 0; i < vt_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = vt_map_at(&s->tabs, i);
        buf_clear(&idx);
        buf_format(&idx, "%u", wl->idx);
        if (word.len != 0 && !str_starts_with(buf_str(&idx), word)) {
            continue;
        }
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        str name = t == nullptr ? STR("") : buf_str(&t->name);
        buf_clear(&label);
        struct buf *choice = complete_list_push(&p->list);
        if (kind == SESSIONS_PROMPT_WINDOW_TARGET) {
            buf_put(choice, buf_str(&idx));
        } else {
            buf_put(choice, buf_str(&s->name));
            buf_put_byte(choice, ':');
            buf_put(choice, buf_str(&idx));
        }
        buf_put(&label, buf_str(choice));
        buf_put(&label, STR(" ("));
        buf_put(&label, name);
        buf_put_byte(&label, ')');
        str l = buf_str(&label);
        sessions_menu_add(&m, &l, '0' + (p->list.len - 1), nullptr, sx);
        if (p->list.len == height) {
            break;
        }
    }
    buf_drop(&idx);
    buf_drop(&label);
    if (p->list.len <= 1) {
        bool one = p->list.len == 1;
        if (one) {
            if (flag != 0) {
                buf_put_byte(out, '-');
                buf_put_byte(out, flag);
            }
            buf_put(out, buf_str(&p->list.items[0]));
        }
        sessions_menu_drop(&m);
        complete_pick_drop(core->a, p);
        return one;
    }
    if (height > p->list.len) {
        height = (uint32_t)p->list.len;
    }
    uint32_t px;
    uint32_t py;
    complete_menu_place(core, client, prompt, offset, height, &px, &py);
    (void)sessions_menu_display(core, client, &m, SESSIONS_MENU_NOMOUSE | SESSIONS_MENU_TAB, 0, nullptr, px, py,
                                VT_BOX_LINES_DEFAULT, nullptr, nullptr, complete_menu_choice, p,
                                complete_pick_drop);
    return false;
}

// The session a target's text before its colon names: the client's for none, else by name.
static bool complete_target_session(const struct sessions_core *core, uint32_t client, str s, size_t colon,
                                    uint32_t *session) {
    if (colon == 0) {
        const struct sessions_client *c = sessions_core_client(core, client);
        if (c == nullptr || !c->has_session) {
            return false;
        }
        *session = c->session;
        return true;
    }
    str name = str_slice(s, 0, colon);
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (str_eq(buf_str(&e->session->name), name)) {
            *session = e->id;
            return true;
        }
    }
    return false;
}

bool sessions_prompt_complete(struct sessions_core *core, uint32_t client, str prompt,
                              const struct sessions_prompt_editor *editor, str word, size_t offset, struct buf *out) {
    enum sessions_prompt_kind kind = editor->kind;
    bool target = kind == SESSIONS_PROMPT_TARGET || kind == SESSIONS_PROMPT_WINDOW_TARGET;
    if (word.len == 0 && !target) {
        return false;
    }

    struct complete_list list;
    complete_list_init(&list, core->a);
    char flag = 0;
    struct buf found;
    buf_init(&found, core->a);
    bool has_out = false;

    if (!target && !str_starts_with(word, STR("-t")) && !str_starts_with(word, STR("-s"))) {
        struct buf noun;
        buf_init(&noun, core->a);
        bool has_noun = sessions_prompt_editor_noun_before(editor, offset, complete_is_noun, core, &noun);
        str n = buf_str(&noun);
        complete_candidates(core, word, offset == 0, has_noun ? &n : nullptr, &list);
        buf_drop(&noun);
        if (list.len == 1) {
            buf_put(&found, buf_str(&list.items[0]));
            buf_put_byte(&found, ' ');
            has_out = true;
        } else if (list.len > 1) {
            has_out = sessions_prompt_complete_prefix(list.items, list.len, &found);
        }
    } else {
        str s = word;
        if (!target) {
            flag = word.ptr[1];
            offset += 2;
            s = str_slice(word, 2, word.len);
        }
        size_t colon = str_find(s, STR(":"));
        if (kind == SESSIONS_PROMPT_WINDOW_TARGET) {
            const struct sessions_client *c = sessions_core_client(core, client);
            if (c == nullptr || !c->has_session) {
                complete_list_drop(&list);
                buf_drop(&found);
                return false;
            }
            has_out = complete_window_menu(core, client, prompt, kind, c->session, s, offset, 0, &found);
        } else if (colon == s.len) {
            has_out = complete_sessions(core, s, flag, &list, &found);
        } else {
            str after = str_slice(s, colon + 1, s.len);
            uint32_t session;
            if (str_find(after, STR(".")) == after.len && complete_target_session(core, client, s, colon, &session)) {
                has_out = complete_window_menu(core, client, prompt, kind, session, after, offset, flag, &found);
                if (!has_out) {
                    complete_list_drop(&list);
                    buf_drop(&found);
                    return false;
                }
            }
        }
    }

    complete_sort(&list);
    for (size_t i = 0; i < list.len; i++) {
        str l = buf_str(&list.items[i]);
        sessions_log_debug("complete %zu: %.*s", i, (int)l.len, l.ptr);
    }
    if (has_out && str_eq(buf_str(&found), word)) {
        has_out = false;
    }
    if (!has_out) {
        complete_list_menu(core, client, prompt, &list, offset, flag);
    } else {
        complete_list_drop(&list);
        buf_put(out, buf_str(&found));
    }
    buf_drop(&found);
    return has_out;
}
