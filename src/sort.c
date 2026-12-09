// Sorting the lists commands print and pickers show (sort.c): clients, sessions, panes and
// winlinks by activity, creation, index, name, order or size, reversed or not. Order keeps the
// list's own order (reversed if asked).
//
// From tmux's sort.c:
// Copyright (c) 2026 Dane Jensen <dhcjensen@gmail.com>
// ISC licence: see COPYING.
#include "sessions/sort.h"

#include "sessions/core.h"
#include "sessions/objects.h"
#include "sessions/paste.h"
#include "sessions/server.h"

struct sessions_sort_criteria sessions_sort_criteria(enum sessions_sort_order order, bool reversed) {
    return (struct sessions_sort_criteria){.order = order, .reversed = reversed};
}

void sessions_sort_next_order(struct sessions_sort_criteria *crit) {
    if (crit->norder_seq == 0) {
        return;
    }
    size_t i = 0;
    for (size_t k = 0; k < crit->norder_seq; k++) {
        if (crit->order_seq[k] == crit->order) {
            i = k + 1 >= crit->norder_seq ? 0 : k + 1;
            break;
        }
    }
    crit->order = crit->order_seq[i];
}

static bool sort_equal_nocase(str a, const char *b) {
    str bs = str_from(b);
    if (a.len != bs.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char c = a.ptr[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != bs.ptr[i]) {
            return false;
        }
    }
    return true;
}

enum sessions_sort_order sessions_sort_order_from_string(const str *order) {
    if (order == nullptr) {
        return SESSIONS_SORT_END;
    }
    if (sort_equal_nocase(*order, "activity")) {
        return SESSIONS_SORT_ACTIVITY;
    }
    if (sort_equal_nocase(*order, "creation")) {
        return SESSIONS_SORT_CREATION;
    }
    if (sort_equal_nocase(*order, "index")) {
        return SESSIONS_SORT_INDEX;
    }
    if (sort_equal_nocase(*order, "name") || sort_equal_nocase(*order, "title")) {
        return SESSIONS_SORT_NAME;
    }
    if (sort_equal_nocase(*order, "order")) {
        return SESSIONS_SORT_ORDER;
    }
    if (sort_equal_nocase(*order, "size")) {
        return SESSIONS_SORT_SIZE;
    }
    return SESSIONS_SORT_END;
}

bool sessions_sort_order_to_string(enum sessions_sort_order order, str *out) {
    switch (order) {
    case SESSIONS_SORT_ACTIVITY:
        *out = STR("activity");
        return true;
    case SESSIONS_SORT_CREATION:
        *out = STR("creation");
        return true;
    case SESSIONS_SORT_INDEX:
        *out = STR("index");
        return true;
    case SESSIONS_SORT_NAME:
        *out = STR("name");
        return true;
    case SESSIONS_SORT_ORDER:
        *out = STR("order");
        return true;
    case SESSIONS_SORT_SIZE:
        *out = STR("size");
        return true;
    case SESSIONS_SORT_END:
        return false;
    }
    return false;
}

// Swaps items i and j of size bytes each.
static void sort_swap(unsigned char *bytes, size_t size, size_t i, size_t j) {
    for (size_t k = 0; k < size; k++) {
        unsigned char t = bytes[i * size + k];
        bytes[i * size + k] = bytes[j * size + k];
        bytes[j * size + k] = t;
    }
}

static int sort_sign(int r) {
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}

void sessions_sort_by(void *items, size_t count, size_t size, const struct sessions_sort_criteria *crit,
                      int (*cmp)(const void *a, const void *b, void *context), void *context) {
    unsigned char *bytes = items;
    switch (crit->order) {
    case SESSIONS_SORT_END:
        return;
    case SESSIONS_SORT_ORDER:
        if (crit->reversed) {
            for (size_t i = 0; i < count / 2; i++) {
                sort_swap(bytes, size, i, count - 1 - i);
            }
        }
        return;
    case SESSIONS_SORT_ACTIVITY:
    case SESSIONS_SORT_CREATION:
    case SESSIONS_SORT_INDEX:
    case SESSIONS_SORT_NAME:
    case SESSIONS_SORT_SIZE:
        break;
    }
    // A stable sort, as Rust's sort_by was: equal items keep their order, reversed or not.
    for (size_t i = 1; i < count; i++) {
        for (size_t j = i; j > 0; j--) {
            int r = sort_sign(cmp(&bytes[(j - 1) * size], &bytes[j * size], context));
            if (crit->reversed) {
                r = -r;
            }
            if (r <= 0) {
                break;
            }
            sort_swap(bytes, size, j - 1, j);
        }
    }
}

// The C compared int differences of unsigned fields: the sign of the wrapped difference.
static int sort_diff_sign(uint32_t a, uint32_t b) {
    int32_t d = (int32_t)(a - b);
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static int sort_cmp_i64(int64_t a, int64_t b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

static int sort_cmp_u32(uint32_t a, uint32_t b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

static int sort_bytes_cmp(str a, str b) {
    return sort_sign(str_compare(a, b));
}

struct sort_context {
    const struct sessions_core *core;
    const struct sessions_sort_criteria *crit;
};

static int sort_session_cmp(const void *a, const void *b, void *context) {
    const struct sort_context *ctx = context;
    const struct sessions_session *sa = sessions_core_session(ctx->core, *(const uint32_t *)a);
    const struct sessions_session *sb = sessions_core_session(ctx->core, *(const uint32_t *)b);
    int r = 0;
    switch (ctx->crit->order) {
    case SESSIONS_SORT_INDEX:
        r = sort_cmp_u32(sa->order, sb->order);
        if (r == 0) {
            r = sort_cmp_u32(sa->id, sb->id);
        }
        break;
    case SESSIONS_SORT_CREATION:
        r = sort_cmp_i64(sa->created, sb->created);
        break;
    case SESSIONS_SORT_ACTIVITY:
        r = sort_cmp_i64(sb->activity, sa->activity);
        break;
    case SESSIONS_SORT_NAME:
        r = sort_bytes_cmp(buf_str(&sa->name), buf_str(&sb->name));
        break;
    case SESSIONS_SORT_ORDER:
    case SESSIONS_SORT_SIZE:
    case SESSIONS_SORT_END:
        break;
    }
    return r != 0 ? r : sort_bytes_cmp(buf_str(&sa->name), buf_str(&sb->name));
}

struct sessions_id_list sessions_sort_sessions(const struct sessions_core *core,
                                               const struct sessions_sort_criteria *crit) {
    struct sessions_id_list l = sessions_session_by_name(core);
    struct sort_context ctx = {.core = core, .crit = crit};
    sessions_sort_by(l.items, l.len, sizeof *l.items, crit, sort_session_cmp, &ctx);
    return l;
}

// The title of the screen a pane shows.
static str sort_pane_title(const struct sessions_pane *p) {
    return buf_str(&sessions_pane_shown_screen(p)->title);
}

static int sort_pane_cmp(const void *a, const void *b, void *context) {
    const struct sort_context *ctx = context;
    uint32_t ida = *(const uint32_t *)a;
    uint32_t idb = *(const uint32_t *)b;
    const struct sessions_pane *pa = sessions_core_pane(ctx->core, ida);
    const struct sessions_pane *pb = sessions_core_pane(ctx->core, idb);
    int r = 0;
    switch (ctx->crit->order) {
    case SESSIONS_SORT_ACTIVITY:
        r = sort_diff_sign(pa->active_point, pb->active_point);
        break;
    case SESSIONS_SORT_CREATION:
        r = sort_diff_sign(pa->id, pb->id);
        break;
    case SESSIONS_SORT_SIZE:
        r = sort_diff_sign(pa->sx * pa->sy, pb->sx * pb->sy);
        break;
    case SESSIONS_SORT_INDEX: {
        uint32_t ai = 0;
        uint32_t bi = 0;
        (void)sessions_tab_pane_index(ctx->core, ida, &ai);
        (void)sessions_tab_pane_index(ctx->core, idb, &bi);
        r = sort_diff_sign(ai, bi);
        break;
    }
    case SESSIONS_SORT_NAME:
        r = sort_bytes_cmp(sort_pane_title(pa), sort_pane_title(pb));
        break;
    case SESSIONS_SORT_ORDER:
    case SESSIONS_SORT_END:
        break;
    }
    return r != 0 ? r : sort_bytes_cmp(sort_pane_title(pa), sort_pane_title(pb));
}

// A session's tabs' panes, in index order, onto l.
static void sort_session_panes(const struct sessions_core *core, uint32_t session, struct sessions_id_list *l) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        const struct sessions_tab *w = sessions_core_tab(core, wl->tab);
        if (w == nullptr) {
            continue;
        }
        for (size_t k = 0; k < w->panes.len; k++) {
            sessions_id_list_push(core->a, l, w->panes.items[k]);
        }
    }
}

static void sort_panes_list(const struct sessions_core *core, struct sessions_id_list *l,
                            const struct sessions_sort_criteria *crit) {
    struct sort_context ctx = {.core = core, .crit = crit};
    sessions_sort_by(l->items, l->len, sizeof *l->items, crit, sort_pane_cmp, &ctx);
}

struct sessions_id_list sessions_sort_panes(const struct sessions_core *core, const struct sessions_sort_criteria *crit) {
    struct sessions_id_list l = {0};
    struct sessions_id_list sessions = sessions_session_by_name(core);
    for (size_t i = 0; i < sessions.len; i++) {
        sort_session_panes(core, sessions.items[i], &l);
    }
    sessions_id_list_drop(core->a, &sessions);
    sort_panes_list(core, &l, crit);
    return l;
}

struct sessions_id_list sessions_sort_panes_session(const struct sessions_core *core, uint32_t session,
                                                    const struct sessions_sort_criteria *crit) {
    struct sessions_id_list l = {0};
    sort_session_panes(core, session, &l);
    sort_panes_list(core, &l, crit);
    return l;
}

struct sessions_id_list sessions_sort_panes_tab(const struct sessions_core *core, uint32_t tab,
                                                const struct sessions_sort_criteria *crit) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    struct sessions_id_list l = {0};
    if (w != nullptr) {
        l = sessions_id_list_copy(core->a, &w->panes);
    }
    sort_panes_list(core, &l, crit);
    return l;
}

static const struct sessions_tab *sort_winlink_tab(const struct sessions_core *core, struct sessions_winlink_ref r) {
    const struct sessions_session *s = sessions_core_session(core, r.session);
    const struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, r.idx);
    const struct sessions_tab *t = wl == nullptr ? nullptr : sessions_core_tab(core, wl->tab);
    if (t == nullptr) {
        fault("sort: no winlink $%u:%u", r.session, r.idx);
    }
    return t;
}

static int sort_winlink_cmp_refs(const struct sessions_core *core, const struct sessions_sort_criteria *crit,
                                 struct sessions_winlink_ref a, struct sessions_winlink_ref b) {
    const struct sessions_tab *wa = sort_winlink_tab(core, a);
    const struct sessions_tab *wb = sort_winlink_tab(core, b);
    int r = 0;
    switch (crit->order) {
    case SESSIONS_SORT_INDEX:
        r = sort_diff_sign(a.idx, b.idx);
        break;
    case SESSIONS_SORT_CREATION:
        r = sort_cmp_i64(wb->created, wa->created);
        break;
    case SESSIONS_SORT_ACTIVITY:
        r = sort_cmp_i64(wb->activity, wa->activity);
        break;
    case SESSIONS_SORT_NAME:
        r = sort_bytes_cmp(buf_str(&wa->name), buf_str(&wb->name));
        break;
    case SESSIONS_SORT_SIZE:
        r = sort_diff_sign(wa->sx * wa->sy, wb->sx * wb->sy);
        break;
    case SESSIONS_SORT_ORDER:
    case SESSIONS_SORT_END:
        break;
    }
    return r != 0 ? r : sort_bytes_cmp(buf_str(&wa->name), buf_str(&wb->name));
}

static int sort_winlink_cmp(const void *a, const void *b, void *context) {
    const struct sort_context *ctx = context;
    return sort_winlink_cmp_refs(ctx->core, ctx->crit, *(const struct sessions_winlink_ref *)a,
                                 *(const struct sessions_winlink_ref *)b);
}

bool sessions_sort_would_tree_swap(const struct sessions_core *core, const struct sessions_sort_criteria *crit,
                                   struct sessions_winlink_ref a, struct sessions_winlink_ref b) {
    if (crit->order == SESSIONS_SORT_INDEX) {
        return false;
    }
    return sort_winlink_cmp_refs(core, crit, a, b) != 0;
}

// A growing array of winlink refs.
struct sort_refs {
    struct sessions_winlink_ref *items;
    size_t len;
    size_t cap;
};

static void sort_refs_push(struct allocator *a, struct sort_refs *l, struct sessions_winlink_ref r) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC(a, struct sessions_winlink_ref, cap) : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len] = r;
    l->len++;
}

static void sort_session_winlinks(const struct sessions_core *core, uint32_t session, struct sort_refs *l) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        sort_refs_push(core->a, l, (struct sessions_winlink_ref){.session = session, .idx = wl->idx});
    }
}

// The refs sorted, trimmed to their count (nullptr for none) for the caller to drop.
static struct sessions_winlink_ref *sort_refs_finish(const struct sessions_core *core, struct sort_refs *l,
                                                     const struct sessions_sort_criteria *crit, size_t *count) {
    struct sort_context ctx = {.core = core, .crit = crit};
    sessions_sort_by(l->items, l->len, sizeof *l->items, crit, sort_winlink_cmp, &ctx);
    *count = l->len;
    if (l->len == 0) {
        if (l->cap != 0) {
            ALLOC_DROP(core->a, l->items, l->cap);
        }
        return nullptr;
    }
    if (l->cap != l->len) {
        l->items = ALLOC_RESIZE(core->a, l->items, l->cap, l->len);
    }
    return l->items;
}

struct sessions_winlink_ref *sessions_sort_winlinks(const struct sessions_core *core,
                                                    const struct sessions_sort_criteria *crit, size_t *count) {
    struct sort_refs l = {0};
    struct sessions_id_list sessions = sessions_session_by_name(core);
    for (size_t i = 0; i < sessions.len; i++) {
        sort_session_winlinks(core, sessions.items[i], &l);
    }
    sessions_id_list_drop(core->a, &sessions);
    return sort_refs_finish(core, &l, crit, count);
}

struct sessions_winlink_ref *sessions_sort_winlinks_session(const struct sessions_core *core, uint32_t session,
                                                            const struct sessions_sort_criteria *crit,
                                                            size_t *count) {
    struct sort_refs l = {0};
    sort_session_winlinks(core, session, &l);
    return sort_refs_finish(core, &l, crit, count);
}

static int sort_client_cmp(const void *a, const void *b, void *context) {
    const struct sort_context *ctx = context;
    struct sessions_client_sort_key ka = sessions_client_sort_key(sessions_core_client(ctx->core, *(const uint32_t *)a));
    struct sessions_client_sort_key kb = sessions_client_sort_key(sessions_core_client(ctx->core, *(const uint32_t *)b));
    int r = 0;
    switch (ctx->crit->order) {
    case SESSIONS_SORT_NAME:
        r = sort_bytes_cmp(ka.name, kb.name);
        break;
    case SESSIONS_SORT_SIZE:
        r = sort_diff_sign(ka.sx, kb.sx);
        if (r == 0) {
            r = sort_diff_sign(ka.sy, kb.sy);
        }
        break;
    case SESSIONS_SORT_CREATION:
        r = sort_cmp_i64(ka.created, kb.created);
        break;
    case SESSIONS_SORT_ACTIVITY:
        r = sort_cmp_i64(kb.activity, ka.activity);
        break;
    case SESSIONS_SORT_INDEX:
    case SESSIONS_SORT_ORDER:
    case SESSIONS_SORT_END:
        break;
    }
    return r != 0 ? r : sort_bytes_cmp(ka.name, kb.name);
}

struct sessions_id_list sessions_sort_clients(const struct sessions_core *core, const struct sessions_sort_criteria *crit) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        if ((sessions_client_flags(e->client) & SESSIONS_CLIENT_IDENTIFIED) != 0) {
            sessions_id_list_push(core->a, &l, e->id);
        }
    }
    struct sort_context ctx = {.core = core, .crit = crit};
    sessions_sort_by(l.items, l.len, sizeof *l.items, crit, sort_client_cmp, &ctx);
    return l;
}

static int sort_buffer_cmp(const void *a, const void *b, void *context) {
    const struct sort_context *ctx = context;
    const struct sessions_paste_buffer *pa = *(const struct sessions_paste_buffer *const *)a;
    const struct sessions_paste_buffer *pb = *(const struct sessions_paste_buffer *const *)b;
    int r = 0;
    switch (ctx->crit->order) {
    case SESSIONS_SORT_NAME:
        r = sort_bytes_cmp(buf_str(&pa->name), buf_str(&pb->name));
        break;
    case SESSIONS_SORT_CREATION:
        r = sort_diff_sign(pa->order, pb->order);
        break;
    case SESSIONS_SORT_SIZE:
        r = sort_diff_sign((uint32_t)pa->data.len, (uint32_t)pb->data.len);
        break;
    case SESSIONS_SORT_ACTIVITY:
    case SESSIONS_SORT_INDEX:
    case SESSIONS_SORT_ORDER:
    case SESSIONS_SORT_END:
        break;
    }
    return r != 0 ? r : sort_bytes_cmp(buf_str(&pa->name), buf_str(&pb->name));
}

const struct sessions_paste_buffer **sessions_sort_buffers(const struct sessions_core *core,
                                                           const struct sessions_sort_criteria *crit, size_t *count) {
    const struct sessions_paste_buffer **l = sessions_paste_walk(core->buffers, count);
    struct sort_context ctx = {.core = core, .crit = crit};
    sessions_sort_by((void *)l, *count, sizeof *l, crit, sort_buffer_cmp, &ctx);
    return l;
}
