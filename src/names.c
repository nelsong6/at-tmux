// A tab's automatic name: automatic-rename-format expanded against the tab and its active pane, at
// most once per NAME_INTERVAL while its active pane changes.
//
// From tmux's names.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/names.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/objects.h"
#include "sessions/server.h"

#include "platform/core.h"

bool sessions_names_time_left(bool has_last, uint64_t last, uint64_t now, uint64_t *left) {
    if (!has_last || now < last) {
        return false;
    }
    uint64_t since = now - last;
    if (since > SESSIONS_NAME_INTERVAL_MS) {
        return false;
    }
    *left = SESSIONS_NAME_INTERVAL_MS - since;
    return *left != 0;
}

void sessions_names_check(struct sessions_core *core, uint32_t tab) {
    struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr || !w->has_active) {
        return;
    }
    uint32_t active = w->active;
    if (sessions_opts_tab_number(core, tab, STR("automatic-rename")) == 0) {
        return;
    }
    struct sessions_pane *wp = sessions_core_pane(core, active);
    if (wp == nullptr || (wp->flags & SESSIONS_PANE_CHANGED) == 0) {
        sessions_log_debug("@%u active pane not changed", tab);
        return;
    }
    sessions_log_debug("@%u active pane changed", tab);

    uint64_t now = platform_timer_ms();
    uint64_t left;
    if (sessions_names_time_left(w->has_name_time, w->name_time, now, &left)) {
        sessions_log_debug("@%u name timer queued (%llu left)", tab, (unsigned long long)left * 1000);
        // Arming again moves the timer, and the C left one already pending alone: the left time
        // can only be shorter, so the end is the same.
        sessions_objects_arm(core, SESSIONS_TIMER_NAME, tab, left);
        return;
    }
    w->has_name_time = true;
    w->name_time = now;
    sessions_objects_disarm(core, SESSIONS_TIMER_NAME, tab);
    wp->flags &= ~SESSIONS_PANE_CHANGED;
    uint64_t wait;
    (void)sessions_pane_front(wp, &wait);
    if (wait != 0) {
        // Looked at again once the app in front counts.
        wp->flags |= SESSIONS_PANE_CHANGED;
        sessions_objects_arm(core, SESSIONS_TIMER_NAME, tab, wait);
    }

    // format_window_name: automatic-rename-format against the tab and its active pane.
    struct buf name;
    buf_init(&name, core->a);
    str fmt = sessions_opts_tab_string(core, tab, STR("automatic-rename-format"));
    sessions_format_expand_context(core, nullptr, nullptr, &tab, &active, fmt, &name);
    w = sessions_core_tab(core, tab);
    str old = buf_str(&w->name);
    if (!str_eq(buf_str(&name), old)) {
        sessions_log_debug("@%u new name %.*s (was %.*s)", tab, (int)name.len, name.ptr, (int)old.len, old.ptr);
        sessions_tab_set_name(core, tab, buf_str(&name));
        sessions_server_redraw_window_borders(core, tab);
        sessions_server_status_window(core, tab);
    } else {
        sessions_log_debug("@%u name not changed (still %.*s)", tab, (int)old.len, old.ptr);
    }
    buf_drop(&name);
}

void sessions_names_default(const struct sessions_core *core, uint32_t tab, struct buf *out) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    const struct sessions_pane *wp = w == nullptr || !w->has_active ? nullptr : sessions_core_pane(core, w->active);
    if (wp == nullptr) {
        return;
    }
    struct buf cmd;
    buf_init(&cmd, core->a);
    str *words = wp->nwords == 0 ? nullptr : ALLOC(core->a, str, wp->nwords);
    for (size_t i = 0; i < wp->nwords; i++) {
        words[i] = buf_str(&wp->words[i]);
    }
    sessions_stringify_argv(words, wp->nwords, &cmd);
    if (words != nullptr) {
        ALLOC_DROP(core->a, words, wp->nwords);
    }
    if (cmd.len == 0) {
        // No words: a typed run's app, else the shell.
        sessions_pane_app(core, wp, &cmd);
    }
    sessions_names_parse(buf_str(&cmd), out);
    buf_drop(&cmd);
}

static bool names_is_slash(char b) {
#ifdef _WIN32
    return b == '/' || b == '\\';
#else
    return b == '/';
#endif
}

#ifndef _WIN32
// basename(3): the last part, trailing slashes ignored; "/" for only slashes.
static str names_basename(str p) {
    size_t end = p.len;
    while (end > 1 && p.ptr[end - 1] == '/') {
        end--;
    }
    p = str_slice(p, 0, end);
    if (str_eq(p, STR("/"))) {
        return p;
    }
    for (size_t i = p.len; i > 0; i--) {
        if (p.ptr[i - 1] == '/') {
            return str_slice(p, i, p.len - i);
        }
    }
    return p;
}
#endif

// isalnum or ispunct in the C locale.
static bool names_is_graph(char c) {
    unsigned char b = (unsigned char)c;
    return b > ' ' && b < 0x7f;
}

void sessions_names_parse(str input, struct buf *out) {
    str name = input;
    if (name.len != 0 && name.ptr[0] == '"') {
        name = str_slice(name, 1, name.len - 1);
    }
    size_t q = str_find(name, STR("\""));
    if (q != name.len) {
        name = str_slice(name, 0, q);
    }
    if (str_starts_with(name, STR("exec "))) {
        name = str_slice(name, 5, name.len - 5);
    }
    while (name.len != 0 && (name.ptr[0] == ' ' || name.ptr[0] == '-')) {
        name = str_slice(name, 1, name.len - 1);
    }
    size_t sp = str_find(name, STR(" "));
    if (sp != name.len) {
        name = str_slice(name, 0, sp);
    }
    if (name.len != 0) {
        size_t end = name.len;
        while (end > 1 && !names_is_graph(name.ptr[end - 1])) {
            end--;
        }
        name = str_slice(name, 0, end);
    }

    if (name.len != 0 && names_is_slash(name.ptr[0])) {
#ifdef _WIN32
        // The last slash of either kind, when something follows it.
        for (size_t i = name.len; i > 0; i--) {
            if (names_is_slash(name.ptr[i - 1])) {
                if (i < name.len) {
                    name = str_slice(name, i, name.len - i);
                }
                break;
            }
        }
#else
        name = names_basename(name);
#endif
    }
    buf_put(out, name);
}
