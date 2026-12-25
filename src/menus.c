// Menus in panes (menus.h): the mode that shows one, the main menu's tab, and what opens and closes them.
#include "sessions/menus.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/job.h"
#include "sessions/log.h"
#include "sessions/mouse.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/pieces.h"
#include "sessions/popup.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"
#include "sessions/typed.h"
#include "sessions/ui.h"
#include "vt/screen.h"

// A cancelled menu's status, as Escape in fzt.
#define MENUS_CANCELLED 130
// The smallest box worth opening in a pane big enough for it.
#define MENUS_LEAST_COLS 40U
#define MENUS_LEAST_ROWS 12U

// A menu up in a pane. The list holds it, and so does its pane's mode, which may be freed first (the pane closed, or
// put back by something else) with no core to act on: it says so in gone, and the next look ends the menu.
struct menus_menu {
    struct allocator *a;
    size_t refs;
    uint32_t pane;
    uint32_t job;
    bool has_job;
    bool main;
    bool gone;
    bool moved; // the pane's size changed
    bool ended; // it failed, and shows what it printed until a key
    int32_t status;
    enum vt_box_lines lines;
    // Its box in the pane: as asked, and as it is.
    uint32_t want_sx, want_sy;
    uint32_t x, y, sx, sy;
    struct vt_screen inner; // what it draws
    struct vt_screen shown; // the pane with it on
    struct lang_picker_answer *pick;
    struct buf output;
    struct sessions_menus_callback cb;
};

// The menus up, and the main menu's tab.
struct menus_state {
    struct menus_menu **items;
    size_t n;
    size_t cap;
    bool has_tab;
    uint32_t tab;
    uint32_t session;
    uint32_t from_tab;
    uint32_t from_pane;
};

static void menus_unref(struct menus_menu *m) {
    if (--m->refs != 0) {
        return;
    }
    struct allocator *a = m->a;
    if (m->cb.drop != nullptr) {
        m->cb.drop(a, m->cb.data);
    }
    vt_screen_drop(&m->inner);
    vt_screen_drop(&m->shown);
    lang_free(a, &lang_picker_answer_desc, m->pick);
    buf_drop(&m->output);
    ALLOC_DROP(a, m, 1);
}

static void menus_drop(struct allocator *a, void *state) {
    struct menus_state *s = state;
    for (size_t i = 0; i < s->n; i++) {
        menus_unref(s->items[i]);
    }
    if (s->cap != 0) {
        ALLOC_DROP(a, s->items, s->cap);
    }
}

static const struct sessions_piece_type menus_type = SESSIONS_PIECE_TYPE(struct menus_state, nullptr, menus_drop);

static struct menus_state *menus_of(struct sessions_core *core) {
    return sessions_core_piece_or_default(core, &menus_type);
}

static struct menus_menu *menus_in(struct sessions_core *core, uint32_t pane) {
    struct menus_state *s = menus_of(core);
    for (size_t i = 0; i < s->n; i++) {
        if (s->items[i]->pane == pane && !s->items[i]->gone) {
            return s->items[i];
        }
    }
    return nullptr;
}

// --- Its picture -----------------------------------------------------------------------------------

static uint32_t menus_border(const struct menus_menu *m) {
    return m->lines == VT_BOX_LINES_NONE ? 0 : 1;
}

// Places the box in a pane sx by sy: as asked, never too small to use, never past the pane.
static void menus_place(struct menus_menu *m, uint32_t sx, uint32_t sy) {
    if (m->main) {
        m->x = m->y = 0;
        m->sx = sx;
        m->sy = sy;
        return;
    }
    uint32_t w = m->want_sx > MENUS_LEAST_COLS ? m->want_sx : MENUS_LEAST_COLS;
    uint32_t h = m->want_sy > MENUS_LEAST_ROWS ? m->want_sy : MENUS_LEAST_ROWS;
    m->sx = w < sx ? w : sx;
    m->sy = h < sy ? h : sy;
    m->x = (sx - m->sx) / 2;
    m->y = (sy - m->sy) / 2;
}

static void menus_inside(const struct menus_menu *m, uint32_t *sx, uint32_t *sy) {
    uint32_t edge = menus_border(m) * 2;
    *sx = m->sx > edge ? m->sx - edge : 1;
    *sy = m->sy > edge ? m->sy - edge : 1;
}

// The pane as it is under the menu, the box, and the menu in it, drawn whole.
static void menus_compose(struct sessions_core *core, struct menus_menu *m) {
    struct sessions_pane *p = sessions_core_pane(core, m->pane);
    if (p == nullptr || m->gone) {
        return;
    }
    uint32_t sx;
    uint32_t sy;
    menus_inside(m, &sx, &sy);
    uint32_t edge = menus_border(m);
    struct vt_write_target t = {.screen = &m->shown};
    struct vt_screen_write w;
    vt_screen_write_start(&w, &t);
    vt_screen_write_clear_screen(&w, &t, 8);
    if (!m->main) {
        vt_screen_write_cursor_move(&w, &t, 0, 0, false);
        vt_screen_write_fast_copy(&w, &t, &p->base, 0, p->base.grid.hsize, p->base.grid.sx, p->base.grid.sy);
    }
    if (edge != 0 && m->sx > 2 && m->sy > 2) {
        vt_screen_write_cursor_move(&w, &t, (int32_t)m->x, (int32_t)m->y, false);
        struct vt_grid_cell gc = vt_grid_default_cell;
        vt_screen_write_box(&w, &t, m->sx, m->sy, m->lines, &gc, nullptr, nullptr);
    }
    vt_screen_write_cursor_move(&w, &t, (int32_t)(m->x + edge), (int32_t)(m->y + edge), false);
    vt_screen_write_fast_copy(&w, &t, &m->inner, 0, m->inner.grid.hsize, sx, sy);
    vt_screen_write_cursor_move(&w, &t, (int32_t)(m->x + edge + m->inner.cx), (int32_t)(m->y + edge + m->inner.cy),
                                false);
    vt_screen_write_stop(&w, &t);
    m->shown.mode = (m->shown.mode & ~VT_MODE_CURSOR) | (m->inner.mode & VT_MODE_CURSOR);
    p->flags |= SESSIONS_PANE_REDRAW;
}

// --- The mode --------------------------------------------------------------------------------------

static const struct vt_screen *menus_mode_screen(const struct sessions_mode *mode) {
    const struct menus_menu *m = mode->data;
    return &m->shown;
}

static void menus_mode_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy) {
    struct menus_menu *m = mode->data;
    vt_screen_resize(&m->shown, sx, sy, false);
    menus_place(m, sx, sy);
    m->moved = true;
}

static void menus_mode_free(struct sessions_mode *mode) {
    struct menus_menu *m = mode->data;
    m->gone = true;
    menus_unref(m);
}

static void menus_end(struct sessions_core *core, struct menus_menu *m, bool back);

static void menus_mode_key(struct sessions_core *core, struct sessions_mode *mode, const struct sessions_mode_key *key) {
    struct menus_menu *m = mode->data;
    bool mouse = platform_key_is_mouse(key->key);
    if (m->ended) {
        if (!mouse) {
            menus_end(core, m, true);
        }
        return;
    }
    struct lang_menu_input *input = lang_new(core->a, &lang_menu_input_desc);
    if (mouse) {
        uint32_t x;
        uint32_t y;
        uint32_t sx;
        uint32_t sy;
        menus_inside(m, &sx, &sy);
        uint32_t edge = menus_border(m);
        if (key->mouse != nullptr && sessions_mouse_at(core, m->pane, key->mouse, false, &x, &y) && x >= m->x + edge &&
            y >= m->y + edge && x < m->x + edge + sx && y < m->y + edge + sy) {
            lang_menu_input_set_mouse(
                input, sessions_typed_mouse(core->a, key->mouse, x - m->x - edge, y - m->y - edge));
        }
    } else {
        struct lang_key *k;
        if (sessions_typed_key(core->a, key->key, &k)) {
            lang_menu_input_set_key(input, k);
        }
    }
    sessions_job_resident_input(core, m->job, input);
}

static const struct sessions_mode_ops menus_mode_ops = {
    .name = STR("menu-mode"),
    .key = menus_mode_key,
    .resize = menus_mode_resize,
    .screen = menus_mode_screen,
    .free = menus_mode_free,
};

// --- The main menu's tab -----------------------------------------------------------------------------

bool sessions_menus_is_main(const struct sessions_core *core, uint32_t tab) {
    const struct menus_state *s = sessions_core_piece(core, &menus_type);
    return s != nullptr && s->has_tab && s->tab == tab;
}

bool sessions_menus_target(const struct sessions_core *core, uint32_t tab, struct sessions_found *target) {
    if (!sessions_menus_is_main(core, tab)) {
        return false;
    }
    const struct menus_state *s = sessions_core_piece(core, &menus_type);
    const struct sessions_session *ss = sessions_core_session(core, s->session);
    const struct sessions_pane *p = sessions_core_pane(core, s->from_pane);
    uint32_t idx;
    if (ss != nullptr && p != nullptr && sessions_winlink_find_by_tab(ss, p->tab, &idx) &&
        sessions_find_from_winlink_pane(core, s->session, idx, s->from_pane, target)) {
        return true;
    }
    if (ss != nullptr && sessions_winlink_find_by_tab(ss, s->from_tab, &idx) &&
        sessions_find_from_winlink(core, s->session, idx, target)) {
        return true;
    }
    return false;
}

// The main menu's tab goes; back: to the tab it was opened from, when he is still on the menu's.
static void menus_tab_close(struct sessions_core *core, bool back) {
    struct menus_state *s = menus_of(core);
    if (!s->has_tab) {
        return;
    }
    uint32_t tab = s->tab;
    struct sessions_found from;
    const struct sessions_session *ss = sessions_core_session(core, s->session);
    uint32_t now;
    bool on_it = ss != nullptr && sessions_session_current_tab(ss, &now) && now == tab;
    if (back && on_it && sessions_menus_target(core, tab, &from) && from.has_tab_index &&
        sessions_session_set_current(core, s->session, &from.tab_index) == 0) {
        sessions_server_redraw_session(core, s->session);
    }
    s->has_tab = false;
    if (sessions_core_tab(core, tab) != nullptr) {
        sessions_server_kill_window(core, tab, true);
    }
}

// --- Its end ---------------------------------------------------------------------------------------

// The menu goes: from its pane, its program told if it goes on, and its opener answered.
static void menus_end(struct sessions_core *core, struct menus_menu *m, bool back) {
    struct menus_state *s = menus_of(core);
    for (size_t i = 0; i < s->n; i++) {
        if (s->items[i] == m) {
            s->items[i] = s->items[--s->n];
            break;
        }
    }
    if (m->has_job) {
        m->has_job = false;
        sessions_job_free(core, m->job);
    }
    while (!m->gone) {
        const struct sessions_pane *p = sessions_core_pane(core, m->pane);
        if (p == nullptr || p->nmodes == 0) {
            break;
        }
        sessions_pane_reset_mode(core, m->pane); // copy mode over it goes with it
    }
    if (m->main) {
        menus_tab_close(core, back);
    }
    struct sessions_menus_callback cb = m->cb;
    m->cb = (struct sessions_menus_callback){0};
    if (cb.closed != nullptr) {
        cb.closed(core, m->status, m->pick, buf_str(&m->output), cb.data);
    }
    if (cb.drop != nullptr) {
        cb.drop(core->a, cb.data);
    }
    menus_unref(m);
}

static void menus_job_draw(struct sessions_core *core, uint32_t job, const struct lang_draw *draw, void *data) {
    (void)job;
    struct menus_menu *m = data;
    struct vt_write_target t = {.screen = &m->inner};
    struct vt_screen_write w;
    vt_screen_write_start(&w, &t);
    sessions_typed_draw(&w, &t, draw, nullptr, nullptr);
    vt_screen_write_stop(&w, &t);
    menus_compose(core, m);
}

static void menus_job_complete(struct sessions_core *core, uint32_t job, void *data) {
    struct menus_menu *m = data;
    struct platform_exit_status st = {platform_exit_code, 1};
    (void)sessions_job_status(core, job, &st);
    sessions_job_take_input(core, job, &m->output);
    m->pick = sessions_job_resident_take_pick(core, job);
    m->has_job = false; // freed by its end
    m->status = st.code;
    if (st.code != 0 && st.code != MENUS_CANCELLED) {
        m->ended = true; // what it printed stays until a key, so the failure is seen
        return;
    }
    menus_end(core, m, true);
}

// --- Opening ---------------------------------------------------------------------------------------

static void menus_callback_drop(struct sessions_core *core, const struct sessions_menus_callback *cb) {
    if (cb->drop != nullptr) {
        cb->drop(core->a, cb->data);
    }
}

// The menu up in pane, for over; cb is taken once it is, and only then.
STATUS static enum status menus_start(struct sessions_core *core, uint32_t pane, uint32_t over, bool main,
                                      const struct sessions_menus_spec *spec, const struct sessions_menus_callback *cb,
                                      struct error *err) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (spec->argc == 0 && spec->run == nullptr)) {
        error_set(err, "there is no pane to show the menu in");
        return status_failed;
    }
    struct menus_menu *m = ALLOC_ZEROED(core->a, struct menus_menu, 1);
    m->a = core->a;
    m->refs = 1;
    m->pane = pane;
    m->main = main;
    m->status = MENUS_CANCELLED;
    m->lines = main ? VT_BOX_LINES_NONE : spec->lines;
    if (m->lines == VT_BOX_LINES_DEFAULT) {
        m->lines = sessions_popup_lines(core, p->tab);
    }
    m->want_sx = spec->sx;
    m->want_sy = spec->sy;
    buf_init(&m->output, core->a);
    menus_place(m, p->sx, p->sy);
    uint32_t sx;
    uint32_t sy;
    menus_inside(m, &sx, &sy);
    vt_screen_init(&m->inner, core->a, sx, sy, 0);
    vt_screen_init(&m->shown, core->a, p->sx, p->sy, 0);
    m->inner.mode &= ~VT_MODE_CURSOR;
    struct sessions_job_callbacks jcb = {.complete = menus_job_complete, .draw = menus_job_draw, .data = m};
    bool typed = spec->run != nullptr;
    struct sessions_job_resident menu = {
        .program = typed ? STR("") : spec->argv[0],
        .argv = typed ? nullptr : &spec->argv[1],
        .argc = typed ? 0 : spec->argc - 1,
        .run = spec->run,
        .cwd = spec->cwd,
        .sx = sx,
        .sy = sy,
        .rows = spec->rows,
        .row_count = spec->row_count,
    };
    if (!sessions_job_run_resident(core, &menu, &jcb, &m->job)) {
        if (typed) {
            struct buf name;
            buf_init(&name, core->a);
            lang_case_name(&lang_app_run_desc, spec->run->run_case, &name);
            // A case this build has no name for is another build's, side by side with it in a release.
            if (name.len == 0) {
                buf_put(&name, STR("the menu asked for, which is another build's"));
            }
            error_set(err, "no app of this ix draws %.*s", (int)name.len, name.ptr);
            buf_drop(&name);
        } else {
            error_set(err, "no app draws %.*s's menus", (int)spec->argv[0].len, spec->argv[0].ptr);
        }
        menus_unref(m);
        return status_failed;
    }
    m->has_job = true;
    m->cb = *cb;
    sessions_job_set_pane(core, m->job, over + 1);
    struct menus_state *s = menus_of(core);
    if (s->n == s->cap) {
        size_t cap = s->cap == 0 ? 4 : s->cap * 2;
        s->items = s->cap == 0 ? ALLOC(core->a, struct menus_menu *, cap) : ALLOC_RESIZE(core->a, s->items, s->cap, cap);
        s->cap = cap;
    }
    s->items[s->n++] = m;
    m->refs++;
    (void)sessions_pane_set_mode(core, pane, sessions_mode_new(core->a, &menus_mode_ops, m));
    menus_compose(core, m);
    return status_ok;
}

STATUS enum status sessions_menus_open_in(struct sessions_core *core, uint32_t pane,
                                          const struct sessions_menus_spec *spec,
                                          const struct sessions_menus_callback *cb, struct error *err) {
    enum status s = status_failed;
    if (menus_in(core, pane) != nullptr) {
        error_set(err, "a menu is already open in this pane");
    } else {
        sessions_pane_reset_mode_all(core, pane);
        s = menus_start(core, pane, pane, false, spec, cb, err);
    }
    if (s != status_ok) {
        menus_callback_drop(core, cb);
    }
    return s;
}

// A tab named menu right after target's, with nothing running in it, and the client on it.
STATUS static enum status menus_tab_new(struct sessions_core *core, const struct sessions_found *target,
                                        uint32_t client, uint32_t *pane, struct error *err) {
    uint32_t idx;
    if (!target->has_tab_index || !sessions_winlink_shuffle_up(core, target->session, &target->tab_index, false, &idx)) {
        error_set(err, "there is no place for the menu's tab");
        return status_failed;
    }
    str name = STR("menu");
    struct sessions_spawn_context sc = sessions_spawn_context(target->session);
    sc.client = &client;
    sc.target_session = &target->session;
    sc.tc = &client;
    sc.command = "the main menu";
    sc.name = &name;
    sc.idx = (int32_t)idx;
    sc.flags = SESSIONS_SPAWN_EMPTY;
    uint32_t wl;
    if (sessions_spawn_window(core, &sc, &wl, err) != status_ok) {
        return status_failed;
    }
    const struct sessions_session *ss = sessions_core_session(core, target->session);
    const struct sessions_winlink *link = ss == nullptr ? nullptr : sessions_session_winlink(ss, wl);
    const struct sessions_tab *t = link == nullptr ? nullptr : sessions_core_tab(core, link->tab);
    if (t == nullptr || !sessions_tab_active_pane(t, pane)) {
        error_set(err, "the menu's tab closed as it opened");
        return status_failed;
    }
    struct menus_state *s = menus_of(core);
    s->has_tab = true;
    s->tab = t->id;
    s->session = target->session;
    s->from_tab = target->tab;
    s->from_pane = target->pane;
    (void)sessions_session_set_current(core, target->session, &wl);
    sessions_resize_recalculate_sizes(core);
    sessions_server_redraw_session(core, target->session);
    return status_ok;
}

STATUS enum status sessions_menus_open_tab(struct sessions_core *core, const struct sessions_found *target,
                                           uint32_t client,
                                           const struct sessions_menus_spec *spec,
                                           const struct sessions_menus_callback *cb, struct error *err) {
    struct menus_state *s = menus_of(core);
    struct sessions_found from = *target;
    uint32_t pane = 0;
    bool here = target->has_tab && sessions_menus_target(core, target->tab, &from);
    if (here) {
        // From the main menu itself: its pane is given to the new one.
        uint32_t tab = s->tab;
        uint32_t session = s->session;
        struct menus_menu *m = target->has_pane ? menus_in(core, target->pane) : nullptr;
        pane = target->pane;
        if (m != nullptr) {
            m->main = false; // its tab stays
            menus_end(core, m, false);
        }
        s->has_tab = true;
        s->tab = tab;
        s->session = session;
    } else {
        sessions_menus_close_main(core);
    }
    enum status st = here ? status_ok : menus_tab_new(core, &from, client, &pane, err);
    if (st == status_ok) {
        st = menus_start(core, pane, from.pane, true, spec, cb, err);
    }
    if (st != status_ok) {
        menus_tab_close(core, true);
        menus_callback_drop(core, cb);
    }
    return st;
}

// --- Closing ---------------------------------------------------------------------------------------

bool sessions_menus_close(struct sessions_core *core, uint32_t pane) {
    struct menus_menu *m = menus_in(core, pane);
    if (m == nullptr) {
        return false;
    }
    menus_end(core, m, true);
    return true;
}

bool sessions_menus_close_main(struct sessions_core *core) {
    struct menus_state *s = menus_of(core);
    if (!s->has_tab) {
        return false;
    }
    for (size_t i = 0; i < s->n; i++) {
        if (s->items[i]->main) {
            menus_end(core, s->items[i], true);
            return true;
        }
    }
    menus_tab_close(core, true);
    return true;
}

void sessions_menus_close_all(struct sessions_core *core) {
    struct menus_state *s = menus_of(core);
    while (s->n != 0) {
        struct menus_menu *m = s->items[0];
        // Its opener is told it wasn't the person who closed it, unless he had picked by then.
        if (m->pick == nullptr) {
            m->pick = lang_new(core->a, &lang_picker_answer_desc);
            m->pick->withdrawn = true;
        }
        menus_end(core, m, true);
    }
    menus_tab_close(core, true);
}

bool sessions_menus_up(const struct sessions_core *core) {
    const struct menus_state *s = sessions_core_piece(core, &menus_type);
    return s != nullptr && (s->n != 0 || s->has_tab);
}

// Whether someone is looking at the tab.
static bool menus_tab_shown(const struct sessions_core *core, uint32_t tab) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        const struct sessions_session *ss =
            e->client->has_session ? sessions_core_session(core, e->client->session) : nullptr;
        uint32_t now;
        if (ss != nullptr && sessions_session_current_tab(ss, &now) && now == tab) {
            return true;
        }
    }
    return false;
}

// Each pass: a menu whose pane went ends, one whose pane changed size follows, and the main menu's tab closes once
// nobody is on it: he left it.
static void menus_look(struct sessions_core *core, const struct sessions_event *event, void *data) {
    (void)data;
    if (event->kind != SESSIONS_EVENT_LOOP_PASS && event->kind != SESSIONS_EVENT_LOOP_DONE) {
        return;
    }
    struct menus_state *s = sessions_core_piece(core, &menus_type);
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < s->n;) {
        struct menus_menu *m = s->items[i];
        if (m->gone) {
            menus_end(core, m, false);
            i = 0;
            continue;
        }
        if (m->moved) {
            m->moved = false;
            uint32_t sx;
            uint32_t sy;
            menus_inside(m, &sx, &sy);
            vt_screen_resize(&m->inner, sx, sy, false);
            if (m->has_job) {
                sessions_job_resize(core, m->job, sx, sy);
            }
            menus_compose(core, m);
        }
        i++;
    }
    if (s->has_tab && !menus_tab_shown(core, s->tab)) {
        for (size_t i = 0; i < s->n; i++) {
            if (s->items[i]->main) {
                menus_end(core, s->items[i], false);
                return;
            }
        }
        menus_tab_close(core, false);
    }
}

// --- What reaches it -------------------------------------------------------------------------------

bool sessions_menus_paste(struct sessions_core *core, uint32_t pane, bool keys, str text) {
    struct menus_menu *m = menus_in(core, pane);
    if (m == nullptr) {
        return false;
    }
    if (!keys && m->has_job && !m->ended) {
        struct lang_paste *paste = lang_new(core->a, &lang_paste_desc);
        paste->text = lang_str_copy(core->a, text);
        struct lang_menu_input *input = lang_new(core->a, &lang_menu_input_desc);
        lang_menu_input_set_paste(input, paste);
        sessions_job_resident_input(core, m->job, input);
    }
    return true;
}

void sessions_menus_under(struct sessions_core *core, uint32_t pane) {
    struct menus_menu *m = menus_in(core, pane);
    if (m != nullptr && !m->main) {
        menus_compose(core, m);
    }
}

void sessions_menus_register(struct sessions_core *core) {
    sessions_registry_listen(core->registry, (struct sessions_listener){menus_look, nullptr});
}
