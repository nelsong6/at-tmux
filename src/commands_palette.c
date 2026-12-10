// palette open: every command, the world's listed handlers and the root and prefix tables'
// bindings, as rows for a picker (fzt -tiered) run in a popup. The picker prints the id of the
// pick, with a tab and the typed text for a row that asks for text, and the pick runs once the
// popup closes. A row that offers a choice (a menu, a session, tab or buffer chooser, reorder's
// places) is a folder of the choices.
//
// A row is depth, name, description, the hint of a row that asks for text (empty for the rest),
// id and tags, separated by tabs. A top-level row's tags are the words of its commands' names and
// the manual sections they are in, and a handler's own tags; deeper rows have none. With -S the
// picker is a program that stays running (a resident): the copy already running draws the palette,
// and the rows and pick go with the menu rather than through pipes.
//
// Stated differences from the C (nothing reads them):
// - The world's aliases are its listed handlers (command-alias, -note and -tags are gone): a
//   handler's row runs it, its note is the description, and a handler that opens a menu is a
//   folder of that menu's entries, labelled as the menu shows them.
// - A binding's or menu item's action is typed, so it runs as it is, never as command text
//   re-parsed; run-shell -C's folders are gone with run-shell. Text a person types into a row (a
//   prompt's answer) and a person's template (choose-tree's, choose-buffer's) are still words,
//   parsed when the pick runs.
// - The manual's descriptions are read from data/tmux.1, built in, as each palette opens (the C
//   generated a table at build time).
// - The pipes to the picker are fzt-automate's C port's (sessions_palette_pipes, a stub until
//   then), so without -S no palette opens. With -S a resident draws it, which the C world has none
//   of yet; and a resident's standard output isn't carried by the jobs, so its pick reads nothing.
//
// From tmux's cmd-display-palette.c and tools/palette-descriptions.c (no copyright line).
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdlib.h>

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/grid.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/menu.h"
#include "sessions/options.h"
#include "sessions/parse.h"
#include "sessions/paste.h"
#include "sessions/popup.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/tty.h"

// A prefix binding with no note is named by its action, cut to this many bytes.
#define SESSIONS_PALETTE_NAME_MAX 48

// What split_whitespace splits at.
#define SESSIONS_PALETTE_SPACES " \t\n\v\f\r"

// --- The manual's descriptions -------------------------------------------------------------------

static const char palette_manual_bytes[] = {
#embed "../data/tmux.1"
};

str sessions_palette_manual(void) {
    return (str){palette_manual_bytes, sizeof palette_manual_bytes};
}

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

static char palette_last(const struct buf *b) {
    return b->len == 0 ? '\0' : b->ptr[b->len - 1];
}

static bool palette_starts_macro(str line, const char *mac) {
    str m = str_from(mac);
    if (line.len < 1 + m.len || line.ptr[0] != '.' || !str_eq(str_slice(line, 1, m.len), m)) {
        return false;
    }
    return line.len == 1 + m.len || palette_is_sep(line.ptr[1 + m.len], SESSIONS_PALETTE_SPACES);
}

// The inline macros whose name is dropped, leaving their words.
static const char *const palette_dropped[] = {"Ar", "Ic", "Ql", "Em", "Cm", "Ev", "Pa", "Va",
                                              "Xr", "Dq", "Pq", "Sq", "Op", "Ns", "No", "Li"};

static bool palette_is_dropped(str word) {
    for (size_t i = 0; i < sizeof palette_dropped / sizeof palette_dropped[0]; i++) {
        if (str_eq(word, str_from(palette_dropped[i]))) {
            return true;
        }
    }
    return false;
}

// Appends a line to the text, a macro line reduced to its words (append_line).
static void palette_append_line(struct buf *text, str line) {
    if (text->len != 0) {
        buf_put_byte(text, ' ');
    }
    if (line.len == 0 || line.ptr[0] != '.') {
        buf_put(text, line);
        return;
    }
    str copy = str_slice(line, 1, line.len - 1);
    size_t n = 0;
    str word;
    for (size_t at = 0; palette_next_word(copy, " \t", &at, &word);) {
        n++;
    }
    if (n == 0) {
        return;
    }
    str *words = ALLOC(text->a, str, n);
    n = 0;
    for (size_t at = 0; palette_next_word(copy, " \t", &at, &word);) {
        words[n++] = word;
    }
    size_t i = 0;
    while (i < n) {
        word = words[i];
        i++;
        if (str_eq(word, STR("Nm"))) {
            word = STR("tmux");
        } else if (str_eq(word, STR("Fl")) && i < n) {
            if (text->len != 0 && palette_last(text) != ' ') {
                buf_put_byte(text, ' ');
            }
            buf_put_byte(text, '-');
            buf_put(text, words[i]);
            i++;
            continue;
        } else if (str_eq(word, STR("Xr")) && i < n) {
            word = words[i];
            i++;
            if (i < n && words[i].ptr[0] >= '0' && words[i].ptr[0] <= '9') {
                i++;
            }
        } else if (palette_is_dropped(word)) {
            continue;
        }
        // Punctuation closes up to the word before it.
        bool punct = palette_is_sep(word.ptr[0], ".,:;)");
        if (text->len != 0) {
            char c = palette_last(text);
            if (c != ' ' && !punct) {
                buf_put_byte(text, ' ');
            } else if (c == ' ' && punct) {
                text->len--;
            }
        }
        buf_put(text, word);
    }
    ALLOC_DROP(text->a, words, n);
}

// The first sentence of the text starting at line j, into text (first_sentence); false for none.
static bool palette_first_sentence(const str *lines, size_t n, size_t j, struct buf *text) {
    for (size_t k = j < n ? j : n; k < n; k++) {
        str line = lines[k];
        if (palette_starts_macro(line, "D1") && str_starts_with(line, STR(".D1 Pq alias"))) {
            continue;
        }
        if (palette_starts_macro(line, "It") || palette_starts_macro(line, "El") || palette_starts_macro(line, "Pp") ||
            palette_starts_macro(line, "Bl") || palette_starts_macro(line, "Bd")) {
            return false;
        }
        palette_append_line(text, line);
        for (size_t e = 0; e < text->len; e++) {
            if (text->ptr[e] == '.' && (e + 1 == text->len || palette_is_sep(text->ptr[e + 1], " \t\n\f\r"))) {
                text->len = e + 1;
                return true;
            }
        }
    }
    return false;
}

// The tags of a .Sh line's title: its words in lower case, without "and", plurals made singular
// (section_tags).
static void palette_section_tags(str line, struct buf *out) {
    buf_clear(out);
    str title = line.len > 3 ? str_slice(line, 3, line.len - 3) : STR("");
    str word;
    struct buf w;
    buf_init(&w, out->a);
    for (size_t at = 0; palette_next_word(title, " \t", &at, &word);) {
        buf_clear(&w);
        for (size_t i = 0; i < word.len; i++) {
            char c = word.ptr[i];
            buf_put_byte(&w, c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c);
        }
        if (str_eq(buf_str(&w), STR("and"))) {
            continue;
        }
        // clients and panes are plural; status and miscellaneous aren't.
        size_t n = w.len;
        if (n > 3 && w.ptr[n - 1] == 's' && w.ptr[n - 2] != 's' && w.ptr[n - 2] != 'u') {
            w.len--;
        }
        if (out->len != 0) {
            buf_put_byte(out, ' ');
        }
        buf_put(out, buf_str(&w));
    }
    buf_drop(&w);
}

static bool palette_described(const struct sessions_palette_descriptions *d, str name) {
    for (size_t i = 0; i < d->len; i++) {
        if (str_eq(buf_str(&d->items[i].name), name)) {
            return true;
        }
    }
    return false;
}

void sessions_palette_descriptions_of(struct allocator *a, str manual, struct sessions_palette_descriptions *out) {
    *out = (struct sessions_palette_descriptions){.a = a};
    // The manual's lines, without their line ends.
    size_t n = 1;
    for (size_t i = 0; i < manual.len; i++) {
        if (manual.ptr[i] == '\n') {
            n++;
        }
    }
    str *lines = ALLOC(a, str, n);
    size_t count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= manual.len; i++) {
        if (i < manual.len && manual.ptr[i] != '\n') {
            continue;
        }
        if (i == manual.len && start == manual.len) {
            break;
        }
        size_t end = i;
        while (end > start && manual.ptr[end - 1] == '\r') {
            end--;
        }
        lines[count++] = str_slice(manual, start, end - start);
        start = i + 1;
    }

    struct buf section;
    buf_init(&section, a);
    struct buf text;
    buf_init(&text, a);
    for (size_t i = 0; i < count; i++) {
        str line = lines[i];
        if (palette_starts_macro(line, "Sh")) {
            palette_section_tags(line, &section);
            continue;
        }
        str rest;
        bool xo;
        if (str_eq(line, STR(".It Xo")) && i + 1 < count && str_starts_with(lines[i + 1], STR(".Ic "))) {
            rest = str_slice(lines[i + 1], 4, lines[i + 1].len - 4);
            xo = true;
        } else if (str_starts_with(line, STR(".It Xo Ic "))) {
            rest = str_slice(line, 10, line.len - 10);
            xo = true;
        } else if (str_starts_with(line, STR(".It Ic "))) {
            rest = str_slice(line, 7, line.len - 7);
            xo = false;
        } else {
            continue;
        }
        str name;
        size_t at = 0;
        if (!palette_next_word(rest, SESSIONS_PALETTE_SPACES, &at, &name) || palette_described(out, name)) {
            continue;
        }
        size_t j = i + 1;
        if (xo) {
            while (j < count && !str_eq(lines[j], STR(".Xc"))) {
                j++;
            }
            j++;
        }
        buf_clear(&text);
        if (!palette_first_sentence(lines, count, j, &text)) {
            continue;
        }
        if (out->len == out->cap) {
            size_t cap = out->cap == 0 ? 64 : out->cap * 2;
            out->items = out->cap == 0 ? ALLOC(a, struct sessions_palette_description, cap)
                                       : ALLOC_RESIZE(a, out->items, out->cap, cap);
            out->cap = cap;
        }
        struct sessions_palette_description *d = &out->items[out->len++];
        buf_init(&d->name, a);
        buf_put(&d->name, name);
        buf_init(&d->text, a);
        buf_put(&d->text, buf_str(&text));
        buf_init(&d->tags, a);
        buf_put(&d->tags, buf_str(&section));
    }
    buf_drop(&text);
    buf_drop(&section);
    ALLOC_DROP(a, lines, n);
}

void sessions_palette_descriptions_drop(struct sessions_palette_descriptions *d) {
    for (size_t i = 0; i < d->len; i++) {
        buf_drop(&d->items[i].name);
        buf_drop(&d->items[i].text);
        buf_drop(&d->items[i].tags);
    }
    if (d->cap != 0) {
        ALLOC_DROP(d->a, d->items, d->cap);
    }
    *d = (struct sessions_palette_descriptions){.a = d->a};
}

// --- Rows ----------------------------------------------------------------------------------------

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

void sessions_palette_template(str template, str text, struct buf *out) {
    bool replaced = false;
    bool inquotes = false;
    size_t i = 0;
    while (i < template.len) {
        char ch = template.ptr[i];
        i++;
        if (ch == '\\') {
            buf_put_byte(out, ch);
            if (i < template.len) {
                buf_put_byte(out, template.ptr[i]);
                i++;
            }
            continue;
        }
        if (ch == '"') {
            inquotes = !inquotes;
        } else if (ch == '%' && i < template.len) {
            char next = template.ptr[i];
            bool take = next == '1';
            if (next == '%' && !replaced) {
                replaced = true;
                take = true;
            }
            if (take) {
                i++;
                bool quoted = inquotes;
                if (i < template.len && template.ptr[i] == '%') {
                    quoted = true;
                    i++;
                }
                for (size_t k = 0; k < text.len; k++) {
                    char c = text.ptr[k];
                    if (quoted && palette_is_sep(c, "\"\\$;~")) {
                        buf_put_byte(out, '\\');
                    }
                    buf_put_byte(out, c);
                }
                continue;
            }
        }
        buf_put_byte(out, ch);
    }
}

bool sessions_palette_required(str usage, struct buf *out) {
    buf_clear(out);
    uint32_t depth = 0;
    for (size_t i = 0; i < usage.len; i++) {
        char c = usage.ptr[i];
        if (c == '[') {
            depth++;
        } else if (c == ']' && depth > 0) {
            depth--;
        } else if (depth == 0 && (c != ' ' || (out->len != 0 && palette_last(out) != ' '))) {
            buf_put_byte(out, c);
        }
    }
    while (out->len != 0 && palette_last(out) == ' ') {
        out->len--;
    }
    return out->len != 0;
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

void sessions_palette_sgr_fg(int32_t fg, str name, struct buf *out) {
    int len = (int)name.len;
    if ((fg & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        buf_format(out, "\x1b[38;2;%d;%d;%dm%.*s\x1b[39m", (fg >> 16) & 0xff, (fg >> 8) & 0xff, fg & 0xff, len,
                   name.ptr);
    } else if ((fg & SESSIONS_COLOUR_FLAG_256) != 0) {
        buf_format(out, "\x1b[38;5;%dm%.*s\x1b[39m", fg & 0xff, len, name.ptr);
    } else if (fg >= 0 && fg <= 7) {
        buf_format(out, "\x1b[%dm%.*s\x1b[39m", 30 + fg, len, name.ptr);
    } else if (fg >= 90 && fg <= 97) {
        buf_format(out, "\x1b[%dm%.*s\x1b[39m", fg, len, name.ptr);
    } else {
        buf_put(out, name);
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
    case SESSIONS_PALETTE_PICK_TEXT:
    case SESSIONS_PALETTE_PICK_TEMPLATE:
        buf_drop(&pick->text);
        break;
    }
}

struct sessions_palette_pick sessions_palette_pick_text(struct allocator *a, enum sessions_palette_pick_kind kind,
                                                        str text) {
    struct sessions_palette_pick pick = {.kind = kind};
    buf_init(&pick.text, a);
    buf_put(&pick.text, text);
    return pick;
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
    p->descriptions = (struct sessions_palette_descriptions){.a = a};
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
    sessions_palette_descriptions_drop(&p->descriptions);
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

// A format expanded as menu open expands its items' names.
static void palette_expand(const struct sessions_core *core, const struct sessions_palette *p, str fmt,
                           struct buf *out) {
    const struct sessions_found *t = &p->target;
    struct sessions_format_context ctx = {.has_client = true,
                                          .client = p->tc,
                                          .has_session = t->has_session,
                                          .session = t->session,
                                          .has_tab = t->has_tab,
                                          .tab = t->tab,
                                          .has_pane = t->has_pane,
                                          .pane = t->pane};
    sessions_format_expand(core, &ctx, fmt, out);
}

// The row saying a chooser has nothing.
static void palette_nothing(struct sessions_palette *p, uint32_t depth, str name, str desc) {
    struct lang_message_show *ms = lang_new(p->a, &lang_message_show_desc);
    ms->text = lang_str_copy(p->a, STR("Nothing to choose from"));
    struct lang_request *request = lang_new(p->a, &lang_request_desc);
    lang_request_set_message_show(request, ms);
    sessions_palette_add(p, depth, name, desc, nullptr,
                         (struct sessions_palette_pick){.kind = SESSIONS_PALETTE_PICK_ACTION,
                                                        .action = sessions_action_request(request)});
}

// A tab's name in the colour the tab bar gives it (its Claude state, from the same format).
static void palette_tab_colour(const struct sessions_core *core, uint32_t s, uint32_t t, str name, struct buf *out) {
    struct sessions_format_context ctx = {.has_session = true, .session = s, .has_tab = true, .tab = t};
    struct buf expanded;
    buf_init(&expanded, core->a);
    sessions_format_expand(core, &ctx, str_from(sessions_options_claude_style), &expanded);
    struct sessions_style sy = sessions_style_from_cell(&sessions_grid_default_cell);
    str rest = buf_str(&expanded);
    for (;;) {
        size_t start = str_find(rest, STR("#["));
        if (start == rest.len) {
            break;
        }
        str from = str_slice(rest, start, rest.len - start);
        size_t end = str_find(from, STR("]"));
        if (end == from.len) {
            break;
        }
        // A word that doesn't parse leaves the style as it was.
        struct error err;
        (void)sessions_style_parse(&sy, &sessions_grid_default_cell, str_slice(from, 2, end - 2), &err);
        rest = str_slice(from, end + 1, from.len - end - 1);
    }
    sessions_palette_sgr_fg(sy.gc.fg, name, out);
    buf_drop(&expanded);
}

// A folder of a session's tabs, each running the template with its id. A tab's name is in the
// colour the tab bar gives it, the current one's in brackets.
static void palette_add_tabs(const struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str tmpl,
                             bool by_index, uint32_t s) {
    const struct sessions_session *session = sessions_core_session(core, s);
    if (session == nullptr) {
        return;
    }
    struct buf wname;
    struct buf coloured;
    struct buf id;
    struct buf name;
    struct buf desc;
    struct buf text;
    buf_init(&wname, core->a);
    buf_init(&coloured, core->a);
    buf_init(&id, core->a);
    buf_init(&name, core->a);
    buf_init(&desc, core->a);
    buf_init(&text, core->a);
    for (size_t i = 0; i < sessions_map_count(&session->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&session->tabs, i);
        const struct sessions_tab *w = sessions_core_tab(core, wl->tab);
        if (w == nullptr) {
            continue;
        }
        buf_clear(&wname);
        buf_clear(&coloured);
        buf_clear(&id);
        buf_clear(&name);
        buf_clear(&desc);
        buf_clear(&text);
        if (session->has_current && session->current == wl->idx) {
            buf_format(&wname, "[%.*s]", (int)w->name.len, w->name.ptr);
        } else {
            buf_put(&wname, buf_str(&w->name));
        }
        palette_tab_colour(core, s, w->id, buf_str(&wname), &coloured);
        if (by_index) {
            buf_format(&id, "%" PRIu32, wl->idx);
            buf_format(&name, "%" PRIu32, wl->idx);
            buf_put(&desc, buf_str(&coloured));
        } else {
            buf_format(&id, "@%" PRIu32, w->id);
            buf_format(&name, "%" PRIu32 ": %.*s", wl->idx, (int)coloured.len, coloured.ptr);
            buf_format(&desc, "%zu panes", w->panes.len);
        }
        sessions_palette_template(tmpl, buf_str(&id), &text);
        sessions_palette_add(p, depth, buf_str(&name), buf_str(&desc), nullptr,
                             sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEXT, buf_str(&text)));
    }
    buf_drop(&wname);
    buf_drop(&coloured);
    buf_drop(&id);
    buf_drop(&name);
    buf_drop(&desc);
    buf_drop(&text);
}

// A menu's entry for a folder: its label and action, both owned.
struct palette_entry {
    struct buf label;
    struct sessions_action action;
};

static void palette_node(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                         const struct sessions_action *action, bool expanded);

// A folder of a menu's entries (taken), or the row saying there is nothing.
static void palette_folder(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                           struct palette_entry *entries, size_t count) {
    if (count == 0) {
        palette_nothing(p, depth, name, desc);
        return;
    }
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_nothing());
    for (size_t i = 0; i < count; i++) {
        palette_node(core, p, depth + 1, buf_str(&entries[i].label), STR(""), &entries[i].action, true);
    }
    for (size_t i = 0; i < count; i++) {
        buf_drop(&entries[i].label);
        sessions_action_drop(core->a, &entries[i].action);
    }
}

// A menu open's items as a folder: as menu open shows them, an empty name is a separator, and an
// item whose name expands to nothing or to -name (greyed out) is not offered.
static void palette_menu_open(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name,
                              str desc, const struct lang_menu_open *m) {
    size_t n = m->items.len;
    struct palette_entry *entries = n == 0 ? nullptr : ALLOC(core->a, struct palette_entry, n);
    size_t count = 0;
    struct buf expanded;
    buf_init(&expanded, core->a);
    struct buf why;
    buf_init(&why, core->a);
    for (size_t i = 0; i < n; i++) {
        const struct lang_menu_item *mi = &m->items.items[i];
        if (mi->name.len == 0 || mi->action == nullptr) {
            continue;
        }
        buf_clear(&expanded);
        palette_expand(core, p, mi->name, &expanded);
        struct palette_entry *e = &entries[count];
        buf_init(&e->label, core->a);
        sessions_palette_strip_styles(buf_str(&expanded), &e->label);
        e->action = sessions_action_handler("");
        buf_clear(&why);
        if (e->label.len == 0 || e->label.ptr[0] == '-' || !sessions_commands_action(core, mi->action, &e->action, &why)) {
            buf_drop(&e->label);
            sessions_action_drop(core->a, &e->action);
            continue;
        }
        count++;
    }
    buf_drop(&why);
    buf_drop(&expanded);
    palette_folder(core, p, depth, name, desc, entries, count);
    if (entries != nullptr) {
        ALLOC_DROP(core->a, entries, n);
    }
}

static int palette_session_by_name(const void *x, const void *y) {
    const struct sessions_session *const *a = (const struct sessions_session *const *)x;
    const struct sessions_session *const *b = (const struct sessions_session *const *)y;
    return str_compare(buf_str(&(*a)->name), buf_str(&(*b)->name));
}

// A folder of what a session chooser offers: tmux's own default switches to the chosen session or
// tab.
static void palette_session_choose(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name,
                                   str desc, const struct lang_session_choose *r) {
    str tmpl = r->has_template ? r->template : STR("client switch -Zt '%%'");
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_nothing());
    size_t all = sessions_map_count(&core->sessions);
    const struct sessions_session **sessions =
        all == 0 ? nullptr : ALLOC(core->a, const struct sessions_session *, all);
    size_t n = 0;
    for (size_t i = 0; i < all; i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
        if (!sessions_session_hidden(e->session)) {
            sessions[n++] = e->session;
        }
    }
    if (n > 1) {
        qsort((void *)sessions, n, sizeof sessions[0], palette_session_by_name);
    }
    struct buf sdesc;
    buf_init(&sdesc, core->a);
    struct buf id;
    buf_init(&id, core->a);
    struct buf text;
    buf_init(&text, core->a);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_session *s = sessions[i];
        buf_clear(&sdesc);
        buf_format(&sdesc, "%zu windows%s", sessions_map_count(&s->tabs), s->attached != 0 ? " (attached)" : "");
        if (r->sessions_collapsed) {
            buf_clear(&id);
            buf_clear(&text);
            buf_format(&id, "$%" PRIu32, s->id);
            sessions_palette_template(tmpl, buf_str(&id), &text);
            sessions_palette_add(p, depth + 1, buf_str(&s->name), buf_str(&sdesc), nullptr,
                                 sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEXT, buf_str(&text)));
        } else {
            sessions_palette_add(p, depth + 1, buf_str(&s->name), buf_str(&sdesc), nullptr, palette_pick_nothing());
            palette_add_tabs(core, p, depth + 2, tmpl, false, s->id);
        }
    }
    buf_drop(&sdesc);
    buf_drop(&id);
    buf_drop(&text);
    if (sessions != nullptr) {
        ALLOC_DROP(core->a, sessions, all);
    }
}

// A folder of the paste buffers, newest first, or the row saying there are none.
static void palette_buffer_choose(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name,
                                  str desc, const struct lang_buffer_choose *r) {
    size_t count = 0;
    const struct sessions_paste_buffer **pbs = sessions_paste_walk(core->buffers, &count);
    if (count == 0) {
        palette_nothing(p, depth, name, desc);
        return;
    }
    // Newest first, as choose-buffer lists them.
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_nothing());
    struct buf sample;
    buf_init(&sample, core->a);
    struct buf text;
    buf_init(&text, core->a);
    for (size_t i = 0; i < count; i++) {
        const struct sessions_paste_buffer *pb = pbs[i];
        buf_clear(&sample);
        sessions_paste_sample(pb, &sample);
        struct sessions_palette_pick pick;
        if (r->has_template) {
            buf_clear(&text);
            sessions_palette_template(r->template, buf_str(&pb->name), &text);
            pick = sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEXT, buf_str(&text));
        } else {
            struct lang_buffer_paste *bp = lang_new(p->a, &lang_buffer_paste_desc);
            bp->bracketed = true;
            bp->has_buffer = true;
            bp->buffer = lang_str_copy(p->a, buf_str(&pb->name));
            struct lang_request *request = lang_new(p->a, &lang_request_desc);
            lang_request_set_buffer_paste(request, bp);
            pick = (struct sessions_palette_pick){.kind = SESSIONS_PALETTE_PICK_ACTION,
                                                  .action = sessions_action_request(request)};
        }
        sessions_palette_add(p, depth + 1, buf_str(&pb->name), buf_str(&sample), nullptr, pick);
    }
    buf_drop(&sample);
    buf_drop(&text);
    ALLOC_DROP(core->buffers->a, pbs, count);
}

// A folder of what a menu or chooser offers, or a row saying there is nothing; false if the
// request opens no menu or chooser.
static bool palette_menu(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                         const struct lang_request *request) {
    const struct lang_session_reorder *ro = lang_request_get_session_reorder(request);
    if (ro != nullptr && !ro->has_place && ro->target == nullptr && !ro->after && !ro->before) {
        // With no place, reorder offers the places in a menu.
        struct lang_menu_open *m = sessions_session_reorder_menu(core->a, ro->source);
        palette_menu_open(core, p, depth, name, desc, m);
        lang_free(core->a, &lang_menu_open_desc, m);
        return true;
    }
    const struct lang_menu_open *m = lang_request_get_menu_open(request);
    if (m != nullptr) {
        palette_menu_open(core, p, depth, name, desc, m);
        return true;
    }
    const struct lang_buffer_choose *bc = lang_request_get_buffer_choose(request);
    if (bc != nullptr) {
        palette_buffer_choose(core, p, depth, name, desc, bc);
        return true;
    }
    const struct lang_session_choose *sc = lang_request_get_session_choose(request);
    if (sc != nullptr) {
        palette_session_choose(core, p, depth, name, desc, sc);
        return true;
    }
    return false;
}

// Whether a template takes %2 to %9: several prompts' answers.
static bool palette_several_answers(str tmpl) {
    for (size_t k = 0; k + 1 < tmpl.len; k++) {
        if (tmpl.ptr[k] == '%' && tmpl.ptr[k + 1] >= '2' && tmpl.ptr[k + 1] <= '9') {
            return true;
        }
    }
    return false;
}

// A row for a command prompt that only asks for one line of text, with its hint and template;
// false for one that can't be asked in the picker (a key to press, several prompts, or, unless its
// formats were already expanded, a template that is itself a format). A prompt for a tab is a
// folder of the tabs.
static bool palette_prompt(const struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name,
                           str desc, const struct lang_request *request, bool expanded) {
    const struct lang_command_prompt *r = lang_request_get_command_prompt(request);
    if (r == nullptr || r->key_name || r->one_key || (r->template_is_format && !expanded) || !r->has_template) {
        return false;
    }
    str tmpl = r->template;
    if ((r->has_prompts && str_find(r->prompts, STR(",")) != r->prompts.len) || palette_several_answers(tmpl)) {
        return false;
    }
    if (r->has_prompt_type && str_eq(r->prompt_type, STR("window-target"))) {
        sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_nothing());
        if (p->target.has_session) {
            palette_add_tabs(core, p, depth + 1, tmpl, true, p->target.session);
        }
        return true;
    }
    struct buf hint;
    buf_init(&hint, p->a);
    if (r->has_prompts) {
        size_t end = r->prompts.len;
        while (end != 0 && (r->prompts.ptr[end - 1] == ':' || r->prompts.ptr[end - 1] == ' ')) {
            end--;
        }
        buf_put(&hint, str_slice(r->prompts, 0, end));
    } else {
        str words[3];
        size_t n = 0;
        str word;
        for (size_t at = 0; n < 3 && palette_next_word(tmpl, " ", &at, &word);) {
            words[n++] = word;
        }
        const struct lang_command *command;
        size_t used;
        char flag;
        struct error err;
        if (n == 0 || lang_words_find(words, n, &command, &used, &flag, &err) != status_ok ||
            !sessions_palette_required(str_from(command->usage), &hint)) {
            buf_clear(&hint);
            buf_put(&hint, STR("text"));
        }
    }
    if (r->has_inputs) {
        buf_put(&hint, STR(" (now "));
        palette_expand(core, p, r->inputs, &hint);
        buf_put_byte(&hint, ')');
    }
    str h = buf_str(&hint);
    sessions_palette_add(p, depth, name, desc, &h,
                         sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEMPLATE, tmpl));
    buf_drop(&hint);
    return true;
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

// A row for an action: one that asks for text, a folder of what a menu or chooser offers, or one
// that runs. expanded is set when its formats were already expanded, as a menu item's are.
static void palette_node(struct sessions_core *core, struct sessions_palette *p, uint32_t depth, str name, str desc,
                         const struct sessions_action *action, bool expanded) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
        if (palette_prompt(core, p, depth, name, desc, action->request, expanded) ||
            palette_menu(core, p, depth, name, desc, action->request)) {
            return;
        }
        break;
    case SESSIONS_ACTION_HANDLER:
        if (palette_handler_menu(core, p, depth, name, desc, action->handler)) {
            return;
        }
        break;
    case SESSIONS_ACTION_SEQUENCE:
        break;
    }
    sessions_palette_add(p, depth, name, desc, nullptr, palette_pick_action(p->a, action));
}

// The manual's description of a command, by its old name; nullptr for none.
static const struct sessions_palette_description *palette_description_of(const struct sessions_palette *p,
                                                                         const struct sessions_command_entry *e) {
    if (e->old_name == nullptr) {
        return nullptr;
    }
    str name = str_from(e->old_name);
    for (size_t i = 0; i < p->descriptions.len; i++) {
        if (str_eq(buf_str(&p->descriptions.items[i].name), name)) {
            return &p->descriptions.items[i];
        }
    }
    return nullptr;
}

// A command's tags: the words of its name and old name, and its manual section's tags.
static void palette_entry_tags(const struct sessions_palette *p, struct buf *tags,
                               const struct sessions_command_entry *e) {
    struct buf name;
    buf_init(&name, p->a);
    buf_format(&name, "%s %s", e->noun, e->verb);
    sessions_palette_add_tags(tags, buf_str(&name), " -");
    buf_drop(&name);
    if (e->old_name != nullptr) {
        sessions_palette_add_tags(tags, str_from(e->old_name), "-");
    }
    const struct sessions_palette_description *d = palette_description_of(p, e);
    if (d != nullptr) {
        sessions_palette_add_tags(tags, buf_str(&d->tags), " ");
    }
}

// The registry's entry for a request.
static const struct sessions_command_entry *palette_entry_of(const struct sessions_core *core,
                                                             const struct lang_request *r) {
    const char *name = lang_command_name(r);
    if (name == nullptr) {
        return nullptr;
    }
    str all = str_from(name);
    size_t space = str_find(all, STR(" "));
    str noun = str_slice(all, 0, space);
    str verb = space == all.len ? STR("") : str_slice(all, space + 1, all.len - space - 1);
    return sessions_registry_find(core->registry, noun, verb);
}

// The tags of the commands an action runs (palette_set_tags).
static void palette_set_tags(const struct sessions_core *core, struct sessions_palette *p,
                             const struct sessions_action *action) {
    buf_clear(&p->tags);
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST: {
        const struct sessions_command_entry *e = palette_entry_of(core, action->request);
        if (e != nullptr) {
            palette_entry_tags(p, &p->tags, e);
        }
        break;
    }
    case SESSIONS_ACTION_HANDLER: {
        const struct sessions_handler *h = sessions_registry_find_handler(core->registry, str_from(action->handler));
        if (h != nullptr && h->tags != nullptr) {
            sessions_palette_add_tags(&p->tags, str_from(h->tags), " ,");
        }
        break;
    }
    case SESSIONS_ACTION_SEQUENCE: {
        struct buf tags;
        buf_init(&tags, p->a);
        for (size_t i = 0; i < action->sequence.len; i++) {
            palette_set_tags(core, p, &action->sequence.items[i]);
            sessions_palette_add_tags(&tags, buf_str(&p->tags), " ");
        }
        buf_clear(&p->tags);
        buf_put(&p->tags, buf_str(&tags));
        buf_drop(&tags);
        break;
    }
    }
}

// A command that takes nothing: it runs (a folder if it opens a menu or chooser).
static void palette_add_bare(struct sessions_core *core, struct sessions_palette *p, str name, str desc) {
    struct lang_request *r = lang_new(p->a, &lang_request_desc);
    struct error err;
    if (lang_words_parse_text(p->a, name, r, &err) == status_ok && r->request_case != lang_request_request_none) {
        struct sessions_action act = sessions_action_request(r);
        palette_node(core, p, 0, name, desc, &act, false);
        sessions_action_drop(p->a, &act);
        return;
    }
    lang_free(p->a, &lang_request_desc, r);
    sessions_palette_add(p, 0, name, desc, nullptr, sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEXT, name));
}

// A command whose one required argument is a choice: a folder of the choices.
static void palette_add_choices(struct sessions_palette *p, str name, str desc, str choices) {
    sessions_palette_add(p, 0, name, desc, nullptr, palette_pick_nothing());
    struct buf text;
    buf_init(&text, p->a);
    size_t start = 0;
    for (size_t k = 0; k <= choices.len; k++) {
        if (k < choices.len && choices.ptr[k] != '|') {
            continue;
        }
        str choice = str_slice(choices, start, k - start);
        buf_clear(&text);
        buf_format(&text, "%.*s %.*s", (int)name.len, name.ptr, (int)choice.len, choice.ptr);
        sessions_palette_add(p, 1, choice, STR(""), nullptr,
                             sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEXT, buf_str(&text)));
        start = k + 1;
    }
    buf_drop(&text);
}

// Every command: one that takes nothing runs, one whose one argument is a choice is a folder of
// the choices, and the rest ask for their arguments.
static void palette_add_commands(struct sessions_core *core, struct sessions_palette *p) {
    struct buf name;
    buf_init(&name, p->a);
    struct buf req;
    buf_init(&req, p->a);
    struct buf text;
    buf_init(&text, p->a);
    for (size_t i = 0; i < core->registry->commands.len; i++) {
        const struct sessions_command_entry *e = core->registry->commands.items[i];
        buf_clear(&name);
        buf_format(&name, "%s %s", e->noun, e->verb);
        str nm = buf_str(&name);
        buf_clear(&p->tags);
        palette_entry_tags(p, &p->tags, e);
        const struct sessions_palette_description *d = palette_description_of(p, e);
        str desc = d != nullptr ? buf_str(&d->text) : str_from(e->usage);
        if (!sessions_palette_required(str_from(e->usage), &req)) {
            palette_add_bare(core, p, nm, desc);
            continue;
        }
        str rq = buf_str(&req);
        bool spaced = str_find(rq, STR(" ")) != rq.len;
        // A single required argument with fixed alternatives is a choice.
        if (str_find(rq, STR("|")) != rq.len && !spaced) {
            palette_add_choices(p, nm, desc, rq);
            continue;
        }
        // One argument is quoted, so a name with spaces stays one; several are words.
        buf_clear(&text);
        if (spaced) {
            buf_format(&text, "%.*s %%%%", (int)nm.len, nm.ptr);
        } else {
            buf_format(&text, "%.*s \"%%%%%%\"", (int)nm.len, nm.ptr);
        }
        sessions_palette_add(p, 0, nm, desc, &rq,
                             sessions_palette_pick_text(p->a, SESSIONS_PALETTE_PICK_TEMPLATE, buf_str(&text)));
    }
    buf_drop(&name);
    buf_drop(&req);
    buf_drop(&text);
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
        palette_node(core, p, 0, str_from(h->name), palette_or_empty(h->note), &act, false);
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
        lang_action_set_request(&la, action->request);
        break;
    case SESSIONS_ACTION_HANDLER:
        lang_action_set_handler(&la, str_from(action->handler));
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

// The bindings in the prefix and root tables. No key reaches the prefix table, so its bindings are
// named by what they do, not by their key.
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
        for (size_t k = 0; k < sessions_map_count(&t->bindings); k++) {
            const struct sessions_binding *bd = sessions_map_at(&t->bindings, k);
            palette_set_tags(core, p, &bd->action);
            buf_clear(&command);
            bool first = true;
            palette_action_text(p->a, &bd->action, &first, &command);
            buf_clear(&name);
            buf_clear(&desc);
            palette_binding_row(bd, i == 1, buf_str(&command), &name, &desc);
            palette_node(core, p, 0, buf_str(&name), buf_str(&desc), &bd->action, false);
        }
    }
    buf_drop(&command);
    buf_drop(&name);
    buf_drop(&desc);
}

// --- Running the pick ----------------------------------------------------------------------------

// Words parsed as requests run after the item; one that doesn't parse fails the item.
static void palette_run_text(struct sessions_core *core, uint64_t after, str text) {
    struct lang_request **requests = nullptr;
    size_t count = 0;
    struct error err;
    uint64_t last;
    if (sessions_parse_config_to_requests(core->a, text, &requests, &count, &err) != status_ok) {
        struct sessions_item *error = sessions_item_error_item(core, error_text(&err));
        (void)sessions_queue_insert_items_after_id(core, after, &error, 1, &last);
        return;
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    for (size_t i = 0; i < count; i++) {
        sessions_actions_push(core->a, &actions, sessions_action_request(requests[i]));
    }
    if (requests != nullptr) {
        ALLOC_DROP(core->a, requests, count);
    }
    (void)sessions_queue_insert_after_id(core, after, &actions, &last);
    sessions_actions_drop(core->a, &actions);
}

// Runs the pick, if there is one, once the popup has closed.
static void palette_closed(struct sessions_core *core, int32_t status, str out, void *data) {
    const struct sessions_palette *p = data;
    if (status != 0) {
        return;
    }
    size_t id;
    struct buf typed;
    buf_init(&typed, core->a);
    if (!sessions_palette_read_pick(out, p->count, &id, &typed)) {
        buf_drop(&typed);
        return;
    }
    const struct sessions_palette_pick *pick = &p->picks[id];
    struct buf text;
    buf_init(&text, core->a);
    switch (pick->kind) {
    case SESSIONS_PALETTE_PICK_NOTHING:
        break;
    case SESSIONS_PALETTE_PICK_ACTION: {
        struct sessions_actions actions;
        sessions_actions_init(&actions);
        struct sessions_action a;
        sessions_action_clone(core->a, &a, &pick->action);
        sessions_actions_push(core->a, &actions, a);
        uint64_t last;
        (void)sessions_queue_insert_after_id(core, p->item, &actions, &last);
        sessions_actions_drop(core->a, &actions);
        break;
    }
    case SESSIONS_PALETTE_PICK_TEXT:
        palette_run_text(core, p->item, buf_str(&pick->text));
        break;
    case SESSIONS_PALETTE_PICK_TEMPLATE:
        sessions_palette_template(buf_str(&pick->text), buf_str(&typed), &text);
        palette_run_text(core, p->item, buf_str(&text));
        break;
    }
    buf_drop(&text);
    buf_drop(&typed);
}

// A resident's popup closed: its standard output isn't carried, so there is no pick to read.
static void palette_resident_closed(struct sessions_core *core, int32_t status, void *data) {
    palette_closed(core, status, STR(""), data);
}

static void palette_free(struct allocator *a, void *data) {
    struct sessions_palette *p = data;
    sessions_palette_drop(p);
    ALLOC_DROP(a, p, 1);
}

// The palette's rows for the item's target and client.
static struct sessions_palette *palette_build(struct sessions_core *core, const struct sessions_item *item,
                                              uint32_t tc, const struct sessions_found *target) {
    struct sessions_palette *p = ALLOC(core->a, struct sessions_palette, 1);
    sessions_palette_init(p, core->a);
    p->item = item->id;
    p->tc = tc;
    p->target = *target;
    sessions_palette_descriptions_of(core->a, sessions_palette_manual(), &p->descriptions);
    palette_add_commands(core, p);
    palette_add_handlers(core, p);
    palette_add_bindings(core, p);
    return p;
}

// Opens the popup running the picker on the palette (taken): through a resident with -S, else
// through pipes. False if none opened.
static bool palette_show(struct sessions_core *core, const struct lang_palette_open *r, uint32_t tc, uint32_t s,
                         const struct sessions_popup_spec *spec, struct sessions_palette *p) {
    struct buf cwd;
    buf_init(&cwd, core->a);
    sessions_client_cwd(core, &tc, &s, &cwd);
    str cwds = buf_str(&cwd);
    struct buf rows = p->rows;
    buf_init(&p->rows, core->a);
    uint64_t id;
    bool shown;
    if (r->resident) {
        struct sessions_popup_callback cb = {.closed = palette_resident_closed, .drop = palette_free, .data = p};
        shown = sessions_popup_display_resident(core, tc, spec, r->argv.items, r->argv.len, &cwds, buf_str(&rows), &cb,
                                                &id);
    } else {
        struct sessions_palette_callback cb = {.closed = palette_closed, .drop = palette_free, .data = p};
        shown = sessions_palette_pipes(core, tc, spec, r->argv.items, r->argv.len, &cwds, buf_str(&rows), &cb, &id);
    }
    buf_drop(&rows);
    buf_drop(&cwd);
    return shown;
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
    uint32_t s = target.session;
    const struct sessions_client *cl = sessions_core_client(core, tc);
    bool overlay = cl != nullptr && cl->overlay != nullptr;
    if (overlay && (!r->replace || !sessions_popup_present(core, tc))) {
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t tty_sx = cl == nullptr ? 0 : cl->tty->sx;
    uint32_t tty_sy = cl == nullptr ? 0 : cl->tty->sy;
    uint32_t h = tty_sy / 2;
    if (r->has_height && !sessions_menu_cmd_size(item, "height", r->height, 3, tty_sy, &h)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t w = tty_sx / 2;
    if (r->has_width && !sessions_menu_cmd_size(item, "width", r->width, 3, tty_sx, &w)) {
        return SESSIONS_CMD_ERROR;
    }
    enum sessions_box_lines lines;
    if (!sessions_menu_cmd_border_lines(core, item, "popup-border-lines", r->has_border_lines, r->border_lines,
                                        &lines)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_palette *p = palette_build(core, item, tc, &target);

    // With -R, a popup already open is closed and this palette opens in its place. Whatever waited
    // for that popup waits for this one instead, so this command holds no queue of its own.
    bool has_waiting = false;
    uint64_t waiting = 0;
    if (overlay) {
        has_waiting = sessions_popup_take_item(core, tc, &waiting);
        sessions_client_clear_overlay(core, tc);
        if (has_waiting) {
            p->item = waiting;
        }
    }

    // A picker that fails (not 0, nor 130 for a cancel) leaves the popup open on what it printed
    // until a key, so the failure is seen, not a flash.
    uint64_t popup_item = p->item;
    str title = STR("");
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_CLOSEEXITCANCEL | SESSIONS_POPUP_CLOSEANYKEY,
        .lines = lines,
        .item = &popup_item,
        .px = (uint32_t)(tty_sx - w) / 2,
        .py = (uint32_t)(tty_sy - h) / 2,
        .sx = w,
        .sy = h,
        .title = &title,
        .session = &s,
    };
    if (!palette_show(core, r, tc, s, &spec, p)) {
        str first = r->argv.len == 0 ? STR("") : r->argv.items[0];
        sessions_item_errorf(item, "can't open a %" PRIu32 "x%" PRIu32 " popup running %.*s", w, h, (int)first.len,
                             first.ptr);
        if (has_waiting) {
            sessions_queue_continue(core, waiting);
        }
        return SESSIONS_CMD_ERROR;
    }
    return has_waiting ? SESSIONS_CMD_NORMAL : SESSIONS_CMD_WAIT;
}

const struct sessions_command_entry sessions_cmd_palette_open = {
    .piece = "sessions",
    .noun = "palette",
    .verb = "open",
    .old_name = "display-palette",
    .usage = "[-RS] [-b border-lines] [-c target-client] [-h height] [-t target-pane] [-w width] program "
             "[argument ...]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = palette_cmd_open,
};

// fzt-automate's C port: the palette's pipes. Piping the palette's rows to the picker and reading
// its pick back is one world program capturing another's output; the palette goes through the
// world's menu service, the resident, once fzt-automate is ported (ORD-395, ORD-157). Until then it
// opens no popup, and palette open says it can't.
bool sessions_palette_pipes(struct sessions_core *core, uint32_t client, const struct sessions_popup_spec *spec,
                            const str *argv, size_t argc, const str *cwd, str rows,
                            const struct sessions_palette_callback *cb, uint64_t *id) {
    (void)client;
    (void)spec;
    (void)argv;
    (void)argc;
    (void)cwd;
    (void)rows;
    (void)id;
    if (cb != nullptr && cb->drop != nullptr) {
        cb->drop(core->a, cb->data);
    }
    return false;
}
