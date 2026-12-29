// A client's keys (server_client_handle_key, server_client_key_callback): overlays and the prompt
// first, then the key tables, the prefix, repeat and the any key, then the pane.
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/client_input.h"

#include "sessions/client.h"
#include "sessions/copy.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/ids.h"
#include "sessions/key_bindings.h"
#include "sessions/mouse.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/ui.h"

#include "platform/core.h"
#include "platform/reactor.h"

#include <string.h>

static void input_taken(struct sessions_core *core, uint32_t client, platform_key_code key, const char *reason) {
    struct sessions_event ev = {.kind = SESSIONS_EVENT_KEY_TAKEN};
    ev.key_taken.client = client;
    ev.key_taken.key = key;
    ev.key_taken.reason = str_from(reason);
    sessions_core_raise(core, &ev);
}

static struct sessions_place input_session_place(uint32_t session) {
    return (struct sessions_place){SESSIONS_PLACE_SESSION, session};
}

static int64_t input_session_number(const struct sessions_core *core, uint32_t session, const char *name) {
    return sessions_options_get_number(core, input_session_place(session), str_from(name));
}

// The table a client goes back to: its session's key-table, else root
// (server_client_default_key_table), into out.
static void input_default_key_table(const struct sessions_core *core, uint32_t client, struct buf *out) {
    buf_clear(out);
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->has_session) {
        str name = sessions_options_get_string(core, input_session_place(c->session), STR("key-table"));
        if (name.len != 0) {
            buf_put(out, name);
            return;
        }
    }
    buf_put(out, STR("root"));
}

static bool input_is_default(const struct sessions_core *core, uint32_t client, str table) {
    struct buf d;
    buf_init(&d, alloc_heap());
    input_default_key_table(core, client, &d);
    bool same = str_eq(buf_str(&d), table);
    buf_drop(&d);
    return same;
}

static platform_key_code input_run_key(struct sessions_core *core, uint32_t client, struct sessions_client_key *event);

bool sessions_input_handle_key(struct sessions_core *core, uint32_t client, struct sessions_client_key *event) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || sessions_client_has(c, SESSIONS_CLIENT_UNATTACHEDFLAGS)) {
        buf_drop(&event->buf);
        return false;
    }
    platform_key_code key = event->key;
    struct sessions_event ev = {.kind = SESSIONS_EVENT_KEY_READ};
    ev.key_read.client = client;
    ev.key_read.key = key;
    sessions_core_raise(core, &ev);
    // Theme reports work even with a popup open.
    if (key == PLATFORM_KEYC_REPORT_LIGHT_THEME || key == PLATFORM_KEYC_REPORT_DARK_THEME) {
        sessions_client_report_theme(core, client,
                                     key == PLATFORM_KEYC_REPORT_LIGHT_THEME ? VT_THEME_LIGHT
                                                                              : VT_THEME_DARK);
        buf_drop(&event->buf);
        return false;
    }
    // A message, an overlay and the prompt take keys first.
    c = sessions_core_client(core, client);
    bool read_only = c != nullptr && sessions_client_has(c, SESSIONS_CLIENT_READONLY);
    if (!read_only) {
        const bool passes = c != nullptr && sessions_client_types(c, key);
        // That the window has the focus, or has lost it, isn't a key: a message stays, and the pane is told. Nor is the
        // mouse's moving or a button let go, which come right after the click a message answers.
        const bool focus = key == PLATFORM_KEYC_FOCUS_IN || key == PLATFORM_KEYC_FOCUS_OUT;
        const bool mouse =
            key == PLATFORM_KEYC_MOUSE && (sessions_mouse_drag(event->m.b) || sessions_mouse_release(event->m.b));
        const bool no_key = focus || (mouse && !sessions_status_message_holds(core, client));
        if (mouse && no_key) {
            sessions_status_message_thaw(core, client); // what is being dragged shows
        }
        if (!no_key && sessions_status_message_active(core, client)) {
            if (sessions_status_message_ignore_keys(core, client)) {
                input_taken(core, client, key, "a message");
                buf_drop(&event->buf);
                return false;
            }
            sessions_status_message_clear(core, client);
        }
        c = sessions_core_client(core, client);
        if (c != nullptr && c->overlay != nullptr && !passes) {
            input_taken(core, client, key, "a menu or popup");
            int result = sessions_overlay_key(core, client, event);
            if (result == 0) {
                buf_drop(&event->buf);
                return false;
            }
            if (result == 1) {
                sessions_client_clear_overlay(core, client);
                buf_drop(&event->buf);
                return false;
            }
        }
        if (!passes) {
            sessions_client_clear_overlay(core, client);
        }
        if (sessions_status_prompt_active(core, client)) {
            input_taken(core, client, key, "the answer line");
            // What the answer does is his, by a key that isn't told: it is what he typed.
            const struct sessions_by was = sessions_by_set(core, SESSIONS_BY_KEY, PLATFORM_KEYC_NONE, STR(""));
            const int taken = sessions_status_prompt_key(core, client, key);
            core->by = was;
            if (taken == 0) {
                buf_drop(&event->buf);
                return false;
            }
        }
    }
    c = sessions_core_client(core, client);
    if (c == nullptr) {
        buf_drop(&event->buf);
        return false;
    }
    // The key's work now (server_client_key_callback): what it binds is called as it is pressed.
    platform_key_code done = input_run_key(core, client, event);
    buf_drop(&event->buf);
    c = sessions_core_client(core, client);
    if (c != nullptr && c->has_session && done != PLATFORM_KEYC_FOCUS_OUT) {
        sessions_client_update_latest(core, client);
    }
    return true;
}

// A bracketed paste's start and end, and whether the key is inside one
// (server_client_is_bracket_paste).
static bool input_is_bracket_paste(struct sessions_core *core, uint32_t client, platform_key_code key) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return false;
    }
    if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_PASTE_START) {
        c->flags |= SESSIONS_CLIENT_BRACKETPASTING;
        sessions_log_debug("%.*s: bracket paste on", (int)c->name.len, c->name.ptr);
        return false;
    }
    if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_PASTE_END) {
        c->flags &= ~SESSIONS_CLIENT_BRACKETPASTING;
        sessions_log_debug("%.*s: bracket paste off", (int)c->name.len, c->name.ptr);
        return false;
    }
    return sessions_client_has(c, SESSIONS_CLIENT_BRACKETPASTING);
}

// Whether keys come fast enough to be a paste (server_client_is_assume_paste).
static bool input_is_assume_paste(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    // A window's paste is typed (Paste): its keys are always keys.
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_BRACKETPASTING | SESSIONS_CLIENT_CELLS) ||
        !c->has_session) {
        return false;
    }
    int64_t t = input_session_number(core, c->session, "assume-paste-time");
    if (t == 0) {
        return false;
    }
    uint64_t gap = c->activity_time > c->last_activity_time ? c->activity_time - c->last_activity_time : 0;
    if (gap < (uint64_t)t) {
        if (sessions_client_has(c, SESSIONS_CLIENT_ASSUMEPASTING)) {
            return true;
        }
        c->flags |= SESSIONS_CLIENT_ASSUMEPASTING;
        sessions_log_debug("%.*s: assume paste on", (int)c->name.len, c->name.ptr);
        return false;
    }
    if (sessions_client_has(c, SESSIONS_CLIENT_ASSUMEPASTING)) {
        c->flags &= ~SESSIONS_CLIENT_ASSUMEPASTING;
        sessions_log_debug("%.*s: assume paste off", (int)c->name.len, c->name.ptr);
    }
    return false;
}

// How long a binding repeats for: repeat-time, or initial-repeat-time for its first press
// (server_client_repeat_time).
static uint32_t input_repeat_time(const struct sessions_core *core, uint32_t client, bool repeat,
                                  platform_key_code key) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (!repeat || c == nullptr || !c->has_session) {
        return 0;
    }
    uint32_t r = (uint32_t)input_session_number(core, c->session, "repeat-time");
    if (r == 0) {
        return 0;
    }
    if (!sessions_client_has(c, SESSIONS_CLIENT_REPEAT) || key != c->last_key) {
        uint32_t initial = (uint32_t)input_session_number(core, c->session, "initial-repeat-time");
        if (initial != 0) {
            r = initial;
        }
    }
    return r;
}

// The key goes to the pane (forward_key).
static platform_key_code input_forward(struct sessions_core *core, uint32_t client, const uint32_t *pane,
                                       platform_key_code key, const struct sessions_client_key *event) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_READONLY)) {
        return key;
    }
    if (pane != nullptr) {
        // As forward_key: the client's session and its current winlink.
        bool has_session = c->has_session;
        uint32_t session = c->session;
        const struct sessions_session *ss = has_session ? sessions_core_session(core, session) : nullptr;
        uint32_t wl = ss != nullptr ? ss->current : 0;
        (void)sessions_pane_key(core, *pane, &client, has_session ? &session : nullptr,
                                ss != nullptr && ss->has_current ? &wl : nullptr, key, &event->m);
    }
    return key;
}

// Typing in a pane scrolled back, or with copy mode on, ends that before the key is looked up: it is the program's.
static void input_typed_over_history(struct sessions_core *core, uint32_t client, uint32_t pane,
                                     platform_key_code key) {
    platform_key_code before;
    if (sessions_copy_typed(core, pane, key, platform_timer_ms(), &before) && before != 0) {
        (void)sessions_pane_key(core, pane, &client, nullptr, nullptr, before, nullptr);
    }
}

void sessions_client_key_at(struct sessions_core *core, uint32_t client, uint32_t pane, platform_key_code key) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || sessions_client_has(c, SESSIONS_CLIENT_READONLY)) {
        return;
    }
    const platform_key_code mask = PLATFORM_KEYC_MASK_KEY | PLATFORM_KEYC_MASK_MODIFIERS;
    const platform_key_code bare = key & mask;
    const platform_key_code prefix = (platform_key_code)input_session_number(core, c->session, "prefix");
    const platform_key_code prefix2 = (platform_key_code)input_session_number(core, c->session, "prefix2");
    if (bare == (prefix & mask) || bare == (prefix2 & mask) ||
        sessions_key_bindings_get(core, STR("root"), bare) != nullptr ||
        sessions_key_bindings_get(core, buf_str(&c->key_table), bare) != nullptr) {
        return;
    }
    input_typed_over_history(core, client, pane, key);
    (void)sessions_pane_key(core, pane, &client, nullptr, nullptr, key, nullptr);
}

// A paste's bytes go to the pane whole (paste_key).
static platform_key_code input_paste(struct sessions_core *core, uint32_t client, const uint32_t *pane,
                                     const struct sessions_client_key *event) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_READONLY)) {
        return event->key;
    }
    if (pane != nullptr && event->buf.len != 0) {
        sessions_pane_paste(core, *pane, event->key, buf_str(&event->buf));
    }
    return PLATFORM_KEYC_NONE;
}

// A client's key table set (nullptr: its default), and table to what it is now.
static void input_table_reset(struct sessions_core *core, uint32_t client, struct buf *table) {
    sessions_client_set_key_table(core, client, nullptr);
    const struct sessions_client *c = sessions_core_client(core, client);
    buf_clear(table);
    if (c != nullptr) {
        buf_put(table, buf_str(&c->key_table));
    }
}

static void input_clear_repeat(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags &= ~SESSIONS_CLIENT_REPEAT;
    }
}

static bool input_repeating(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    return c != nullptr && sessions_client_has(c, SESSIONS_CLIENT_REPEAT);
}

// The click that brought ix's window to the front comes this soon after the focus it gave.
#define INPUT_FOCUS_CLICK_MS 100U

// A key, or a button pressed over a pane, answers the tab in front (sessions_winlink_answered). Not what brought him
// to it: that is worked out before the tab changes, and the click that gave ix the focus is left out. Nor the mouse
// moving, its wheel, or a button let go.
static void input_answers(struct sessions_core *core, uint32_t client, const struct sessions_client_key *event,
                          bool was_mouse, uint32_t button) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || (event->key & PLATFORM_KEYC_SENT) != 0) {
        return;
    }
    if (was_mouse) {
        if (sessions_mouse_drag(button) || sessions_mouse_release(button) || sessions_mouse_wheel(button) ||
            !event->m.has_pane || c->activity_time - c->focused_time < INPUT_FOCUS_CLICK_MS) {
            return;
        }
    } else if (event->key == PLATFORM_KEYC_FOCUS_IN || event->key == PLATFORM_KEYC_FOCUS_OUT) {
        return;
    }
    sessions_winlink_answered(core, c->session);
}

// The key's work; returns the key as it ended (PLATFORM_KEYC_NONE after a paste).
static platform_key_code input_run_key(struct sessions_core *core, uint32_t client, struct sessions_client_key *event) {
    platform_key_code key = event->key;
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || sessions_client_has(c, SESSIONS_CLIENT_UNATTACHEDFLAGS)) {
        return key;
    }
    uint32_t s = c->session;
    // The activity timer.
    c->last_activity_time = c->activity_time;
    c->activity_time = platform_timer_ms();
    c->activity_wall = platform_unix_ns();
    bool read_only = sessions_client_has(c, SESSIONS_CLIENT_READONLY);
    sessions_session_update_activity(core, s, true, platform_unix_ns());

    // Mouse keys.
    const bool was_mouse = key == PLATFORM_KEYC_MOUSE;
    const bool was_timer = key == PLATFORM_KEYC_DOUBLECLICK;
    const uint32_t button = event->m.b;
    event->m.valid = false;
    if (key == PLATFORM_KEYC_MOUSE || key == PLATFORM_KEYC_DOUBLECLICK) {
        if (read_only) {
            return key;
        }
        key = sessions_client_check_mouse(core, client, event);
        if (key == PLATFORM_KEYC_UNKNOWN) {
            return key;
        }
        event->m.valid = true;
        // A drag in progress: its callback, now the event is valid.
        if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_DRAGGING) {
            c = sessions_core_client(core, client);
            if (c != nullptr && c->mouse.drag_update != nullptr) {
                c->mouse.drag_update(core, client, &event->m);
            }
            return key;
        }
        event->key = key;
    }
    if (!was_timer) {
        input_answers(core, client, event, was_mouse, button);
    }
    struct sessions_key_event kev = {.key = key, .has_mouse = event->m.valid, .mouse = event->m};

    // The pane it is for.
    bool is_mouse = sessions_input_is_mouse_key(key);
    struct sessions_found found = {0};
    if (!is_mouse || !sessions_find_from_mouse(core, &event->m, &found)) {
        found = (struct sessions_found){0};
        sessions_find_from_client(core, client, &found);
    }
    const uint32_t *wp = found.has_pane ? &found.pane : nullptr;

    if (is_mouse && input_session_number(core, s, "mouse") == 0) {
        return input_forward(core, client, wp, key, event);
    }
    if (input_is_bracket_paste(core, client, key)) {
        return input_paste(core, client, wp, event);
    }
    if (!is_mouse && key != PLATFORM_KEYC_FOCUS_IN && key != PLATFORM_KEYC_FOCUS_OUT &&
        (key & PLATFORM_KEYC_SENT) == 0 && input_is_assume_paste(core, client) &&
        (wp == nullptr || sessions_copy_of(core, *wp) == nullptr)) {
        return input_paste(core, client, wp, event);
    }

    // The table: a mode's own when the client is in its default one.
    struct buf table;
    buf_init(&table, alloc_heap());
    struct buf first;
    buf_init(&first, alloc_heap());
    c = sessions_core_client(core, client);
    buf_put(&table, buf_str(&c->key_table));
    struct buf mode_table;
    buf_init(&mode_table, alloc_heap());
    if (wp != nullptr && !read_only && !is_mouse && input_is_default(core, client, buf_str(&table))) {
        input_typed_over_history(core, client, *wp, key);
    }
    if (wp != nullptr && sessions_pane_mode_key_table(core, *wp, &mode_table) &&
        input_is_default(core, client, buf_str(&table))) {
        (void)sessions_key_bindings_table(core, buf_str(&mode_table), true);
        buf_clear(&table);
        buf_put(&table, buf_str(&mode_table));
    }
    buf_drop(&mode_table);
    buf_put(&first, buf_str(&table));

    platform_key_code result = key;
    for (;;) {
        // The prefix always takes precedence and switches to the prefix table.
        platform_key_code prefix = (platform_key_code)input_session_number(core, s, "prefix");
        platform_key_code prefix2 = (platform_key_code)input_session_number(core, s, "prefix2");
        platform_key_code mask = PLATFORM_KEYC_MASK_KEY | PLATFORM_KEYC_MASK_MODIFIERS;
        platform_key_code key0 = key & mask;
        if ((key0 == (prefix & mask) || key0 == (prefix2 & mask)) && !str_eq(buf_str(&table), STR("prefix"))) {
            str name = STR("prefix");
            sessions_client_set_key_table(core, client, &name);
            sessions_server_status_client(core, client);
            goto out;
        }
        c = sessions_core_client(core, client);
        uint64_t flags = c != nullptr ? c->flags : 0;
        bool table_changed = false;
        for (;;) {
            if (wp == nullptr) {
                sessions_log_debug("key table %.*s (no pane)", (int)table.len, table.ptr);
            } else {
                sessions_log_debug("key table %.*s (pane %%%u)", (int)table.len, table.ptr, *wp);
            }
            bool repeating = input_repeating(core, client);
            if (repeating) {
                sessions_log_debug("currently repeating");
            }
            const struct sessions_binding *bd = sessions_key_bindings_get(core, buf_str(&table), key0);
            // prefix-timeout: past it, the prefix table reverts to root.
            uint64_t prefix_delay = (uint64_t)sessions_options_get_number(
                core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0}, STR("prefix-timeout"));
            c = sessions_core_client(core, client);
            uint64_t diff = c != nullptr && c->activity_time > c->key_table_time
                                ? c->activity_time - c->key_table_time
                                : 0;
            if (prefix_delay > 0 && str_eq(buf_str(&table), STR("prefix")) && diff > prefix_delay) {
                if (bd != nullptr && bd->repeat && repeating) {
                    sessions_log_debug("prefix timeout ignored, repeat is active");
                } else {
                    sessions_log_debug("prefix timeout exceeded");
                    input_table_reset(core, client, &table);
                    buf_clear(&first);
                    buf_put(&first, buf_str(&table));
                    sessions_server_status_client(core, client);
                    table_changed = true;
                    break;
                }
            }
            if (bd != nullptr) {
                // Repeating but this binding doesn't: try again in the root table.
                if (repeating && !bd->repeat) {
                    sessions_log_debug("found in key table %.*s (not repeating)", (int)table.len, table.ptr);
                    input_table_reset(core, client, &table);
                    buf_clear(&first);
                    buf_put(&first, buf_str(&table));
                    input_clear_repeat(core, client);
                    sessions_server_status_client(core, client);
                    table_changed = true;
                    break;
                }
                sessions_log_debug("found in key table %.*s", (int)table.len, table.ptr);
                uint32_t r = input_repeat_time(core, client, bd->repeat, bd->key);
                if (r != 0) {
                    c = sessions_core_client(core, client);
                    if (c != nullptr) {
                        c->flags |= SESSIONS_CLIENT_REPEAT;
                        c->last_key = bd->key;
                    }
                    uint64_t id = sessions_source_encode(
                        (struct sessions_source){SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_CLIENT_REPEAT, client});
                    platform_reactor_cancel_timer(core->reactor, id);
                    platform_reactor_timer(core->reactor, id, r);
                } else {
                    input_clear_repeat(core, client);
                    sessions_client_set_key_table(core, client, nullptr);
                }
                sessions_server_status_client(core, client);
                input_taken(core, client, key, "a key binding");
                // The binding is looked up again: the status line may have changed the tables.
                bd = sessions_key_bindings_get(core, buf_str(&table), key0);
                if (bd != nullptr) {
                    sessions_key_bindings_dispatch(core, bd, &client, &kev, &found);
                }
                goto out;
            }
            // No match: try the any key.
            if (key0 != PLATFORM_KEYC_ANY) {
                key0 = PLATFORM_KEYC_ANY;
                continue;
            }
            break;
        }
        if (table_changed) {
            continue;
        }
        // Movement keys are only on when a program asks, so they never leave the prefix table.
        if (key >= PLATFORM_KEYC_MOUSEMOVE_PANE && key <= PLATFORM_KEYC_MOUSEMOVE_BORDER &&
            key != PLATFORM_KEYC_MOUSEMOVE_SCROLLBAR_UP && key != PLATFORM_KEYC_MOUSEMOVE_SCROLLBAR_SLIDER &&
            key != PLATFORM_KEYC_MOUSEMOVE_SCROLLBAR_DOWN) {
            result = input_forward(core, client, wp, key, event);
            goto out;
        }
        // Not in this table: back to the root table and try again, if not there or repeating.
        sessions_log_debug("not found in key table %.*s", (int)table.len, table.ptr);
        bool repeating = input_repeating(core, client);
        if (!input_is_default(core, client, buf_str(&table)) || repeating) {
            sessions_log_debug("trying in root table");
            input_table_reset(core, client, &table);
            if (repeating) {
                buf_clear(&first);
                buf_put(&first, buf_str(&table));
            }
            input_clear_repeat(core, client);
            sessions_server_status_client(core, client);
            continue;
        }
        // Not in the root table either: a key that began in another table isn't the pane's.
        if (!str_eq(buf_str(&first), buf_str(&table)) && (flags & SESSIONS_CLIENT_REPEAT) == 0) {
            sessions_client_set_key_table(core, client, nullptr);
            sessions_server_status_client(core, client);
            goto out;
        }
        result = input_forward(core, client, wp, key, event);
        goto out;
    }
out:
    buf_drop(&first);
    buf_drop(&table);
    return result;
}

bool sessions_input_is_mouse_key(platform_key_code key) {
    platform_key_code k = key & PLATFORM_KEYC_MASK_KEY;
    return k >= PLATFORM_KEYC_MOUSE && k < PLATFORM_KEYC_BSPACE;
}
