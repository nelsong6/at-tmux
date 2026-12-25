// What the person does in ix, told in ix.log (did.h).
#include "sessions/did.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/ids.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/log.h"
#include "sessions/pane.h"
#include "sessions/pieces.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"

#include "base/utf8.h"

// How long a tab stays in front before that is told.
#define DID_RESTS_MS 1000U
// The most fields a line of these has.
#define DID_FIELDS 8

struct did_state {
    // The tab he was on when the last line was told; none yet in a new ix.
    bool has_at;
    uint32_t at;
    // He has gone on from there to this one, by this, and it isn't told yet.
    bool waits;
    uint32_t to;
    struct sessions_by by;
    // The last call that opened or closed a tab: what else it put in front is no line of its own.
    uint64_t told;
    // What ran in the tab whose program ended in this call: its pane has gone before the tab closes.
    uint64_t ended;
    struct buf ran;
};

static void did_state_drop(struct allocator *a, void *state) {
    (void)a;
    struct did_state *d = state;
    if (d->ran.a != nullptr) {
        buf_drop(&d->ran);
    }
}

static const struct sessions_piece_type did_type = SESSIONS_PIECE_TYPE(struct did_state, nullptr, did_state_drop);

static struct did_state *did_of(struct sessions_core *core) {
    return sessions_core_piece_or_default(core, &did_type);
}

// --- By what ---------------------------------------------------------------------------------------

struct sessions_by sessions_by_set(struct sessions_core *core, enum sessions_by_kind kind, platform_key_code key,
                                   str with) {
    const struct sessions_by was = core->by;
    core->acts++;
    core->by = (struct sessions_by){.kind = kind, .key = key, .act = core->acts};
    core->by.len = utf8_floor_boundary(with, sizeof core->by.with);
    for (size_t i = 0; i < core->by.len; i++) {
        core->by.with[i] = with.ptr[i];
    }
    return was;
}

// --- A line ----------------------------------------------------------------------------------------

struct did_line {
    size_t n;
    struct sessions_log_field fields[DID_FIELDS];
    struct buf texts[DID_FIELDS];
};

// The line's next field, its text still to be put; one left empty isn't written.
static struct buf *did_field(struct did_line *l, const char *key) {
    l->fields[l->n].key = str_from(key);
    buf_init(&l->texts[l->n], alloc_heap());
    return &l->texts[l->n++];
}

static void did_tell(struct did_line *l, str message) {
    for (size_t i = 0; i < l->n; i++) {
        l->fields[i].value = buf_str(&l->texts[i]);
        l->fields[i].absent = l->texts[i].len == 0;
    }
    sessions_log_event_later(message, l->fields, l->n);
    for (size_t i = 0; i < l->n; i++) {
        buf_drop(&l->texts[i]);
    }
}

// The app in a pane by its name: the one typed in its shell, once that has lasted, else its own.
static void did_runs(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (p->flags & SESSIONS_PANE_EMPTY) != 0) {
        return;
    }
    uint64_t wait;
    const str front = sessions_pane_front(p, &wait);
    if (front.len != 0 && wait == 0) {
        buf_put(out, front);
    } else {
        sessions_pane_app(core, p, out);
    }
}

// A tab: its number, which it keeps as long as it is there, and what runs in it.
static void did_tab(struct did_line *l, const struct sessions_core *core, uint32_t tab, const char *key,
                    const char *runs) {
    buf_format(did_field(l, key), "@%u", tab);
    struct buf *out = did_field(l, runs);
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    uint32_t pane;
    if (t != nullptr && sessions_tab_active_pane(t, &pane)) {
        did_runs(core, pane, out);
    }
}

// Where a tab is: its session and its place there.
static void did_place(struct did_line *l, const struct sessions_core *core, uint32_t tab) {
    struct buf *out = did_field(l, "place");
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr && t->nwinlinks != 0) {
        const struct sessions_session *s = sessions_core_session(core, t->winlinks[0].session);
        if (s != nullptr) {
            buf_format(out, "%.*s:%u", (int)s->name.len, s->name.ptr, t->winlinks[0].idx);
        }
    }
}

static void did_by(struct did_line *l, const struct sessions_by *by) {
    const char *kind = "";
    switch (by->kind) {
    case SESSIONS_BY_NOBODY:
        break;
    case SESSIONS_BY_KEY:
        kind = "key";
        break;
    case SESSIONS_BY_MOUSE:
        kind = "mouse";
        break;
    case SESSIONS_BY_MENU:
        kind = "menu";
        break;
    case SESSIONS_BY_COMMAND:
        kind = "command";
        break;
    case SESSIONS_BY_APP:
        kind = "app";
        break;
    case SESSIONS_BY_ITSELF:
        kind = "itself";
        break;
    }
    buf_put(did_field(l, "by"), str_from(kind));
    struct buf *with = did_field(l, "with");
    if ((by->kind == SESSIONS_BY_KEY || by->kind == SESSIONS_BY_MOUSE) && by->key != PLATFORM_KEYC_NONE) {
        sessions_key_name(with, by->key);
    } else {
        buf_put(with, (str){by->with, by->len});
    }
}

// Whether a tab is the main menu's, in which nothing runs: it comes and goes with the menu, and he is on the tab he
// opened it from.
static bool did_is_menu(const struct sessions_core *core, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    uint32_t pane;
    if (t == nullptr || !sessions_tab_active_pane(t, &pane)) {
        return false;
    }
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    return p != nullptr && (p->flags & SESSIONS_PANE_EMPTY) != 0;
}

// --- What he did -----------------------------------------------------------------------------------

// He is on tab, and it is told.
static void did_be_at(const struct sessions_core *core, struct did_state *d, uint32_t tab) {
    if (!did_is_menu(core, tab)) {
        d->has_at = true;
        d->at = tab;
    }
}

static uint64_t did_timer(void) {
    return sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_DID, 0});
}

void sessions_did_rested(struct sessions_core *core) {
    struct did_state *d = did_of(core);
    if (!d->waits) {
        return;
    }
    d->waits = false;
    platform_reactor_cancel_timer(core->reactor, did_timer());
    if ((d->has_at && d->at == d->to) || sessions_core_tab(core, d->to) == nullptr || did_is_menu(core, d->to)) {
        return;
    }
    struct did_line l = {0};
    did_tab(&l, core, d->to, "tab", "runs");
    did_place(&l, core, d->to);
    if (d->has_at) {
        did_tab(&l, core, d->at, "from", "from_runs");
    }
    did_by(&l, &d->by);
    did_tell(&l, STR("a tab was switched to"));
    did_be_at(core, d, d->to);
}

void sessions_did_front(struct sessions_core *core, const uint32_t *from, uint32_t to) {
    struct did_state *d = did_of(core);
    if (!d->waits && from != nullptr) {
        did_be_at(core, d, *from);
    }
    if (core->by.kind == SESSIONS_BY_NOBODY) {
        // Shown by itself, as a new tab is once it has drawn.
        sessions_did_rested(core);
        did_be_at(core, d, to);
        return;
    }
    if (core->by.act == d->told) {
        did_be_at(core, d, to);
        return;
    }
    d->waits = true;
    d->to = to;
    d->by = core->by;
    platform_reactor_timer(core->reactor, did_timer(), DID_RESTS_MS);
}

// What this call has put in front is told in the line of the tab it opened or closed.
static void did_in_one(struct sessions_core *core, struct did_state *d) {
    d->told = core->by.act;
    if (d->waits && d->by.act == core->by.act) {
        d->waits = false;
        platform_reactor_cancel_timer(core->reactor, did_timer());
        did_be_at(core, d, d->to);
    }
}

void sessions_did_opened(struct sessions_core *core, uint32_t tab) {
    if (core->by.kind == SESSIONS_BY_NOBODY || did_is_menu(core, tab)) {
        return;
    }
    struct did_state *d = did_of(core);
    if (d->by.act != core->by.act) {
        sessions_did_rested(core);
    }
    struct did_line l = {0};
    did_tab(&l, core, tab, "tab", "runs");
    did_place(&l, core, tab);
    if (d->has_at && d->at != tab) {
        did_tab(&l, core, d->at, "from", "from_runs");
    }
    did_by(&l, &core->by);
    did_tell(&l, STR("a tab was opened"));
    did_in_one(core, d);
}

void sessions_did_split(struct sessions_core *core, const uint32_t *from, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (core->by.kind == SESSIONS_BY_NOBODY || p == nullptr) {
        return;
    }
    sessions_did_rested(core);
    struct did_line l = {0};
    buf_format(did_field(&l, "tab"), "@%u", p->tab);
    struct buf *runs = did_field(&l, "runs");
    if (from != nullptr) {
        did_runs(core, *from, runs);
    }
    did_place(&l, core, p->tab);
    did_runs(core, pane, did_field(&l, "new_runs"));
    did_by(&l, &core->by);
    did_tell(&l, STR("a tab was split"));
}

static void did_closed(struct sessions_core *core, uint32_t tab) {
    if (core->by.kind == SESSIONS_BY_NOBODY || core->server->exit || did_is_menu(core, tab)) {
        return;
    }
    struct did_state *d = did_of(core);
    did_in_one(core, d);
    sessions_did_rested(core);
    struct did_line l = {0};
    did_tab(&l, core, tab, "tab", "runs");
    if (l.texts[1].len == 0 && d->ended == core->by.act) {
        buf_put(&l.texts[1], buf_str(&d->ran));
    }
    if (d->has_at && d->at != tab) {
        did_tab(&l, core, d->at, "front", "front_runs");
    }
    did_by(&l, &core->by);
    did_tell(&l, STR("a tab was closed"));
}

void sessions_did_ask_to_close(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr && core->by.kind != SESSIONS_BY_NOBODY) {
        sessions_did_rested(core);
        p->close_by = core->by;
    }
}

struct sessions_by sessions_did_end(struct sessions_core *core, uint32_t pane) {
    const struct sessions_by was = sessions_by_set(core, SESSIONS_BY_ITSELF, PLATFORM_KEYC_NONE, STR(""));
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr && (p->flags & SESSIONS_PANE_CLOSING) != 0 && p->close_by.kind != SESSIONS_BY_NOBODY) {
        core->by = p->close_by;
        core->by.act = core->acts;
    }
    struct did_state *d = did_of(core);
    if (d->ran.a == nullptr) {
        buf_init(&d->ran, core->a);
    }
    buf_clear(&d->ran);
    did_runs(core, pane, &d->ran);
    d->ended = core->by.act;
    return was;
}

// What a row does, by the names of the functions it calls: a row's own text may be a tab's name, or a word on the screen.
static void did_row(const struct sessions_action *action, struct buf *out) {
    if (action->kind == SESSIONS_ACTION_SEQUENCE) {
        for (size_t i = 0; i < action->sequence.len; i++) {
            did_row(&action->sequence.items[i], out);
        }
        return;
    }
    if (out->len != 0) {
        buf_put(out, STR(" ; "));
    }
    buf_put(out, str_from(action->kind == SESSIONS_ACTION_FUNCTION ? lang_commands[action->function].name
                                                                   : action->call_name));
}

void sessions_did_pick(struct sessions_core *core, const uint32_t *client, const struct sessions_found *current,
                       const struct sessions_key_event *event, struct sessions_action *action) {
    struct buf row;
    buf_init(&row, alloc_heap());
    did_row(action, &row);
    struct sessions_found on = {0};
    if (current != nullptr) {
        on = *current;
    } else if (client != nullptr) {
        sessions_find_from_client(core, *client, &on);
    }
    struct did_line l = {0};
    buf_put(did_field(&l, "row"), buf_str(&row));
    if (on.has_tab) {
        did_tab(&l, core, on.tab, "tab", "runs");
    }
    did_tell(&l, STR("a menu row was picked"));
    const struct sessions_by was = sessions_by_set(core, SESSIONS_BY_MENU, PLATFORM_KEYC_NONE, buf_str(&row));
    sessions_action_run_now(core, client, current, event, action);
    core->by = was;
    buf_drop(&row);
}

static void did_heard(struct sessions_core *core, const struct sessions_event *event, void *data) {
    (void)data;
    if (event->kind == SESSIONS_EVENT_TAB_CLOSED) {
        did_closed(core, event->tab);
    } else if (event->kind == SESSIONS_EVENT_SERVER_ENDING) {
        // A move to a new build ends this process without sessions_log_end.
        sessions_did_rested(core);
        sessions_log_settle();
    }
}

void sessions_did_register(struct sessions_core *core) {
    sessions_registry_listen(core->registry, (struct sessions_listener){did_heard, nullptr});
}
