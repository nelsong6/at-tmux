// channel: wait, signal, lock, unlock. A command client waits on a channel by its queue item; a
// tool's Wait and LockChannel wait without holding its queue, as a callback woken with true when
// the channel is signalled or its lock taken, and false when the server ends. A move carries what
// nobody has taken yet (the signalled channels nobody waited on) and a command client whose last
// command is a wait.
//
// From tmux's cmd-wait-for.c:
// Copyright (c) 2013 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2013 Thiago de Arruda <tpadilha84@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <string.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/dispatch.h"
#include "sessions/events.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/waits.h"

// The map's entry: the channel's name (its own text) first, as the map sorts by it.
struct channel_entry {
    str name;
    struct sessions_channel *channel;
};

static struct sessions_map *channel_map(const struct sessions_core *core) {
    return &core->commands->channels;
}

void sessions_channels_init(struct sessions_commands_state *st) {
    SESSIONS_MAP_INIT(&st->channels, st->a, struct channel_entry, sessions_map_compare_str);
}

static void channel_list_drop(struct allocator *a, struct sessions_channel_waiters *l) {
    if (l->items != nullptr) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    *l = (struct sessions_channel_waiters){0};
}

static void channel_free(struct allocator *a, struct sessions_channel *ch) {
    buf_drop(&ch->name);
    channel_list_drop(a, &ch->waiters);
    channel_list_drop(a, &ch->lockers);
    ALLOC_DROP(a, ch, 1);
}

void sessions_channels_drop(struct sessions_commands_state *st) {
    for (size_t i = 0; i < sessions_map_count(&st->channels); i++) {
        const struct channel_entry *e = sessions_map_at(&st->channels, i);
        channel_free(st->a, e->channel);
    }
    sessions_map_drop(&st->channels);
}

static void channel_push(struct allocator *a, struct sessions_channel_waiters *l, struct sessions_channel_waiter w) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 4 : l->cap * 2;
        struct sessions_channel_waiter *items = ALLOC(a, struct sessions_channel_waiter, cap);
        if (l->len != 0) {
            memcpy(items, l->items, l->len * sizeof(*items));
        }
        if (l->items != nullptr) {
            ALLOC_DROP(a, l->items, l->cap);
        }
        l->items = items;
        l->cap = cap;
    }
    l->items[l->len++] = w;
}

// The list taken out of where it was, which is left empty.
static struct sessions_channel_waiters channel_take(struct sessions_channel_waiters *l) {
    struct sessions_channel_waiters taken = *l;
    *l = (struct sessions_channel_waiters){0};
    return taken;
}

const struct sessions_channel *sessions_channel_find(const struct sessions_core *core, str name) {
    const struct channel_entry *e = sessions_map_find(channel_map(core), &name);
    return e == nullptr ? nullptr : e->channel;
}

size_t sessions_channel_count(const struct sessions_core *core) {
    return sessions_map_count(channel_map(core));
}

static struct sessions_channel *channel_get(const struct sessions_core *core, str name) {
    struct channel_entry *e = sessions_map_find(channel_map(core), &name);
    return e == nullptr ? nullptr : e->channel;
}

// cmd_wait_for_add: a channel made if missing.
static struct sessions_channel *channel_add(struct sessions_core *core, str name) {
    struct sessions_channel *ch = channel_get(core, name);
    if (ch != nullptr) {
        return ch;
    }
    sessions_log_debug("add wait channel %.*s", (int)name.len, name.ptr);
    struct allocator *a = core->commands->a;
    ch = ALLOC_ZEROED(a, struct sessions_channel, 1);
    buf_init(&ch->name, a);
    buf_put(&ch->name, name);
    bool added;
    struct channel_entry *e = sessions_map_put(channel_map(core), &name, &added);
    e->name = buf_str(&ch->name);
    e->channel = ch;
    return ch;
}

// cmd_wait_for_remove: a channel nobody holds, nobody waits on and that was woken goes.
static void channel_remove(struct sessions_core *core, str name) {
    struct sessions_channel *ch = channel_get(core, name);
    if (ch == nullptr || ch->locked || ch->latched || ch->waiters.len != 0 || !ch->woken) {
        return;
    }
    sessions_log_debug("remove wait channel %.*s", (int)name.len, name.ptr);
    sessions_map_remove(channel_map(core), &name, nullptr);
    channel_free(core->commands->a, ch);
}

// A command client a move carried has its wait done (cmd_wait_for_carried_done).
static void channel_carried_done(struct sessions_core *core, uint32_t client) {
    if (!sessions_client_is_dead(core, client)) {
        sessions_client_exit(core, client);
    }
    sessions_client_unref(core, client);
}

// cmd_wait_for_wake: continues an item, or calls a callback.
static void channel_wake(struct sessions_core *core, const struct sessions_channel_waiter *w, bool done) {
    switch (w->kind) {
    case SESSIONS_CHANNEL_WAITER_ITEM:
        sessions_queue_continue(core, w->id);
        break;
    case SESSIONS_CHANNEL_WAITER_CALLBACK:
        w->wake(core, w->token, w->data, done);
        break;
    case SESSIONS_CHANNEL_WAITER_CARRIED:
        channel_carried_done(core, w->client);
        break;
    }
}

// Wakes every waiter of a list taken out, which then goes.
static void channel_wake_all(struct sessions_core *core, struct sessions_channel_waiters *l, bool done) {
    for (size_t i = 0; i < l->len; i++) {
        channel_wake(core, &l->items[i], done);
    }
    channel_list_drop(core->commands->a, l);
}

static void channel_raise_signalled(struct sessions_core *core, str name) {
    struct sessions_event ev = {.kind = SESSIONS_EVENT_CHANNEL_SIGNALLED};
    ev.channel_signalled.channel = name;
    sessions_core_raise(core, &ev);
}

enum sessions_cmd_result sessions_channel_signal(struct sessions_core *core, str name) {
    channel_add(core, name);
    channel_raise_signalled(core, name);

    struct sessions_channel *ch = channel_add(core, name);
    if (ch->waiters.len == 0 && !ch->woken) {
        sessions_log_debug("signal wait channel %.*s, no waiters", (int)name.len, name.ptr);
        ch->woken = true;
        return SESSIONS_CMD_NORMAL;
    }
    sessions_log_debug("signal wait channel %.*s, with waiters", (int)name.len, name.ptr);
    struct sessions_channel_waiters waiters = channel_take(&ch->waiters);
    channel_wake_all(core, &waiters, true);
    channel_remove(core, name);
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_channel_wait(struct sessions_core *core, struct sessions_item *item, str name) {
    if (!item->has_client) {
        sessions_item_error(item, STR("not able to wait"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_channel *ch = channel_add(core, name);
    if (ch->woken) {
        sessions_log_debug("wait channel %.*s already woken (%" PRIu32 ")", (int)name.len, name.ptr, item->client);
        channel_remove(core, name); // a latched one stays woken
        return SESSIONS_CMD_NORMAL;
    }
    sessions_log_debug("wait channel %.*s not woken (%" PRIu32 ")", (int)name.len, name.ptr, item->client);
    channel_push(core->commands->a, &ch->waiters,
                 (struct sessions_channel_waiter){
                     .kind = SESSIONS_CHANNEL_WAITER_ITEM, .id = item->id, .has_client = true, .client = item->client});
    return SESSIONS_CMD_WAIT;
}

enum sessions_cmd_result sessions_channel_lock(struct sessions_core *core, struct sessions_item *item, str name) {
    if (!item->has_client) {
        sessions_item_error(item, STR("not able to lock"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_channel *ch = channel_add(core, name);
    if (ch->locked) {
        channel_push(core->commands->a, &ch->lockers,
                     (struct sessions_channel_waiter){.kind = SESSIONS_CHANNEL_WAITER_ITEM,
                                                      .id = item->id,
                                                      .has_client = true,
                                                      .client = item->client});
        return SESSIONS_CMD_WAIT;
    }
    ch->locked = true;
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_channel_unlock(struct sessions_core *core, struct sessions_item *item, str name) {
    struct sessions_channel *ch = channel_get(core, name);
    if (ch == nullptr || !ch->locked) {
        sessions_item_errorf(item, "channel %.*s not locked", (int)name.len, name.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (ch->lockers.len != 0) {
        struct sessions_channel_waiter next = ch->lockers.items[0];
        for (size_t i = 1; i < ch->lockers.len; i++) {
            ch->lockers.items[i - 1] = ch->lockers.items[i];
        }
        ch->lockers.len--;
        channel_wake(core, &next, true);
    } else {
        ch->locked = false;
        channel_remove(core, name);
    }
    return SESSIONS_CMD_NORMAL;
}

void sessions_channel_flush(struct sessions_core *core) {
    struct allocator *a = core->commands->a;
    size_t n = sessions_map_count(channel_map(core));
    struct buf *names = n == 0 ? nullptr : ALLOC(a, struct buf, n);
    for (size_t i = 0; i < n; i++) {
        const struct channel_entry *e = sessions_map_at(channel_map(core), i);
        buf_init(&names[i], a);
        buf_put(&names[i], e->name);
    }
    for (size_t i = 0; i < n; i++) {
        str name = buf_str(&names[i]);
        struct sessions_channel *ch = channel_get(core, name);
        if (ch != nullptr) {
            struct sessions_channel_waiters waiters = channel_take(&ch->waiters);
            ch->woken = true;
            struct sessions_channel_waiters lockers = channel_take(&ch->lockers);
            ch->locked = false;
            channel_wake_all(core, &waiters, false);
            channel_wake_all(core, &lockers, false);
            channel_remove(core, name);
        }
        buf_drop(&names[i]);
    }
    if (names != nullptr) {
        ALLOC_DROP(a, names, n);
    }
}

bool sessions_channel_tool(struct sessions_core *core, str name, bool lock, uint64_t token,
                           sessions_channel_wake *wake, void *data) {
    struct sessions_channel *ch = channel_add(core, name);
    if (lock && !ch->locked) {
        ch->locked = true;
        return true;
    }
    if (!lock && ch->woken) {
        sessions_log_debug("wait channel %.*s already woken (a tool)", (int)name.len, name.ptr);
        channel_remove(core, name);
        return true;
    }
    struct sessions_channel_waiter w = {
        .kind = SESSIONS_CHANNEL_WAITER_CALLBACK, .token = token, .wake = wake, .data = data};
    channel_push(core->commands->a, lock ? &ch->lockers : &ch->waiters, w);
    return false;
}

void sessions_channel_latch(struct sessions_core *core, str name, bool on) {
    if (channel_get(core, name) == nullptr && !on) {
        return;
    }
    struct sessions_channel *ch = channel_add(core, name);
    if (!on) {
        ch->latched = false;
        ch->woken = false;
        channel_remove(core, name);
        return;
    }
    if (ch->latched) {
        return;
    }
    ch->latched = true;
    ch->woken = true;
    struct sessions_channel_waiters waiters = channel_take(&ch->waiters);
    channel_raise_signalled(core, name);
    channel_wake_all(core, &waiters, true);
}

// Takes out of a list the waiters keep says to drop: how many.
static size_t channel_retain(struct sessions_channel_waiters *l, enum sessions_channel_waiter_kind kind,
                             uint64_t token, uint32_t client) {
    size_t kept = 0;
    for (size_t i = 0; i < l->len; i++) {
        const struct sessions_channel_waiter *w = &l->items[i];
        bool drop = w->kind == kind && (kind == SESSIONS_CHANNEL_WAITER_CALLBACK ? w->token == token
                                                                                 : w->client == client);
        if (!drop) {
            l->items[kept++] = *w;
        }
    }
    size_t n = l->len - kept;
    l->len = kept;
    return n;
}

static size_t channel_cancel_kind(struct sessions_core *core, enum sessions_channel_waiter_kind kind,
                                  uint64_t token, uint32_t client) {
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(channel_map(core)); i++) {
        const struct channel_entry *e = sessions_map_at(channel_map(core), i);
        n += channel_retain(&e->channel->waiters, kind, token, client);
        n += channel_retain(&e->channel->lockers, kind, token, client);
    }
    return n;
}

size_t sessions_channel_cancel(struct sessions_core *core, uint64_t token) {
    return channel_cancel_kind(core, SESSIONS_CHANNEL_WAITER_CALLBACK, token, 0);
}

size_t sessions_channel_cancel_client(struct sessions_core *core, uint32_t client) {
    return channel_cancel_kind(core, SESSIONS_CHANNEL_WAITER_CARRIED, 0, client);
}

bool sessions_channel_client_channel(const struct sessions_core *core, uint32_t client, str *out) {
    for (size_t i = 0; i < sessions_map_count(channel_map(core)); i++) {
        const struct channel_entry *e = sessions_map_at(channel_map(core), i);
        const struct sessions_channel_waiters *l = &e->channel->waiters;
        for (size_t j = 0; j < l->len; j++) {
            const struct sessions_channel_waiter *w = &l->items[j];
            bool item = w->kind == SESSIONS_CHANNEL_WAITER_ITEM && w->has_client && w->client == client &&
                        sessions_queue_waits_last(core, w->id, SESSIONS_COMMAND_DONE);
            bool carried = w->kind == SESSIONS_CHANNEL_WAITER_CARRIED && w->client == client;
            if (item || carried) {
                *out = e->name;
                return true;
            }
        }
    }
    return false;
}

size_t sessions_channel_woken_count(const struct sessions_core *core) {
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(channel_map(core)); i++) {
        const struct channel_entry *e = sessions_map_at(channel_map(core), i);
        n += e->channel->woken && !e->channel->latched && e->channel->waiters.len == 0;
    }
    return n;
}

str sessions_channel_woken_at(const struct sessions_core *core, size_t i) {
    for (size_t k = 0; k < sessions_map_count(channel_map(core)); k++) {
        const struct channel_entry *e = sessions_map_at(channel_map(core), k);
        if (e->channel->woken && !e->channel->latched && e->channel->waiters.len == 0) {
            if (i == 0) {
                return e->name;
            }
            i--;
        }
    }
    return STR("");
}

void sessions_channel_carry(struct sessions_core *core, str name, uint32_t client) {
    struct sessions_channel *ch = channel_add(core, name);
    if (ch->woken) {
        channel_remove(core, name);
        channel_carried_done(core, client);
        return;
    }
    channel_push(core->commands->a, &ch->waiters,
                 (struct sessions_channel_waiter){.kind = SESSIONS_CHANNEL_WAITER_CARRIED, .client = client});
}

void sessions_channel_carry_woken(struct sessions_core *core, str name) {
    struct sessions_channel *ch = channel_add(core, name);
    if (ch->waiters.len == 0) {
        ch->woken = true;
    }
}

// --- The waiter for a tool's held Wait or LockChannel ---------------------------------------------

// A held wait's answer: Done, or the server ending.
static struct sessions_wait_result channel_answer(struct sessions_core *core, bool done) {
    if (done) {
        return (struct sessions_wait_result){.ok = true, .answer = sessions_answer_done(core->a)};
    }
    return sessions_wait_result_error(core->a, STR("the server is ending"));
}

static void channel_waited(struct sessions_core *core, uint64_t ticket, void *data, bool done) {
    (void)data;
    struct sessions_wait_result result = channel_answer(core, done);
    sessions_waits_waited(core, ticket, &result);
}

static bool channel_waiter_handles(const void *data, const struct sessions_wait_on *on) {
    (void)data;
    return on->kind == SESSIONS_WAIT_CHANNEL;
}

static void channel_waiter_wait(void *data, struct sessions_core *core, uint64_t ticket,
                                const struct sessions_wait_on *on, struct sessions_waited *out) {
    (void)data;
    if (on->kind != SESSIONS_WAIT_CHANNEL) {
        *out = (struct sessions_waited){.now = true,
                                        .result = sessions_wait_result_error(core->a, STR("not a channel"))};
        return;
    }
    if (sessions_channel_tool(core, on->channel, on->lock, ticket, channel_waited, nullptr)) {
        *out = (struct sessions_waited){.now = true, .result = channel_answer(core, true)};
    } else {
        *out = (struct sessions_waited){.now = false};
    }
}

// The move carries the wait: the new build waits again, so this one lets it go.
static void channel_waiter_carried(void *data, struct sessions_core *core, uint64_t ticket,
                                   const struct sessions_wait_on *on) {
    (void)data;
    (void)on;
    sessions_channel_cancel(core, ticket);
}

static void channel_waiter_cancel(void *data, struct sessions_core *core, uint64_t ticket) {
    (void)data;
    sessions_channel_cancel(core, ticket);
}

static const struct sessions_waiter_ops channel_waiter_ops = {
    .handles = channel_waiter_handles,
    .wait = channel_waiter_wait,
    .carried = channel_waiter_carried,
    .cancel = channel_waiter_cancel,
};

void sessions_channel_register_waiter(struct sessions_registry *r) {
    sessions_registry_waiter(r, (struct sessions_waiter){.ops = &channel_waiter_ops});
}

// cmd_wait_for_exec, by the request's spelling: signal (-S), lock (-L), unlock (-U), wait.
static enum sessions_cmd_result channel_cmd_exec(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_channel_signal *signal = lang_request_get_channel_signal(item->request);
    if (signal != nullptr) {
        return sessions_channel_signal(core, signal->channel);
    }
    const struct lang_channel_lock *lock = lang_request_get_channel_lock(item->request);
    if (lock != nullptr) {
        return sessions_channel_lock(core, item, lock->channel);
    }
    const struct lang_channel_unlock *unlock = lang_request_get_channel_unlock(item->request);
    if (unlock != nullptr) {
        return sessions_channel_unlock(core, item, unlock->channel);
    }
    const struct lang_channel_wait *wait = lang_request_get_channel_wait(item->request);
    if (wait != nullptr) {
        return sessions_channel_wait(core, item, wait->channel);
    }
    return sessions_commands_wrong(item);
}

const struct sessions_command_entry sessions_cmd_channel_wait = {
    .piece = "sessions",
    .noun = "channel",
    .verb = "wait",
    .old_name = "wait-for",
    .alias = "wait",
    .usage = "[-L|-S|-U] channel",
    .target = SESSIONS_TARGET_NONE,
    .flags = 0,
    .exec = channel_cmd_exec,
};
