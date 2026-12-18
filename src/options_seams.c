// Every call options make into another area, in one place: the C called these directly
// (cmd-parse.y, cmd.c, window.c, tty.c, status.c, ...). Each says whose it is.
//
// From tmux's options.c (options_push_changes):
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/options.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/objects.h"
#include "sessions/parse.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/utf8.h"

STATUS enum status sessions_options_parse_commands(struct allocator *a, str text, struct sessions_actions *out,
                                                   struct error *err) {
    if (text.len == 0) {
        return status_ok;
    }
    struct lang_request **requests = nullptr;
    size_t count = 0;
    if (sessions_parse_config_to_requests(a, text, &requests, &count, err) != status_ok) {
        return status_failed;
    }
    // A command option's actions (a hook's) are functions, called directly when it fires.
    enum status st = status_ok;
    for (size_t i = 0; i < count; i++) {
        struct sessions_action action;
        if (st != status_ok) {
            lang_free(a, &lang_request_desc, requests[i]);
        } else if (sessions_action_function(a, requests[i], &action, err) != status_ok) {
            st = status_failed;
        } else {
            sessions_actions_push(a, out, action);
        }
    }
    if (count != 0) {
        ALLOC_DROP(a, requests, count);
    }
    return st;
}

void sessions_options_commands_to_text(struct buf *out, const struct sessions_actions *commands) {
    for (size_t i = 0; i < commands->len; i++) {
        const struct sessions_action *action = &commands->items[i];
        if (i > 0) {
            buf_put(out, STR(" ; "));
        }
        switch (action->kind) {
        case SESSIONS_ACTION_REQUEST:
        case SESSIONS_ACTION_FUNCTION: {
            struct lang_strs words = {0};
            (void)lang_words_print(out->a, action->request, &words);
            for (size_t k = 0; k < words.len; k++) {
                if (k > 0) {
                    buf_put_byte(out, ' ');
                }
                buf_put(out, words.items[k]);
            }
            lang_strs_drop(out->a, &words);
            break;
        }
        case SESSIONS_ACTION_HANDLER:
            buf_put(out, str_from(action->handler));
            break;
        case SESSIONS_ACTION_CALL:
            buf_put(out, str_from(action->call_name));
            break;
        case SESSIONS_ACTION_SEQUENCE:
            sessions_options_commands_to_text(out, &action->sequence);
            break;
        }
    }
}

// An array option's string items, as views into it (count into *count; free with ALLOC_DROP).
static str *seams_array_strings(struct allocator *a, const struct sessions_option_item *o, size_t *count) {
    *count = 0;
    if (o == nullptr || o->value.kind != SESSIONS_VALUE_ARRAY || vt_map_count(&o->value.array) == 0) {
        return nullptr;
    }
    size_t n = vt_map_count(&o->value.array);
    str *items = ALLOC(a, str, n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
        if (item->value.kind == SESSIONS_VALUE_STRING) {
            items[*count] = buf_str(&item->value.string);
            (*count)++;
        }
    }
    return items;
}

static void seams_strings_drop(struct allocator *a, const struct sessions_option_item *o, str *items) {
    if (items != nullptr) {
        ALLOC_DROP(a, items, vt_map_count(&o->value.array));
    }
}

void sessions_options_pane_hidden_text(struct sessions_core *core, uint32_t pane) {
    const struct sessions_option_item *o = sessions_options_get_item(
        core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = pane}, STR("pane-hidden-text"), nullptr);
    size_t count;
    str *items = seams_array_strings(core->a, o, &count);
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        vt_screen_set_hidden_text(sessions_pane_base(wp), items, count);
    }
    seams_strings_drop(core->a, o, items);
}

// The ids of a map's entries, in order (free with ALLOC_DROP and the count).
static uint32_t *seams_ids(struct allocator *a, const struct vt_map *m, size_t *count) {
    *count = vt_map_count(m);
    if (*count == 0) {
        return nullptr;
    }
    uint32_t *ids = ALLOC(a, uint32_t, *count);
    for (size_t i = 0; i < *count; i++) {
        const uint32_t *id = vt_map_at(m, i);
        ids[i] = *id;
    }
    return ids;
}

static void seams_ids_drop(struct allocator *a, uint32_t *ids, size_t count) {
    if (ids != nullptr) {
        ALLOC_DROP(a, ids, count);
    }
}

static struct sessions_place seams_place(enum sessions_place_kind kind, uint32_t id) {
    return (struct sessions_place){.kind = kind, .id = id};
}

// tty_keys_build (tty-keys.c): each opened terminal's keys with user-keys.
static void seams_tty_keys_build(struct sessions_core *core, uint32_t client) {
    const struct sessions_option_item *o = sessions_options_get_item(
        core, seams_place(SESSIONS_PLACE_SERVER, 0), STR("user-keys"), nullptr);
    struct sessions_tty_user_key *keys = nullptr;
    size_t count = 0;
    size_t n = 0;
    if (o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY) {
        n = vt_map_count(&o->value.array);
    }
    if (n != 0) {
        keys = ALLOC(core->a, struct sessions_tty_user_key, n);
        for (size_t i = 0; i < n; i++) {
            const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
            if (item->value.kind == SESSIONS_VALUE_STRING) {
                keys[count] = (struct sessions_tty_user_key){.idx = item->idx, .key = buf_str(&item->value.string)};
                count++;
            }
        }
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && sessions_client_tty_opened(c)) {
        sessions_tty_keys_build(c, keys, count);
    }
    if (keys != nullptr) {
        ALLOC_DROP(core->a, keys, n);
    }
}

static void seams_pane_colours(struct sessions_core *core, uint32_t pane) {
    const struct sessions_option_item *o = sessions_options_get_item(core, seams_place(SESSIONS_PLACE_PANE, pane),
                                                                     STR("pane-colours"), nullptr);
    struct vt_colour_item *items = nullptr;
    size_t count = 0;
    size_t n = 0;
    if (o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY) {
        n = vt_map_count(&o->value.array);
    }
    if (n != 0) {
        items = ALLOC(core->a, struct vt_colour_item, n);
        for (size_t i = 0; i < n; i++) {
            const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
            if (item->value.kind == SESSIONS_VALUE_NUMBER) {
                items[count] = (struct vt_colour_item){.n = item->idx, .c = (int32_t)item->value.number};
                count++;
            }
        }
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        vt_colour_palette_from_option(sessions_pane_palette(wp), items, count);
    }
    if (items != nullptr) {
        ALLOC_DROP(core->a, items, n);
    }
}

static void seams_pane_flags(struct sessions_core *core, uint32_t pane, uint32_t flags) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        sessions_pane_add_flags(wp, flags);
    }
}

// What options_push_changes did after a command set an option: each area that keeps something
// worked out from an option works it out again, then the clients redraw (only what draws outside
// panes, for an option only that reads). Whose each is:
// - the status line (chunk 12): `@claude` (window_status_seen), status and status-interval (its
//   timers), every session's status cache; the redraw (chunk 10).
// - the objects (chunks 4 and 5): user options and automatic-rename(-format) (each automatic name
//   checked again), fill-character, monitor-silence (alerts), pane-border-status and the scrollbar
//   options (layout_fix_panes), history-limit, recalculate_sizes.
// - the screen: cursor-colour and cursor-style (each pane's default cursor), pane-colours
//   (palettes), codepoint-widths (the width cache), input-buffer-size.
// - the terminal (tty.h): key-table, terminal-features/overrides, extended-keys, user-keys
//   (each opened terminal).
// - the pieces: SESSIONS_EVENT_OPTION_APPLIED.
void sessions_options_seams_push_changes(struct sessions_core *core, str name, bool outside_panes_only) {
    struct allocator *a = core->a;
    sessions_log_debug("options_push_changes: %.*s", (int)name.len, name.ptr);
    size_t npanes;
    size_t ntabs;
    size_t nclients;
    uint32_t *panes = seams_ids(a, &core->panes, &npanes);
    uint32_t *tabs = seams_ids(a, &core->tabs, &ntabs);
    uint32_t *clients = seams_ids(a, &core->clients, &nclients);

    if (str_eq(name, STR("@claude"))) {
        sessions_needs_window_status_seen(core);
    }
    // A window's automatic name is worked out again only when its active pane changed; a user
    // option the format reads, or the format itself, has every one checked again (TMUX-231).
    if ((name.len > 0 && name.ptr[0] == '@') || str_eq(name, STR("automatic-rename")) ||
        str_eq(name, STR("automatic-rename-format"))) {
        for (size_t i = 0; i < ntabs; i++) {
            struct sessions_tab *t = sessions_core_tab(core, tabs[i]);
            uint32_t active;
            if (t == nullptr || !sessions_tab_active_pane(t, &active)) {
                continue;
            }
            if (sessions_options_get_number(core, seams_place(SESSIONS_PLACE_TAB, tabs[i]), STR("automatic-rename")) !=
                0) {
                seams_pane_flags(core, active, SESSIONS_PANE_CHANGED);
            }
        }
    }
    if (str_eq(name, STR("cursor-colour")) || str_eq(name, STR("cursor-style"))) {
        for (size_t i = 0; i < npanes; i++) {
            sessions_pane_default_cursor(core, panes[i]);
        }
    }
    struct sessions_event applied = {.kind = SESSIONS_EVENT_OPTION_APPLIED};
    applied.option_applied.name = name;
    sessions_core_raise(core, &applied);
    if (str_eq(name, STR("fill-character"))) {
        for (size_t i = 0; i < ntabs; i++) {
            sessions_tab_set_fill_character(core, tabs[i]);
        }
    }
    if (str_eq(name, STR("key-table"))) {
        for (size_t i = 0; i < nclients; i++) {
            sessions_client_set_key_table(core, clients[i], nullptr);
        }
    }
    if (str_eq(name, STR("terminal-features")) || str_eq(name, STR("terminal-overrides"))) {
        for (size_t i = 0; i < nclients; i++) {
            struct sessions_client *c = sessions_core_client(core, clients[i]);
            if (c != nullptr && sessions_client_tty_opened(c)) {
                sessions_tty_update_term(core, clients[i]);
            }
        }
    }
    if (str_eq(name, STR("extended-keys"))) {
        for (size_t i = 0; i < nclients; i++) {
            struct sessions_client *c = sessions_core_client(core, clients[i]);
            if (c != nullptr && sessions_client_tty_opened(c)) {
                sessions_tty_update_extended_keys(core, clients[i]);
            }
        }
    }
    if (str_eq(name, STR("user-keys"))) {
        for (size_t i = 0; i < nclients; i++) {
            seams_tty_keys_build(core, clients[i]);
        }
    }
    if (str_eq(name, STR("status")) || str_eq(name, STR("status-interval"))) {
        sessions_status_timer_start_all(core);
    }
    if (str_eq(name, STR("monitor-silence"))) {
        sessions_alerts_reset_all(core);
    }
    if (str_eq(name, STR("tab-style")) || str_eq(name, STR("tab-active-style"))) {
        for (size_t i = 0; i < npanes; i++) {
            seams_pane_flags(core, panes[i], SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED);
        }
    }
    // The C's screen read the pane's options live (wp->base.hidden_text = wp->options); the
    // screen keeps the texts, so each pane takes them again, and is drawn again.
    if (str_eq(name, STR("pane-hidden-text"))) {
        for (size_t i = 0; i < npanes; i++) {
            sessions_options_pane_hidden_text(core, panes[i]);
            seams_pane_flags(core, panes[i], SESSIONS_PANE_REDRAW);
        }
    }
    if (str_eq(name, STR("pane-colours"))) {
        for (size_t i = 0; i < npanes; i++) {
            seams_pane_colours(core, panes[i]);
        }
    }
    if (str_eq(name, STR("pane-border-status")) || str_eq(name, STR("pane-scrollbars")) ||
        str_eq(name, STR("pane-scrollbars-position"))) {
        for (size_t i = 0; i < ntabs; i++) {
            sessions_layout_fix_panes(core, tabs[i], nullptr);
        }
    }
    if (str_eq(name, STR("pane-scrollbars-style"))) {
        for (size_t i = 0; i < npanes; i++) {
            sessions_needs_pane_style_from_options(core, panes[i]);
        }
        for (size_t i = 0; i < ntabs; i++) {
            sessions_layout_fix_panes(core, tabs[i], nullptr);
        }
    }
    if (str_eq(name, STR("codepoint-widths"))) {
        const struct sessions_option_item *o =
            sessions_options_get_item(core, seams_place(SESSIONS_PLACE_SERVER, 0), name, nullptr);
        size_t count;
        str *items = seams_array_strings(a, o, &count);
        vt_utf8_update_width_cache(items, count);
        seams_strings_drop(a, o, items);
    }
    if (str_eq(name, STR("input-buffer-size"))) {
        // input_set_buffer_size: the input parser's buffer has no fixed size here.
        (void)sessions_options_get_number(core, seams_place(SESSIONS_PLACE_SERVER, 0), name);
    }
    if (str_eq(name, STR("history-limit"))) {
        size_t nsessions;
        uint32_t *sessions = seams_ids(a, &core->sessions, &nsessions);
        for (size_t i = 0; i < nsessions; i++) {
            sessions_session_update_history(core, sessions[i]);
        }
        seams_ids_drop(a, sessions, nsessions);
    }
    size_t nsessions;
    uint32_t *sessions = seams_ids(a, &core->sessions, &nsessions);
    for (size_t i = 0; i < nsessions; i++) {
        sessions_status_update_cache(core, sessions[i]);
    }
    seams_ids_drop(a, sessions, nsessions);

    if (outside_panes_only) {
        // options_redraw_outside_panes: panes only where their styles changed, then the status
        // lines, and the borders for a border option or format border styles.
        for (size_t i = 0; i < npanes; i++) {
            bool changed = sessions_tty_window_pane_styles_changed(core, panes[i]);
            struct sessions_pane *wp = sessions_core_pane(core, panes[i]);
            if (wp == nullptr) {
                continue;
            }
            if (changed) {
                sessions_pane_add_flags(wp, SESSIONS_PANE_REDRAW);
            }
            if (sessions_pane_has_modes(wp)) {
                sessions_pane_add_flags(wp, SESSIONS_PANE_STYLECHANGED);
            }
        }
        for (size_t i = 0; i < nclients; i++) {
            struct sessions_client *c = sessions_core_client(core, clients[i]);
            uint32_t s;
            if (c == nullptr || !sessions_client_session(c, &s)) {
                continue;
            }
            bool borders = str_starts_with(name, STR("pane-"));
            struct sessions_session *session = sessions_core_session(core, s);
            uint32_t tab;
            if (!borders && session != nullptr && sessions_session_current_tab(session, &tab)) {
                struct sessions_place at = seams_place(SESSIONS_PLACE_TAB, tab);
                borders = sessions_options_is_format(core, at, STR("pane-border-style")) ||
                          sessions_options_is_format(core, at, STR("pane-active-border-style"));
            }
            uint64_t flags = SESSIONS_CLIENT_REDRAWSTATUS;
            if (borders) {
                flags |= SESSIONS_CLIENT_REDRAWBORDERS;
            }
            sessions_client_add_flags(c, flags);
        }
    } else {
        sessions_resize_recalculate_sizes(core);
        for (size_t i = 0; i < nclients; i++) {
            struct sessions_client *c = sessions_core_client(core, clients[i]);
            uint32_t s;
            if (c != nullptr && sessions_client_session(c, &s)) {
                sessions_server_redraw_client(core, clients[i]);
            }
        }
    }
    seams_ids_drop(a, panes, npanes);
    seams_ids_drop(a, tabs, ntabs);
    seams_ids_drop(a, clients, nclients);
}
