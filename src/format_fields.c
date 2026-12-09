// The format variables the core has (format.c's format_cb_* and its table, listed by
// format-fields.h): each a function of the tree giving a typed value, sorted by name. The
// language's field list is the view of these a tool gets.
//
// From tmux's format.c:
// Copyright (c) 2011 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/format.h"

#include "sessions/colour.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/format_time.h"
#include "sessions/hyperlinks.h"
#include "sessions/layout.h"
#include "sessions/names.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "sessions/utf8.h"

#include "platform.h"

#include <inttypes.h>
#include <string.h>

// format_cb_history_bytes' struct sizes in tmux: grid_line, grid_cell_entry, grid_extd_entry.
#define FIELDS_LINE_BYTES 40u
#define FIELDS_CELL_BYTES 5u
#define FIELDS_EXTD_BYTES 23u

typedef void fields_get(const struct sessions_format_tree *ft, struct sessions_format_value *v);

// --- Values --------------------------------------------------------------------------------------

static void fields_none(struct sessions_format_value *v, enum sessions_format_value_kind kind) {
    v->kind = kind;
    v->has = false;
}

static void fields_text(struct sessions_format_value *v, str s) {
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = true;
    buf_put(&v->text, s);
}

static void fields_number(struct sessions_format_value *v, int64_t n) {
    v->kind = SESSIONS_FORMAT_NUMBER;
    v->has = true;
    v->number = n;
}

static void fields_flag(struct sessions_format_value *v, bool on) {
    v->kind = SESSIONS_FORMAT_FLAG;
    v->has = true;
    v->flag = on;
}

static void fields_time(struct sessions_format_value *v, int64_t seconds) {
    v->kind = SESSIONS_FORMAT_TIME;
    v->has = true;
    v->number = seconds;
}

static void fields_id(struct sessions_format_value *v, enum sessions_format_value_kind kind, bool has, uint32_t id) {
    v->kind = kind;
    v->has = has;
    v->id = id;
}

// Names a field has joined in v->text: none if there were none (the callbacks' evbuffer lists).
static void fields_list_done(struct sessions_format_value *v, bool any) {
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = any;
}

// A name added to a list in v->text, a comma before all but the first.
static void fields_list_add(struct sessions_format_value *v, str name, bool *first) {
    if (!*first) {
        buf_put_byte(&v->text, ',');
    }
    *first = false;
    buf_put(&v->text, name);
}

// --- What the tree names ---------------------------------------------------------------------------

static const struct sessions_pane *fields_pane(const struct sessions_format_tree *ft) {
    return ft->has_wp ? sessions_core_pane(ft->core, ft->wp) : nullptr;
}

static const struct sessions_tab *fields_tab(const struct sessions_format_tree *ft) {
    return ft->has_w ? sessions_core_tab(ft->core, ft->w) : nullptr;
}

static const struct sessions_session *fields_session(const struct sessions_format_tree *ft) {
    return ft->has_s ? sessions_core_session(ft->core, ft->s) : nullptr;
}

static const struct sessions_client *fields_client(const struct sessions_format_tree *ft) {
    return ft->has_c ? sessions_core_client(ft->core, ft->c) : nullptr;
}

// The tree's winlink: its session and winlink, or nullptr.
static const struct sessions_winlink *fields_winlink(const struct sessions_format_tree *ft,
                                                     const struct sessions_session **session) {
    if (!ft->has_wl) {
        return nullptr;
    }
    const struct sessions_session *s = sessions_core_session(ft->core, ft->wl_session);
    if (s == nullptr) {
        return nullptr;
    }
    *session = s;
    return sessions_session_winlink(s, ft->wl_idx);
}

// The tab the tree's winlink shows (ft->wl->window).
static const struct sessions_tab *fields_wl_tab(const struct sessions_format_tree *ft) {
    const struct sessions_session *s;
    const struct sessions_winlink *wl = fields_winlink(ft, &s);
    return wl == nullptr ? nullptr : sessions_core_tab(ft->core, wl->tab);
}

// The screen a pane shows (wp->screen): its mode's, else its own.
static const struct sessions_screen *fields_shown(const struct sessions_pane *p) {
    return p->nmodes != 0 ? sessions_mode_screen(p->modes[0]) : &p->base;
}

static void fields_base_mode(const struct sessions_format_tree *ft, uint32_t bit, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (p->base.mode & bit) != 0);
}

static void fields_shown_mode(const struct sessions_format_tree *ft, uint32_t bit, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (fields_shown(p)->mode & bit) != 0);
}

// The screen whose facts a field reads, base or shown, for a tree with a pane; nullptr when the
// pane is gone (the facts are then a blank screen's).
static const struct sessions_screen *fields_facts_screen(const struct sessions_format_tree *ft, bool shown) {
    const struct sessions_pane *p = sessions_core_pane(ft->core, ft->wp);
    if (p == nullptr) {
        return nullptr;
    }
    return shown ? fields_shown(p) : &p->base;
}

// A registered field the core lists (at_protocol_version, server_upgrade): its value for a
// context, appended to out, or false.
static bool fields_registered(const struct sessions_core *core, const struct sessions_format_context *ctx,
                              const char *name, struct buf *out) {
    if (core->registry == nullptr) {
        return false;
    }
    for (size_t i = 0; i < core->registry->formats.len; i++) {
        const struct sessions_registry_format *f = &core->registry->formats.items[i];
        if (strcmp(f->name, name) == 0) {
            return f->callback(core, ctx, out);
        }
    }
    return false;
}

// The session group a session is in (session_group_contains), or nullptr.
static const struct sessions_session_group *fields_group(const struct sessions_core *core, uint32_t s) {
    for (size_t i = 0; i < sessions_map_count(&core->objects->groups); i++) {
        const struct sessions_session_group *g = sessions_map_at(&core->objects->groups, i);
        if (sessions_id_list_contains(&g->members, s)) {
            return g;
        }
    }
    return nullptr;
}

// A session's name, "" for none.
static str fields_session_name(const struct sessions_core *core, uint32_t s) {
    const struct sessions_session *session = sessions_core_session(core, s);
    return session == nullptr ? STR("") : buf_str(&session->name);
}

// The tab a client's session shows.
static bool fields_client_tab(const struct sessions_core *core, const struct sessions_client *c, uint32_t *tab) {
    uint32_t s;
    if (!sessions_client_session(c, &s)) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, s);
    return session != nullptr && sessions_session_current_tab(session, tab);
}

// The marked pane, if one is (server_check_marked and marked_pane): its session, winlink and pane.
static bool fields_marked(const struct sessions_core *core, uint32_t *session, uint32_t *idx, uint32_t *pane) {
    if (!sessions_server_check_marked(core)) {
        return false;
    }
    return sessions_server_marked_winlink(core, session, idx) && sessions_server_marked_pane(core, pane);
}

// A client's facts, its bufs from a.
static void fields_facts_init(struct sessions_client_facts *f, struct allocator *a) {
    *f = (struct sessions_client_facts){0};
    buf_init(&f->flags, a);
    buf_init(&f->term_name, a);
    buf_init(&f->term_type, a);
    buf_init(&f->term_features, a);
    buf_init(&f->default_key_table, a);
}

static void fields_facts_drop(struct sessions_client_facts *f) {
    buf_drop(&f->flags);
    buf_drop(&f->term_name);
    buf_drop(&f->term_type);
    buf_drop(&f->term_features);
    buf_drop(&f->default_key_table);
}

// The tree's client's facts (f initialised); false with no client.
static bool fields_facts(const struct sessions_format_tree *ft, struct sessions_client_facts *f) {
    if (fields_client(ft) == nullptr) {
        return false;
    }
    sessions_client_format_facts(ft->core, ft->c, f);
    return true;
}

// Whether the tree's client's terminal has started.
static bool fields_started(const struct sessions_format_tree *ft) {
    struct sessions_client_facts f;
    fields_facts_init(&f, ft->core->a);
    bool started = fields_facts(ft, &f) && f.started;
    fields_facts_drop(&f);
    return started;
}

// A pane's command line's words as one string, quoted where needed (cmd_stringify_argv), appended
// to out; nothing with none.
static void fields_words(struct allocator *a, const struct sessions_pane *p, struct buf *out) {
    if (p->nwords == 0) {
        return;
    }
    str *argv = ALLOC(a, str, p->nwords);
    for (size_t i = 0; i < p->nwords; i++) {
        argv[i] = buf_str(&p->words[i]);
    }
    sessions_stringify_argv(argv, p->nwords, out);
    ALLOC_DROP(a, argv, p->nwords);
}

// --- Grid text (format_grid_word, format_grid_line, format_grid_hyperlink) --------------------------

// format_is_word_separator.
static bool fields_is_separator(str ws, const struct sessions_grid_cell *gc) {
    return sessions_utf8_cstrhas(ws, &gc->data) || (gc->flags & SESSIONS_GRID_FLAG_TAB) != 0 ||
           str_eq(sessions_utf8_bytes(&gc->data), STR(" "));
}

static bool fields_wrapped(const struct sessions_grid *gd, uint32_t y) {
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, y);
    return gl != nullptr && (gl->flags & SESSIONS_GRID_LINE_WRAPPED) != 0;
}

// The word at a cell (absolute row), by the global word-separators, following wrapped lines either
// way, appended to out; false for none.
static bool fields_grid_word(const struct sessions_core *core, const struct sessions_grid *gd, uint32_t x,
                             uint32_t y, struct buf *out) {
    str ws = sessions_options_get_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION},
                                         STR("word-separators"));
    struct sessions_grid_cell gc;
    bool found = false;
    for (;;) {
        sessions_grid_get_cell(gd, x, y, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0 && fields_is_separator(ws, &gc)) {
            found = true;
            break;
        }
        if (x == 0) {
            if (y == 0 || !fields_wrapped(gd, y - 1)) {
                break;
            }
            y--;
            x = sessions_grid_line_length(gd, y);
            if (x == 0) {
                break;
            }
        }
        x--;
    }
    struct sessions_utf8_list ud;
    sessions_utf8_list_init(&ud, core->a);
    for (;;) {
        if (found) {
            uint32_t end = sessions_grid_line_length(gd, y);
            if (end == 0 || x == end - 1) {
                if (y == gd->hsize + gd->sy - 1 || !fields_wrapped(gd, y)) {
                    break;
                }
                y++;
                x = 0;
            } else {
                x++;
            }
        }
        found = true;
        sessions_grid_get_cell(gd, x, y, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
            continue;
        }
        if (fields_is_separator(ws, &gc)) {
            break;
        }
        sessions_utf8_list_push(&ud, &gc.data);
    }
    bool any = ud.len != 0;
    sessions_utf8_tocstr(out, ud.items, ud.len);
    sessions_utf8_list_drop(&ud);
    return any;
}

// A line's text (absolute row), a tab as a tab, appended to out; false for none.
static bool fields_grid_line(struct allocator *a, const struct sessions_grid *gd, uint32_t y, struct buf *out) {
    struct sessions_utf8_list ud;
    sessions_utf8_list_init(&ud, a);
    uint32_t len = sessions_grid_line_length(gd, y);
    for (uint32_t x = 0; x < len; x++) {
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, x, y, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
            continue;
        }
        if ((gc.flags & SESSIONS_GRID_FLAG_TAB) != 0) {
            struct sessions_utf8_data tab = sessions_utf8_one('\t');
            sessions_utf8_list_push(&ud, &tab);
        } else {
            sessions_utf8_list_push(&ud, &gc.data);
        }
    }
    bool any = ud.len != 0;
    sessions_utf8_tocstr(out, ud.items, ud.len);
    sessions_utf8_list_drop(&ud);
    return any;
}

// The URI of the link at a cell (absolute row), the wide character's own cell if it is padding,
// appended to out; false for none.
static bool fields_grid_hyperlink(struct allocator *a, const struct sessions_grid *gd, uint32_t x, uint32_t y,
                                  const struct sessions_hyperlinks *hl, struct buf *out) {
    struct sessions_grid_cell gc;
    for (;;) {
        sessions_grid_get_cell(gd, x, y, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
            break;
        }
        if (x == 0) {
            return false;
        }
        x--;
    }
    if (gc.link == 0 || hl == nullptr) {
        return false;
    }
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, a);
    bool found = sessions_hyperlinks_get(hl, gc.link, &h);
    if (found) {
        buf_put(out, buf_str(&h.uri));
    }
    sessions_hyperlink_drop(&h);
    return found;
}

bool sessions_format_grid_text(const struct sessions_core *core, const struct sessions_grid *gd, uint32_t x,
                               uint32_t y, enum sessions_copy_text what, const struct sessions_hyperlinks *hl,
                               struct buf *out) {
    switch (what) {
    case SESSIONS_COPY_TEXT_WORD:
        return fields_grid_word(core, gd, x, y, out);
    case SESSIONS_COPY_TEXT_LINE:
        return fields_grid_line(core->a, gd, y, out);
    case SESSIONS_COPY_TEXT_HYPERLINK:
        return fields_grid_hyperlink(core->a, gd, x, y, hl, out);
    }
    return false;
}

// The word, line or link at a cell of a pane, in copy mode from its copy, else from its grid;
// appended to out, false for none.
static bool fields_text_at(const struct sessions_core *core, uint32_t wp, uint32_t x, uint32_t y,
                           enum sessions_copy_text what, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p == nullptr) {
        return false;
    }
    if (p->nmodes != 0) {
        return sessions_copy_text_at(core, wp, x, y, what, out);
    }
    const struct sessions_grid *gd = &p->base.grid;
    return sessions_format_grid_text(core, gd, x, gd->hsize + y, what, p->base.hyperlinks, out);
}

// --- The fields --------------------------------------------------------------------------------------

static void fields_active_tab_index(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr || !s->has_current) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, s->current);
}

static void fields_alternate_on(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, p->base.saved_grid != nullptr);
}

static void fields_alternate_saved_x(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    const struct sessions_screen *s = fields_facts_screen(ft, false);
    fields_number(v, s == nullptr ? 0 : s->saved_cx);
}

static void fields_alternate_saved_y(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    const struct sessions_screen *s = fields_facts_screen(ft, false);
    fields_number(v, s == nullptr ? 0 : s->saved_cy);
}

static void fields_at_protocol_version(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    struct sessions_format_context ctx = sessions_format_tree_context(ft);
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = fields_registered(ft->core, &ctx, "at_protocol_version", &v->text);
}

static const struct sessions_paste_buffer *fields_buffer(const struct sessions_format_tree *ft) {
    return ft->has_pb ? sessions_paste_get(ft->core->buffers, buf_str(&ft->pb)) : nullptr;
}

static void fields_buffer_created(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_paste_buffer *pb = fields_buffer(ft);
    if (pb == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, (int64_t)pb->created);
}

static void fields_buffer_full(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_paste_buffer *pb = fields_buffer(ft);
    if (pb == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&pb->data));
}

static void fields_buffer_mode_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, STR("#{t/p:buffer_created}: #{buffer_sample}"));
}

static void fields_buffer_name(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_paste_buffer *pb = fields_buffer(ft);
    if (pb == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&pb->name));
}

static void fields_buffer_sample(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_paste_buffer *pb = fields_buffer(ft);
    if (pb == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    sessions_paste_sample(pb, &v->text);
}

static void fields_buffer_size(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_paste_buffer *pb = fields_buffer(ft);
    if (pb == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)pb->data.len);
}

static void fields_client_activity(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(sessions_client_sort_key(c).activity));
}

// The client's terminal's size, once it has started: which of sx, sy, xpixel, ypixel.
static void fields_client_size(const struct sessions_format_tree *ft, int which, bool started,
                               struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr || (started && !fields_started(ft))) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    uint32_t size[4];
    sessions_client_tty_size(c, &size[0], &size[1], &size[2], &size[3]);
    fields_number(v, size[which]);
}

static void fields_client_cell_height(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_size(ft, 3, true, v);
}

static void fields_client_cell_width(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_size(ft, 2, true, v);
}

static void fields_client_control_mode(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (sessions_client_flags(c) & SESSIONS_CLIENT_CONTROL) != 0);
}

static void fields_client_created(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(sessions_client_sort_key(c).created));
}

// What a client's facts give: discarded, flags, last session, termname, termtype, termfeatures,
// written, utf8, the prefix flag.
enum fields_fact : uint8_t {
    FIELDS_FACT_DISCARDED,
    FIELDS_FACT_FLAGS,
    FIELDS_FACT_LAST_SESSION,
    FIELDS_FACT_TERM_NAME,
    FIELDS_FACT_TERM_TYPE,
    FIELDS_FACT_TERM_FEATURES,
    FIELDS_FACT_WRITTEN,
    FIELDS_FACT_UTF8,
    FIELDS_FACT_PREFIX,
};

static void fields_client_fact(const struct sessions_format_tree *ft, enum fields_fact what,
                               struct sessions_format_value *v) {
    struct sessions_client_facts f;
    fields_facts_init(&f, ft->core->a);
    bool have = fields_facts(ft, &f);
    switch (what) {
    case FIELDS_FACT_DISCARDED:
        if (have) {
            fields_number(v, (int64_t)f.discarded);
        } else {
            fields_none(v, SESSIONS_FORMAT_NUMBER);
        }
        break;
    case FIELDS_FACT_WRITTEN:
        if (have) {
            fields_number(v, (int64_t)f.written);
        } else {
            fields_none(v, SESSIONS_FORMAT_NUMBER);
        }
        break;
    case FIELDS_FACT_FLAGS:
        if (have) {
            fields_text(v, buf_str(&f.flags));
        } else {
            fields_none(v, SESSIONS_FORMAT_TEXT);
        }
        break;
    case FIELDS_FACT_LAST_SESSION: {
        const struct sessions_session *s =
            have && f.has_last_session ? sessions_core_session(ft->core, f.last_session) : nullptr;
        if (s != nullptr) {
            fields_text(v, buf_str(&s->name));
        } else {
            fields_none(v, SESSIONS_FORMAT_TEXT);
        }
        break;
    }
    case FIELDS_FACT_TERM_NAME:
        if (have) {
            fields_text(v, buf_str(&f.term_name));
        } else {
            fields_none(v, SESSIONS_FORMAT_TEXT);
        }
        break;
    case FIELDS_FACT_TERM_TYPE:
        if (have) {
            fields_text(v, f.has_term_type ? buf_str(&f.term_type) : STR(""));
        } else {
            fields_none(v, SESSIONS_FORMAT_TEXT);
        }
        break;
    case FIELDS_FACT_TERM_FEATURES:
        if (have) {
            fields_text(v, buf_str(&f.term_features));
        } else {
            fields_none(v, SESSIONS_FORMAT_TEXT);
        }
        break;
    case FIELDS_FACT_UTF8:
        if (have) {
            fields_flag(v, f.utf8);
        } else {
            fields_none(v, SESSIONS_FORMAT_FLAG);
        }
        break;
    case FIELDS_FACT_PREFIX:
        if (have) {
            str table = sessions_client_key_table(fields_client(ft));
            fields_flag(v, !str_eq(table, buf_str(&f.default_key_table)));
        } else {
            fields_none(v, SESSIONS_FORMAT_FLAG);
        }
        break;
    }
    fields_facts_drop(&f);
}

static void fields_client_discarded(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_DISCARDED, v);
}

static void fields_client_flags(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_FLAGS, v);
}

static void fields_client_height(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_size(ft, 1, true, v);
}

static void fields_client_key_table(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, sessions_client_key_table(c));
}

static void fields_client_last_session(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_LAST_SESSION, v);
}

static void fields_client_mode_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, STR("#{t/p:client_activity}: session #{session_name}"));
}

static void fields_client_name(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (fields_client(ft) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    sessions_client_name(ft->core, ft->c, &v->text);
}

static void fields_client_pid(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, sessions_client_pid(c));
}

static void fields_client_prefix(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_PREFIX, v);
}

static void fields_client_readonly(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (sessions_client_flags(c) & SESSIONS_CLIENT_READONLY) != 0);
}

static void fields_client_session(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    uint32_t s;
    if (c == nullptr || !sessions_client_session(c, &s)) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, fields_session_name(ft->core, s));
}

static void fields_client_termfeatures(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_TERM_FEATURES, v);
}

static void fields_client_termname(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_TERM_NAME, v);
}

static void fields_client_termtype(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_TERM_TYPE, v);
}

static void fields_client_theme(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    switch (sessions_client_theme(c)) {
    case SESSIONS_THEME_DARK:
        fields_text(v, STR("dark"));
        break;
    case SESSIONS_THEME_LIGHT:
        fields_text(v, STR("light"));
        break;
    case SESSIONS_THEME_UNKNOWN:
        fields_none(v, SESSIONS_FORMAT_TEXT);
        break;
    }
}

static void fields_client_tty(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, sessions_client_ttyname(c));
}

static void fields_client_uid(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    uint32_t uid;
    if (fields_client(ft) == nullptr || !sessions_server_peer_uid(ft->core, ft->c, &uid)) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, uid);
}

static void fields_client_user(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    uint32_t uid;
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = fields_client(ft) != nullptr && sessions_server_peer_uid(ft->core, ft->c, &uid) &&
             platform_user_name(uid, &v->text);
}

static void fields_client_utf8(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_UTF8, v);
}

static void fields_client_width(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_size(ft, 0, false, v);
}

static void fields_client_written(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_client_fact(ft, FIELDS_FACT_WRITTEN, v);
}

static void fields_config_files(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_text(v, STR(""));
    sessions_config_files(ft->core, &v->text);
}

static void fields_cursor_blinking(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_shown_mode(ft, SESSIONS_MODE_CURSOR_BLINKING, v);
}

static void fields_cursor_character(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_screen *s = ft->has_wp ? fields_facts_screen(ft, false) : nullptr;
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    // The cell under the cursor unless it is a wide one's padding.
    struct sessions_grid_cell gc;
    sessions_grid_get_cell(&s->grid, s->cx, s->grid.hsize + s->cy, &gc);
    if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, sessions_utf8_bytes(&gc.data));
}

static void fields_cursor_colour(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    const struct sessions_screen *s = fields_facts_screen(ft, true);
    int32_t c = -1;
    if (s != nullptr) {
        c = s->ccolour != -1 ? s->ccolour : s->default_ccolour;
    }
    fields_text(v, STR(""));
    sessions_colour_tostring(&v->text, c);
}

static void fields_cursor_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_CURSOR, v);
}

static void fields_cursor_shape(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    const struct sessions_screen *s = fields_facts_screen(ft, true);
    switch (s == nullptr ? 0 : s->cstyle) {
    case 1:
        fields_text(v, STR("block"));
        break;
    case 2:
        fields_text(v, STR("underline"));
        break;
    case 3:
        fields_text(v, STR("bar"));
        break;
    default:
        fields_text(v, STR("default"));
        break;
    }
}

static void fields_cursor_very_visible(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_shown_mode(ft, SESSIONS_MODE_CURSOR_VERY_VISIBLE, v);
}

static void fields_cursor_x(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.cx);
}

static void fields_cursor_y(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.cy);
}

// A grid's lines, cells and extended cells (format_cb_history_bytes' counts).
static void fields_history_counts(const struct sessions_screen *s, uint64_t *lines, uint64_t *cells,
                                  uint64_t *extended) {
    *lines = 0;
    *cells = 0;
    *extended = 0;
    if (s == nullptr) {
        return;
    }
    const struct sessions_grid *gd = &s->grid;
    uint32_t n = gd->hsize + gd->sy;
    *lines = n;
    for (uint32_t i = 0; i < n; i++) {
        const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, i);
        if (gl != nullptr) {
            *cells += gl->cellsize;
            *extended += gl->extdsize;
        }
    }
}

static void fields_history_all_bytes(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    const struct sessions_screen *s = fields_facts_screen(ft, false);
    fields_text(v, STR(""));
    if (s == nullptr) {
        return;
    }
    uint64_t lines;
    uint64_t cells;
    uint64_t extended;
    fields_history_counts(s, &lines, &cells, &extended);
    buf_format(&v->text, "%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64, lines,
               lines * FIELDS_LINE_BYTES, cells, cells * FIELDS_CELL_BYTES, extended, extended * FIELDS_EXTD_BYTES);
}

static void fields_history_bytes(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    uint64_t lines;
    uint64_t cells;
    uint64_t extended;
    fields_history_counts(fields_facts_screen(ft, false), &lines, &cells, &extended);
    fields_number(v,
                  (int64_t)(cells * FIELDS_CELL_BYTES + extended * FIELDS_EXTD_BYTES + lines * FIELDS_LINE_BYTES));
}

static void fields_history_limit(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.grid.hlimit);
}

static void fields_history_size(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.grid.hsize);
}

static void fields_host(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, STR(""));
    platform_hostname(&v->text);
}

static void fields_host_short(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, STR(""));
    platform_hostname(&v->text);
    str h = buf_str(&v->text);
    v->text.len = str_find(h, STR("."));
}

static void fields_insert_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_INSERT, v);
}

static void fields_keypad_cursor_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_KCURSOR, v);
}

static void fields_keypad_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_KKEYPAD, v);
}

static void fields_last_tab_index(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    size_t n = s == nullptr ? 0 : sessions_map_count(&s->tabs);
    if (n == 0) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    const struct sessions_winlink *wl = sessions_map_at(&s->tabs, n - 1);
    fields_number(v, wl->idx);
}

static void fields_loop_last_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_flag(v, (ft->flags & SESSIONS_FORMAT_TREE_LAST) != 0);
}

static void fields_mouse_all_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_MOUSE_ALL, v);
}

static void fields_mouse_any_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_ALL_MOUSE_MODES, v);
}

static void fields_mouse_button_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_MOUSE_BUTTON, v);
}

// The pane a tree's mouse event is over and, if it is in it, the cell (cmd_mouse_pane,
// cmd_mouse_at); false for none.
static bool fields_mouse_cell(const struct sessions_format_tree *ft, uint32_t *wp, bool *has_xy, uint32_t *x,
                              uint32_t *y) {
    if (!ft->m.valid) {
        return false;
    }
    uint32_t s;
    uint32_t idx;
    if (!sessions_mouse_pane(ft->core, &ft->m.event, &s, &idx, wp)) {
        return false;
    }
    *has_xy = sessions_mouse_at(ft->core, *wp, &ft->m.event, false, x, y);
    return true;
}

static void fields_mouse_text(const struct sessions_format_tree *ft, enum sessions_copy_text what,
                              struct sessions_format_value *v) {
    uint32_t wp;
    bool has_xy = false;
    uint32_t x;
    uint32_t y;
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = fields_mouse_cell(ft, &wp, &has_xy, &x, &y) && has_xy && fields_text_at(ft->core, wp, x, y, what, &v->text);
}

static void fields_mouse_hyperlink(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_mouse_text(ft, SESSIONS_COPY_TEXT_HYPERLINK, v);
}

static void fields_mouse_line(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_mouse_text(ft, SESSIONS_COPY_TEXT_LINE, v);
}

static void fields_mouse_pane(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    uint32_t wp = 0;
    bool has_xy;
    uint32_t x;
    uint32_t y;
    bool has = fields_mouse_cell(ft, &wp, &has_xy, &x, &y);
    fields_id(v, SESSIONS_FORMAT_PANE, has, wp);
}

static void fields_mouse_sgr_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_MOUSE_SGR, v);
}

static void fields_mouse_standard_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_MOUSE_STANDARD, v);
}

// The row of the client's status lines a mouse event is on, if it is on one.
static bool fields_mouse_status_row(const struct sessions_format_tree *ft, uint32_t *row) {
    if (!ft->m.valid || !fields_started(ft)) {
        return false;
    }
    const struct sessions_format_mouse *m = &ft->m;
    if (m->statusat == 0 && m->y < m->statuslines) {
        *row = m->y;
        return true;
    }
    if (m->statusat > 0 && m->y >= (uint32_t)m->statusat) {
        *row = m->y - (uint32_t)m->statusat;
        return true;
    }
    return false;
}

static void fields_mouse_status_line(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    uint32_t row;
    if (!fields_mouse_status_row(ft, &row)) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, row);
}

static void fields_mouse_status_range(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    uint32_t row;
    struct sessions_style_range sr;
    if (!fields_mouse_status_row(ft, &row) || !ft->has_c ||
        !sessions_status_get_range(ft->core, ft->c, ft->m.x, row, &sr)) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    switch (sr.type) {
    case SESSIONS_STYLE_RANGE_NONE:
        fields_none(v, SESSIONS_FORMAT_TEXT);
        break;
    case SESSIONS_STYLE_RANGE_LEFT:
        fields_text(v, STR("left"));
        break;
    case SESSIONS_STYLE_RANGE_RIGHT:
        fields_text(v, STR("right"));
        break;
    case SESSIONS_STYLE_RANGE_PANE:
        fields_text(v, STR("pane"));
        break;
    case SESSIONS_STYLE_RANGE_WINDOW:
        fields_text(v, STR("window"));
        break;
    case SESSIONS_STYLE_RANGE_SESSION:
        fields_text(v, STR("session"));
        break;
    case SESSIONS_STYLE_RANGE_USER:
        fields_text(v, (str){sr.string, sr.string_len});
        break;
    }
}

static void fields_mouse_utf8_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_MOUSE_UTF8, v);
}

static void fields_mouse_word(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_mouse_text(ft, SESSIONS_COPY_TEXT_WORD, v);
}

// mouse_x and mouse_y: in the pane, else on a status line.
static void fields_mouse_xy(const struct sessions_format_tree *ft, bool want_y, struct sessions_format_value *v) {
    if (!ft->m.valid) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    uint32_t wp;
    bool has_xy = false;
    uint32_t x;
    uint32_t y;
    if (fields_mouse_cell(ft, &wp, &has_xy, &x, &y) && has_xy) {
        fields_number(v, want_y ? y : x);
        return;
    }
    if (fields_started(ft)) {
        const struct sessions_format_mouse *m = &ft->m;
        if (m->statusat == 0 && m->y < m->statuslines) {
            fields_number(v, want_y ? m->y : m->x);
            return;
        }
        if (m->statusat > 0 && m->y >= (uint32_t)m->statusat) {
            fields_number(v, want_y ? m->y - (uint32_t)m->statusat : m->x);
            return;
        }
    }
    fields_none(v, SESSIONS_FORMAT_NUMBER);
}

static void fields_mouse_x(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_mouse_xy(ft, false, v);
}

static void fields_mouse_y(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_mouse_xy(ft, true, v);
}

static void fields_next_session_id(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_id(v, SESSIONS_FORMAT_SESSION, true, ft->core->next.session);
}

static void fields_origin_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_ORIGIN, v);
}

static void fields_pane_active(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(ft->core, p->tab);
    fields_flag(v, w != nullptr && w->has_active && w->active == p->id);
}

static int64_t fields_border_status(const struct sessions_format_tree *ft, const struct sessions_tab *w) {
    return sessions_options_get_number(ft->core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = w->id},
                                       STR("pane-border-status"));
}

static void fields_pane_at_bottom(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    const struct sessions_tab *w = p == nullptr ? nullptr : sessions_core_tab(ft->core, p->tab);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    if (fields_border_status(ft, w) == SESSIONS_PANE_STATUS_BOTTOM) {
        fields_flag(v, p->yoff + p->sy == w->sy - 1);
    } else {
        fields_flag(v, p->yoff + p->sy == w->sy);
    }
}

static void fields_pane_at_left(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, p->xoff == 0);
}

static void fields_pane_at_right(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(ft->core, p->tab);
    fields_flag(v, w != nullptr && p->xoff + p->sx == w->sx);
}

static void fields_pane_at_top(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    const struct sessions_tab *w = p == nullptr ? nullptr : sessions_core_tab(ft->core, p->tab);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    if (fields_border_status(ft, w) == SESSIONS_PANE_STATUS_TOP) {
        fields_flag(v, p->yoff == 1);
    } else {
        fields_flag(v, p->yoff == 0);
    }
}

// A pane's terminal's default colour as text (tty_default_colours): its background or foreground.
static void fields_pane_colour(const struct sessions_format_tree *ft, bool bg, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    struct sessions_grid_cell gc;
    sessions_tty_default_colours_now(ft->core, ft->wp, &gc);
    fields_text(v, STR(""));
    sessions_colour_tostring(&v->text, bg ? gc.bg : gc.fg);
}

static void fields_pane_bg(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_pane_colour(ft, true, v);
}

static void fields_pane_bottom(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)p->yoff + (int64_t)p->sy - 1);
}

static void fields_pane_closing(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (p->flags & SESSIONS_PANE_CLOSING) != 0);
}

static void fields_pane_current_command(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr || !p->has_shell) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    struct buf cmd;
    buf_init(&cmd, ft->core->a);
    if (p->pty == nullptr || !platform_pty_current_command(p->pty, &cmd)) {
        buf_clear(&cmd);
    }
    if (cmd.len == 0) {
        fields_words(ft->core->a, p, &cmd);
        if (cmd.len == 0) {
            buf_put(&cmd, buf_str(&p->shell));
        }
    }
    fields_text(v, STR(""));
    sessions_names_parse(buf_str(&cmd), &v->text);
    buf_drop(&cmd);
}

static void fields_pane_current_path(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    if (p->has_pid) {
        fields_text(v, STR(""));
        if (platform_process_folder(p->pid, &v->text)) {
            return;
        }
        buf_clear(&v->text);
    }
#ifdef _WIN32
    // No process folder on Windows: the folder the pane reported with OSC 7, file://HOST/D:/x
    // read as D:/x.
    str path = p->base.has_path ? buf_str(&p->base.path) : STR("");
    if (path.len != 0) {
        str rest = path;
        if (str_starts_with(path, STR("file://"))) {
            rest = str_slice(path, 7, path.len - 7);
            size_t slash = str_find(rest, STR("/"));
            if (slash != rest.len) {
                rest = str_slice(rest, slash + 1, rest.len - slash - 1);
            }
        }
        if (rest.len != 0) {
            fields_text(v, rest);
            return;
        }
    }
#endif
    fields_none(v, SESSIONS_FORMAT_TEXT);
}

static void fields_pane_dead(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, !sessions_pane_has_terminal(p) && (p->flags & SESSIONS_PANE_STATUSREADY) != 0);
}

static void fields_pane_dead_signal(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr || (p->flags & SESSIONS_PANE_STATUSREADY) == 0 || p->status.kind != platform_exit_signal) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, platform_signal_name(p->status.code));
}

static void fields_pane_dead_status(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr || (p->flags & SESSIONS_PANE_STATUSREADY) == 0 || p->status.kind != platform_exit_code) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->status.code);
}

static void fields_pane_dead_time(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr || (p->flags & SESSIONS_PANE_STATUSDRAWN) == 0 || !p->has_dead_time) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(p->dead_time));
}

static void fields_pane_fg(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_pane_colour(ft, false, v);
}

static void fields_pane_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_flag(v, ft->type == SESSIONS_FORMAT_TYPE_PANE);
}

static void fields_pane_height(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->sy);
}

static void fields_pane_id(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    fields_id(v, SESSIONS_FORMAT_PANE, p != nullptr, p == nullptr ? 0 : p->id);
}

static void fields_pane_in_mode(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)p->nmodes);
}

static void fields_pane_index(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // window_pane_index: its place among its tab's panes, from pane-base-index.
    const struct sessions_pane *p = fields_pane(ft);
    const struct sessions_tab *w = p == nullptr ? nullptr : sessions_core_tab(ft->core, p->tab);
    size_t n;
    if (w == nullptr || !sessions_id_list_position(&w->panes, p->id, &n)) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    int64_t base = sessions_options_get_number(
        ft->core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = w->id}, STR("pane-base-index"));
    fields_number(v, base + (int64_t)n);
}

static void fields_pane_input_off(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (p->flags & SESSIONS_PANE_INPUTOFF) != 0);
}

static void fields_pane_key_mode(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    uint32_t mode = fields_shown(p)->mode & SESSIONS_EXTENDED_KEY_MODES;
    if (mode == SESSIONS_MODE_KEYS_EXTENDED) {
        fields_text(v, STR("Ext 1"));
    } else if (mode == SESSIONS_MODE_KEYS_EXTENDED_2) {
        fields_text(v, STR("Ext 2"));
    } else {
        fields_text(v, STR("VT10x"));
    }
}

static void fields_pane_last(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(ft->core, p->tab);
    fields_flag(v, w != nullptr && w->last_panes.len != 0 && w->last_panes.items[0] == p->id);
}

static void fields_pane_left(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->xoff);
}

static void fields_pane_marked(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t s;
    uint32_t idx;
    uint32_t wp;
    fields_flag(v, fields_marked(ft->core, &s, &idx, &wp) && wp == p->id);
}

static void fields_pane_marked_set(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (fields_pane(ft) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t s;
    uint32_t idx;
    uint32_t wp;
    fields_flag(v, fields_marked(ft->core, &s, &idx, &wp));
}

static void fields_pane_mode(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr || p->nmodes == 0) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, sessions_mode_name(p->modes[0]));
}

static void fields_pane_path(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, p->base.has_path ? buf_str(&p->base.path) : STR(""));
}

static void fields_pane_pid(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // A pane with no process printed tmux's -1.
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->has_pid ? (int64_t)p->pid : -1);
}

static void fields_pane_pipe(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, p->has_pipe);
}

static void fields_pane_right(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)p->xoff + (int64_t)p->sx - 1);
}

static void fields_pane_search_string(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, p->has_searchstr ? buf_str(&p->searchstr) : STR(""));
}

static void fields_pane_start_command(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    fields_words(ft->core->a, p, &v->text);
}

static void fields_pane_start_path(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, p->has_cwd ? buf_str(&p->cwd) : STR(""));
}

static void fields_pane_synchronized(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, sessions_options_get_number(ft->core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = p->id},
                                               STR("synchronize-panes")) != 0);
}

static void fields_pane_tabs(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (!ft->has_wp) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    // format_cb_pane_tabs: the stops within the grid's width.
    const struct sessions_screen *s = fields_facts_screen(ft, false);
    bool first = true;
    if (s != nullptr) {
        for (uint32_t i = 0; i < s->grid.sx; i++) {
            if (i < s->ntabs && s->tabs[i]) {
                if (!first) {
                    buf_put_byte(&v->text, ',');
                }
                first = false;
                buf_format(&v->text, "%" PRIu32, i);
            }
        }
    }
    fields_list_done(v, !first);
}

static void fields_pane_title(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&p->base.title));
}

static void fields_pane_top(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->yoff);
}

static void fields_pane_tty(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&p->tty));
}

static void fields_pane_unseen_changes(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (p->flags & SESSIONS_PANE_UNSEENCHANGES) != 0);
}

static void fields_pane_width(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->sx);
}

static void fields_pid(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_number(v, platform_process_id());
}

static void fields_scroll_region_lower(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.rlower);
}

static void fields_scroll_region_upper(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_pane *p = fields_pane(ft);
    if (p == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, p->base.rupper);
}

static void fields_server_restore(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_text(v, STR(""));
    sessions_restore_set_status(ft->core, &v->text);
}

static void fields_server_sessions(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_number(v, (int64_t)sessions_map_count(&ft->core->sessions));
}

static void fields_server_upgrade(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // The move registers it; the place is no object's.
    struct sessions_format_context ctx = {0};
    fields_text(v, STR(""));
    if (!fields_registered(ft->core, &ctx, "server_upgrade", &v->text)) {
        buf_clear(&v->text);
    }
}

static void fields_session_active(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_client *c = fields_client(ft);
    if (!ft->has_s || c == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t s;
    fields_flag(v, sessions_client_session(c, &s) && s == ft->s);
}

static void fields_session_activity(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(s->activity));
}

// session_activity_flag and session_silence_flag read the tree's winlink, and session_bell_flag
// the session's first, once the session has any (as format.c does).
static void fields_session_wl_flag(const struct sessions_format_tree *ft, uint32_t bit, bool first,
                                   struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr || sessions_map_count(&s->tabs) == 0) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t flags = 0;
    if (first) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, 0);
        flags = wl->flags;
    } else {
        const struct sessions_session *ws;
        const struct sessions_winlink *wl = fields_winlink(ft, &ws);
        flags = wl == nullptr ? 0 : wl->flags;
    }
    fields_flag(v, (flags & bit) != 0);
}

static void fields_session_activity_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_session_wl_flag(ft, SESSIONS_WINLINK_ACTIVITY, false, v);
}

static void fields_session_alert(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    static const uint32_t bits[3] = {SESSIONS_WINLINK_ACTIVITY, SESSIONS_WINLINK_BELL, SESSIONS_WINLINK_SILENCE};
    static const char marks[3] = {'#', '!', '~'};
    uint32_t alerted = 0;
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        if ((wl->flags & SESSIONS_WINLINK_ALERTFLAGS) == 0) {
            continue;
        }
        for (size_t j = 0; j < 3; j++) {
            if ((alerted & bits[j]) == 0 && (wl->flags & bits[j]) != 0) {
                buf_put_byte(&v->text, marks[j]);
                alerted |= bits[j];
            }
        }
    }
}

static void fields_session_alerts(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        if ((wl->flags & SESSIONS_WINLINK_ALERTFLAGS) == 0) {
            continue;
        }
        if (v->text.len != 0) {
            buf_put_byte(&v->text, ',');
        }
        buf_format(&v->text, "%" PRIu32, wl->idx);
        if ((wl->flags & SESSIONS_WINLINK_ACTIVITY) != 0) {
            buf_put_byte(&v->text, '#');
        }
        if ((wl->flags & SESSIONS_WINLINK_BELL) != 0) {
            buf_put_byte(&v->text, '!');
        }
        if ((wl->flags & SESSIONS_WINLINK_SILENCE) != 0) {
            buf_put_byte(&v->text, '~');
        }
    }
}

static void fields_session_attached(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, s->attached);
}

// The names of the clients on a session (any: members nullptr) or on any session of a group,
// joined by commas into v.
static void fields_clients_on(const struct sessions_format_tree *ft, uint32_t session,
                              const struct sessions_id_list *members, struct sessions_format_value *v) {
    const struct sessions_core *core = ft->core;
    struct buf name;
    buf_init(&name, core->a);
    bool first = true;
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        uint32_t s;
        if (!sessions_client_session(e->client, &s)) {
            continue;
        }
        if (members != nullptr ? !sessions_id_list_contains(members, s) : s != session) {
            continue;
        }
        buf_clear(&name);
        sessions_client_name(core, e->id, &name);
        fields_list_add(v, buf_str(&name), &first);
    }
    buf_drop(&name);
    fields_list_done(v, !first);
}

static void fields_session_attached_list(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (fields_session(ft) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_clients_on(ft, ft->s, nullptr, v);
}

static void fields_session_bell_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_session_wl_flag(ft, SESSIONS_WINLINK_BELL, true, v);
}

static void fields_session_created(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(s->created));
}

static void fields_session_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_flag(v, ft->type == SESSIONS_FORMAT_TYPE_SESSION);
}

static const struct sessions_session_group *fields_tree_group(const struct sessions_format_tree *ft) {
    return ft->has_s ? fields_group(ft->core, ft->s) : nullptr;
}

static void fields_session_group(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, g->name);
}

// How many clients are attached across a group (session_group_attached_count).
static uint32_t fields_group_attached(const struct sessions_core *core, const struct sessions_session_group *g) {
    uint32_t n = 0;
    for (size_t i = 0; i < g->members.len; i++) {
        const struct sessions_session *s = sessions_core_session(core, g->members.items[i]);
        if (s != nullptr) {
            n += s->attached;
        }
    }
    return n;
}

static void fields_session_group_attached(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, fields_group_attached(ft->core, g));
}

static void fields_session_group_attached_list(const struct sessions_format_tree *ft,
                                               struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_clients_on(ft, 0, &g->members, v);
}

static void fields_session_group_list(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    bool first = true;
    for (size_t i = 0; i < g->members.len; i++) {
        fields_list_add(v, fields_session_name(ft->core, g->members.items[i]), &first);
    }
    fields_list_done(v, !first);
}

static void fields_session_group_many_attached(const struct sessions_format_tree *ft,
                                               struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, fields_group_attached(ft->core, g) > 1);
}

static void fields_session_group_size(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session_group *g = fields_tree_group(ft);
    if (g == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)g->members.len);
}

static void fields_session_grouped(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    if (fields_session(ft) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, fields_tree_group(ft) != nullptr);
}

static void fields_session_hidden(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, sessions_session_hidden(s));
}

static void fields_session_id(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    fields_id(v, SESSIONS_FORMAT_SESSION, s != nullptr, s == nullptr ? 0 : s->id);
}

static void fields_session_last_attached(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(s->last_attached));
}

static void fields_session_many_attached(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, s->attached > 1);
}

static void fields_session_marked(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t ms;
    uint32_t idx;
    uint32_t wp;
    fields_flag(v, fields_marked(ft->core, &ms, &idx, &wp) && ms == s->id);
}

static void fields_session_name_field(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&s->name));
}

static void fields_session_path(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&s->cwd));
}

static void fields_session_silence_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_session_wl_flag(ft, SESSIONS_WINLINK_SILENCE, false, v);
}

static void fields_session_stack(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    if (s->has_current) {
        buf_format(&v->text, "%" PRIu32, s->current);
    }
    for (size_t i = 0; i < s->last.len; i++) {
        if (v->text.len != 0) {
            buf_put_byte(&v->text, ',');
        }
        buf_format(&v->text, "%" PRIu32, s->last.items[i]);
    }
}

static void fields_session_tabs(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s = fields_session(ft);
    if (s == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)sessions_map_count(&s->tabs));
}

static void fields_sixel_support(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // The world keeps sixel.
    (void)ft;
    fields_flag(v, true);
}

static void fields_socket_path(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_text(v, sessions_socket_path(ft->core));
}

static void fields_start_time(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_time(v, sessions_time_seconds(ft->core->start_time));
}

static void fields_synchronized_output_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_SYNC, v);
}

static void fields_tab_active(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, s->has_current && s->current == ft->wl_idx);
}

// The clients whose session shows a tab: their count, or their names into v's text.
static size_t fields_clients_showing(const struct sessions_format_tree *ft, uint32_t tab,
                                     struct sessions_format_value *v) {
    const struct sessions_core *core = ft->core;
    size_t n = 0;
    bool first = true;
    struct buf name;
    buf_init(&name, core->a);
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        uint32_t t;
        if (!fields_client_tab(core, e->client, &t) || t != tab) {
            continue;
        }
        n++;
        if (v != nullptr) {
            buf_clear(&name);
            sessions_client_name(core, e->id, &name);
            fields_list_add(v, buf_str(&name), &first);
        }
    }
    buf_drop(&name);
    return n;
}

static void fields_tab_active_clients(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)fields_clients_showing(ft, w->id, nullptr));
}

static void fields_tab_active_clients_list(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_list_done(v, fields_clients_showing(ft, w->id, v) != 0);
}

// The sessions of the winlinks showing a tab whose session shows it now: their count, or their
// names into v's text.
static size_t fields_active_winlinks(const struct sessions_format_tree *ft, const struct sessions_tab *w,
                                     struct sessions_format_value *v) {
    size_t n = 0;
    bool first = true;
    for (size_t i = 0; i < w->nwinlinks; i++) {
        const struct sessions_session *s = sessions_core_session(ft->core, w->winlinks[i].session);
        if (s == nullptr || !s->has_current || s->current != w->winlinks[i].idx) {
            continue;
        }
        n++;
        if (v != nullptr) {
            fields_list_add(v, buf_str(&s->name), &first);
        }
    }
    return n;
}

static void fields_tab_active_sessions(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)fields_active_winlinks(ft, w, nullptr));
}

static void fields_tab_active_sessions_list(const struct sessions_format_tree *ft,
                                            struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_list_done(v, fields_active_winlinks(ft, w, v) != 0);
}

static void fields_tab_activity(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TIME);
        return;
    }
    fields_time(v, sessions_time_seconds(w->activity));
}

static void fields_wl_flag(const struct sessions_format_tree *ft, uint32_t bit, struct sessions_format_value *v) {
    const struct sessions_session *s;
    const struct sessions_winlink *wl = fields_winlink(ft, &s);
    if (wl == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, (wl->flags & bit) != 0);
}

static void fields_tab_activity_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_wl_flag(ft, SESSIONS_WINLINK_ACTIVITY, v);
}

static void fields_tab_bell_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_wl_flag(ft, SESSIONS_WINLINK_BELL, v);
}

// The tab's offset in the tree's client when the tab is bigger than it (tty_window_offset): false
// with no client; *bigger false when it fits.
static bool fields_client_offset(const struct sessions_format_tree *ft, bool *bigger, uint32_t *ox, uint32_t *oy) {
    if (fields_client(ft) == nullptr) {
        return false;
    }
    uint32_t sx;
    uint32_t sy;
    *bigger = sessions_tty_window_offset(ft->core, ft->c, ox, oy, &sx, &sy);
    return true;
}

static void fields_tab_bigger(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    bool bigger;
    uint32_t ox;
    uint32_t oy;
    if (!fields_client_offset(ft, &bigger, &ox, &oy)) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, bigger);
}

static void fields_tab_cell_height(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, w->ypixel);
}

static void fields_tab_cell_width(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, w->xpixel);
}

static void fields_tab_closing(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, sessions_tab_closing(ft->core, w->id));
}

static void fields_tab_end_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    size_t n = sessions_map_count(&s->tabs);
    const struct sessions_winlink *last = sessions_map_at(&s->tabs, n - 1);
    fields_flag(v, last->idx == ft->wl_idx);
}

static void fields_tab_printable(const struct sessions_format_tree *ft, bool escape, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, STR(""));
    sessions_tab_printable_flags(ft->core, s->id, ft->wl_idx, escape, &v->text);
}

static void fields_tab_flags(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_tab_printable(ft, true, v);
}

static void fields_tab_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_flag(v, ft->type == SESSIONS_FORMAT_TYPE_TAB);
}

static void fields_tab_height(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, w->sy);
}

static void fields_tab_id(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    fields_id(v, SESSIONS_FORMAT_TAB, w != nullptr, w == nullptr ? 0 : w->id);
}

static void fields_tab_index(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, ft->wl_idx);
}

static void fields_tab_last_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, s->last.len != 0 && s->last.items[0] == ft->wl_idx);
}

// A layout as text (layout_dump): the saved one (the unzoomed tree while zoomed) or the visible.
static void fields_layout(const struct sessions_format_tree *ft, bool saved, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = false;
    if (w == nullptr) {
        return;
    }
    sessions_cell_id root = saved ? w->layout.saved_root : w->layout.root;
    if (root == SESSIONS_NO_CELL) {
        return;
    }
    v->has = sessions_layout_dump(ft->core, w->id, root, &v->text);
    if (!v->has) {
        buf_clear(&v->text);
    }
}

static void fields_tab_layout(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_layout(ft, true, v);
}

// How many of a session's winlinks show a tab.
static size_t fields_shows(const struct sessions_core *core, uint32_t session, uint32_t tab) {
    const struct sessions_session *s = sessions_core_session(core, session);
    size_t n = 0;
    for (size_t i = 0; s != nullptr && i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        if (wl->tab == tab) {
            n++;
        }
    }
    return n;
}

static void fields_tab_linked(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // Shown by more than one winlink, in any session.
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(&ft->core->sessions); i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&ft->core->sessions, i);
        n += fields_shows(ft->core, e->id, w->id);
    }
    fields_flag(v, n > 1);
}

static void fields_tab_linked_sessions(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // Each group counted once, by its first session, and each session in no group.
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    const struct sessions_core *core = ft->core;
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(&core->objects->groups); i++) {
        const struct sessions_session_group *g = sessions_map_at(&core->objects->groups, i);
        if (g->members.len != 0 && fields_shows(core, g->members.items[0], w->id) != 0) {
            n++;
        }
    }
    for (size_t i = 0; i < sessions_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
        if (fields_group(core, e->id) == nullptr && fields_shows(core, e->id, w->id) != 0) {
            n++;
        }
    }
    fields_number(v, (int64_t)n);
}

static void fields_tab_linked_sessions_list(const struct sessions_format_tree *ft,
                                            struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_wl_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    bool first = true;
    for (size_t i = 0; i < w->nwinlinks; i++) {
        fields_list_add(v, fields_session_name(ft->core, w->winlinks[i].session), &first);
    }
    fields_list_done(v, !first);
}

static void fields_tab_marked_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    uint32_t ms;
    uint32_t mi;
    uint32_t wp;
    fields_flag(v, fields_marked(ft->core, &ms, &mi, &wp) && ms == s->id && mi == ft->wl_idx);
}

static void fields_tab_name(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_TEXT);
        return;
    }
    fields_text(v, buf_str(&w->name));
}

static void fields_tab_offset(const struct sessions_format_tree *ft, bool want_y, struct sessions_format_value *v) {
    bool bigger = false;
    uint32_t ox = 0;
    uint32_t oy = 0;
    if (!fields_client_offset(ft, &bigger, &ox, &oy) || !bigger) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, want_y ? oy : ox);
}

static void fields_tab_offset_x(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_tab_offset(ft, false, v);
}

static void fields_tab_offset_y(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_tab_offset(ft, true, v);
}

static void fields_tab_panes(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, (int64_t)w->panes.len);
}

static void fields_tab_raw_flags(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_tab_printable(ft, false, v);
}

static void fields_tab_silence_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_wl_flag(ft, SESSIONS_WINLINK_SILENCE, v);
}

static void fields_tab_stack_index(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    size_t n;
    fields_number(v, sessions_id_list_position(&s->last, ft->wl_idx, &n) ? (int64_t)n + 1 : 0);
}

static void fields_tab_start_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_session *s;
    if (fields_winlink(ft, &s) == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    const struct sessions_winlink *first = sessions_map_at(&s->tabs, 0);
    fields_flag(v, first->idx == ft->wl_idx);
}

static void fields_tab_visible_layout(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_layout(ft, false, v);
}

static void fields_tab_width(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_NUMBER);
        return;
    }
    fields_number(v, w->sx);
}

static void fields_tab_zoomed_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    const struct sessions_tab *w = fields_tab(ft);
    if (w == nullptr) {
        fields_none(v, SESSIONS_FORMAT_FLAG);
        return;
    }
    fields_flag(v, sessions_tab_zoomed(w));
}

static void fields_tree_mode_format(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, STR("#{?pane_format,"
                       "#{?pane_marked,#[reverse],}"
                       "#{pane_current_command}#{?pane_active,*,}#{?pane_marked,M,}"
                       "#{?#{&&:#{pane_title},#{!=:#{pane_title},#{host_short}}},: \"#{pane_title}\",}"
                       ",window_format,"
                       "#{?tab_marked_flag,#[reverse],}"
                       "#{tab_name}#{tab_flags}"
                       "#{?#{&&:#{==:#{tab_panes},1},#{&&:#{pane_title},#{!=:#{pane_title},#{host_short}}}},: "
                       "\"#{pane_title}\",}"
                       ","
                       "#{session_tabs} windows"
                       "#{?session_grouped, "
                       "(group #{session_group}: "
                       "#{session_group_list}),"
                       "}"
                       "#{?session_attached, (attached),}"
                       "}"));
}

static void fields_uid(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_number(v, platform_uid());
}

static void fields_user(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    v->kind = SESSIONS_FORMAT_TEXT;
    v->has = platform_user_name(platform_uid(), &v->text);
}

static void fields_version(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    (void)ft;
    fields_text(v, sessions_version());
}

static void fields_world_file(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    // The file every role of the world runs as; on Windows with / for \, which survives a
    // command's double quotes.
    (void)ft;
    fields_text(v, STR(""));
    platform_world_file(&v->text);
#ifdef _WIN32
    for (size_t i = 0; i < v->text.len; i++) {
        if (v->text.ptr[i] == '\\') {
            v->text.ptr[i] = '/';
        }
    }
#endif
}

static void fields_wrap_flag(const struct sessions_format_tree *ft, struct sessions_format_value *v) {
    fields_base_mode(ft, SESSIONS_MODE_WRAP, v);
}

// --- The table ---------------------------------------------------------------------------------------

struct fields_entry {
    const char *name;
    fields_get *get;
};

// Every field, sorted by name as format-fields.h is.
static const struct fields_entry fields_table[] = {
    {"active_tab_index", fields_active_tab_index},
    {"alternate_on", fields_alternate_on},
    {"alternate_saved_x", fields_alternate_saved_x},
    {"alternate_saved_y", fields_alternate_saved_y},
    {"at_protocol_version", fields_at_protocol_version},
    {"buffer_created", fields_buffer_created},
    {"buffer_full", fields_buffer_full},
    {"buffer_mode_format", fields_buffer_mode_format},
    {"buffer_name", fields_buffer_name},
    {"buffer_sample", fields_buffer_sample},
    {"buffer_size", fields_buffer_size},
    {"client_activity", fields_client_activity},
    {"client_cell_height", fields_client_cell_height},
    {"client_cell_width", fields_client_cell_width},
    {"client_control_mode", fields_client_control_mode},
    {"client_created", fields_client_created},
    {"client_discarded", fields_client_discarded},
    {"client_flags", fields_client_flags},
    {"client_height", fields_client_height},
    {"client_key_table", fields_client_key_table},
    {"client_last_session", fields_client_last_session},
    {"client_mode_format", fields_client_mode_format},
    {"client_name", fields_client_name},
    {"client_pid", fields_client_pid},
    {"client_prefix", fields_client_prefix},
    {"client_readonly", fields_client_readonly},
    {"client_session", fields_client_session},
    {"client_termfeatures", fields_client_termfeatures},
    {"client_termname", fields_client_termname},
    {"client_termtype", fields_client_termtype},
    {"client_theme", fields_client_theme},
    {"client_tty", fields_client_tty},
    {"client_uid", fields_client_uid},
    {"client_user", fields_client_user},
    {"client_utf8", fields_client_utf8},
    {"client_width", fields_client_width},
    {"client_written", fields_client_written},
    {"config_files", fields_config_files},
    {"cursor_blinking", fields_cursor_blinking},
    {"cursor_character", fields_cursor_character},
    {"cursor_colour", fields_cursor_colour},
    {"cursor_flag", fields_cursor_flag},
    {"cursor_shape", fields_cursor_shape},
    {"cursor_very_visible", fields_cursor_very_visible},
    {"cursor_x", fields_cursor_x},
    {"cursor_y", fields_cursor_y},
    {"history_all_bytes", fields_history_all_bytes},
    {"history_bytes", fields_history_bytes},
    {"history_limit", fields_history_limit},
    {"history_size", fields_history_size},
    {"host", fields_host},
    {"host_short", fields_host_short},
    {"insert_flag", fields_insert_flag},
    {"keypad_cursor_flag", fields_keypad_cursor_flag},
    {"keypad_flag", fields_keypad_flag},
    {"last_tab_index", fields_last_tab_index},
    {"loop_last_flag", fields_loop_last_flag},
    {"mouse_all_flag", fields_mouse_all_flag},
    {"mouse_any_flag", fields_mouse_any_flag},
    {"mouse_button_flag", fields_mouse_button_flag},
    {"mouse_hyperlink", fields_mouse_hyperlink},
    {"mouse_line", fields_mouse_line},
    {"mouse_pane", fields_mouse_pane},
    {"mouse_sgr_flag", fields_mouse_sgr_flag},
    {"mouse_standard_flag", fields_mouse_standard_flag},
    {"mouse_status_line", fields_mouse_status_line},
    {"mouse_status_range", fields_mouse_status_range},
    {"mouse_utf8_flag", fields_mouse_utf8_flag},
    {"mouse_word", fields_mouse_word},
    {"mouse_x", fields_mouse_x},
    {"mouse_y", fields_mouse_y},
    {"next_session_id", fields_next_session_id},
    {"origin_flag", fields_origin_flag},
    {"pane_active", fields_pane_active},
    {"pane_at_bottom", fields_pane_at_bottom},
    {"pane_at_left", fields_pane_at_left},
    {"pane_at_right", fields_pane_at_right},
    {"pane_at_top", fields_pane_at_top},
    {"pane_bg", fields_pane_bg},
    {"pane_bottom", fields_pane_bottom},
    {"pane_closing", fields_pane_closing},
    {"pane_current_command", fields_pane_current_command},
    {"pane_current_path", fields_pane_current_path},
    {"pane_dead", fields_pane_dead},
    {"pane_dead_signal", fields_pane_dead_signal},
    {"pane_dead_status", fields_pane_dead_status},
    {"pane_dead_time", fields_pane_dead_time},
    {"pane_fg", fields_pane_fg},
    {"pane_format", fields_pane_format},
    {"pane_height", fields_pane_height},
    {"pane_id", fields_pane_id},
    {"pane_in_mode", fields_pane_in_mode},
    {"pane_index", fields_pane_index},
    {"pane_input_off", fields_pane_input_off},
    {"pane_key_mode", fields_pane_key_mode},
    {"pane_last", fields_pane_last},
    {"pane_left", fields_pane_left},
    {"pane_marked", fields_pane_marked},
    {"pane_marked_set", fields_pane_marked_set},
    {"pane_mode", fields_pane_mode},
    {"pane_path", fields_pane_path},
    {"pane_pid", fields_pane_pid},
    {"pane_pipe", fields_pane_pipe},
    {"pane_right", fields_pane_right},
    {"pane_search_string", fields_pane_search_string},
    {"pane_start_command", fields_pane_start_command},
    {"pane_start_path", fields_pane_start_path},
    {"pane_synchronized", fields_pane_synchronized},
    {"pane_tabs", fields_pane_tabs},
    {"pane_title", fields_pane_title},
    {"pane_top", fields_pane_top},
    {"pane_tty", fields_pane_tty},
    {"pane_unseen_changes", fields_pane_unseen_changes},
    {"pane_width", fields_pane_width},
    {"pid", fields_pid},
    {"scroll_region_lower", fields_scroll_region_lower},
    {"scroll_region_upper", fields_scroll_region_upper},
    {"server_restore", fields_server_restore},
    {"server_sessions", fields_server_sessions},
    {"server_upgrade", fields_server_upgrade},
    {"session_active", fields_session_active},
    {"session_activity", fields_session_activity},
    {"session_activity_flag", fields_session_activity_flag},
    {"session_alert", fields_session_alert},
    {"session_alerts", fields_session_alerts},
    {"session_attached", fields_session_attached},
    {"session_attached_list", fields_session_attached_list},
    {"session_bell_flag", fields_session_bell_flag},
    {"session_created", fields_session_created},
    {"session_format", fields_session_format},
    {"session_group", fields_session_group},
    {"session_group_attached", fields_session_group_attached},
    {"session_group_attached_list", fields_session_group_attached_list},
    {"session_group_list", fields_session_group_list},
    {"session_group_many_attached", fields_session_group_many_attached},
    {"session_group_size", fields_session_group_size},
    {"session_grouped", fields_session_grouped},
    {"session_hidden", fields_session_hidden},
    {"session_id", fields_session_id},
    {"session_last_attached", fields_session_last_attached},
    {"session_many_attached", fields_session_many_attached},
    {"session_marked", fields_session_marked},
    {"session_name", fields_session_name_field},
    {"session_path", fields_session_path},
    {"session_silence_flag", fields_session_silence_flag},
    {"session_stack", fields_session_stack},
    {"session_tabs", fields_session_tabs},
    {"sixel_support", fields_sixel_support},
    {"socket_path", fields_socket_path},
    {"start_time", fields_start_time},
    {"synchronized_output_flag", fields_synchronized_output_flag},
    {"tab_active", fields_tab_active},
    {"tab_active_clients", fields_tab_active_clients},
    {"tab_active_clients_list", fields_tab_active_clients_list},
    {"tab_active_sessions", fields_tab_active_sessions},
    {"tab_active_sessions_list", fields_tab_active_sessions_list},
    {"tab_activity", fields_tab_activity},
    {"tab_activity_flag", fields_tab_activity_flag},
    {"tab_bell_flag", fields_tab_bell_flag},
    {"tab_bigger", fields_tab_bigger},
    {"tab_cell_height", fields_tab_cell_height},
    {"tab_cell_width", fields_tab_cell_width},
    {"tab_closing", fields_tab_closing},
    {"tab_end_flag", fields_tab_end_flag},
    {"tab_flags", fields_tab_flags},
    {"tab_format", fields_tab_format},
    {"tab_height", fields_tab_height},
    {"tab_id", fields_tab_id},
    {"tab_index", fields_tab_index},
    {"tab_last_flag", fields_tab_last_flag},
    {"tab_layout", fields_tab_layout},
    {"tab_linked", fields_tab_linked},
    {"tab_linked_sessions", fields_tab_linked_sessions},
    {"tab_linked_sessions_list", fields_tab_linked_sessions_list},
    {"tab_marked_flag", fields_tab_marked_flag},
    {"tab_name", fields_tab_name},
    {"tab_offset_x", fields_tab_offset_x},
    {"tab_offset_y", fields_tab_offset_y},
    {"tab_panes", fields_tab_panes},
    {"tab_raw_flags", fields_tab_raw_flags},
    {"tab_silence_flag", fields_tab_silence_flag},
    {"tab_stack_index", fields_tab_stack_index},
    {"tab_start_flag", fields_tab_start_flag},
    {"tab_visible_layout", fields_tab_visible_layout},
    {"tab_width", fields_tab_width},
    {"tab_zoomed_flag", fields_tab_zoomed_flag},
    {"tree_mode_format", fields_tree_mode_format},
    {"uid", fields_uid},
    {"user", fields_user},
    {"version", fields_version},
    {"world_file", fields_world_file},
    {"wrap_flag", fields_wrap_flag},
};

#define FIELDS_COUNT (sizeof fields_table / sizeof fields_table[0])

size_t sessions_format_field_count(void) {
    return FIELDS_COUNT;
}

const char *sessions_format_field_name(size_t i) {
    return i < FIELDS_COUNT ? fields_table[i].name : nullptr;
}

bool sessions_format_field_find(str name, size_t *i) {
    size_t lo = 0;
    size_t hi = FIELDS_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = str_compare(str_from(fields_table[mid].name), name);
        if (c == 0) {
            *i = mid;
            return true;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return false;
}

void sessions_format_field_get(size_t i, const struct sessions_format_tree *ft, struct sessions_format_value *out) {
    fields_table[i].get(ft, out);
}
