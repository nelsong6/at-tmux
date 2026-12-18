// client: list, detach, suspend, switch, refresh, lock; and ix lock, which shares lock's file.
//
// Stated differences from the C (nothing reads them):
// - Control mode is gone, so refresh's -A, -B and -C (a control client's pane states,
//   subscriptions and size) always say "not a control client".
// - `client switch -H` holds its table on every platform the world runs on: the C meant it for
//   Windows, macOS and Linux (HAVE_DESKTOP_KEYBOARD), and its define was lost in ORD-23's move to
//   include/, which compiled -H out.
// - switch applies no update-environment: the world keeps no client environment (ORD-253
//   decision 1).
//
// From tmux's cmd-list-clients.c, cmd-detach-client.c, cmd-switch-client.c and
// cmd-refresh-client.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-lock-server.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <stdio.h>

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/pane.h"
#include "sessions/proto.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/tab.h"
#include "sessions/tty.h"

#define CLIENT_CMD_LIST_TEMPLATE                                                                                       \
    "#{client_name}: #{session_name} [#{client_width}x#{client_height} #{client_termname}] "                          \
    "#{?#{!=:#{client_uid},#{uid}},[user #{?client_user,#{client_user},#{client_uid},}] ,}"                           \
    "#{?client_flags,(,}#{client_flags}#{?client_flags,),}"

// --- client list ------------------------------------------------------------------------------------

static enum sessions_cmd_result client_cmd_list(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_list *r = lang_request_get_list(item->request);
    if (r == nullptr || r->kind != lang_list_clients) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_SESSION, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_only = r->target != nullptr && target.has_session;
    struct sessions_commands_list l;
    sessions_commands_list_start(core, item, r, CLIENT_CMD_LIST_TEMPLATE, &l);
    struct sessions_sort_criteria crit =
        sessions_sort_criteria(sessions_sort_order_from_string(r->order.len == 0 ? nullptr : &r->order), r->reverse);
    struct sessions_id_list clients = sessions_sort_clients(core, &crit);
    for (size_t i = 0; i < clients.len; i++) {
        const struct sessions_client *c = sessions_core_client(core, clients.items[i]);
        if (c == nullptr || !c->has_session || (has_only && c->session != target.session)) {
            continue;
        }
        struct sessions_format_context ctx = {.has_client = true,
                                              .client = clients.items[i],
                                              .has_session = true,
                                              .session = c->session};
        char number[24];
        int n = snprintf(number, sizeof number, "%zu", i);
        struct sessions_format_extra line = {.key = STR("line"), .value = {number, (size_t)n}};
        sessions_commands_list_one(core, item, &l, &ctx, &line, 1);
    }
    sessions_id_list_drop(core->a, &clients);
    sessions_commands_list_end(item, &l);
    return SESSIONS_CMD_NORMAL;
}

// --- client detach, suspend -------------------------------------------------------------------------

// Detaches a client, or with a command line has it leave running that.
static void client_cmd_detach_or_exec(struct sessions_core *core, uint32_t c, const struct lang_client_detach *r) {
    if (r->has_exec) {
        sessions_client_exec(core, c, r->exec);
    } else {
        sessions_client_detach(core, c, r->hangup ? SESSIONS_MSG_DETACHKILL : SESSIONS_MSG_DETACH);
    }
}

// The clients on session s (all_but: every attached client but that one).
static struct sessions_id_list client_cmd_on(const struct sessions_core *core, bool has_s, uint32_t s,
                                             uint32_t all_but) {
    struct sessions_id_list out = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        bool take = has_s ? e->client->has_session && e->client->session == s
                          : e->client->has_session && e->id != all_but;
        if (take) {
            sessions_id_list_push(core->a, &out, e->id);
        }
    }
    return out;
}

static enum sessions_cmd_result client_cmd_detach(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_client_detach *r = lang_request_get_client_detach(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found source;
    if (!sessions_commands_find_source(core, item, r->session, SESSIONS_TARGET_SESSION, SESSIONS_FIND_CANFAIL,
                                       &source)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has, &tc) || !has) {
        return SESSIONS_CMD_ERROR;
    }

    if (r->session != nullptr || r->all_others) {
        if (r->session != nullptr && !source.has_session) {
            return SESSIONS_CMD_NORMAL;
        }
        struct sessions_id_list on = client_cmd_on(core, r->session != nullptr, source.session, tc);
        for (size_t i = 0; i < on.len; i++) {
            client_cmd_detach_or_exec(core, on.items[i], r);
        }
        sessions_id_list_drop(core->a, &on);
        return r->session != nullptr ? SESSIONS_CMD_STOP : SESSIONS_CMD_NORMAL;
    }
    client_cmd_detach_or_exec(core, tc, r);
    return SESSIONS_CMD_STOP;
}

static enum sessions_cmd_result client_cmd_suspend(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_client_suspend *r = lang_request_get_client_suspend(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    bool has;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->target, false, &has, &tc) || !has) {
        return SESSIONS_CMD_ERROR;
    }
    sessions_client_suspend(core, tc);
    return SESSIONS_CMD_NORMAL;
}

// --- client switch ------------------------------------------------------------------------------------

void sessions_commands_switch_kind(const str *tflag, enum sessions_target_kind *kind, uint32_t *flags) {
    if (tflag != nullptr &&
        (str_find(*tflag, STR(":")) != tflag->len || str_find(*tflag, STR(".")) != tflag->len ||
         str_find(*tflag, STR("%")) != tflag->len || str_eq(*tflag, STR("=")))) {
        *kind = SESSIONS_TARGET_PANE;
        *flags = 0;
        return;
    }
    *kind = SESSIONS_TARGET_SESSION;
    *flags = SESSIONS_FIND_PREFER_UNATTACHED;
}

// -R's action as the core's (action_from_language), into out; false (the item told why) when it
// has no request or names no handler.
static bool client_cmd_release(const struct sessions_core *core, struct sessions_item *item,
                               const struct lang_action *action, struct sessions_action *out) {
    struct buf why;
    buf_init(&why, item->a);
    bool ok = sessions_commands_action(core, action, out, &why);
    if (!ok && why.len != 0) {
        sessions_item_errorf(item, "-R: %.*s", (int)why.len, why.ptr);
    }
    buf_drop(&why);
    return ok;
}

// The client goes to a key table, held while modifiers (none: not held) are down, with release (taken, nullptr for
// none) run as they come up.
static void client_cmd_set_table(struct sessions_core *core, uint32_t client, str table, uint64_t modifiers,
                                 struct sessions_actions *release) {
    sessions_client_cancel_hold(core, client);
    // -T sets the table alone (no hold cancelled, no activity time).
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        buf_clear(&c->key_table);
        buf_put(&c->key_table, table);
    }
    if (modifiers != 0) {
        sessions_client_hold_key_table(core, client, modifiers, release);
    } else if (release != nullptr) {
        sessions_actions_drop(core->a, release);
        ALLOC_DROP(core->a, release, 1);
    }
}

// switch -T: the client goes to a key table, held while the key's modifiers are down with -H.
static enum sessions_cmd_result client_cmd_switch_table(struct sessions_core *core, struct sessions_item *item,
                                                        const struct lang_client_switch *r, uint32_t tc) {
    if (sessions_key_bindings_table(core, r->key_table, false) == nullptr) {
        sessions_item_errorf(item, "table %.*s doesn't exist", (int)r->key_table.len, r->key_table.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (r->on_release != nullptr && !r->end_on_release) {
        sessions_item_error(item, STR("-R needs -H"));
        return SESSIONS_CMD_ERROR;
    }
    if (!r->end_on_release) {
        client_cmd_set_table(core, tc, r->key_table, 0, nullptr);
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_action release = sessions_action_sequence();
    if (r->on_release != nullptr && !client_cmd_release(core, item, r->on_release, &release)) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    if (sessions_client_hold_table(core, tc, r->key_table, item->has_event ? item->event.key : 0, &release, &err) !=
        status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

STATUS enum status sessions_client_hold_table(struct sessions_core *core, uint32_t client, str table,
                                              platform_key_code key, struct sessions_action *on_release,
                                              struct error *err) {
    uint64_t modifiers = key & (PLATFORM_KEYC_CTRL | PLATFORM_KEYC_META | PLATFORM_KEYC_SHIFT);
    if (sessions_key_bindings_table(core, table, false) == nullptr || modifiers == 0) {
        sessions_action_drop(core->a, on_release);
        error_set(err, modifiers == 0 ? "-H needs a key with a modifier" : "no such key table");
        return status_failed;
    }
    struct sessions_actions *release = nullptr;
    if (on_release->kind != SESSIONS_ACTION_SEQUENCE || on_release->sequence.len != 0) {
        release = ALLOC(core->a, struct sessions_actions, 1);
        sessions_actions_init(release);
        sessions_actions_push(core->a, release, *on_release);
        *on_release = sessions_action_sequence();
    }
    sessions_action_drop(core->a, on_release);
    client_cmd_set_table(core, client, table, modifiers, release);
    return status_ok;
}

// The target's pane made active and its tab current (switch with neither -n, -p nor -l).
static void client_cmd_make_current(struct sessions_core *core, const struct sessions_found *target, bool keep_zoom) {
    if (target->has_tab_index && target->has_pane && target->has_tab && target->has_session) {
        const struct sessions_tab *t = sessions_core_tab(core, target->tab);
        if (t != nullptr && (!t->has_active || t->active != target->pane)) {
            if (sessions_tab_push_zoom(core, target->tab, false, keep_zoom)) {
                sessions_server_redraw_window(core, target->tab);
            }
            sessions_tab_redraw_active_switch(core, target->tab, target->pane);
            sessions_tab_set_active_pane(core, target->tab, target->pane, true);
            if (sessions_tab_pop_zoom(core, target->tab)) {
                sessions_server_redraw_window(core, target->tab);
            }
        }
    }
    if (target->has_tab_index && target->has_session) {
        sessions_session_set_current(core, target->session, &target->tab_index);
    }
}

static void client_cmd_switch_to(struct sessions_core *core, struct sessions_item *item,
                                 const struct lang_client_switch *r, const struct sessions_found *target) {
    client_cmd_make_current(core, target, r->keep_zoom);
    if (target->has_tab_index && target->has_session) {
        sessions_find_from_session(core, target->session, &item->current);
    }
}

void sessions_client_show_tab(struct sessions_core *core, uint32_t client, const struct sessions_found *target) {
    if (!target->has_session) {
        return;
    }
    client_cmd_make_current(core, target, false);
    uint32_t s = target->session;
    sessions_client_set_session(core, client, &s);
    sessions_client_set_key_table(core, client, nullptr);
}

enum status sessions_client_switch_session(struct sessions_core *core, uint32_t client, bool next, struct error *err) {
    const struct sessions_client *c = sessions_core_client(core, client);
    str index = STR("index");
    struct sessions_sort_criteria crit = sessions_sort_criteria(sessions_sort_order_from_string(&index), false);
    uint32_t s;
    bool found = c != nullptr && c->has_session &&
                 (next ? sessions_session_next_session(core, c->session, &crit, &s)
                       : sessions_session_previous_session(core, c->session, &crit, &s));
    if (!found) {
        error_set(err, "%s", next ? "can't find next session" : "can't find previous session");
        return status_failed;
    }
    sessions_client_set_session(core, client, &s);
    sessions_client_set_key_table(core, client, nullptr);
    return status_ok;
}

// The session -n, -p or -l names; false (the item told) for none.
static bool client_cmd_switch_other(struct sessions_core *core, struct sessions_item *item,
                                    const struct lang_client_switch *r, uint32_t tc, uint32_t *s) {
    const struct sessions_client *c = sessions_core_client(core, tc);
    if (r->last) {
        if (c == nullptr || !c->has_last_session || sessions_core_session(core, c->last_session) == nullptr) {
            sessions_item_error(item, STR("can't find last session"));
            return false;
        }
        *s = c->last_session;
        return true;
    }
    // -r is both read only's toggle and the order's reversal, as in the C.
    struct sessions_sort_criteria crit = sessions_sort_criteria(
        sessions_sort_order_from_string(r->has_order ? &r->order : nullptr), r->toggle_read_only);
    bool found = false;
    if (c != nullptr && c->has_session) {
        found = r->next ? sessions_session_next_session(core, c->session, &crit, s)
                        : sessions_session_previous_session(core, c->session, &crit, s);
    }
    if (!found) {
        sessions_item_error(item, r->next ? STR("can't find next session") : STR("can't find previous session"));
    }
    return found;
}

static enum sessions_cmd_result client_cmd_switch(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_client_switch *r = lang_request_get_client_switch(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    bool has;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has, &tc) || !has) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf text;
    buf_init(&text, core->a);
    bool has_text;
    if (!sessions_commands_target_text(item, r->target, &has_text, &text)) {
        buf_drop(&text);
        return SESSIONS_CMD_ERROR;
    }
    str tflag = buf_str(&text);
    enum sessions_target_kind kind;
    uint32_t flags;
    sessions_commands_switch_kind(has_text ? &tflag : nullptr, &kind, &flags);
    struct sessions_found target;
    struct error err;
    enum status found = sessions_find_target(core, item, has_text ? &tflag : nullptr, kind, flags, &target, &err);
    buf_drop(&text);
    if (found != status_ok) {
        return SESSIONS_CMD_ERROR;
    }

    if (r->toggle_read_only) {
        struct sessions_client *c = sessions_core_client(core, tc);
        if (c != nullptr) {
            if ((c->flags & SESSIONS_CLIENT_READONLY) != 0) {
                c->flags &= ~(SESSIONS_CLIENT_READONLY | SESSIONS_CLIENT_IGNORESIZE);
            } else {
                c->flags |= SESSIONS_CLIENT_READONLY | SESSIONS_CLIENT_IGNORESIZE;
            }
        }
    }
    if (r->has_key_table) {
        return client_cmd_switch_table(core, item, r, tc);
    }

    bool has_s = target.has_session;
    uint32_t s = target.session;
    if (r->next || r->previous || r->last) {
        if (!client_cmd_switch_other(core, item, r, tc, &s)) {
            return SESSIONS_CMD_ERROR;
        }
        has_s = true;
    } else {
        if (!item->has_client) {
            return SESSIONS_CMD_NORMAL;
        }
        client_cmd_switch_to(core, item, r, &target);
    }
    if (!has_s) {
        return SESSIONS_CMD_NORMAL;
    }
    sessions_client_set_session(core, tc, &s);
    if (!sessions_commands_repeating(item)) {
        sessions_client_set_key_table(core, tc, nullptr);
    }
    return SESSIONS_CMD_NORMAL;
}

// --- client refresh -----------------------------------------------------------------------------------

bool sessions_commands_pane_report(str value, uint32_t *pane, str *report) {
    if (value.len == 0 || value.ptr[0] != '%') {
        return false;
    }
    str rest = str_slice(value, 1, value.len - 1);
    size_t colon = str_find(rest, STR(":"));
    if (colon == rest.len) {
        return false;
    }
    size_t n = 0;
    uint64_t v = 0;
    while (n < colon && rest.ptr[n] >= '0' && rest.ptr[n] <= '9') {
        v = v * 10 + (uint64_t)(rest.ptr[n] - '0');
        if (v > UINT32_MAX) {
            return false;
        }
        n++;
    }
    if (n == 0) {
        return false;
    }
    *pane = (uint32_t)v;
    *report = str_slice(rest, colon + 1, rest.len - colon - 1);
    return true;
}

void sessions_commands_pan_move(uint32_t *ox, uint32_t *oy, uint32_t sx, uint32_t sy, uint32_t osx, uint32_t osy,
                                char dir, uint32_t adjust) {
    switch (dir) {
    case 'L':
        *ox = *ox > adjust ? *ox - adjust : 0;
        break;
    case 'R':
        *ox += adjust;
        if (*ox > sx - osx) {
            *ox = sx - osx;
        }
        break;
    case 'U':
        *oy = *oy > adjust ? *oy - adjust : 0;
        break;
    case 'D':
        *oy += adjust;
        if (*oy > sy - osy) {
            *oy = sy - osy;
        }
        break;
    default:
        break;
    }
}

// refresh -c, -L, -R, -U or -D: the client's view tracks the cursor or pans.
static enum sessions_cmd_result client_cmd_refresh_pan(struct sessions_core *core, struct sessions_item *item,
                                                       const struct lang_client_refresh *r, uint32_t tc) {
    uint32_t adjust = 1;
    if (r->has_adjustment) {
        int64_t n;
        struct error err;
        if (vt_strtonum(r->adjustment, 1, INT32_MAX, &n, &err) != status_ok) {
            sessions_item_errorf(item, "adjustment %.*s", (int)error_text(&err).len, error_text(&err).ptr);
            return SESSIONS_CMD_ERROR;
        }
        adjust = (uint32_t)n;
    }
    struct sessions_client *c = sessions_core_client(core, tc);
    if (c == nullptr || c->tty == nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_tty *tty = c->tty;
    if (r->track_cursor) {
        tty->has_pan_tab = false;
    } else {
        uint32_t w;
        const struct sessions_session *s = c->has_session ? sessions_core_session(core, c->session) : nullptr;
        if (s == nullptr || !sessions_session_current_tab(s, &w)) {
            return SESSIONS_CMD_NORMAL;
        }
        if (!tty->has_pan_tab || tty->pan_tab != w) {
            tty->has_pan_tab = true;
            tty->pan_tab = w;
            tty->pan_ox = tty->oox;
            tty->pan_oy = tty->ooy;
        }
        const struct sessions_tab *t = sessions_core_tab(core, w);
        uint32_t sx = t == nullptr ? 0 : t->sx;
        uint32_t sy = t == nullptr ? 0 : t->sy;
        char dir = 'D';
        if (r->pan_left) {
            dir = 'L';
        } else if (r->pan_right) {
            dir = 'R';
        } else if (r->pan_up) {
            dir = 'U';
        }
        sessions_commands_pan_move(&tty->pan_ox, &tty->pan_oy, sx, sy, tty->osx, tty->osy, dir, adjust);
    }
    sessions_tty_update_client_offset(core, tc);
    sessions_server_redraw_client(core, tc);
    return SESSIONS_CMD_NORMAL;
}

// refresh -r: a pane's colours from a report (the C's tty is the reporting client's, used only to
// clear its wait for an OSC 10/11 answer, which a control client never asks: a scratch one stands
// in).
static void client_cmd_report_colours(struct sessions_core *core, uint32_t pane, str report) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    struct sessions_tty *tty = sessions_tty_create(core->a, 0);
    int32_t fg = wp->control_fg;
    int32_t bg = wp->control_bg;
    size_t size;
    (void)sessions_tty_keys_colours(tty, STR(""), report, &fg, &bg, &size);
    sessions_tty_destroy(tty);
    wp->control_fg = fg;
    wp->control_bg = bg;
}

static enum sessions_cmd_result client_cmd_refresh(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_client_refresh *r = lang_request_get_client_refresh(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    bool has;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->target, false, &has, &tc) || !has) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->track_cursor || r->pan_left || r->pan_right || r->pan_up || r->pan_down) {
        return client_cmd_refresh_pan(core, item, r, tc);
    }
    if (r->request_clipboard) {
        sessions_tty_clipboard_query(core, tc);
        return SESSIONS_CMD_NORMAL;
    }

    // -F is another spelling of -f.
    if (r->has_client_flags_old) {
        sessions_client_set_flags(core, tc, r->client_flags_old);
    }
    if (r->has_client_flags) {
        sessions_client_set_flags(core, tc, r->client_flags);
    }
    uint32_t pane;
    str report;
    if (r->has_report && sessions_commands_pane_report(r->report, &pane, &report)) {
        client_cmd_report_colours(core, pane, report);
    }
    if (r->has_pane_state || r->has_subscription || r->has_size) {
        // Only a control client has these, and there are none.
        sessions_item_error(item, STR("not a control client"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_client *c = sessions_core_client(core, tc);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_STATUSFORCE;
    }
    if (r->status_only) {
        sessions_server_status_client(core, tc);
    } else {
        sessions_server_redraw_client(core, tc);
    }
    return SESSIONS_CMD_NORMAL;
}

// --- locks ------------------------------------------------------------------------------------------------

static enum sessions_cmd_result client_cmd_lock(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_client_lock *r = lang_request_get_client_lock(item->request);
    if (lang_request_get_ix_lock(item->request) != nullptr) {
        sessions_server_lock(core);
    } else if (r != nullptr) {
        bool has;
        uint32_t tc;
        if (!sessions_commands_target_client(core, item, r->target, false, &has, &tc) || !has) {
            return SESSIONS_CMD_ERROR;
        }
        sessions_server_lock_client(core, tc);
    } else {
        return sessions_commands_wrong(item);
    }
    sessions_resize_recalculate_sizes_now(core, false);
    return SESSIONS_CMD_NORMAL;
}

// --- The entries -----------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_client_list = {
    .piece = "sessions",
    .noun = "client",
    .verb = "list",
    .old_name = "list-clients",
    .alias = "lsc",
    .usage = "[-F format] [-f filter] [-O order][-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_READ_ONLY | SESSIONS_COMMAND_AFTER_HOOK,
    .exec = client_cmd_list,
};

const struct sessions_command_entry sessions_cmd_client_detach = {
    .piece = "sessions",
    .noun = "client",
    .verb = "detach",
    .old_name = "detach-client",
    .alias = "detach",
    .usage = "[-aP] [-E shell-command] [-s target-session] [-t target-client]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_READ_ONLY,
    .exec = client_cmd_detach,
};

const struct sessions_command_entry sessions_cmd_client_suspend = {
    .piece = "sessions",
    .noun = "client",
    .verb = "suspend",
    .old_name = "suspend-client",
    .alias = "suspendc",
    .usage = "[-t target-client]",
    .target = SESSIONS_TARGET_CLIENT,
    .exec = client_cmd_suspend,
};

const struct sessions_command_entry sessions_cmd_client_switch = {
    .piece = "sessions",
    .noun = "client",
    .verb = "switch",
    .old_name = "switch-client",
    .alias = "switchc",
    .usage = "[-EHlnprZ] [-c target-client] [-t target-session] [-T key-table] [-R release-command] [-O order]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_READ_ONLY,
    .exec = client_cmd_switch,
};

const struct sessions_command_entry sessions_cmd_client_refresh = {
    .piece = "sessions",
    .noun = "client",
    .verb = "refresh",
    .old_name = "refresh-client",
    .alias = "refresh",
    .usage = "[-cDlLRSU] [-A pane:state] [-B name:what:format] [-C XxY] [-f flags] [-r pane:report] [-t "
             "target-client] [adjustment]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = client_cmd_refresh,
};

const struct sessions_command_entry sessions_cmd_client_lock = {
    .piece = "sessions",
    .noun = "client",
    .verb = "lock",
    .old_name = "lock-client",
    .alias = "lockc",
    .usage = "[-t target-client]",
    .target = SESSIONS_TARGET_CLIENT,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = client_cmd_lock,
};

const struct sessions_command_entry sessions_cmd_ix_lock = {
    .piece = "sessions",
    .noun = "ix",
    .verb = "lock",
    .old_name = "lock-server",
    .alias = "lock",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = client_cmd_lock,
};

const struct sessions_command_entry *const sessions_cmd_client_entries[] = {
    &sessions_cmd_client_list,   &sessions_cmd_client_detach,  &sessions_cmd_client_suspend, &sessions_cmd_client_switch,
    &sessions_cmd_client_refresh, &sessions_cmd_client_lock,   &sessions_cmd_ix_lock,
};
const size_t sessions_cmd_client_entries_count =
    sizeof sessions_cmd_client_entries / sizeof sessions_cmd_client_entries[0];
