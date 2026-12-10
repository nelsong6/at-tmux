// Finding a target (cmd-find.c): the language's typed Target, or target text a person typed
// (`-t work:2.1`, `%3`, `{last}`), resolved against the current state, the item's client and the
// event that ran it, to numbers (struct sessions_found).
//
// A typed target is turned into the text tmux would read for it (as the C glue did) and resolved
// the same way, so a tool and a person reach the same object by the same rules.
//
// From tmux's cmd-find.c:
// Copyright (c) 2015 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/command.h"

#include <inttypes.h>

#include "vt/colour.h"
#include "sessions/core.h"
#include "sessions/fnmatch.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/query.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"

#include "platform.h"

// What the tab and pane special names map to (cmd_find_window_table, cmd_find_pane_table).
static const char *const find_window_table[][2] = {
    {"{start}", "^"}, {"{last}", "!"}, {"{end}", "$"}, {"{next}", "+"}, {"{previous}", "-"},
};
static const char *const find_pane_table[][2] = {
    {"{last}", "!"},
    {"{next}", "+"},
    {"{previous}", "-"},
    {"{top}", "top"},
    {"{bottom}", "bottom"},
    {"{left}", "left"},
    {"{right}", "right"},
    {"{top-left}", "top-left"},
    {"{top-right}", "top-right"},
    {"{bottom-left}", "bottom-left"},
    {"{bottom-right}", "bottom-right"},
    {"{up-of}", "{up-of}"},
    {"{down-of}", "{down-of}"},
    {"{left-of}", "{left-of}"},
    {"{right-of}", "{right-of}"},
};

static str find_map_table(const char *const (*table)[2], size_t n, str s) {
    for (size_t i = 0; i < n; i++) {
        if (str_eq(s, str_from(table[i][0]))) {
            return str_from(table[i][1]);
        }
    }
    return s;
}

// The search's state (struct cmd_find_state): what is found so far, by number, and its flags. idx
// is the winlink's index, or -1.
struct find_state {
    uint32_t flags;
    bool has_s;
    uint32_t s;
    bool has_wl;
    uint32_t wl;
    bool has_w;
    uint32_t w;
    bool has_wp;
    uint32_t wp;
    int64_t idx;
};

static struct find_state find_clear(uint32_t flags) {
    return (struct find_state){.flags = flags, .idx = -1};
}

static struct find_state find_of(const struct sessions_found *f, uint32_t flags) {
    return (struct find_state){
        .flags = flags,
        .has_s = f->has_session,
        .s = f->session,
        .has_wl = f->has_tab_index,
        .wl = f->tab_index,
        .has_w = f->has_tab,
        .w = f->tab,
        .has_wp = f->has_pane,
        .wp = f->pane,
        .idx = f->has_idx ? (int64_t)f->idx : -1,
    };
}

static struct sessions_found find_found(const struct find_state *fs) {
    return (struct sessions_found){
        .has_session = fs->has_s,
        .session = fs->s,
        .has_tab = fs->has_w,
        .tab = fs->w,
        .has_tab_index = fs->has_wl,
        .tab_index = fs->wl,
        .has_pane = fs->has_wp,
        .pane = fs->wp,
        .has_idx = fs->idx >= 0,
        .idx = fs->idx >= 0 ? (uint32_t)fs->idx : 0,
    };
}

// --- The objects' links -------------------------------------------------------------------------

static bool find_session_current(const struct sessions_core *core, uint32_t s, uint32_t *idx, uint32_t *tab) {
    const struct sessions_session *session = sessions_core_session(core, s);
    if (session == nullptr || !session->has_current) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(session, session->current);
    if (wl == nullptr) {
        return false;
    }
    *idx = session->current;
    *tab = wl->tab;
    return true;
}

static bool find_tab_active(const struct sessions_core *core, uint32_t t, uint32_t *pane) {
    const struct sessions_tab *tab = sessions_core_tab(core, t);
    if (tab == nullptr || !tab->has_active) {
        return false;
    }
    *pane = tab->active;
    return true;
}

static void find_set_active(const struct sessions_core *core, struct find_state *fs) {
    fs->has_wp = fs->has_w && find_tab_active(core, fs->w, &fs->wp);
}

// Whether a session links a tab (session_has).
static bool find_session_has(const struct sessions_core *core, uint32_t s, uint32_t t) {
    const struct sessions_session *session = sessions_core_session(core, s);
    uint32_t idx;
    return session != nullptr && sessions_winlink_find_by_tab(session, t, &idx);
}

bool sessions_find_valid(const struct sessions_core *core, const struct sessions_found *found) {
    if (!found->has_session || !found->has_tab_index || !found->has_tab || !found->has_pane) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, found->session);
    if (session == nullptr) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(session, found->tab_index);
    if (wl == nullptr || wl->tab != found->tab) {
        return false;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, found->tab);
    return tab != nullptr && sessions_id_list_contains(&tab->panes, found->pane);
}

void sessions_find_from_session(const struct sessions_core *core, uint32_t session, struct sessions_found *out) {
    struct find_state fs = find_clear(0);
    fs.has_s = true;
    fs.s = session;
    if (find_session_current(core, session, &fs.wl, &fs.w)) {
        fs.has_wl = true;
        fs.has_w = true;
        find_set_active(core, &fs);
    }
    *out = find_found(&fs);
}

bool sessions_find_from_winlink(const struct sessions_core *core, uint32_t session, uint32_t idx,
                                struct sessions_found *out) {
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return false;
    }
    struct find_state fs = find_clear(0);
    fs.has_s = true;
    fs.s = session;
    fs.has_wl = true;
    fs.wl = idx;
    fs.has_w = true;
    fs.w = wl->tab;
    find_set_active(core, &fs);
    *out = find_found(&fs);
    return true;
}

// --- Best of several ----------------------------------------------------------------------------

// When a client last did something (c->activity_time).
static int64_t find_client_activity(const struct sessions_client *c) {
    return sessions_client_sort_key(c).activity;
}

bool sessions_find_best_client(const struct sessions_core *core, const uint32_t *session, uint32_t *client) {
    bool has_s = false;
    uint32_t s = 0;
    if (session != nullptr) {
        const struct sessions_session *ss = sessions_core_session(core, *session);
        if (ss != nullptr && ss->attached != 0) {
            has_s = true;
            s = *session;
        }
    }
    bool found = false;
    int64_t best_activity = 0;
    uint32_t best = 0;
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t cs;
        if (!sessions_client_session(e->client, &cs) || (has_s && cs != s)) {
            continue;
        }
        int64_t activity = find_client_activity(e->client);
        // The most recently active; a tie goes to the higher number.
        if (!found || activity > best_activity || (activity == best_activity && e->id > best)) {
            found = true;
            best_activity = activity;
            best = e->id;
        }
    }
    if (found) {
        *client = best;
    }
    return found;
}

// Whether session a is better than than (cmd_find_session_better).
static bool find_session_better(const struct sessions_core *core, uint32_t a, bool has_than, uint32_t than,
                                uint32_t flags) {
    if (!has_than) {
        return true;
    }
    const struct sessions_session *sa = sessions_core_session(core, a);
    const struct sessions_session *st = sessions_core_session(core, than);
    // A hidden session is never chosen over another.
    bool ha = sessions_session_hidden(sa);
    if (ha != sessions_session_hidden(st)) {
        return !ha;
    }
    if ((flags & SESSIONS_FIND_PREFER_UNATTACHED) != 0) {
        bool attached = st->attached != 0;
        if (attached && sa->attached == 0) {
            return true;
        }
        if (!attached && sa->attached != 0) {
            return false;
        }
    }
    return sa->activity > st->activity;
}

// Every session in name order, as tmux's sessions tree holds them, into *out (count of the core's
// sessions, from core->a).
static uint32_t *find_sessions_by_name(const struct sessions_core *core, size_t *count) {
    size_t n = vt_map_count(&core->sessions);
    *count = n;
    if (n == 0) {
        return nullptr;
    }
    uint32_t *ids = ALLOC(core->a, uint32_t, n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        // Insertion sort by name: few sessions.
        str name = buf_str(&e->session->name);
        size_t at = i;
        while (at > 0) {
            const struct sessions_session *prev = sessions_core_session(core, ids[at - 1]);
            if (str_compare(buf_str(&prev->name), name) <= 0) {
                break;
            }
            ids[at] = ids[at - 1];
            at--;
        }
        ids[at] = e->id;
    }
    return ids;
}

// The best of a list of sessions (cmd_find_best_session).
static bool find_best_of(const struct sessions_core *core, const uint32_t *list, size_t n, uint32_t flags,
                         uint32_t *out) {
    bool has = false;
    uint32_t best = 0;
    for (size_t i = 0; i < n; i++) {
        if (find_session_better(core, list[i], has, best, flags)) {
            has = true;
            best = list[i];
        }
    }
    if (has) {
        *out = best;
    }
    return has;
}

// The best of all sessions.
static bool find_best_session(const struct sessions_core *core, uint32_t flags, uint32_t *out) {
    size_t n;
    uint32_t *all = find_sessions_by_name(core, &n);
    bool found = find_best_of(core, all, n, flags, out);
    if (n != 0) {
        ALLOC_DROP(core->a, all, n);
    }
    return found;
}

// The session's current winlink if it holds the tab, else its first that does
// (cmd_find_best_winlink_with_window).
static bool find_best_winlink_with_window(const struct sessions_core *core, struct find_state *fs) {
    if (!fs->has_s || !fs->has_w) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, fs->s);
    if (session == nullptr) {
        return false;
    }
    uint32_t idx;
    const struct sessions_winlink *cur =
        session->has_current ? sessions_session_winlink(session, session->current) : nullptr;
    if (cur != nullptr && cur->tab == fs->w) {
        idx = session->current;
    } else if (!sessions_winlink_find_by_tab(session, fs->w, &idx)) {
        return false;
    }
    fs->has_wl = true;
    fs->wl = idx;
    fs->idx = idx;
    return true;
}

// The best session holding the state's tab, and the winlink (cmd_find_best_session_with_window).
static bool find_best_session_with_window(const struct sessions_core *core, struct find_state *fs) {
    if (!fs->has_w) {
        return false;
    }
    size_t n;
    uint32_t *all = find_sessions_by_name(core, &n);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        if (find_session_has(core, all[i], fs->w)) {
            all[kept++] = all[i];
        }
    }
    uint32_t best;
    bool found = kept != 0 && find_best_of(core, all, kept, fs->flags, &best);
    if (n != 0) {
        ALLOC_DROP(core->a, all, n);
    }
    if (!found) {
        return false;
    }
    fs->has_s = true;
    fs->s = best;
    return find_best_winlink_with_window(core, fs);
}

bool sessions_find_from_session_tab(const struct sessions_core *core, uint32_t session, uint32_t tab,
                                    struct sessions_found *out) {
    struct find_state fs = find_clear(0);
    fs.has_s = true;
    fs.s = session;
    fs.has_w = true;
    fs.w = tab;
    if (!find_best_winlink_with_window(core, &fs)) {
        return false;
    }
    find_set_active(core, &fs);
    *out = find_found(&fs);
    return true;
}

// cmd_find_from_window; false when no session holds it.
static bool find_from_tab(const struct sessions_core *core, uint32_t tab, struct sessions_found *out) {
    struct find_state fs = find_clear(0);
    fs.has_w = true;
    fs.w = tab;
    if (!find_best_session_with_window(core, &fs)) {
        return false;
    }
    find_set_active(core, &fs);
    *out = find_found(&fs);
    return true;
}

void sessions_find_from_tab(const struct sessions_core *core, uint32_t tab, struct sessions_found *out) {
    if (!find_from_tab(core, tab, out)) {
        *out = (struct sessions_found){0};
    }
}

static bool find_from_pane(const struct sessions_core *core, uint32_t pane, struct sessions_found *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !find_from_tab(core, p->tab, out)) {
        return false;
    }
    out->has_pane = true;
    out->pane = pane;
    return true;
}

void sessions_find_from_pane(const struct sessions_core *core, uint32_t pane, struct sessions_found *out) {
    if (!find_from_pane(core, pane, out)) {
        *out = (struct sessions_found){0};
    }
}

bool sessions_find_from_winlink_pane(const struct sessions_core *core, uint32_t session, uint32_t idx, uint32_t pane,
                                     struct sessions_found *out) {
    if (!sessions_find_from_winlink(core, session, idx, out)) {
        return false;
    }
    out->has_pane = true;
    out->pane = pane;
    out->has_idx = true;
    out->idx = idx;
    return true;
}

// The best session's current tab and pane (cmd_find_from_nothing).
static bool find_from_nothing(const struct sessions_core *core, uint32_t flags, struct sessions_found *out) {
    uint32_t s;
    uint32_t idx;
    uint32_t t;
    if (!find_best_session(core, flags, &s) || !find_session_current(core, s, &idx, &t)) {
        return false;
    }
    *out = (struct sessions_found){
        .has_session = true,
        .session = s,
        .has_tab = true,
        .tab = t,
        .has_tab_index = true,
        .tab_index = idx,
        .has_idx = true,
        .idx = idx,
    };
    out->has_pane = find_tab_active(core, t, &out->pane);
    return true;
}

void sessions_find_from_nothing(const struct sessions_core *core, struct sessions_found *out) {
    if (!find_from_nothing(core, 0, out)) {
        *out = (struct sessions_found){0};
    }
}

bool sessions_find_from_mouse(const struct sessions_core *core, const struct sessions_mouse *m,
                              struct sessions_found *out) {
    uint32_t s;
    uint32_t idx;
    uint32_t p;
    if (!m->valid || !sessions_mouse_pane(core, m, &s, &idx, &p)) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(sessions_core_session(core, s), idx);
    if (wl == nullptr) {
        return false;
    }
    *out = (struct sessions_found){
        .has_session = true,
        .session = s,
        .has_tab = true,
        .tab = wl->tab,
        .has_tab_index = true,
        .tab_index = idx,
        .has_pane = true,
        .pane = p,
    };
    return true;
}

bool sessions_find_inside_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return false;
    }
    str ttyname = sessions_client_ttyname(c);
    if (ttyname.len != 0) {
        for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
            const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
            if (sessions_pane_has_terminal(e->pane) && str_eq(buf_str(&e->pane->tty), ttyname)) {
                *pane = e->id;
                return true;
            }
        }
    }
    uint32_t pid = sessions_client_pid(c);
    if (pid == 0) {
        return false;
    }
    // No terminal of its: the pane whose job holds the client's process. A shell that was in a pane
    // before the world was ordos is in the pane's job, as is what it starts (kb
    // ordos-container-is-lifetime).
#ifdef _WIN32
    uint32_t holder;
    if (platform_jobs_holder(pid, &holder) && sessions_query_pane_of_process(core, holder, nullptr, 0, nullptr, pane)) {
        return true;
    }
#endif
    uint32_t over;
    if (sessions_query_process_owner(core, &pid, 1, &over) && over != 0 &&
        sessions_core_pane(core, over - 1) != nullptr) {
        *pane = over - 1;
        return true;
    }
    return false;
}

void sessions_find_from_client(const struct sessions_core *core, uint32_t client, struct sessions_found *out) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        uint32_t s;
        if (sessions_client_session(c, &s)) {
            sessions_find_from_session(core, s, out);
            return;
        }
        uint32_t wp;
        if (sessions_find_inside_pane(core, client, &wp)) {
            struct find_state fs = find_clear(0);
            const struct sessions_pane *p = sessions_core_pane(core, wp);
            fs.has_w = p != nullptr;
            fs.w = p == nullptr ? 0 : p->tab;
            if (fs.has_w && find_best_session_with_window(core, &fs)) {
                // The session's current tab, and its active pane.
                sessions_find_from_session(core, fs.s, out);
                return;
            }
        }
    }
    sessions_find_from_nothing(core, out);
}

// --- Text to objects ----------------------------------------------------------------------------

// strtonum: a whole decimal number in range, nothing after it.
static bool find_strtonum(str s, int64_t min, int64_t max, int64_t *out) {
    struct error err;
    return vt_strtonum(s, min, max, out, &err) == status_ok;
}

// The client a name names: its name or its tty's path (with or without /dev/), attached only.
bool sessions_find_client_by_name(const struct sessions_core *core, str name, uint32_t *client) {
    if (str_ends_with(name, STR(":"))) {
        name.len--;
    }
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t s;
        if (!sessions_client_session(e->client, &s)) {
            continue;
        }
        str tty = sessions_client_ttyname(e->client);
        bool match = str_eq(sessions_client_sort_key(e->client).name, name);
        if (!match && tty.len != 0) {
            match =
                str_eq(tty, name) || (str_starts_with(tty, STR("/dev/")) && str_eq(str_slice(tty, 5, tty.len), name));
        }
        if (match) {
            *client = e->id;
            return true;
        }
    }
    return false;
}

// A session from text: `$N`, an exact name, a client's session, a unique prefix, a unique pattern
// (cmd_find_get_session).
static bool find_get_session(const struct sessions_core *core, struct find_state *fs, str session) {
    if (str_starts_with(session, STR("$"))) {
        uint32_t id;
        if (!sessions_parse_id(session, '$', &id) || sessions_core_session(core, id) == nullptr) {
            fs->has_s = false;
            return false;
        }
        fs->has_s = true;
        fs->s = id;
        return true;
    }
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (str_eq(buf_str(&e->session->name), session)) {
            fs->has_s = true;
            fs->s = e->id;
            return true;
        }
    }
    uint32_t c;
    if (sessions_find_client_by_name(core, session, &c)) {
        uint32_t s;
        if (sessions_client_session(sessions_core_client(core, c), &s)) {
            fs->has_s = true;
            fs->s = s;
            return true;
        }
    }
    if ((fs->flags & SESSIONS_FIND_EXACT_SESSION) != 0) {
        return false;
    }
    size_t n;
    uint32_t *names = find_sessions_by_name(core, &n);
    bool found = false;
    bool many = false;
    uint32_t id = 0;
    for (int pass = 0; pass < 2 && !found && !many; pass++) {
        for (size_t i = 0; i < n; i++) {
            str name = buf_str(&sessions_core_session(core, names[i])->name);
            bool match = pass == 0 ? str_starts_with(name, session) : sessions_fnmatch(session, name, false);
            if (!match) {
                continue;
            }
            if (found) {
                many = true;
                break;
            }
            found = true;
            id = names[i];
        }
    }
    if (n != 0) {
        ALLOC_DROP(core->a, names, n);
    }
    if (many || !found) {
        fs->has_s = false;
        return false;
    }
    fs->has_s = true;
    fs->s = id;
    return true;
}

// Moves the state to a winlink of its session.
static void find_set_winlink(const struct sessions_session *session, struct find_state *fs, uint32_t idx) {
    fs->has_wl = true;
    fs->wl = idx;
    fs->idx = idx;
    fs->has_w = true;
    fs->w = sessions_session_winlink(session, idx)->tab;
}

// The winlink n after (or before) idx, wrapping (winlink_next_by_number).
static bool find_winlink_step(const struct sessions_session *s, uint32_t idx, int64_t n, bool forward, uint32_t *out) {
    size_t count = vt_map_count(&s->tabs);
    bool found;
    size_t at = vt_map_position(&s->tabs, &idx, &found);
    if (!found) {
        return false;
    }
    for (int64_t i = 0; i < n; i++) {
        at = forward ? (at + 1) % count : (at == 0 ? count - 1 : at - 1);
    }
    *out = ((const struct sessions_winlink *)vt_map_at(&s->tabs, at))->idx;
    return true;
}

// A tab's name by a session's index.
static str find_tab_name(const struct sessions_core *core, const struct sessions_winlink *wl) {
    const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
    return t == nullptr ? (str){0} : buf_str(&t->name);
}

// A tab from text, in the state's session (cmd_find_get_window_with_session).
static bool find_get_window_with_session(const struct sessions_core *core, struct find_state *fs, str window) {
    bool exact = (fs->flags & SESSIONS_FIND_EXACT_WINDOW) != 0;
    if (!fs->has_s) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, fs->s);
    if (session == nullptr) {
        return false;
    }
    // The current tab is the default, so an index alone leaves it.
    uint32_t cur_idx;
    uint32_t cur_tab;
    if (!find_session_current(core, fs->s, &cur_idx, &cur_tab)) {
        return false;
    }
    fs->has_wl = true;
    fs->wl = cur_idx;
    fs->has_w = true;
    fs->w = cur_tab;

    if (str_starts_with(window, STR("@"))) {
        uint32_t id;
        if (!sessions_parse_id(window, '@', &id) || sessions_core_tab(core, id) == nullptr ||
            !find_session_has(core, fs->s, id)) {
            return false;
        }
        fs->w = id;
        return find_best_winlink_with_window(core, fs);
    }

    // An offset.
    char first = window.len == 0 ? '\0' : window.ptr[0];
    if (!exact && (first == '+' || first == '-')) {
        // strtonum fails to 0, which moves nowhere.
        int64_t n = 1;
        if (window.len > 1 && !find_strtonum(str_slice(window, 1, window.len), 1, INT32_MAX, &n)) {
            n = 0;
        }
        bool forward = first == '+';
        if ((fs->flags & SESSIONS_FIND_WINDOW_INDEX) != 0) {
            int64_t cur = cur_idx;
            if (forward) {
                if (INT32_MAX - cur < n) {
                    return false;
                }
                fs->idx = cur + n;
            } else {
                if (n > cur) {
                    return false;
                }
                fs->idx = cur - n;
            }
            return true;
        }
        uint32_t idx;
        if (find_winlink_step(session, cur_idx, n, forward, &idx)) {
            find_set_winlink(session, fs, idx);
            return true;
        }
    }

    // Special characters.
    if (!exact && window.len == 1 && (first == '!' || first == '^' || first == '$')) {
        size_t count = vt_map_count(&session->tabs);
        uint32_t idx;
        if (first == '!') {
            if (session->last.len == 0) {
                return false;
            }
            idx = session->last.items[0];
        } else {
            if (count == 0) {
                return false;
            }
            idx = ((const struct sessions_winlink *)vt_map_at(&session->tabs, first == '^' ? 0 : count - 1))->idx;
        }
        find_set_winlink(session, fs, idx);
        return true;
    }

    // An index in this session.
    if (first != '+' && first != '-') {
        int64_t idx;
        if (find_strtonum(window, 0, INT32_MAX, &idx)) {
            if (sessions_session_winlink(session, (uint32_t)idx) != nullptr) {
                find_set_winlink(session, fs, (uint32_t)idx);
                return true;
            }
            if ((fs->flags & SESSIONS_FIND_WINDOW_INDEX) != 0) {
                fs->idx = idx;
                return true;
            }
        }
    }

    // An exact name, then (unless exact) the start of one, then a pattern: one only.
    for (int test = 0; test < 3; test++) {
        if (test > 0 && exact) {
            return false;
        }
        bool found = false;
        uint32_t idx = 0;
        for (size_t i = 0; i < vt_map_count(&session->tabs); i++) {
            const struct sessions_winlink *wl = vt_map_at(&session->tabs, i);
            str name = find_tab_name(core, wl);
            bool match = test == 0   ? str_eq(name, window)
                         : test == 1 ? str_starts_with(name, window)
                                     : sessions_fnmatch(window, name, false);
            if (!match) {
                continue;
            }
            if (found) {
                return false;
            }
            found = true;
            idx = wl->idx;
        }
        if (found) {
            find_set_winlink(session, fs, idx);
            return true;
        }
    }
    return false;
}

// A tab from text, in the current session or as a session (cmd_find_get_window).
static bool find_get_window(const struct sessions_core *core, struct find_state *fs, const struct find_state *current,
                            str window, bool only) {
    if (str_starts_with(window, STR("@"))) {
        uint32_t id;
        if (!sessions_parse_id(window, '@', &id) || sessions_core_tab(core, id) == nullptr) {
            return false;
        }
        fs->has_w = true;
        fs->w = id;
        return find_best_session_with_window(core, fs);
    }
    fs->has_s = current->has_s;
    fs->s = current->s;
    if (find_get_window_with_session(core, fs, window)) {
        return true;
    }
    if (!only && find_get_session(core, fs, window)) {
        uint32_t idx;
        uint32_t t;
        if (!find_session_current(core, fs->s, &idx, &t)) {
            return false;
        }
        fs->has_wl = true;
        fs->wl = idx;
        fs->has_w = true;
        fs->w = t;
        if ((fs->flags & SESSIONS_FIND_WINDOW_INDEX) == 0) {
            fs->idx = idx;
        }
        return true;
    }
    return false;
}

// The pane n after (or before) from in a tab's order, wrapping (window_pane_next_by_number,
// window_pane_previous_by_number).
static bool find_pane_step(const struct sessions_id_list *panes, uint32_t from, int64_t n, bool forward,
                           uint32_t *out) {
    size_t at;
    if (!sessions_id_list_position(panes, from, &at)) {
        return false;
    }
    for (int64_t i = 0; i < n; i++) {
        at = forward ? (at + 1) % panes->len : (at == 0 ? panes->len - 1 : at - 1);
    }
    *out = panes->items[at];
    return true;
}

// The pane at a named place in a tab: top, bottom-left, ... (window_find_string); false for a word
// that names no place.
static bool find_pane_at_place(const struct sessions_core *core, uint32_t t, str place, uint32_t *out) {
    static const char *const places[] = {"top",      "bottom",    "left",        "right",
                                         "top-left", "top-right", "bottom-left", "bottom-right"};
    bool named = false;
    for (size_t i = 0; i < sizeof places / sizeof places[0] && !named; i++) {
        str p = str_from(places[i]);
        if (p.len != place.len) {
            continue;
        }
        named = true;
        for (size_t j = 0; j < p.len; j++) {
            char c = place.ptr[j];
            if (c >= 'A' && c <= 'Z') {
                c = (char)(c - 'A' + 'a');
            }
            if (c != p.ptr[j]) {
                named = false;
                break;
            }
        }
    }
    return named && sessions_tab_find_string(core, t, place, out);
}

// A pane from text, in the state's tab (cmd_find_get_pane_with_window).
static bool find_get_pane_with_window(const struct sessions_core *core, struct find_state *fs, str pane) {
    if (!fs->has_w) {
        return false;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, fs->w);
    if (tab == nullptr) {
        return false;
    }
    if (str_starts_with(pane, STR("%"))) {
        uint32_t id;
        const struct sessions_pane *p = nullptr;
        if (sessions_parse_id(pane, '%', &id)) {
            p = sessions_core_pane(core, id);
        }
        if (p == nullptr || p->tab != fs->w) {
            return false;
        }
        fs->has_wp = true;
        fs->wp = id;
        return true;
    }

    const uint32_t *active = tab->has_active ? &tab->active : nullptr;
    bool picked = true;
    bool ok = false;
    uint32_t p = 0;
    if (str_eq(pane, STR("!"))) {
        ok = tab->last_panes.len != 0;
        p = ok ? tab->last_panes.items[0] : 0;
    } else if (str_eq(pane, STR("{up-of}"))) {
        ok = active != nullptr && sessions_tab_pane_find_up(core, active, &p);
    } else if (str_eq(pane, STR("{down-of}"))) {
        ok = active != nullptr && sessions_tab_pane_find_down(core, active, &p);
    } else if (str_eq(pane, STR("{left-of}"))) {
        ok = active != nullptr && sessions_tab_pane_find_left(core, active, &p);
    } else if (str_eq(pane, STR("{right-of}"))) {
        ok = active != nullptr && sessions_tab_pane_find_right(core, active, &p);
    } else {
        picked = false;
    }
    if (picked) {
        if (!ok) {
            return false;
        }
        fs->has_wp = true;
        fs->wp = p;
        return true;
    }

    // An offset from the active pane, wrapping.
    char first = pane.len == 0 ? '\0' : pane.ptr[0];
    if (first == '+' || first == '-') {
        int64_t n = 1;
        if (pane.len > 1 && !find_strtonum(str_slice(pane, 1, pane.len), 1, INT32_MAX, &n)) {
            n = 0;
        }
        if (active != nullptr && find_pane_step(&tab->panes, *active, n, first == '+', &p)) {
            fs->has_wp = true;
            fs->wp = p;
            return true;
        }
    }

    // An index (from pane-base-index).
    int64_t idx;
    if (find_strtonum(pane, 0, INT32_MAX, &idx)) {
        struct sessions_place place = {.kind = SESSIONS_PLACE_TAB, .id = fs->w};
        int64_t at = idx - sessions_options_get_number(core, place, STR("pane-base-index"));
        if (at >= 0 && (size_t)at < tab->panes.len) {
            fs->has_wp = true;
            fs->wp = tab->panes.items[at];
            return true;
        }
    }

    // A place in the tab: top, bottom-left, ...
    if (find_pane_at_place(core, fs->w, pane, &p)) {
        fs->has_wp = true;
        fs->wp = p;
        return true;
    }
    return false;
}

// A pane from text, in the state's session's current tab (cmd_find_get_pane_with_session).
static bool find_get_pane_with_session(const struct sessions_core *core, struct find_state *fs, str pane) {
    if (str_starts_with(pane, STR("%"))) {
        uint32_t id;
        const struct sessions_pane *p = nullptr;
        if (sessions_parse_id(pane, '%', &id)) {
            p = sessions_core_pane(core, id);
        }
        if (p == nullptr) {
            return false;
        }
        fs->has_wp = true;
        fs->wp = id;
        fs->has_w = true;
        fs->w = p->tab;
        return find_best_winlink_with_window(core, fs);
    }
    uint32_t idx;
    uint32_t t;
    if (!fs->has_s || !find_session_current(core, fs->s, &idx, &t)) {
        return false;
    }
    fs->has_wl = true;
    fs->wl = idx;
    fs->idx = idx;
    fs->has_w = true;
    fs->w = t;
    return find_get_pane_with_window(core, fs, pane);
}

// A pane from text, in the current tab or as a tab (cmd_find_get_pane).
static bool find_get_pane(const struct sessions_core *core, struct find_state *fs, const struct find_state *current,
                          str pane, bool only) {
    if (str_starts_with(pane, STR("%"))) {
        uint32_t id;
        const struct sessions_pane *p = nullptr;
        if (sessions_parse_id(pane, '%', &id)) {
            p = sessions_core_pane(core, id);
        }
        if (p == nullptr) {
            return false;
        }
        fs->has_wp = true;
        fs->wp = id;
        fs->has_w = true;
        fs->w = p->tab;
        return find_best_session_with_window(core, fs);
    }
    fs->has_s = current->has_s;
    fs->s = current->s;
    fs->has_wl = current->has_wl;
    fs->wl = current->wl;
    fs->idx = current->idx;
    fs->has_w = current->has_w;
    fs->w = current->w;
    if (find_get_pane_with_window(core, fs, pane)) {
        return true;
    }
    if (!only && find_get_window(core, fs, current, pane, false)) {
        find_set_active(core, fs);
        return true;
    }
    return false;
}

// --- The entry points -----------------------------------------------------------------------------

bool sessions_find_target_text(const struct lang_target *target, struct buf *out) {
    return target != nullptr && lang_target_text(target, out);
}

// The current state as found (the `current:` label): its index unset for an index target.
static struct sessions_found find_to_current(struct find_state fs, const struct find_state *current, uint32_t flags) {
    fs.has_s = current->has_s;
    fs.s = current->s;
    fs.has_wl = current->has_wl;
    fs.wl = current->wl;
    fs.idx = current->idx;
    fs.has_w = current->has_w;
    fs.w = current->w;
    fs.has_wp = current->has_wp;
    fs.wp = current->wp;
    if ((flags & SESSIONS_FIND_WINDOW_INDEX) != 0) {
        fs.idx = -1;
    }
    return find_found(&fs);
}

// The marked pane, while it is valid (server_check_marked).
static bool find_marked_pane(const struct sessions_core *core, struct sessions_found *out) {
    uint32_t s;
    uint32_t idx;
    uint32_t p;
    if (!sessions_server_marked_winlink(core, &s, &idx) || !sessions_server_marked_pane(core, &p)) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, s);
    const struct sessions_winlink *wl = session == nullptr ? nullptr : sessions_session_winlink(session, idx);
    if (wl == nullptr) {
        return false;
    }
    *out = (struct sessions_found){
        .has_session = true,
        .session = s,
        .has_tab = true,
        .tab = wl->tab,
        .has_tab_index = true,
        .tab_index = idx,
        .has_pane = true,
        .pane = p,
    };
    return sessions_find_valid(core, out);
}

// A failure: given to the item unless quiet, the tool told when nothing was found; with CANFAIL
// nothing found and no failure.
STATUS [[gnu::format(printf, 6, 7)]] static enum status find_fail(struct sessions_item *item, uint32_t flags,
                                                                  bool not_found, struct sessions_found *out,
                                                                  struct error *err, const char *format, ...) {
    struct error why;
    va_list args;
    va_start(args, format);
    struct buf text;
    buf_init(&text, item->a);
    buf_vformat(&text, format, args);
    va_end(args);
    error_set(&why, "%.*s", (int)text.len, text.ptr);
    if ((flags & SESSIONS_FIND_QUIET) == 0) {
        sessions_item_error(item, buf_str(&text));
    }
    buf_drop(&text);
    if (not_found && sessions_item_answer_wanted(item)) {
        sessions_item_not_found(item);
    }
    if ((flags & SESSIONS_FIND_CANFAIL) != 0) {
        *out = (struct sessions_found){0};
        return status_ok;
    }
    *err = why;
    return status_failed;
}

enum status sessions_find_target(const struct sessions_core *core, struct sessions_item *item, const str *target,
                                 enum sessions_target_kind kind, uint32_t flags, struct sessions_found *out,
                                 struct error *err) {
    bool has_target = target != nullptr && target->len != 0;
    // Can-fail implies quiet; but a target a tool names must exist: the tool is told it doesn't,
    // by kind, not given the command's quiet fallback.
    if ((flags & SESSIONS_FIND_CANFAIL) != 0) {
        if (has_target && sessions_item_answer_wanted(item)) {
            flags &= ~SESSIONS_FIND_CANFAIL;
        } else {
            flags |= SESSIONS_FIND_QUIET;
        }
    }

    struct find_state fs = find_clear(flags);

    // The current state: the marked pane, the queue's, the client's.
    struct sessions_found marked;
    bool has_marked = find_marked_pane(core, &marked);
    struct find_state current;
    struct sessions_found from;
    if (has_marked && (flags & SESSIONS_FIND_DEFAULT_MARKED) != 0) {
        current = find_of(&marked, flags);
    } else if (sessions_find_valid(core, &item->current)) {
        current = find_of(&item->current, flags);
    } else if (item->has_client) {
        sessions_find_from_client(core, item->client, &from);
        current = find_of(&from, flags);
    } else if (find_from_nothing(core, flags, &from)) {
        current = find_of(&from, flags);
    } else {
        return find_fail(item, flags, false, out, err, "no current target");
    }

    if (!has_target) {
        *out = find_to_current(fs, &current, flags);
        return status_ok;
    }
    str t = *target;

    if (str_eq(t, STR("@")) || str_eq(t, STR("{active}")) || str_eq(t, STR("{current}"))) {
        const struct sessions_client *c = item->has_client ? sessions_core_client(core, item->client) : nullptr;
        uint32_t s;
        if (c == nullptr || !sessions_client_session(c, &s)) {
            sessions_item_error(item, STR("no current client"));
            if ((flags & SESSIONS_FIND_CANFAIL) != 0) {
                *out = (struct sessions_found){0};
                return status_ok;
            }
            error_set(err, "no current client");
            return status_failed;
        }
        fs.has_s = true;
        fs.s = s;
        if (find_session_current(core, s, &fs.wl, &fs.w)) {
            fs.has_wl = true;
            fs.has_w = true;
            find_set_active(core, &fs);
        }
        *out = find_found(&fs);
        return status_ok;
    }
    // The pane the command was run from.
    if (str_eq(t, STR("{caller}"))) {
        uint32_t p;
        if (item->has_client && sessions_find_inside_pane(core, item->client, &p) && find_from_pane(core, p, out)) {
            return status_ok;
        }
        return find_fail(item, flags, true, out, err, "no caller pane");
    }
    if (str_eq(t, STR("=")) || str_eq(t, STR("{mouse}"))) {
        struct sessions_mouse m =
            item->has_event && item->event.has_mouse ? item->event.mouse : (struct sessions_mouse){0};
        struct sessions_found found = {0};
        bool has = false;
        uint32_t s;
        uint32_t idx;
        uint32_t p;
        if (kind == SESSIONS_TARGET_PANE && sessions_mouse_pane(core, &m, &s, &idx, &p)) {
            has = sessions_find_from_winlink_pane(core, s, idx, p, &found);
        }
        if (!has && sessions_mouse_tab(core, &m, &s, &idx)) {
            has = sessions_find_from_winlink(core, s, idx, &found);
        }
        if (has && found.has_pane) {
            *out = found;
            return status_ok;
        }
        return find_fail(item, flags, false, out, err, "no mouse target");
    }
    if (str_eq(t, STR("~")) || str_eq(t, STR("{marked}"))) {
        if (has_marked) {
            *out = marked;
            return status_ok;
        }
        return find_fail(item, flags, false, out, err, "no marked target");
    }

    // The parts: session:window.pane.
    bool has_session = false;
    bool has_window = false;
    bool has_pane = false;
    str session = {0};
    str window = {0};
    str pane = {0};
    bool window_only = false;
    bool pane_only = false;
    size_t colon_at = str_find(t, STR(":"));
    bool colon = colon_at != t.len;
    str head = colon ? str_slice(t, 0, colon_at) : t;
    str period_in = colon ? str_slice(t, colon_at + 1, t.len) : head;
    size_t period_at = str_find(period_in, STR("."));
    bool period = period_at != period_in.len;
    str before = period ? str_slice(period_in, 0, period_at) : period_in;
    if (colon && period) {
        has_session = has_window = has_pane = true;
        session = head;
        window = before;
        pane = str_slice(period_in, period_at + 1, period_in.len);
        window_only = pane_only = true;
    } else if (colon) {
        has_session = has_window = true;
        session = head;
        window = period_in;
        window_only = true;
    } else if (period) {
        has_window = has_pane = true;
        window = before;
        pane = str_slice(period_in, period_at + 1, period_in.len);
        pane_only = true;
    } else if (str_starts_with(head, STR("$"))) {
        has_session = true;
        session = head;
    } else if (str_starts_with(head, STR("@"))) {
        has_window = true;
        window = head;
    } else if (str_starts_with(head, STR("%"))) {
        has_pane = true;
        pane = head;
    } else {
        switch (kind) {
        case SESSIONS_TARGET_SESSION:
            has_session = true;
            session = head;
            break;
        case SESSIONS_TARGET_TAB:
        case SESSIONS_TARGET_TAB_INDEX:
            has_window = true;
            window = head;
            break;
        case SESSIONS_TARGET_PANE:
            has_pane = true;
            pane = head;
            break;
        case SESSIONS_TARGET_NONE:
        case SESSIONS_TARGET_CLIENT:
            break;
        }
    }

    // Exact matches.
    if (has_session && str_starts_with(session, STR("="))) {
        session = str_slice(session, 1, session.len);
        fs.flags |= SESSIONS_FIND_EXACT_SESSION;
    }
    if (has_window && str_starts_with(window, STR("="))) {
        window = str_slice(window, 1, window.len);
        fs.flags |= SESSIONS_FIND_EXACT_WINDOW;
    }
    has_session = has_session && session.len != 0;
    has_window = has_window && window.len != 0;
    has_pane = has_pane && pane.len != 0;
    if (has_window) {
        window = find_map_table(find_window_table, sizeof find_window_table / sizeof find_window_table[0], window);
    }
    if (has_pane) {
        pane = find_map_table(find_pane_table, sizeof find_pane_table / sizeof find_pane_table[0], pane);
    }

    if (has_pane && (flags & SESSIONS_FIND_WINDOW_INDEX) != 0) {
        return find_fail(item, flags, false, out, err, "can't specify pane here");
    }

    if (has_session) {
        if (!find_get_session(core, &fs, session)) {
            goto no_session;
        }
        if (!has_window && !has_pane) {
            uint32_t idx = 0;
            uint32_t tab = 0;
            find_session_current(core, fs.s, &idx, &tab);
            fs.has_wl = true;
            fs.wl = idx;
            fs.idx = -1;
            fs.has_w = true;
            fs.w = tab;
            find_set_active(core, &fs);
        } else if (has_window && !has_pane) {
            if (!find_get_window_with_session(core, &fs, window)) {
                goto no_window;
            }
            // An index alone leaves the current winlink with it.
            find_set_active(core, &fs);
        } else if (!has_window) {
            if (!find_get_pane_with_session(core, &fs, pane)) {
                goto no_pane;
            }
        } else {
            if (!find_get_window_with_session(core, &fs, window)) {
                goto no_window;
            }
            if (!find_get_pane_with_window(core, &fs, pane)) {
                goto no_pane;
            }
        }
        *out = find_found(&fs);
        return status_ok;
    }

    if (has_window && has_pane) {
        if (!find_get_window(core, &fs, &current, window, window_only)) {
            goto no_window;
        }
        if (!find_get_pane_with_window(core, &fs, pane)) {
            goto no_pane;
        }
    } else if (has_window) {
        if (!find_get_window(core, &fs, &current, window, window_only)) {
            goto no_window;
        }
        find_set_active(core, &fs);
    } else if (has_pane) {
        if (!find_get_pane(core, &fs, &current, pane, pane_only)) {
            goto no_pane;
        }
    } else {
        *out = find_to_current(fs, &current, flags);
        return status_ok;
    }
    *out = find_found(&fs);
    return status_ok;

no_session:
    return find_fail(item, flags, true, out, err, "can't find session: %.*s", (int)session.len, session.ptr);
no_window:
    return find_fail(item, flags, true, out, err, "can't find window: %.*s", (int)window.len, window.ptr);
no_pane:
    return find_fail(item, flags, true, out, err, "can't find pane: %.*s", (int)pane.len, pane.ptr);
}

enum status sessions_find_resolve(const struct sessions_core *core, struct sessions_item *item,
                                  const struct lang_target *target, enum sessions_target_kind kind, uint32_t flags,
                                  struct sessions_found *out, struct error *err) {
    struct buf text;
    buf_init(&text, item->a);
    bool has_text = false;
    if (target != nullptr && target->target_case == lang_target_is_caller) {
        // A tool's caller is the pane its caller facts name (the glue's at_glue_caller_pane): in no
        // pane but in this world, no target; facts naming nothing here, `{caller}`.
        if (item->has_client && core->registry->caller_pane != nullptr) {
            struct sessions_caller_pane c = core->registry->caller_pane(core, item->client);
            switch (c.kind) {
            case SESSIONS_CALLER_PANE:
                buf_format(&text, "%%%" PRIu32, c.pane);
                has_text = true;
                break;
            case SESSIONS_CALLER_NO_PANE:
                // What may find nothing (a query) finds nothing: the record of a caller in no
                // pane has no pane, not the current one's.
                if ((flags & SESSIONS_FIND_CANFAIL) != 0) {
                    buf_drop(&text);
                    *out = (struct sessions_found){0};
                    return status_ok;
                }
                break;
            case SESSIONS_CALLER_NOT_HERE:
                buf_put(&text, STR("{caller}"));
                has_text = true;
                break;
            }
        } else {
            buf_put(&text, STR("{caller}"));
            has_text = true;
        }
    } else if (target != nullptr) {
        if (!sessions_find_target_text(target, &text)) {
            buf_drop(&text);
            sessions_item_error(item, STR("a target names nothing"));
            error_set(err, "a target names nothing");
            return status_failed;
        }
        has_text = true;
    }
    if (kind == SESSIONS_TARGET_TAB_INDEX) {
        flags |= SESSIONS_FIND_WINDOW_INDEX;
    }
    str t = buf_str(&text);
    enum status st = sessions_find_target(core, item, has_text ? &t : nullptr, kind, flags, out, err);
    buf_drop(&text);
    return st;
}

bool sessions_find_current_client(const struct sessions_core *core, const struct sessions_item *item,
                                  uint32_t *client) {
    if (item->has_client) {
        const struct sessions_client *c = sessions_core_client(core, item->client);
        uint32_t s;
        if (c != nullptr && sessions_client_session(c, &s)) {
            *client = item->client;
            return true;
        }
        uint32_t wp;
        if (sessions_find_inside_pane(core, item->client, &wp)) {
            struct find_state fs = find_clear(SESSIONS_FIND_QUIET);
            const struct sessions_pane *p = sessions_core_pane(core, wp);
            fs.has_w = p != nullptr;
            fs.w = p == nullptr ? 0 : p->tab;
            if (fs.has_w && find_best_session_with_window(core, &fs)) {
                return sessions_find_best_client(core, &fs.s, client);
            }
            return false;
        }
    }
    uint32_t s;
    if (!find_best_session(core, SESSIONS_FIND_QUIET, &s)) {
        return false;
    }
    return sessions_find_best_client(core, &s, client);
}

bool sessions_find_client(const struct sessions_core *core, struct sessions_item *item,
                          const struct lang_target *target, bool quiet, uint32_t *client) {
    if (target == nullptr) {
        bool found = sessions_find_current_client(core, item, client);
        if (!found && !quiet) {
            sessions_item_error(item, STR("no current client"));
        }
        return found;
    }
    struct buf text;
    buf_init(&text, item->a);
    if (!sessions_find_target_text(target, &text)) {
        buf_drop(&text);
        if (!quiet) {
            sessions_item_error(item, STR("a target names nothing"));
        }
        return false;
    }
    str name = buf_str(&text);
    bool found = sessions_find_client_by_name(core, name, client);
    if (!found && !quiet) {
        if (str_ends_with(name, STR(":"))) {
            name.len--;
        }
        sessions_item_errorf(item, "can't find client: %.*s", (int)name.len, name.ptr);
    }
    buf_drop(&text);
    return found;
}
