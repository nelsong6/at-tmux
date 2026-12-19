// More of what an app asks of the core as calls (calls_pane.h): a pane's hook that calls a function, a pane's captured
// lines, a sound for a pane, and a channel that tells a ready (and a wait on one). As calls.c: arguments and results
// in a struct on the asking thread's stack, the work on the core's thread, nothing waited for there.
#include "sessions/calls_pane.h"

#include "sessions/answer.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/options.h"
#include "sessions/pane.h"

#include "vt/grid.h"
#include "vt/screen.h"

#include "platform.h"

#include <inttypes.h>
#include <stdatomic.h>

// What every call's work sets: how it failed, if it did.
struct pane_done {
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
};

static void pane_fail(struct pane_done *d, enum sessions_call_failure kind, str why) {
    d->failed = true;
    d->kind = kind;
    error_set(&d->error, "%.*s", (int)why.len, why.ptr);
}

// Runs work on the core through line, data's first member its pane_done; its failure, or the line's, into err.
STATUS static enum status pane_run(struct sessions_door_line *line, void (*work)(struct sessions_core *, void *),
                                   void *data, struct sessions_call_error *err) {
    struct pane_done *d = data;
    if (line == nullptr || !sessions_door_line_run(line, work, data)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (d->failed) {
        err->kind = d->kind;
        err->error = d->error;
        return status_failed;
    }
    return status_ok;
}

// The pane, or the call told there is none.
static struct sessions_pane *pane_of(struct sessions_core *core, uint32_t pane, struct pane_done *d) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        pane_fail(d, sessions_call_not_found, STR("no such pane"));
    }
    return p;
}

// --- A pane's hook

struct hook_call {
    struct pane_done done;
    uint32_t pane;
    str hook;
    sessions_call_fn *fn;
    const char *name;
};

static void hook_work(struct sessions_core *core, void *data) {
    struct hook_call *c = data;
    if (pane_of(core, c->pane, &c->done) == nullptr) {
        return;
    }
    const struct sessions_option_entry *entry = sessions_options_table_find(core, c->hook);
    if (entry == nullptr || (entry->flags & SESSIONS_OPTION_IS_HOOK) == 0) {
        pane_fail(&c->done, sessions_call_failed, STR("no such hook"));
        return;
    }
    struct sessions_place place = {.kind = SESSIONS_PLACE_PANE, .id = c->pane};
    const struct sessions_options *oo = sessions_options_at(core, place);
    sessions_options_change_begin(core);
    if (oo == nullptr || sessions_options_get_only(oo, c->hook) == nullptr) {
        sessions_options_empty(core, place, entry);
    }
    sessions_options_array_clear(core, place, c->hook);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(core->a, &actions, sessions_action_call(core->a, c->name, c->fn, nullptr, 0));
    struct error why;
    if (sessions_options_array_add_commands(core, place, c->hook, nullptr, &actions, &why) != status_ok) {
        pane_fail(&c->done, sessions_call_failed, error_text(&why));
    }
    sessions_actions_drop(core->a, &actions);
    sessions_options_change_end(core);
}

enum status sessions_call_pane_hook(struct sessions_door_line *line, uint32_t pane, str hook, sessions_call_fn *fn,
                                    const char *name, struct sessions_call_error *err) {
    struct hook_call c = {.pane = pane, .hook = hook, .fn = fn, .name = name};
    return pane_run(line, hook_work, &c, err);
}

// --- A pane's lines

struct capture_call {
    struct pane_done done;
    uint32_t pane;
    const struct sessions_call_capture *how;
    struct allocator *a;
    struct lang_captured *out;
};

static void capture_work(struct sessions_core *core, void *data) {
    struct capture_call *c = data;
    const struct sessions_pane *p = pane_of(core, c->pane, &c->done);
    if (p == nullptr) {
        return;
    }
    const struct sessions_call_capture *how = c->how;
    const struct vt_screen *s = &p->base;
    const struct vt_grid *gd = &p->base.grid;
    struct sessions_capture_lines lines = {
        .has_start = how->has_start, .start = how->start, .has_end = how->has_end, .end = how->end};
    uint32_t top;
    uint32_t bottom;
    sessions_capture_range(&lines, gd->hsize, gd->sy, &top, &bottom);
    int flags = 0;
    if (how->cells) {
        flags |= VT_GRID_STRING_WITH_SEQUENCES;
    }
    if (!how->join && !how->trim_trailing) {
        flags |= VT_GRID_STRING_EMPTY_CELLS;
    }
    if (!how->join && !how->keep_spaces) {
        flags |= VT_GRID_STRING_TRIM_SPACES;
    }
    struct buf text;
    buf_init(&text, core->a);
    struct vt_grid_last_cell last = {0};
    for (uint32_t i = top; i <= bottom; i++) {
        vt_grid_string_cells(gd, 0, i, gd->sx, &last, flags, s->hyperlinks, &text);
        const struct vt_grid_line *gl = vt_grid_peek_line(gd, i);
        bool wrapped = gl != nullptr && (gl->flags & VT_GRID_LINE_WRAPPED) != 0;
        if (!how->join || !wrapped) {
            buf_put_byte(&text, '\n');
        }
    }
    struct lang_answer *answer = sessions_answer_captured(core->a, buf_str(&text));
    const struct lang_captured *got = lang_answer_get_captured(answer);
    c->out = got != nullptr ? lang_copy(c->a, &lang_captured_desc, got) : lang_new(c->a, &lang_captured_desc);
    lang_free(core->a, &lang_answer_desc, answer);
    buf_drop(&text);
}

enum status sessions_call_pane_capture(struct sessions_door_line *line, uint32_t pane,
                                       const struct sessions_call_capture *how, struct allocator *a,
                                       struct lang_captured **out, struct sessions_call_error *err) {
    struct capture_call c = {.pane = pane, .how = how, .a = a};
    enum status s = pane_run(line, capture_work, &c, err);
    *out = c.out;
    return s;
}

// --- A sound

struct sound_call {
    struct pane_done done;
    bool has_pane;
    uint32_t pane;
    str path;
    const str *reason;
};

static void sound_work(struct sessions_core *core, void *data) {
    struct sound_call *c = data;
    bool has_tab = false;
    uint32_t tab = 0;
    if (c->has_pane) {
        const struct sessions_pane *p = pane_of(core, c->pane, &c->done);
        if (p == nullptr) {
            return;
        }
        has_tab = true;
        tab = p->tab;
    }
    struct error why;
    if (sessions_sound_play_for(core, has_tab, tab, c->path, c->reason, &why) != status_ok) {
        pane_fail(&c->done, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_sound(struct sessions_door_line *line, bool has_pane, uint32_t pane, str path,
                                const str *reason, struct sessions_call_error *err) {
    struct sound_call c = {.has_pane = has_pane, .pane = pane, .path = path, .reason = reason};
    return pane_run(line, sound_work, &c, err);
}

// --- A channel that tells a ready, and a wait on one

// Each tell's token, apart from requests' tickets (small numbers): the top bit set.
static _Atomic uint64_t channel_next = 1;

// What a tell has heard, set on the core's thread once.
enum channel_heard : uint8_t {
    CHANNEL_TELL_WAITING,
    CHANNEL_TELL_SIGNALLED,
    CHANNEL_TELL_CORE_ENDED,
};

struct sessions_channel_tell {
    struct allocator *a;
    struct retry_ready *ready;
    uint64_t token;
    _Atomic uint8_t heard;
};

struct channel_call {
    struct pane_done done;
    str channel;
    struct sessions_channel_tell *tell;
};

// On the core, as the channel is signalled or the core ends: heard, then the ready told. The app frees the tell only
// after a call of its own has run on the core (sessions_call_channel_tell_end), so never while this runs.
static void channel_told_now(struct sessions_core *core, uint64_t token, void *data, bool done) {
    (void)core;
    (void)token;
    struct sessions_channel_tell *t = data;
    atomic_store(&t->heard, done ? CHANNEL_TELL_SIGNALLED : CHANNEL_TELL_CORE_ENDED);
    retry_ready_tell(t->ready);
}

static void channel_tell_work(struct sessions_core *core, void *data) {
    struct channel_call *c = data;
    struct sessions_channel_tell *t = c->tell;
    if (sessions_channel_tool(core, c->channel, false, t->token, channel_told_now, t)) {
        atomic_store(&t->heard, CHANNEL_TELL_SIGNALLED); // signalled before: its signal taken now
    }
}

static void channel_untell_work(struct sessions_core *core, void *data) {
    struct channel_call *c = data;
    (void)sessions_channel_cancel(core, c->tell->token);
}

enum status sessions_call_channel_tell(struct sessions_door_line *line, str channel, struct retry_ready *ready,
                                       struct sessions_channel_tell **out, struct sessions_call_error *err) {
    *out = nullptr;
    struct allocator *a = alloc_heap();
    struct sessions_channel_tell *t = ALLOC_ZEROED(a, struct sessions_channel_tell, 1);
    t->a = a;
    t->ready = ready;
    t->token = atomic_fetch_add(&channel_next, 1) | (UINT64_C(1) << 63);
    atomic_store(&t->heard, CHANNEL_TELL_WAITING);
    struct channel_call c = {.channel = channel, .tell = t};
    if (pane_run(line, channel_tell_work, &c, err) != status_ok) {
        ALLOC_DROP(a, t, 1);
        return status_failed;
    }
    *out = t;
    return status_ok;
}

bool sessions_channel_told(const struct sessions_channel_tell *t, bool *signalled) {
    uint8_t heard = atomic_load(&t->heard);
    if (signalled != nullptr) {
        *signalled = heard == CHANNEL_TELL_SIGNALLED;
    }
    return heard != CHANNEL_TELL_WAITING;
}

bool sessions_call_channel_tell_end(struct sessions_door_line *line, struct sessions_channel_tell *t) {
    // Run on the core even once told: a tell running there now has ended when this has. A line refused is a core
    // past its door's end, whose channels tell nobody again.
    struct channel_call c = {.tell = t};
    struct sessions_call_error ignored;
    (void)pane_run(line, channel_untell_work, &c, &ignored);
    bool signalled = false;
    (void)sessions_channel_told(t, &signalled);
    ALLOC_DROP(t->a, t, 1);
    return signalled;
}

static bool channel_tell_heard(void *t) {
    return sessions_channel_told(t, nullptr);
}

enum status sessions_call_channel_wait(struct sessions_door_line *line, str channel, uint64_t until, bool *signalled,
                                       struct sessions_call_error *err) {
    *signalled = false;
    struct retry_ready *ready = retry_ready_new();
    struct sessions_channel_tell *t = nullptr;
    enum status s = sessions_call_channel_tell(line, channel, ready, &t, err);
    if (s == status_ok) {
        // Its time up is no failure: *signalled says it.
        struct error waited;
        (void)retry_ready_wait_until(ready, channel, until, nullptr, channel_tell_heard, t, &waited);
        *signalled = sessions_call_channel_tell_end(line, t);
    }
    retry_ready_free(ready);
    return s;
}
