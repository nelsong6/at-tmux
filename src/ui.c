// The screen's interface (the Rust's ui/mod.rs): the modes over a pane (struct window_mode, whose
// entries window.c keeps) and the screen interface's timers.
//
// From tmux's window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/ui.h"

#include "sessions/core.h"
#include "sessions/pane.h"
#include "sessions/status.h"

struct sessions_mode *sessions_mode_new(struct allocator *a, const struct sessions_mode_ops *ops, void *data) {
    struct sessions_mode *m = ALLOC(a, struct sessions_mode, 1);
    *m = (struct sessions_mode){.ops = ops, .a = a, .data = data};
    return m;
}

str sessions_mode_name(const struct sessions_mode *mode) {
    return mode->ops->name;
}

void sessions_mode_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy) {
    mode->ops->resize(mode, sx, sy);
}

void sessions_mode_free(struct sessions_mode *mode) {
    struct allocator *a = mode->a;
    mode->ops->free(mode);
    ALLOC_DROP(a, mode, 1);
}

void sessions_mode_formats(const struct sessions_mode *mode, const struct sessions_core *core,
                           struct sessions_format_tree *ft) {
    if (mode->ops->formats != nullptr) {
        mode->ops->formats(mode, core, ft);
    }
}

const struct sessions_screen *sessions_mode_screen(const struct sessions_mode *mode) {
    return mode->ops->screen(mode);
}

void sessions_mode_style_changed(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return;
    }
    struct sessions_mode *m = p->modes[0];
    if (m->ops->style_changed != nullptr) {
        m->ops->style_changed(core, m);
    }
}

bool sessions_pane_mode_key_table(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return false;
    }
    const struct sessions_mode *m = p->modes[0];
    str table;
    if (m->ops->key_table == nullptr || !m->ops->key_table(core, m, &table)) {
        return false;
    }
    buf_put(out, table);
    return true;
}

void sessions_needs_mode_key(struct sessions_core *core, uint32_t pane, uint32_t client, const uint32_t *session,
                             const uint32_t *winlink, platform_key_code key, const struct sessions_mouse *mouse) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return;
    }
    struct sessions_mode *m = p->modes[0];
    struct sessions_mode_key k = {
        .key = key,
        .mouse = mouse,
        .client = client,
        .session = session,
        .winlink = winlink,
    };
    // A mode that resets itself (the clock on any key) is freed by it, as window_pane_reset_mode
    // freed the C's mode from under its own key callback.
    m->ops->key(core, m, &k);
}

void sessions_ui_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    switch (kind) {
    case SESSIONS_TIMER_STATUS:
        sessions_status_timer_fired(core, n);
        break;
    case SESSIONS_TIMER_MESSAGE:
        sessions_status_message_clear(core, n);
        break;
    case SESSIONS_TIMER_SESSIONS_RELAYOUT:
        sessions_status_sessions_relayout(core);
        break;
    case SESSIONS_TIMER_CLOCK: {
        // The pane's first mode, if it is still the clock.
        struct sessions_pane *p = sessions_core_pane(core, n);
        if (p == nullptr || p->nmodes == 0 || !str_eq(sessions_mode_name(p->modes[0]), STR("clock-mode"))) {
            return;
        }
        struct sessions_mode *m = p->modes[0];
        if (m->ops->timer != nullptr) {
            m->ops->timer(core, m);
        }
        break;
    }
    default:
        break;
    }
}
