// The prompt's line editor (status.c's status_prompt_key and the functions it calls; the Rust's
// ui/prompt/edit.rs): the buffer of characters and the cursor in it, emacs and vi keys, words,
// paste, history and the place completion fills.
//
// From tmux's status.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/prompt.h"

static const str prompt_kind_names[SESSIONS_PROMPT_KINDS] = {
    STR("command"),
    STR("search"),
    STR("target"),
    STR("window-target"),
};

bool sessions_prompt_kind_from_name(str name, enum sessions_prompt_kind *out) {
    for (size_t i = 0; i < SESSIONS_PROMPT_KINDS; i++) {
        if (str_eq(prompt_kind_names[i], name)) {
            *out = (enum sessions_prompt_kind)i;
            return true;
        }
    }
    return false;
}

str sessions_prompt_kind_name(enum sessions_prompt_kind kind) {
    return prompt_kind_names[kind];
}

// --- History ------------------------------------------------------------------------------------

void sessions_prompt_history_init(struct sessions_prompt_history *h, struct allocator *a) {
    h->a = a;
    for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
        h->lists[k] = (struct sessions_prompt_lines){0};
    }
}

void sessions_prompt_history_drop(struct sessions_prompt_history *h) {
    for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
        struct sessions_prompt_lines *l = &h->lists[k];
        for (size_t i = 0; i < l->len; i++) {
            buf_drop(&l->items[i]);
        }
        if (l->cap != 0) {
            ALLOC_DROP(h->a, l->items, l->cap);
        }
        *l = (struct sessions_prompt_lines){0};
    }
}

static void prompt_lines_push(struct allocator *a, struct sessions_prompt_lines *l, str line) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC(a, struct buf, cap) : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    buf_init(&l->items[l->len], a);
    buf_put(&l->items[l->len], line);
    l->len++;
}

// The first n lines dropped.
static void prompt_lines_drain_front(struct sessions_prompt_lines *l, size_t n) {
    for (size_t i = 0; i < n; i++) {
        buf_drop(&l->items[i]);
    }
    for (size_t i = n; i < l->len; i++) {
        l->items[i - n] = l->items[i];
    }
    l->len -= n;
}

void sessions_prompt_history_add(struct sessions_prompt_history *h, str line, enum sessions_prompt_kind kind,
                                 size_t limit) {
    struct sessions_prompt_lines *list = &h->lists[kind];
    size_t oldsize = list->len;
    bool new = !(oldsize > 0 && str_eq(buf_str(&list->items[oldsize - 1]), line));
    if (limit > oldsize) {
        if (new) {
            prompt_lines_push(h->a, list, line);
        }
        return;
    }
    size_t freecount = oldsize + (new ? 1 : 0) - limit;
    if (freecount > oldsize) {
        freecount = oldsize;
    }
    if (freecount == 0) {
        return;
    }
    prompt_lines_drain_front(list, freecount);
    if (new && limit > 0) {
        prompt_lines_push(h->a, list, line);
    }
}

// The line before the one idx stands at, moving idx back (status_prompt_up_history): false at the
// oldest. idx 0 is the empty line after the newest.
static bool prompt_history_up(const struct sessions_prompt_history *h, size_t *idx, enum sessions_prompt_kind kind,
                              str *out) {
    const struct sessions_prompt_lines *list = &h->lists[kind];
    size_t *i = &idx[kind];
    if (list->len == 0 || *i == list->len) {
        return false;
    }
    (*i)++;
    *out = buf_str(&list->items[list->len - *i]);
    return true;
}

// The line after, back to the empty line (status_prompt_down_history).
static str prompt_history_down(const struct sessions_prompt_history *h, size_t *idx, enum sessions_prompt_kind kind) {
    const struct sessions_prompt_lines *list = &h->lists[kind];
    size_t *i = &idx[kind];
    if (list->len == 0 || *i == 0) {
        return STR("");
    }
    (*i)--;
    if (*i == 0) {
        return STR("");
    }
    return buf_str(&list->items[list->len - *i]);
}

void sessions_prompt_history_add_typed(struct sessions_prompt_history *h, str line, size_t limit) {
    size_t colon = str_find(line, STR(":"));
    enum sessions_prompt_kind kind;
    if (colon != line.len && sessions_prompt_kind_from_name(str_slice(line, 0, colon), &kind)) {
        sessions_prompt_history_add(h, str_slice(line, colon + 1, line.len), kind, limit);
    } else {
        sessions_prompt_history_add(h, line, SESSIONS_PROMPT_COMMAND, limit);
    }
}

void sessions_prompt_history_file_text(const struct sessions_prompt_history *h, struct buf *out) {
    for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
        const struct sessions_prompt_lines *l = &h->lists[k];
        for (size_t i = 0; i < l->len; i++) {
            buf_put(out, prompt_kind_names[k]);
            buf_put_byte(out, ':');
            buf_put(out, buf_str(&l->items[i]));
            buf_put_byte(out, '\n');
        }
    }
}

void sessions_prompt_history_load_text(struct sessions_prompt_history *h, str text, size_t limit) {
    // The bytes are kept as they are (the Rust made each line valid UTF-8, a bad byte becoming
    // U+FFFD).
    size_t start = 0;
    while (start < text.len) {
        str rest = str_slice(text, start, text.len);
        size_t nl = str_find(rest, STR("\n"));
        sessions_prompt_history_add_typed(h, str_slice(rest, 0, nl), limit);
        start += nl == rest.len ? rest.len : nl + 1;
    }
}

bool sessions_prompt_history_path(str option, const str *home, struct buf *out) {
    if (option.len == 0) {
        return false;
    }
    if (option.ptr[0] == '/') {
        buf_put(out, option);
        return true;
    }
    if (!str_starts_with(option, STR("~/")) || home == nullptr) {
        return false;
    }
    buf_put(out, *home);
    buf_put_byte(out, '/');
    buf_put(out, str_slice(option, 2, option.len));
    return true;
}

// --- Outcomes -----------------------------------------------------------------------------------

void sessions_prompt_outcome_drop(struct sessions_prompt_outcome *out) {
    for (size_t i = 0; i < out->nsteps; i++) {
        buf_drop(&out->steps[i].text);
    }
    out->nsteps = 0;
}

static struct sessions_prompt_step *prompt_step_push(struct allocator *a, struct sessions_prompt_outcome *out,
                                                     enum sessions_prompt_step_kind kind) {
    if (out->nsteps == SESSIONS_PROMPT_STEPS_MAX) {
        fault("prompt_step_push: too many steps");
    }
    struct sessions_prompt_step *s = &out->steps[out->nsteps++];
    *s = (struct sessions_prompt_step){.kind = kind};
    buf_init(&s->text, a);
    return s;
}

static void prompt_answer(struct allocator *a, struct sessions_prompt_outcome *out, const str *text, bool done,
                          enum sessions_prompt_close close) {
    struct sessions_prompt_step *s = prompt_step_push(a, out, SESSIONS_PROMPT_STEP_ANSWER);
    s->has_text = text != nullptr;
    if (text != nullptr) {
        buf_put(&s->text, *text);
    }
    s->done = done;
    s->close = close;
}

// --- The editor ---------------------------------------------------------------------------------

static bool prompt_ud_is_space(const struct sessions_utf8_data *ud) {
    return ud->size == 1 && ud->width == 1 && ud->data[0] == ' ';
}

static bool prompt_ud_in_list(str separators, const struct sessions_utf8_data *ud) {
    if (ud->size != 1 || ud->width != 1) {
        return false;
    }
    for (size_t i = 0; i < separators.len; i++) {
        if ((uint8_t)separators.ptr[i] == ud->data[0]) {
            return true;
        }
    }
    return false;
}

static bool prompt_space(const struct sessions_prompt_editor *e, size_t i) {
    return i < e->buffer.len && prompt_ud_is_space(&e->buffer.items[i]);
}

static bool prompt_sep(const struct sessions_prompt_editor *e, str separators, size_t i) {
    return i < e->buffer.len && prompt_ud_in_list(separators, &e->buffer.items[i]);
}

static void prompt_list_set(struct sessions_utf8_list *l, str text) {
    l->len = 0;
    sessions_utf8_fromcstr(text, l);
}

static void prompt_list_insert(struct sessions_utf8_list *l, size_t at, const struct sessions_utf8_data *ud) {
    sessions_utf8_list_push(l, ud);
    for (size_t i = l->len - 1; i > at; i--) {
        l->items[i] = l->items[i - 1];
    }
    l->items[at] = *ud;
}

static void prompt_list_remove_range(struct sessions_utf8_list *l, size_t from, size_t to) {
    size_t n = to - from;
    for (size_t i = to; i < l->len; i++) {
        l->items[i - n] = l->items[i];
    }
    l->len -= n;
}

// src's items put in place of l's from..to.
static void prompt_list_splice(struct sessions_utf8_list *l, size_t from, size_t to,
                               const struct sessions_utf8_list *src) {
    prompt_list_remove_range(l, from, to);
    for (size_t i = 0; i < src->len; i++) {
        prompt_list_insert(l, from + i, &src->items[i]);
    }
}

void sessions_prompt_editor_init(struct sessions_prompt_editor *e, struct allocator *a, str text, uint32_t flags,
                                 enum sessions_prompt_kind kind) {
    *e = (struct sessions_prompt_editor){.a = a, .flags = flags, .kind = kind};
    sessions_utf8_list_init(&e->buffer, a);
    sessions_utf8_list_init(&e->saved, a);
    buf_init(&e->last, a);
    if ((flags & SESSIONS_PROMPT_INCREMENTAL) != 0) {
        e->has_last = true;
        buf_put(&e->last, text);
    } else {
        sessions_utf8_fromcstr(text, &e->buffer);
    }
    e->index = e->buffer.len;
}

void sessions_prompt_editor_drop(struct sessions_prompt_editor *e) {
    sessions_utf8_list_drop(&e->buffer);
    sessions_utf8_list_drop(&e->saved);
    buf_drop(&e->last);
}

void sessions_prompt_editor_text(const struct sessions_prompt_editor *e, struct buf *out) {
    sessions_utf8_tocstr(out, e->buffer.items, e->buffer.len);
}

void sessions_prompt_editor_set_text(struct sessions_prompt_editor *e, str text) {
    prompt_list_set(&e->buffer, text);
    e->index = e->buffer.len;
    for (size_t k = 0; k < SESSIONS_PROMPT_KINDS; k++) {
        e->hindex[k] = 0;
    }
}

void sessions_prompt_editor_cursor_width(const struct sessions_prompt_editor *e, uint32_t *cursor, uint32_t *width) {
    *cursor = sessions_utf8_strwidth(e->buffer.items, e->index);
    *width = sessions_utf8_strwidth(e->buffer.items, e->buffer.len);
}

void sessions_prompt_editor_forward_word(struct sessions_prompt_editor *e, bool vi, str separators) {
    size_t size = e->buffer.len;
    size_t idx = e->index;
    if (!vi) {
        while (idx != size && prompt_space(e, idx)) {
            idx++;
        }
    }
    if (idx == size) {
        e->index = idx;
        return;
    }
    bool word_is_separators = prompt_sep(e, separators, idx) && !prompt_space(e, idx);
    for (;;) {
        idx++;
        if (prompt_space(e, idx)) {
            if (vi) {
                while (idx != size && prompt_space(e, idx)) {
                    idx++;
                }
            }
            break;
        }
        if (!(idx != size && word_is_separators == prompt_sep(e, separators, idx))) {
            break;
        }
    }
    e->index = idx;
}

void sessions_prompt_editor_end_word(struct sessions_prompt_editor *e, str separators) {
    size_t size = e->buffer.len;
    size_t idx = e->index;
    if (idx == size) {
        return;
    }
    for (;;) {
        idx++;
        if (idx == size) {
            e->index = idx;
            return;
        }
        if (!prompt_space(e, idx)) {
            break;
        }
    }
    bool word_is_separators = prompt_sep(e, separators, idx);
    for (;;) {
        idx++;
        if (idx == size) {
            break;
        }
        if (!(!prompt_space(e, idx) && word_is_separators == prompt_sep(e, separators, idx))) {
            break;
        }
    }
    e->index = idx - 1;
}

// The start of the word the cursor is in or after (the scan status_prompt_backward_word and C-w
// share).
static size_t prompt_word_start(const struct sessions_prompt_editor *e, str separators) {
    size_t idx = e->index;
    while (idx != 0) {
        idx--;
        if (!prompt_space(e, idx)) {
            break;
        }
    }
    bool word_is_separators = prompt_sep(e, separators, idx);
    while (idx != 0) {
        idx--;
        if (prompt_space(e, idx) || word_is_separators != prompt_sep(e, separators, idx)) {
            idx++;
            break;
        }
    }
    return idx;
}

void sessions_prompt_editor_backward_word(struct sessions_prompt_editor *e, str separators) {
    e->index = prompt_word_start(e, separators);
}

// Cuts back to the start of the word, keeping what it cut for C-y (C-w).
static void prompt_cut_word(struct sessions_prompt_editor *e, str separators) {
    size_t idx = prompt_word_start(e, separators);
    e->saved.len = 0;
    for (size_t i = idx; i < e->index; i++) {
        sessions_utf8_list_push(&e->saved, &e->buffer.items[i]);
    }
    e->has_saved = true;
    prompt_list_remove_range(&e->buffer, idx, e->index);
    e->index = idx;
}

void sessions_prompt_paste_characters(str data, struct sessions_utf8_list *out) {
    const uint8_t *b = (const uint8_t *)data.ptr;
    size_t i = 0;
    while (i != data.len) {
        struct sessions_utf8_data ud = {0};
        enum sessions_utf8_state more = sessions_utf8_open(&ud, b[i]);
        if (more == SESSIONS_UTF8_MORE) {
            for (;;) {
                i++;
                if (i == data.len || more != SESSIONS_UTF8_MORE) {
                    break;
                }
                more = sessions_utf8_append(&ud, b[i]);
            }
            if (more == SESSIONS_UTF8_DONE) {
                sessions_utf8_list_push(out, &ud);
                continue;
            }
            i -= ud.have;
        }
        if (b[i] <= 31 || b[i] >= 127) {
            break;
        }
        struct sessions_utf8_data one = sessions_utf8_one(b[i]);
        sessions_utf8_list_push(out, &one);
        i++;
    }
}

// Puts what C-w cut back, or else the newest paste buffer (status_prompt_paste). False with nothing
// to paste.
static bool prompt_paste(struct sessions_prompt_editor *e, const struct sessions_prompt_host *host) {
    struct sessions_utf8_list ud;
    sessions_utf8_list_init(&ud, e->a);
    if (e->has_saved) {
        for (size_t i = 0; i < e->saved.len; i++) {
            sessions_utf8_list_push(&ud, &e->saved.items[i]);
        }
    } else {
        struct buf data;
        buf_init(&data, e->a);
        bool have = host->paste_top(host->self, &data);
        if (have) {
            sessions_prompt_paste_characters(buf_str(&data), &ud);
        }
        buf_drop(&data);
        if (!have) {
            sessions_utf8_list_drop(&ud);
            return false;
        }
    }
    prompt_list_splice(&e->buffer, e->index, e->index, &ud);
    e->index += ud.len;
    sessions_utf8_list_drop(&ud);
    return true;
}

bool sessions_prompt_editor_replace_word(struct sessions_prompt_editor *e, const str *s,
                                         const struct sessions_prompt_host *host) {
    size_t size = e->buffer.len;
    size_t idx = e->index == 0 ? 0 : e->index - 1;

    size_t first = idx;
    while (first > 0 && !prompt_space(e, first)) {
        first--;
    }
    while (first < size && prompt_space(e, first)) {
        first++;
    }
    size_t last = idx;
    while (last < size && !prompt_space(e, last)) {
        last++;
    }
    while (last > 0 && prompt_space(e, last)) {
        last--;
    }
    if (last < size) {
        last++;
    }
    if (last < first) {
        return false;
    }

    struct buf completed;
    buf_init(&completed, e->a);
    str with;
    if (s != nullptr) {
        with = *s;
    } else {
        // The word, as long as it fits status.c's 64-byte buffer.
        struct buf word;
        buf_init(&word, e->a);
        for (size_t i = first; i < last; i++) {
            const struct sessions_utf8_data *ud = &e->buffer.items[i];
            if (word.len + ud->size >= 64) {
                buf_drop(&word);
                buf_drop(&completed);
                return false;
            }
            buf_put(&word, sessions_utf8_bytes(ud));
        }
        bool got = host->complete(host->self, e, buf_str(&word), first, &completed);
        buf_drop(&word);
        if (!got) {
            buf_drop(&completed);
            return false;
        }
        with = buf_str(&completed);
    }

    struct sessions_utf8_list new;
    sessions_utf8_list_init(&new, e->a);
    sessions_utf8_fromcstr(with, &new);
    prompt_list_splice(&e->buffer, first, last, &new);
    e->index = first + new.len;
    sessions_utf8_list_drop(&new);
    buf_drop(&completed);
    return true;
}

bool sessions_prompt_editor_noun_before(const struct sessions_prompt_editor *e, size_t offset,
                                        bool (*is_noun)(void *arg, str word), void *arg, struct buf *out) {
    size_t size = e->buffer.len;
    size_t i = 0;
    while (i < size && prompt_space(e, i)) {
        i++;
    }
    size_t start = i;
    while (i < size && !prompt_space(e, i)) {
        i++;
    }
    size_t end = i;
    while (i < size && prompt_space(e, i)) {
        i++;
    }
    if (end == start || end == i || i != offset) {
        return false;
    }
    struct buf word;
    buf_init(&word, e->a);
    sessions_utf8_tocstr(&word, &e->buffer.items[start], end - start);
    bool noun = is_noun(arg, buf_str(&word));
    if (noun) {
        buf_put(out, buf_str(&word));
    }
    buf_drop(&word);
    return noun;
}

#define PROMPT_CTRL(c) ((platform_key_code)(c) | PLATFORM_KEYC_CTRL)
#define PROMPT_META(c) ((platform_key_code)(c) | PLATFORM_KEYC_META)
#define PROMPT_VI(c) ((platform_key_code)(c) | PLATFORM_KEYC_VI)

enum prompt_translated : uint8_t {
    // Process the key.
    PROMPT_KEY_PROCESS,
    // Type it.
    PROMPT_KEY_TYPE,
    // Drop it.
    PROMPT_KEY_DROP,
};

// Translates a vi key to the emacs key that does it (status_prompt_translate_key). Escape and the
// keys that leave command mode change the mode.
static enum prompt_translated prompt_translate_vi(struct sessions_prompt_editor *e, platform_key_code key,
                                                  bool *redraw, platform_key_code *to) {
    *to = key;
    if (e->mode == SESSIONS_PROMPT_MODE_ENTRY) {
        if (key == PROMPT_CTRL('a') || key == PROMPT_CTRL('c') || key == PROMPT_CTRL('e') ||
            key == PROMPT_CTRL('g') || key == PROMPT_CTRL('h') || key == 0x09 || key == PROMPT_CTRL('k') ||
            key == PROMPT_CTRL('n') || key == PROMPT_CTRL('p') || key == PROMPT_CTRL('t') ||
            key == PROMPT_CTRL('u') || key == PROMPT_CTRL('v') || key == PROMPT_CTRL('w') ||
            key == PROMPT_CTRL('y') || key == '\n' || key == '\r' || key == (PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CTRL) ||
            key == (PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CTRL) || key == PLATFORM_KEYC_BSPACE ||
            key == PLATFORM_KEYC_DC || key == PLATFORM_KEYC_DOWN || key == PLATFORM_KEYC_END ||
            key == PLATFORM_KEYC_HOME || key == PLATFORM_KEYC_LEFT || key == PLATFORM_KEYC_RIGHT ||
            key == PLATFORM_KEYC_UP) {
            return PROMPT_KEY_PROCESS;
        }
        if (key == 0x1b) {
            e->mode = SESSIONS_PROMPT_MODE_COMMAND;
            if (e->index != 0) {
                e->index--;
            }
            *redraw = true;
            return PROMPT_KEY_DROP;
        }
        return PROMPT_KEY_TYPE;
    }

    // The keys that leave command mode, first.
    if (key == PLATFORM_KEYC_BSPACE) {
        *to = PLATFORM_KEYC_LEFT;
        return PROMPT_KEY_PROCESS;
    }
    if (key == 'A' || key == 'I' || key == 'C' || key == 's' || key == 'a') {
        e->mode = SESSIONS_PROMPT_MODE_ENTRY;
        *redraw = true;
    } else if (key == 'S') {
        e->mode = SESSIONS_PROMPT_MODE_ENTRY;
        *redraw = true;
        *to = PROMPT_CTRL('u');
        return PROMPT_KEY_PROCESS;
    } else if (key == 'i') {
        e->mode = SESSIONS_PROMPT_MODE_ENTRY;
        *redraw = true;
        return PROMPT_KEY_DROP;
    } else if (key == 0x1b) {
        return PROMPT_KEY_DROP;
    }

    if (key == 'A' || key == '$') {
        *to = PLATFORM_KEYC_END;
    } else if (key == 'I' || key == '0' || key == '^') {
        *to = PLATFORM_KEYC_HOME;
    } else if (key == 'C' || key == 'D') {
        *to = PROMPT_CTRL('k');
    } else if (key == 'X') {
        *to = PLATFORM_KEYC_BSPACE;
    } else if (key == 'b') {
        *to = PROMPT_META('b');
    } else if (key == 'B') {
        *to = PROMPT_VI('B');
    } else if (key == 'd') {
        *to = PROMPT_CTRL('u');
    } else if (key == 'e') {
        *to = PROMPT_VI('e');
    } else if (key == 'E') {
        *to = PROMPT_VI('E');
    } else if (key == 'w') {
        *to = PROMPT_VI('w');
    } else if (key == 'W') {
        *to = PROMPT_VI('W');
    } else if (key == 'p') {
        *to = PROMPT_CTRL('y');
    } else if (key == 'q') {
        *to = PROMPT_CTRL('c');
    } else if (key == 's' || key == PLATFORM_KEYC_DC || key == 'x') {
        *to = PLATFORM_KEYC_DC;
    } else if (key == PLATFORM_KEYC_DOWN || key == 'j') {
        *to = PLATFORM_KEYC_DOWN;
    } else if (key == PLATFORM_KEYC_LEFT || key == 'h') {
        *to = PLATFORM_KEYC_LEFT;
    } else if (key == 'a' || key == PLATFORM_KEYC_RIGHT || key == 'l') {
        *to = PLATFORM_KEYC_RIGHT;
    } else if (key == PLATFORM_KEYC_UP || key == 'k') {
        *to = PLATFORM_KEYC_UP;
    } else if (key == PROMPT_CTRL('h') || key == PROMPT_CTRL('c') || key == '\n' || key == '\r') {
        *to = key;
    } else {
        return PROMPT_KEY_DROP;
    }
    return PROMPT_KEY_PROCESS;
}

// The character a typed key is (append_key's conversion): a C0 control two columns, as it draws as
// ^X; false for a key that types nothing.
static bool prompt_typed(platform_key_code key, struct sessions_utf8_data *ud) {
    if (key <= 0x7f) {
        *ud = sessions_utf8_one((uint8_t)key);
        if (key <= 0x1f || key == 0x7f) {
            ud->width = 2;
        }
        return true;
    }
    if (platform_key_is_unicode(key)) {
        *ud = sessions_utf8_to_data((sessions_utf8_char)(key & PLATFORM_KEYC_MASK_KEY));
        return true;
    }
    return false;
}

// The line changed: an incremental prompt answers with it, prefixed (changed:).
static void prompt_changed(const struct sessions_prompt_editor *e, char prefix, struct sessions_prompt_outcome *out) {
    if ((e->flags & SESSIONS_PROMPT_INCREMENTAL) == 0) {
        return;
    }
    for (size_t i = 0; i < out->nsteps; i++) {
        if (out->steps[i].kind == SESSIONS_PROMPT_STEP_CLEAR) {
            return;
        }
    }
    struct buf text;
    buf_init(&text, e->a);
    buf_put_byte(&text, prefix);
    sessions_prompt_editor_text(e, &text);
    str t = buf_str(&text);
    prompt_answer(e->a, out, &t, false, SESSIONS_PROMPT_CLOSE_NEVER);
    buf_drop(&text);
}

// Types key at the cursor (append_key), then prompt_changed.
static void prompt_append(struct sessions_prompt_editor *e, platform_key_code key, char prefix,
                          struct sessions_prompt_outcome *out) {
    struct sessions_utf8_data ud;
    if (!prompt_typed(key, &ud)) {
        return;
    }
    prompt_list_insert(&e->buffer, e->index, &ud);
    e->index++;

    if ((e->flags & SESSIONS_PROMPT_SINGLE) != 0) {
        if (e->buffer.len != 1) {
            prompt_step_push(e->a, out, SESSIONS_PROMPT_STEP_CLEAR);
        } else {
            struct buf text;
            buf_init(&text, e->a);
            sessions_prompt_editor_text(e, &text);
            str t = buf_str(&text);
            prompt_answer(e->a, out, &t, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT);
            buf_drop(&text);
        }
    }
    out->redraw = true;
    prompt_changed(e, prefix, out);
}

static void prompt_answer_line(struct sessions_prompt_editor *e, struct sessions_prompt_outcome *out,
                               enum sessions_prompt_close close) {
    struct buf text;
    buf_init(&text, e->a);
    sessions_prompt_editor_text(e, &text);
    str t = buf_str(&text);
    prompt_answer(e->a, out, &t, true, close);
    buf_drop(&text);
}

void sessions_prompt_editor_key(struct sessions_prompt_editor *e, platform_key_code key,
                                const struct sessions_prompt_env *env, struct sessions_prompt_outcome *out) {
    *out = (struct sessions_prompt_outcome){0};

    if ((e->flags & SESSIONS_PROMPT_KEY) != 0) {
        struct buf name;
        buf_init(&name, e->a);
        env->host->key_name(env->host->self, key, &name);
        str n = buf_str(&name);
        prompt_answer(e->a, out, &n, true, SESSIONS_PROMPT_CLOSE_ALWAYS);
        buf_drop(&name);
        return;
    }

    if ((e->flags & SESSIONS_PROMPT_NUMERIC) != 0) {
        if (key >= '0' && key <= '9') {
            prompt_append(e, key, '=', out);
            return;
        }
        prompt_answer_line(e, out, SESSIONS_PROMPT_CLOSE_ALWAYS);
        out->pass_on = true;
        return;
    }

    key &= ~PLATFORM_KEYC_MASK_FLAGS;

    if ((e->flags & (SESSIONS_PROMPT_SINGLE | SESSIONS_PROMPT_QUOTENEXT)) != 0) {
        if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_BSPACE) {
            key = 0x7f;
        } else if ((key & PLATFORM_KEYC_MASK_KEY) > 0x7f) {
            if (!platform_key_is_unicode(key)) {
                return;
            }
            key &= PLATFORM_KEYC_MASK_KEY;
        } else {
            key &= (key & PLATFORM_KEYC_CTRL) != 0 ? 0x1f : PLATFORM_KEYC_MASK_KEY;
        }
        e->flags &= ~SESSIONS_PROMPT_QUOTENEXT;
        prompt_append(e, key, '=', out);
        return;
    }

    if (env->vi) {
        platform_key_code to;
        switch (prompt_translate_vi(e, key, &out->redraw, &to)) {
        case PROMPT_KEY_PROCESS:
            key = to;
            break;
        case PROMPT_KEY_TYPE:
            prompt_append(e, to, '=', out);
            return;
        case PROMPT_KEY_DROP:
            return;
        }
    }

    size_t size = e->buffer.len;
    char prefix = '=';
    bool changed;

    if (key == PLATFORM_KEYC_LEFT || key == PROMPT_CTRL('b')) {
        if (e->index > 0) {
            e->index--;
        }
        changed = false;
    } else if (key == PLATFORM_KEYC_RIGHT || key == PROMPT_CTRL('f')) {
        if (e->index < size) {
            e->index++;
        }
        changed = false;
    } else if (key == PLATFORM_KEYC_HOME || key == PROMPT_CTRL('a')) {
        e->index = 0;
        changed = false;
    } else if (key == PLATFORM_KEYC_END || key == PROMPT_CTRL('e')) {
        e->index = size;
        changed = false;
    } else if (key == 0x09) {
        changed = sessions_prompt_editor_replace_word(e, nullptr, env->host);
    } else if (key == PLATFORM_KEYC_BSPACE || key == PROMPT_CTRL('h')) {
        if ((e->flags & SESSIONS_PROMPT_BSPACE_EXIT) != 0 && size == 0) {
            prompt_answer(e->a, out, nullptr, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT);
            changed = false;
        } else if (e->index != 0) {
            prompt_list_remove_range(&e->buffer, e->index - 1, e->index);
            e->index--;
            changed = true;
        } else {
            changed = false;
        }
    } else if (key == PLATFORM_KEYC_DC || key == PROMPT_CTRL('d')) {
        changed = e->index != size;
        if (changed) {
            prompt_list_remove_range(&e->buffer, e->index, e->index + 1);
        }
    } else if (key == PROMPT_CTRL('u')) {
        e->buffer.len = 0;
        e->index = 0;
        changed = true;
    } else if (key == PROMPT_CTRL('k')) {
        changed = e->index < size;
        if (changed) {
            e->buffer.len = e->index;
        }
    } else if (key == PROMPT_CTRL('w')) {
        prompt_cut_word(e, env->separators);
        changed = true;
    } else if (key == (PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CTRL) || key == PROMPT_META('f')) {
        sessions_prompt_editor_forward_word(e, false, env->separators);
        changed = true;
    } else if (key == PROMPT_VI('E')) {
        sessions_prompt_editor_end_word(e, STR(""));
        changed = true;
    } else if (key == PROMPT_VI('e')) {
        sessions_prompt_editor_end_word(e, env->separators);
        changed = true;
    } else if (key == PROMPT_VI('W')) {
        sessions_prompt_editor_forward_word(e, true, STR(""));
        changed = true;
    } else if (key == PROMPT_VI('w')) {
        sessions_prompt_editor_forward_word(e, true, env->separators);
        changed = true;
    } else if (key == PROMPT_VI('B')) {
        sessions_prompt_editor_backward_word(e, STR(""));
        changed = true;
    } else if (key == (PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CTRL) || key == PROMPT_META('b')) {
        sessions_prompt_editor_backward_word(e, env->separators);
        changed = true;
    } else if (key == PLATFORM_KEYC_UP || key == PROMPT_CTRL('p')) {
        str line;
        changed = prompt_history_up(env->history, e->hindex, e->kind, &line);
        if (changed) {
            prompt_list_set(&e->buffer, line);
            e->index = e->buffer.len;
        }
    } else if (key == PLATFORM_KEYC_DOWN || key == PROMPT_CTRL('n')) {
        str line = prompt_history_down(env->history, e->hindex, e->kind);
        prompt_list_set(&e->buffer, line);
        e->index = e->buffer.len;
        changed = true;
    } else if (key == PROMPT_CTRL('y')) {
        changed = prompt_paste(e, env->host);
    } else if (key == PROMPT_CTRL('t')) {
        size_t idx = e->index;
        if (idx < size) {
            idx++;
        }
        changed = idx >= 2;
        if (changed) {
            struct sessions_utf8_data t = e->buffer.items[idx - 2];
            e->buffer.items[idx - 2] = e->buffer.items[idx - 1];
            e->buffer.items[idx - 1] = t;
            e->index = idx;
        }
    } else if (key == '\r' || key == '\n') {
        struct buf text;
        buf_init(&text, e->a);
        sessions_prompt_editor_text(e, &text);
        if (text.len != 0) {
            sessions_prompt_history_add(env->history, buf_str(&text), e->kind, env->history_limit);
        }
        str t = buf_str(&text);
        prompt_answer(e->a, out, &t, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT);
        buf_drop(&text);
        changed = false;
    } else if (key == 0x1b || key == PROMPT_CTRL('c') || key == PROMPT_CTRL('g')) {
        prompt_answer(e->a, out, nullptr, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT);
        changed = false;
    } else if (key == PROMPT_CTRL('r') || key == PROMPT_CTRL('s')) {
        if ((e->flags & SESSIONS_PROMPT_INCREMENTAL) == 0) {
            changed = false;
        } else {
            if (e->buffer.len == 0) {
                prefix = '=';
                prompt_list_set(&e->buffer, e->has_last ? buf_str(&e->last) : STR(""));
                e->index = e->buffer.len;
            } else {
                prefix = key == PROMPT_CTRL('r') ? '-' : '+';
            }
            changed = true;
        }
    } else if (key == PROMPT_CTRL('v')) {
        e->flags |= SESSIONS_PROMPT_QUOTENEXT;
        changed = false;
    } else {
        prompt_append(e, key, '=', out);
        return;
    }

    out->redraw = true;
    if (changed) {
        prompt_changed(e, prefix, out);
    }
}
