// What a command is (cmd.c) and the arguments' text (arguments.c): the mouse's targets, a prompt
// template's replacement, typed sizes, and words quoted as command text.
//
// From tmux's cmd.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's arguments.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/command.h"

#include "sessions/core.h"
#include "sessions/pane.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/utf8.h"

bool sessions_mouse_at(const struct sessions_core *core, uint32_t pane, const struct sessions_mouse *m, bool last,
                       uint32_t *x, uint32_t *y) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return false;
    }
    uint32_t px = last ? m->lx + m->ox : m->x + m->ox;
    uint32_t py = last ? m->ly + m->oy : m->y + m->oy;
    if (m->has_status_at && m->status_at == 0 && py >= m->status_lines) {
        py -= m->status_lines;
    }
    if (px < wp->xoff || px >= wp->xoff + wp->sx || py < wp->yoff || py >= wp->yoff + wp->sy) {
        return false;
    }
    *x = px - wp->xoff;
    *y = py - wp->yoff;
    return true;
}

bool sessions_mouse_tab(const struct sessions_core *core, const struct sessions_mouse *m, uint32_t *session,
                        uint32_t *idx) {
    if (!m->valid || !m->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, m->session);
    if (s == nullptr) {
        return false;
    }
    if (!m->has_tab) {
        if (!s->has_current) {
            return false;
        }
        *idx = s->current;
    } else {
        if (sessions_core_tab(core, m->tab) == nullptr || !sessions_winlink_find_by_tab(s, m->tab, idx)) {
            return false;
        }
    }
    *session = s->id;
    return true;
}

bool sessions_mouse_pane(const struct sessions_core *core, const struct sessions_mouse *m, uint32_t *session,
                         uint32_t *idx, uint32_t *pane) {
    uint32_t s;
    uint32_t i;
    if (!sessions_mouse_tab(core, m, &s, &i)) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(sessions_core_session(core, s), i);
    const struct sessions_tab *tab = wl == nullptr ? nullptr : sessions_core_tab(core, wl->tab);
    if (tab == nullptr) {
        return false;
    }
    uint32_t p;
    if (!m->has_pane) {
        if (!tab->has_active) {
            return false;
        }
        p = tab->active;
    } else {
        if (sessions_core_pane(core, m->pane) == nullptr || !sessions_id_list_contains(&tab->panes, m->pane)) {
            return false;
        }
        p = m->pane;
    }
    *session = s;
    *idx = i;
    *pane = p;
    return true;
}

void sessions_template_replace(str template, str s, uint32_t idx, struct buf *out) {
    if (str_find(template, STR("%")) == template.len) {
        buf_put(out, template);
        return;
    }
    bool replaced = false;
    size_t i = 0;
    while (i < template.len) {
        char ch = template.ptr[i++];
        if (ch == '%') {
            char next = i < template.len ? template.ptr[i] : '\0';
            bool is_idx = next >= '1' && next <= '9' && (uint32_t)(next - '0') == idx;
            if (is_idx || (next == '%' && !replaced)) {
                if (!is_idx) {
                    replaced = true;
                }
                i++;
                bool quoted = i < template.len && template.ptr[i] == '%';
                if (quoted) {
                    i++;
                }
                for (size_t j = 0; j < s.len; j++) {
                    char b = s.ptr[j];
                    if (quoted && (b == '"' || b == '\\' || b == '$' || b == ';' || b == '~')) {
                        buf_put_byte(out, '\\');
                    }
                    buf_put_byte(out, b);
                }
                continue;
            }
        }
        buf_put_byte(out, ch);
    }
}

// Within min and max, in strtonum's words.
STATUS static enum status size_in_range(int64_t n, int64_t min, int64_t max, int64_t *out, struct error *err) {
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

enum status sessions_size_cells(const struct lang_size *size, int64_t min, int64_t max, int64_t total, int64_t *out,
                                struct error *err) {
    enum lang_size_size_case kind = size == nullptr ? lang_size_size_none : size->size_case;
    switch (kind) {
    case lang_size_size_none:
        error_set(err, "empty");
        return status_failed;
    case lang_size_is_percent: {
        uint32_t percent = *lang_size_get_percent(size);
        if (percent > 100) {
            error_set(err, "too large");
            return status_failed;
        }
        return size_in_range(total * (int64_t)percent / 100, min, max, out, err);
    }
    case lang_size_is_cells:
        return size_in_range((int64_t)*lang_size_get_cells(size), min, max, out, err);
    }
    error_set(err, "empty");
    return status_failed;
}

// Whether s holds any of the bytes in set.
static bool holds_any(str s, const char *set) {
    for (size_t i = 0; i < s.len; i++) {
        for (size_t c = 0; set[c] != '\0'; c++) {
            if (s.ptr[i] == set[c]) {
                return true;
            }
        }
    }
    return false;
}

void sessions_args_escape(str s, struct buf *out) {
    if (s.len == 0) {
        buf_put(out, STR("''"));
        return;
    }
    char quotes = '\0';
    if (holds_any(s, " #';${}%")) {
        quotes = '"';
    } else if (holds_any(s, " \"")) {
        quotes = '\'';
    }
    if (s.ptr[0] != ' ' && s.len == 1 && (quotes != '\0' || s.ptr[0] == '~')) {
        buf_put_byte(out, '\\');
        buf_put_byte(out, s.ptr[0]);
        return;
    }
    int flags = SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE | SESSIONS_VIS_TAB | SESSIONS_VIS_NL;
    if (quotes == '"') {
        flags |= SESSIONS_VIS_DQ;
    }
    struct buf escaped;
    buf_init(&escaped, out->a);
    sessions_utf8_strvis(&escaped, s, flags);
    bool tilde = escaped.len != 0 && escaped.ptr[0] == '~';
    if (quotes != '\0') {
        buf_put_byte(out, quotes);
    }
    if (tilde && quotes != '\'') {
        buf_put_byte(out, '\\');
    }
    buf_put(out, buf_str(&escaped));
    if (quotes != '\0') {
        buf_put_byte(out, quotes);
    }
    buf_drop(&escaped);
}

void sessions_stringify_argv(const str *argv, size_t argc, struct buf *out) {
    for (size_t i = 0; i < argc; i++) {
        if (i != 0) {
            buf_put_byte(out, ' ');
        }
        sessions_args_escape(argv[i], out);
    }
}
