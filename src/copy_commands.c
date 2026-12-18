// Copy mode's commands (window-copy.c's window_copy_cmd_table and window_copy_command; the Rust's
// ui/copy/commands.rs): what send-keys -X runs in copy or view mode, each with its flags and
// argument count, and whether it clears the search marks.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "vt/grid_reader.h"
#include "sessions/keys.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/tab.h"

// Whether a command clears the search marks (enum window_copy_cmd_clear).
enum copy_cmd_clear : uint8_t {
    COPY_CLEAR_ALWAYS,
    COPY_CLEAR_NEVER,
    COPY_CLEAR_EMACS_ONLY,
};

// A command's state while it runs (struct window_copy_cmd_state).
struct copy_cmd_state {
    const struct sessions_copy_args *args;
    const struct sessions_mouse *mouse;
    const uint32_t *client;
    const uint32_t *session;
};

typedef enum sessions_copy_outcome copy_cmd_fn(struct sessions_copy_mode *c, struct sessions_core *core,
                                               const struct copy_cmd_state *cs);

struct sessions_copy_command {
    str command;
    str template;
    size_t min;
    size_t max;
    enum copy_cmd_clear clear;
    copy_cmd_fn *f;
};

static bool copy_cmd_has(const struct copy_cmd_state *cs, char flag) {
    for (size_t i = 0; i < cs->args->nflags; i++) {
        if (cs->args->flags[i] == flag) {
            return true;
        }
    }
    return false;
}

// The command's nth argument, false for none.
static bool copy_cmd_arg(const struct copy_cmd_state *cs, size_t n, str *out) {
    if (n >= cs->args->nargs) {
        return false;
    }
    *out = cs->args->args[n];
    return true;
}

// --- Selecting and copying -----------------------------------------------------------------------

static enum sessions_copy_outcome copy_cmd_append_selection(struct sessions_copy_mode *c, struct sessions_core *core,
                                                            const struct copy_cmd_state *cs) {
    if (cs->session != nullptr) {
        sessions_copy_append_selection(c, core);
    }
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_append_selection_and_cancel(struct sessions_copy_mode *c,
                                                                       struct sessions_core *core,
                                                                       const struct copy_cmd_state *cs) {
    if (cs->session != nullptr) {
        sessions_copy_append_selection(c, core);
    }
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_CANCEL;
}

static enum sessions_copy_outcome copy_cmd_back_to_indentation(struct sessions_copy_mode *c,
                                                               struct sessions_core *core,
                                                               const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    sessions_copy_cursor_back_to_indentation(c);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_begin_selection(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    if (cs->mouse != nullptr) {
        // The drag is the client's from here (window_copy_start_drag).
        uint32_t s;
        uint32_t idx;
        uint32_t p;
        if (sessions_mouse_pane(core, cs->mouse, &s, &idx, &p)) {
            if (p != c->pane) {
                sessions_copy_start_drag(core, cs->client, cs->mouse);
            } else {
                sessions_copy_start_drag_here(c, core, cs->client, cs->mouse);
            }
        }
        return SESSIONS_COPY_NOTHING;
    }
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    sessions_copy_start_selection(c);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_stop_selection(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->cursordrag = SESSIONS_COPY_DRAG_NONE;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_bottom_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->cx = 0;
    c->cy = sessions_copy_sy(c) - 1;
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_cancel(struct sessions_copy_mode *c, struct sessions_core *core,
                                                  const struct copy_cmd_state *cs) {
    (void)c;
    (void)core;
    (void)cs;
    return SESSIONS_COPY_CANCEL;
}

static enum sessions_copy_outcome copy_cmd_clear_selection(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_REDRAW;
}

// The buffer prefix for the copy commands: copy-pipe's arguments are (command, prefix), the
// others' (prefix). The command is never run (copy-pipe copies only).
static bool copy_cmd_prefix(const struct copy_cmd_state *cs, bool pipe, str *out) {
    size_t count = cs->args->nargs;
    if (pipe) {
        return count == 2 && copy_cmd_arg(cs, 1, out);
    }
    return count == 1 && copy_cmd_arg(cs, 0, out);
}

// Copies what is selected, the cursor and view back where they were unless cancelling (the end of
// window_copy_do_copy_end_of_line and window_copy_do_copy_line).
static enum sessions_copy_outcome copy_cmd_copy_and_restore(struct sessions_copy_mode *c, struct sessions_core *core,
                                                            const struct copy_cmd_state *cs, bool pipe, bool cancel,
                                                            uint32_t ocx, uint32_t ocy, uint32_t ooy) {
    str prefix;
    bool has_prefix = copy_cmd_prefix(cs, pipe, &prefix);
    bool set_paste = !copy_cmd_has(cs, 'P');
    bool set_clip = !copy_cmd_has(cs, 'C');
    if (cs->session != nullptr) {
        sessions_copy_copy_selection(c, core, has_prefix ? &prefix : nullptr, set_paste, set_clip);
        if (cancel) {
            return SESSIONS_COPY_CANCEL;
        }
    }
    sessions_copy_clear_selection(c);
    c->cx = ocx;
    c->cy = ocy;
    c->oy = ooy;
    return SESSIONS_COPY_REDRAW;
}

// window_copy_do_copy_end_of_line: from the cursor to the end of the line (and the next count-1
// lines), copied.
static enum sessions_copy_outcome copy_cmd_do_copy_end_of_line(struct sessions_copy_mode *c,
                                                               struct sessions_core *core,
                                                               const struct copy_cmd_state *cs, bool pipe,
                                                               bool cancel) {
    uint32_t ocx = c->cx;
    uint32_t ocy = c->cy;
    uint32_t ooy = c->oy;
    sessions_copy_start_selection(c);
    for (uint32_t n = c->prefix; n > 1; n--) {
        sessions_copy_cursor_down(c, false);
    }
    sessions_copy_cursor_end_of_line(c);
    return copy_cmd_copy_and_restore(c, core, cs, pipe, cancel, ocx, ocy, ooy);
}

static enum sessions_copy_outcome copy_cmd_copy_end_of_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                            const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_end_of_line(c, core, cs, false, false);
}

static enum sessions_copy_outcome copy_cmd_copy_end_of_line_and_cancel(struct sessions_copy_mode *c,
                                                                       struct sessions_core *core,
                                                                       const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_end_of_line(c, core, cs, false, true);
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_end_of_line(struct sessions_copy_mode *c,
                                                                 struct sessions_core *core,
                                                                 const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_end_of_line(c, core, cs, true, false);
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_end_of_line_and_cancel(struct sessions_copy_mode *c,
                                                                            struct sessions_core *core,
                                                                            const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_end_of_line(c, core, cs, true, true);
}

// window_copy_do_copy_line: the whole cursor line (and the next count-1), copied.
static enum sessions_copy_outcome copy_cmd_do_copy_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs, bool pipe, bool cancel) {
    uint32_t ocx = c->cx;
    uint32_t ocy = c->cy;
    uint32_t ooy = c->oy;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    sessions_copy_cursor_start_of_line(c);
    sessions_copy_start_selection(c);
    for (uint32_t n = c->prefix; n > 1; n--) {
        sessions_copy_cursor_down(c, false);
    }
    sessions_copy_cursor_end_of_line(c);
    return copy_cmd_copy_and_restore(c, core, cs, pipe, cancel, ocx, ocy, ooy);
}

static enum sessions_copy_outcome copy_cmd_copy_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_line(c, core, cs, false, false);
}

static enum sessions_copy_outcome copy_cmd_copy_line_and_cancel(struct sessions_copy_mode *c,
                                                                struct sessions_core *core,
                                                                const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_line(c, core, cs, false, true);
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_line(c, core, cs, true, false);
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_line_and_cancel(struct sessions_copy_mode *c,
                                                                     struct sessions_core *core,
                                                                     const struct copy_cmd_state *cs) {
    return copy_cmd_do_copy_line(c, core, cs, true, true);
}

static enum sessions_copy_outcome copy_cmd_copy_selection_no_clear(struct sessions_copy_mode *c,
                                                                   struct sessions_core *core,
                                                                   const struct copy_cmd_state *cs) {
    str prefix;
    bool has_prefix = copy_cmd_arg(cs, 0, &prefix);
    if (cs->session != nullptr) {
        sessions_copy_copy_selection(c, core, has_prefix ? &prefix : nullptr, !copy_cmd_has(cs, 'P'),
                                     !copy_cmd_has(cs, 'C'));
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_copy_selection(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    copy_cmd_copy_selection_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_copy_selection_and_cancel(struct sessions_copy_mode *c,
                                                                     struct sessions_core *core,
                                                                     const struct copy_cmd_state *cs) {
    copy_cmd_copy_selection_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_CANCEL;
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_no_clear(struct sessions_copy_mode *c,
                                                              struct sessions_core *core,
                                                              const struct copy_cmd_state *cs) {
    str prefix;
    bool has_prefix = copy_cmd_arg(cs, 1, &prefix);
    // tmux's copy-pipe got the selection even with no session, and copied it.
    sessions_copy_copy_selection(c, core, has_prefix ? &prefix : nullptr, !copy_cmd_has(cs, 'P'),
                                 !copy_cmd_has(cs, 'C'));
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_copy_pipe(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    copy_cmd_copy_pipe_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_copy_pipe_and_cancel(struct sessions_copy_mode *c,
                                                                struct sessions_core *core,
                                                                const struct copy_cmd_state *cs) {
    copy_cmd_copy_pipe_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_CANCEL;
}

// pipe: tmux gave the selection to a shell command and kept nothing; the world runs no shell, so it
// does nothing but what follows it.
static enum sessions_copy_outcome copy_cmd_pipe_no_clear(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)c;
    (void)core;
    (void)cs;
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_pipe(struct sessions_copy_mode *c, struct sessions_core *core,
                                                const struct copy_cmd_state *cs) {
    copy_cmd_pipe_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_pipe_and_cancel(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    copy_cmd_pipe_no_clear(c, core, cs);
    sessions_copy_clear_selection(c);
    return SESSIONS_COPY_CANCEL;
}

// --- Moving --------------------------------------------------------------------------------------

static enum sessions_copy_outcome copy_cmd_cursor_down(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_down(c, false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_cursor_down_and_cancel(struct sessions_copy_mode *c,
                                                                  struct sessions_core *core,
                                                                  const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    uint32_t cy = c->cy;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_down(c, false);
    }
    if (cy == c->cy && c->oy == 0) {
        return SESSIONS_COPY_CANCEL;
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_cursor_left(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_left(c);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_cursor_right(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_right(c, c->screen.has_sel && c->rectflag);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_cursor_up(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_up(c, false);
    }
    return SESSIONS_COPY_NOTHING;
}

// Scrolls the cursor's line to row to of the view (window_copy_cmd_scroll_to).
static enum sessions_copy_outcome copy_cmd_scroll_to_row(struct sessions_copy_mode *c, uint32_t to) {
    int64_t scroll_up = (int64_t)c->cy - (int64_t)to;
    uint32_t delta = (uint32_t)(scroll_up < 0 ? -scroll_up : scroll_up);
    // oy is how far down it can scroll, c->oy how far up.
    uint32_t oy = sessions_copy_hsize(c) - c->oy;
    if (scroll_up > 0 && c->oy >= delta) {
        sessions_copy_scroll_up(c, delta);
        c->cy -= delta;
    } else if (scroll_up < 0 && oy >= delta) {
        sessions_copy_scroll_down(c, delta);
        c->cy += delta;
    }
    sessions_copy_update_selection(c, false, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_scroll_bottom(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_scroll_to_row(c, sessions_copy_sy(c) - 1);
}

static enum sessions_copy_outcome copy_cmd_scroll_middle(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_scroll_to_row(c, (sessions_copy_sy(c) - 1) / 2);
}

static enum sessions_copy_outcome copy_cmd_scroll_top(struct sessions_copy_mode *c, struct sessions_core *core,
                                                      const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_scroll_to_row(c, 0);
}

static enum sessions_copy_outcome copy_cmd_scroll_to_mouse(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    bool scroll_exit = copy_cmd_has(cs, 'e');
    if (cs->client == nullptr || cs->mouse == nullptr) {
        return SESSIONS_COPY_NOTHING;
    }
    const struct sessions_client *cl = sessions_core_client(core, *cs->client);
    int32_t mpos = cl != nullptr ? cl->mouse.slider_mpos : 0;
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p != nullptr) {
        sessions_tab_set_active_pane(core, p->tab, c->pane, false);
    }
    if (sessions_copy_scroll1(c, core, mpos, cs->mouse->y, scroll_exit)) {
        return SESSIONS_COPY_CANCEL;
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_centre_vertical(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)cs;
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    uint32_t sy = p != nullptr ? p->sy : sessions_copy_sy(c);
    sessions_copy_update_cursor(c, c->cx, sy / 2);
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_centre_horizontal(struct sessions_copy_mode *c, struct sessions_core *core,
                                                             const struct copy_cmd_state *cs) {
    (void)cs;
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    uint32_t sx = p != nullptr ? p->sx : sessions_copy_sx(c);
    sessions_copy_update_cursor(c, sx / 2, c->cy);
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_end_of_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    sessions_copy_cursor_end_of_line(c);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_page_down_by(struct sessions_copy_mode *c, bool half, bool scroll_exit) {
    for (uint32_t i = 0; i < c->prefix; i++) {
        if (sessions_copy_pagedown1(c, half, scroll_exit)) {
            return SESSIONS_COPY_CANCEL;
        }
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_halfpage_down(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_page_down_by(c, true, c->scroll_exit);
}

static enum sessions_copy_outcome copy_cmd_halfpage_down_and_cancel(struct sessions_copy_mode *c,
                                                                    struct sessions_core *core,
                                                                    const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_page_down_by(c, true, true);
}

static enum sessions_copy_outcome copy_cmd_halfpage_up(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_pageup1(c, true);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_page_down(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_page_down_by(c, false, c->scroll_exit);
}

static enum sessions_copy_outcome copy_cmd_page_down_and_cancel(struct sessions_copy_mode *c,
                                                                struct sessions_core *core,
                                                                const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    return copy_cmd_page_down_by(c, false, true);
}

static enum sessions_copy_outcome copy_cmd_page_up(struct sessions_copy_mode *c, struct sessions_core *core,
                                                   const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_pageup1(c, false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_toggle_position(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->hide_position = !c->hide_position;
    return SESSIONS_COPY_REDRAW;
}

// Marks found again after the view moved, if a search shows them.
static void copy_cmd_marks_again(struct sessions_copy_mode *c) {
    if (c->searchmark != nullptr && !c->timeout) {
        sessions_copy_search_marks(c, nullptr, c->searchregex, true);
    }
}

static enum sessions_copy_outcome copy_cmd_history_bottom(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    uint32_t oy = sessions_copy_cursor_line(c);
    if (c->lineflag == SESSIONS_COPY_LINE_RIGHT_LEFT && oy == c->endsely) {
        sessions_copy_other_end(c);
    }
    c->cy = sessions_copy_sy(c) - 1;
    c->cx = sessions_copy_find_length(c, sessions_copy_hsize(c) + c->cy);
    c->oy = 0;
    copy_cmd_marks_again(c);
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_history_top(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    uint32_t oy = sessions_copy_cursor_line(c);
    if (c->lineflag == SESSIONS_COPY_LINE_LEFT_RIGHT && oy == c->sely) {
        sessions_copy_other_end(c);
    }
    c->cy = 0;
    c->cx = 0;
    c->oy = sessions_copy_hsize(c);
    copy_cmd_marks_again(c);
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

// One jump of a kind, reversed with reverse.
static void copy_cmd_jump_once(struct sessions_copy_mode *c, enum sessions_copy_jump kind, bool reverse) {
    switch (kind) {
    case SESSIONS_COPY_JUMP_FORWARD:
        if (reverse) {
            sessions_copy_cursor_jump_back(c);
        } else {
            sessions_copy_cursor_jump(c);
        }
        break;
    case SESSIONS_COPY_JUMP_BACKWARD:
        if (reverse) {
            sessions_copy_cursor_jump(c);
        } else {
            sessions_copy_cursor_jump_back(c);
        }
        break;
    case SESSIONS_COPY_JUMP_TO_FORWARD:
        if (reverse) {
            sessions_copy_cursor_jump_to_back(c);
        } else {
            sessions_copy_cursor_jump_to(c);
        }
        break;
    case SESSIONS_COPY_JUMP_TO_BACKWARD:
        if (reverse) {
            sessions_copy_cursor_jump_to(c);
        } else {
            sessions_copy_cursor_jump_to_back(c);
        }
        break;
    case SESSIONS_COPY_JUMP_OFF:
        break;
    }
}

static enum sessions_copy_outcome copy_cmd_jump_again(struct sessions_copy_mode *c, struct sessions_core *core,
                                                      const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        copy_cmd_jump_once(c, c->jumptype, false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_jump_reverse(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        copy_cmd_jump_once(c, c->jumptype, true);
    }
    return SESSIONS_COPY_NOTHING;
}

// The jump commands: the character to jump to, then count jumps.
static enum sessions_copy_outcome copy_cmd_jump(struct sessions_copy_mode *c, const struct copy_cmd_state *cs,
                                                enum sessions_copy_jump kind) {
    str a;
    if (!copy_cmd_arg(cs, 0, &a) || a.len == 0) {
        return SESSIONS_COPY_NOTHING;
    }
    c->jumptype = kind;
    struct vt_utf8_list ud;
    vt_utf8_list_init(&ud, c->a);
    vt_utf8_fromcstr(a, &ud);
    c->has_jumpchar = ud.len != 0;
    if (ud.len != 0) {
        c->jumpchar = ud.items[0];
    }
    vt_utf8_list_drop(&ud);
    for (uint32_t i = 0; i < c->prefix; i++) {
        copy_cmd_jump_once(c, kind, false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_jump_backward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_jump(c, cs, SESSIONS_COPY_JUMP_BACKWARD);
}

static enum sessions_copy_outcome copy_cmd_jump_forward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_jump(c, cs, SESSIONS_COPY_JUMP_FORWARD);
}

static enum sessions_copy_outcome copy_cmd_jump_to_backward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                            const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_jump(c, cs, SESSIONS_COPY_JUMP_TO_BACKWARD);
}

static enum sessions_copy_outcome copy_cmd_jump_to_forward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_jump(c, cs, SESSIONS_COPY_JUMP_TO_FORWARD);
}

static enum sessions_copy_outcome copy_cmd_jump_to_mark(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    sessions_copy_jump_to_mark(c);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_prompt(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    sessions_copy_cursor_prompt(c, true, copy_cmd_has(cs, 'o'));
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_previous_prompt(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)core;
    sessions_copy_cursor_prompt(c, false, copy_cmd_has(cs, 'o'));
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_middle_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->cx = 0;
    c->cy = (sessions_copy_sy(c) - 1) / 2;
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

// --- Brackets ------------------------------------------------------------------------------------

static const char copy_cmd_open[] = "{[(";
static const char copy_cmd_close[] = "}])";

// The single ASCII byte of a cell, if it is one and not padding.
static bool copy_cmd_bracket_byte(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, char *out) {
    struct vt_grid_cell gc;
    vt_grid_get_cell(&c->backing.grid, px, py, &gc);
    if (gc.data.size != 1 || (gc.flags & VT_GRID_FLAG_PADDING) != 0) {
        return false;
    }
    *out = (char)gc.data.data[0];
    return true;
}

// Where ch is in a bracket set of three, or 3.
static size_t copy_cmd_bracket_index(const char *set, char ch) {
    size_t i = 0;
    while (i < 3 && set[i] != ch) {
        i++;
    }
    return i;
}

static enum sessions_copy_outcome copy_cmd_previous_matching_bracket(struct sessions_copy_mode *c,
                                                                     struct sessions_core *core,
                                                                     const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t np = 0; np < c->prefix; np++) {
        // The cursor's position and line length.
        uint32_t px = c->cx;
        uint32_t py = sessions_copy_cursor_line(c);
        uint32_t xx = sessions_copy_find_length(c, py);
        if (xx == 0) {
            break;
        }

        // The current character; if not a bracket, the previous; if still not, as previous-word.
        bool tried = false;
        bool has_found = false;
        char found = 0;
        char start = 0;
        for (;;) {
            char ch;
            size_t i = 3;
            if (copy_cmd_bracket_byte(c, px, py, &ch)) {
                i = copy_cmd_bracket_index(copy_cmd_close, ch);
            }
            if (i < 3) {
                has_found = true;
                found = ch;
                start = copy_cmd_open[i];
                break;
            }
            if (c->modekeys == SESSIONS_MODE_KEYS_EMACS) {
                if (!tried && px > 0) {
                    px--;
                    tried = true;
                    continue;
                }
                sessions_copy_cursor_previous_word(c, STR("}])"), true);
            }
            break;
        }
        if (!has_found) {
            continue;
        }

        // Back until the matching bracket.
        uint32_t n = 1;
        bool failed = false;
        for (;;) {
            if (px == 0) {
                if (py == 0) {
                    failed = true;
                    break;
                }
                do {
                    py--;
                    xx = sessions_copy_find_length(c, py);
                } while (xx == 0 && py > 0);
                if (xx == 0 && py == 0) {
                    failed = true;
                    break;
                }
                px = xx - 1;
            } else {
                px--;
            }
            char ch;
            if (copy_cmd_bracket_byte(c, px, py, &ch)) {
                if (ch == found) {
                    n++;
                } else if (ch == start) {
                    n--;
                }
            }
            if (n == 0) {
                break;
            }
        }
        if (!failed) {
            sessions_copy_scroll_to(c, px, py, false);
        }
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_matching_bracket(struct sessions_copy_mode *c,
                                                                 struct sessions_core *core,
                                                                 const struct copy_cmd_state *cs) {
    for (uint32_t np = 0; np < c->prefix; np++) {
        uint32_t px = c->cx;
        uint32_t py = sessions_copy_cursor_line(c);
        uint32_t xx = sessions_copy_find_length(c, py);
        uint32_t yy = sessions_copy_hsize(c) + c->backing.grid.sy - 1;
        if (xx == 0) {
            break;
        }

        // The current character; if not a bracket, the next; if still not, as next-word.
        bool tried = false;
        bool vi_done = false;
        bool has_found = false;
        char found = 0;
        char end = 0;
        for (;;) {
            char ch;
            if (copy_cmd_bracket_byte(c, px, py, &ch)) {
                // In vi, a closing bracket first: to its opening one if there is one, else back
                // where the cursor was.
                if (copy_cmd_bracket_index(copy_cmd_close, ch) < 3 && c->modekeys == SESSIONS_MODE_KEYS_VI) {
                    uint32_t sx = c->cx;
                    uint32_t sy = sessions_copy_cursor_line(c);
                    sessions_copy_scroll_to(c, px, py, false);
                    uint32_t saved = c->prefix;
                    c->prefix = 1;
                    copy_cmd_previous_matching_bracket(c, core, cs);
                    c->prefix = saved;
                    char at;
                    if (copy_cmd_bracket_byte(c, c->cx, sessions_copy_cursor_line(c), &at) &&
                        copy_cmd_bracket_index(copy_cmd_close, at) < 3) {
                        sessions_copy_scroll_to(c, sx, sy, false);
                    }
                    vi_done = true;
                    break;
                }
                size_t i = copy_cmd_bracket_index(copy_cmd_open, ch);
                if (i < 3) {
                    has_found = true;
                    found = ch;
                    end = copy_cmd_close[i];
                    break;
                }
            }
            if (c->modekeys == SESSIONS_MODE_KEYS_EMACS) {
                if (!tried && px <= xx) {
                    px++;
                    tried = true;
                    continue;
                }
                sessions_copy_cursor_next_word_end(c, STR("{[("), false);
                break;
            }
            // vi looks on for a bracket to the end of the line.
            if (px > xx) {
                if (py == yy) {
                    break;
                }
                const struct vt_grid_line *gl = vt_grid_peek_line(&c->backing.grid, py);
                if (gl == nullptr || (gl->flags & VT_GRID_LINE_WRAPPED) == 0) {
                    break;
                }
                if (gl->cellsize > c->backing.grid.sx) {
                    break;
                }
                px = 0;
                py++;
                xx = sessions_copy_find_length(c, py);
            } else {
                px++;
            }
        }
        if (vi_done) {
            break;
        }
        if (!has_found) {
            continue;
        }

        // Forward until the matching bracket.
        uint32_t n = 1;
        bool failed = false;
        for (;;) {
            if (px > xx) {
                if (py == yy) {
                    failed = true;
                    break;
                }
                px = 0;
                py++;
                xx = sessions_copy_find_length(c, py);
            } else {
                px++;
            }
            char ch;
            if (copy_cmd_bracket_byte(c, px, py, &ch)) {
                if (ch == found) {
                    n++;
                } else if (ch == end) {
                    n--;
                }
            }
            if (n == 0) {
                break;
            }
        }
        if (!failed) {
            sessions_copy_scroll_to(c, px, py, false);
        }
    }
    return SESSIONS_COPY_NOTHING;
}

// --- Words and paragraphs ------------------------------------------------------------------------

static enum sessions_copy_outcome copy_cmd_next_paragraph(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_next_paragraph(c);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_previous_paragraph(struct sessions_copy_mode *c,
                                                              struct sessions_core *core,
                                                              const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_previous_paragraph(c);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_space(struct sessions_copy_mode *c, struct sessions_core *core,
                                                      const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_next_word(c, STR(""));
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_space_end(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_next_word_end(c, STR(""), false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_word(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    str separators = sessions_copy_word_separators(core, cs->session);
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_next_word(c, separators);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_next_word_end(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    str separators = sessions_copy_word_separators(core, cs->session);
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_next_word_end(c, separators, false);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_previous_space(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_previous_word(c, STR(""), true);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_previous_word(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    str separators = sessions_copy_word_separators(core, cs->session);
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_previous_word(c, separators, true);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_other_end(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    if (c->prefix % 2 != 0) {
        sessions_copy_other_end(c);
    }
    return SESSIONS_COPY_NOTHING;
}

static bool copy_cmd_ascii_case_eq(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x + ('a' - 'A'));
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y + ('a' - 'A'));
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

static enum sessions_copy_outcome copy_cmd_selection_mode(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    str s;
    // No argument is char too.
    if (!copy_cmd_arg(cs, 0, &s) || copy_cmd_ascii_case_eq(s, STR("char")) || copy_cmd_ascii_case_eq(s, STR("c"))) {
        c->selflag = SESSIONS_COPY_SEL_CHAR;
    } else if (copy_cmd_ascii_case_eq(s, STR("word")) || copy_cmd_ascii_case_eq(s, STR("w"))) {
        buf_clear(&c->separators);
        buf_put(&c->separators, sessions_copy_word_separators(core, cs->session));
        c->selflag = SESSIONS_COPY_SEL_WORD;
    } else if (copy_cmd_ascii_case_eq(s, STR("line")) || copy_cmd_ascii_case_eq(s, STR("l"))) {
        c->selflag = SESSIONS_COPY_SEL_LINE;
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_rectangle_on(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    sessions_copy_rectangle_set(c, true);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_rectangle_off(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    sessions_copy_rectangle_set(c, false);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_rectangle_toggle(struct sessions_copy_mode *c, struct sessions_core *core,
                                                            const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    sessions_copy_rectangle_set(c, !c->rectflag);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_scroll_down(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_down(c, true);
    }
    if (c->scroll_exit && c->oy == 0) {
        return SESSIONS_COPY_CANCEL;
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_scroll_down_and_cancel(struct sessions_copy_mode *c,
                                                                  struct sessions_core *core,
                                                                  const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_down(c, true);
    }
    if (c->oy == 0) {
        return SESSIONS_COPY_CANCEL;
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_scroll_up(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    for (uint32_t i = 0; i < c->prefix; i++) {
        sessions_copy_cursor_up(c, true);
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_select_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->lineflag = SESSIONS_COPY_LINE_LEFT_RIGHT;
    c->rectflag = false;
    c->selflag = SESSIONS_COPY_SEL_LINE;
    c->dx = c->cx;
    c->dy = sessions_copy_cursor_line(c);

    sessions_copy_cursor_start_of_line(c);
    c->selrx = c->cx;
    c->selry = sessions_copy_cursor_line(c);
    c->endselry = c->selry;
    sessions_copy_start_selection(c);
    sessions_copy_cursor_end_of_line(c);
    c->endselry = sessions_copy_cursor_line(c);
    c->endselrx = sessions_copy_find_length(c, c->endselry);
    for (uint32_t n = c->prefix; n > 1; n--) {
        sessions_copy_cursor_down(c, false);
        sessions_copy_cursor_end_of_line(c);
    }
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_select_word(struct sessions_copy_mode *c, struct sessions_core *core,
                                                       const struct copy_cmd_state *cs) {
    c->lineflag = SESSIONS_COPY_LINE_LEFT_RIGHT;
    c->rectflag = false;
    c->selflag = SESSIONS_COPY_SEL_WORD;
    c->dx = c->cx;
    c->dy = sessions_copy_cursor_line(c);

    buf_clear(&c->separators);
    buf_put(&c->separators, sessions_copy_word_separators(core, cs->session));
    str separators = buf_str(&c->separators);
    sessions_copy_cursor_previous_word(c, separators, false);
    uint32_t px = c->cx;
    uint32_t py = sessions_copy_cursor_line(c);
    c->selrx = px;
    c->selry = py;
    sessions_copy_start_selection(c);

    // A word of one character.
    uint32_t nextx = px + 1;
    uint32_t nexty = py;
    const struct vt_grid_line *gl = vt_grid_peek_line(&c->backing.grid, nexty);
    if (gl != nullptr && (gl->flags & VT_GRID_LINE_WRAPPED) != 0 && nextx > c->backing.grid.sx - 1) {
        nextx = 0;
        nexty++;
    }
    if (px >= sessions_copy_find_length(c, py) || !sessions_copy_in_set(c, nextx, nexty, VT_WHITESPACE)) {
        sessions_copy_cursor_next_word_end(c, separators, true);
    } else {
        sessions_copy_update_cursor(c, px, c->cy);
        if (sessions_copy_update_selection(c, true, true)) {
            c->dirty = true;
        }
    }
    c->endselrx = c->cx;
    c->endselry = sessions_copy_cursor_line(c);
    if (c->dy > c->endselry) {
        c->dy = c->endselry;
        c->dx = c->endselrx;
    } else if (c->dx > c->endselrx) {
        c->dx = c->endselrx;
    }
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_set_mark(struct sessions_copy_mode *c, struct sessions_core *core,
                                                    const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->mx = c->cx;
    c->my = sessions_copy_cursor_line(c);
    c->showmark = true;
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_start_of_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                         const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    sessions_copy_cursor_start_of_line(c);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_top_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                    const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    c->cx = 0;
    c->cy = 0;
    sessions_copy_update_selection(c, true, false);
    return SESSIONS_COPY_REDRAW;
}

static enum sessions_copy_outcome copy_cmd_goto_line(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct copy_cmd_state *cs) {
    (void)core;
    str a;
    if (copy_cmd_arg(cs, 0, &a) && a.len != 0) {
        sessions_copy_goto_line(c, a);
    }
    return SESSIONS_COPY_NOTHING;
}

// --- Searching -----------------------------------------------------------------------------------

// The search again, count times, in the last search's direction or reversed.
static void copy_cmd_search_more(struct sessions_copy_mode *c, bool reverse) {
    bool regex = c->searchregex;
    for (uint32_t i = 0; i < c->prefix; i++) {
        switch (c->searchtype) {
        case SESSIONS_COPY_SEARCH_UP:
            if (reverse) {
                sessions_copy_search_down(c, regex);
            } else {
                sessions_copy_search_up(c, regex);
            }
            break;
        case SESSIONS_COPY_SEARCH_DOWN:
            if (reverse) {
                sessions_copy_search_up(c, regex);
            } else {
                sessions_copy_search_down(c, regex);
            }
            break;
        case SESSIONS_COPY_SEARCH_OFF:
            break;
        }
    }
}

static enum sessions_copy_outcome copy_cmd_search_again(struct sessions_copy_mode *c, struct sessions_core *core,
                                                        const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    copy_cmd_search_more(c, false);
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_search_reverse(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    (void)cs;
    copy_cmd_search_more(c, true);
    return SESSIONS_COPY_NOTHING;
}

// The four plain searches: the string from the argument, searched count times, as a regular
// expression or as text (window_copy_expand_search_string, with no format expansion).
static enum sessions_copy_outcome copy_cmd_plain_search(struct sessions_copy_mode *c, const struct copy_cmd_state *cs,
                                                        bool down, bool regex) {
    str ss;
    if (!copy_cmd_arg(cs, 0, &ss) || ss.len == 0) {
        return SESSIONS_COPY_NOTHING;
    }
    sessions_copy_set_searchstr(c, ss);
    c->searchtype = down ? SESSIONS_COPY_SEARCH_DOWN : SESSIONS_COPY_SEARCH_UP;
    c->searchregex = regex;
    c->timeout = false;
    for (uint32_t i = 0; i < c->prefix; i++) {
        if (down) {
            sessions_copy_search_down(c, regex);
        } else {
            sessions_copy_search_up(c, regex);
        }
    }
    return SESSIONS_COPY_NOTHING;
}

static enum sessions_copy_outcome copy_cmd_search_backward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                           const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_plain_search(c, cs, false, true);
}

static enum sessions_copy_outcome copy_cmd_search_backward_text(struct sessions_copy_mode *c,
                                                                struct sessions_core *core,
                                                                const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_plain_search(c, cs, false, false);
}

static enum sessions_copy_outcome copy_cmd_search_forward(struct sessions_copy_mode *c, struct sessions_core *core,
                                                          const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_plain_search(c, cs, true, true);
}

static enum sessions_copy_outcome copy_cmd_search_forward_text(struct sessions_copy_mode *c,
                                                               struct sessions_core *core,
                                                               const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_plain_search(c, cs, true, false);
}

// The length of the UTF-8 character s starts with, by its first byte; 1 for a byte that starts
// none.
static size_t copy_cmd_first_char_len(str s) {
    if (s.len == 0) {
        return 0;
    }
    uint8_t b = (uint8_t)s.ptr[0];
    size_t n = 1;
    if (b >= 0xf0 && b <= 0xf7) {
        n = 4;
    } else if (b >= 0xe0) {
        n = b <= 0xef ? 3 : 1;
    } else if (b >= 0xc0) {
        n = 2;
    }
    return n <= s.len ? n : s.len;
}

// The incremental searches: the prompt's answer as it is typed, its first character saying which
// way (`=` the command's own, `-` up, `+` down); the cursor goes back to where the search started
// when the text changes.
static enum sessions_copy_outcome copy_cmd_incremental(struct sessions_copy_mode *c, const struct copy_cmd_state *cs,
                                                       bool forward) {
    str arg0 = STR("");
    (void)copy_cmd_arg(cs, 0, &arg0);
    enum sessions_copy_outcome action = SESSIONS_COPY_NOTHING;
    c->timeout = false;
    sessions_log_debug("window_copy_cmd_search_%s_incremental: %.*s", forward ? "forward" : "backward",
                       (int)arg0.len, arg0.ptr);

    size_t first = copy_cmd_first_char_len(arg0);
    char prefix = first == 1 ? arg0.ptr[0] : '\0';
    str text = str_slice(arg0, first, arg0.len - first);
    if (c->searchx == -1 || c->searchy == -1) {
        c->searchx = (int32_t)c->cx;
        c->searchy = (int32_t)c->cy;
        c->searcho = (int32_t)c->oy;
    } else if (c->has_searchstr && !str_eq(buf_str(&c->searchstr), text)) {
        c->cx = (uint32_t)c->searchx;
        c->cy = (uint32_t)c->searchy;
        c->oy = (uint32_t)c->searcho;
        action = SESSIONS_COPY_REDRAW;
    }
    if (text.len == 0) {
        sessions_copy_clear_marks(c);
        return SESSIONS_COPY_REDRAW;
    }
    bool up;
    switch (prefix) {
    case '=':
        up = !forward;
        break;
    case '-':
        up = true;
        break;
    case '+':
        up = false;
        break;
    default:
        return action;
    }
    c->searchtype = up ? SESSIONS_COPY_SEARCH_UP : SESSIONS_COPY_SEARCH_DOWN;
    c->searchregex = false;
    sessions_copy_set_searchstr(c, text);
    bool found = up ? sessions_copy_search_up(c, false) : sessions_copy_search_down(c, false);
    if (!found) {
        sessions_copy_clear_marks(c);
        return SESSIONS_COPY_REDRAW;
    }
    return action;
}

static enum sessions_copy_outcome copy_cmd_search_backward_incremental(struct sessions_copy_mode *c,
                                                                       struct sessions_core *core,
                                                                       const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_incremental(c, cs, false);
}

static enum sessions_copy_outcome copy_cmd_search_forward_incremental(struct sessions_copy_mode *c,
                                                                      struct sessions_core *core,
                                                                      const struct copy_cmd_state *cs) {
    (void)core;
    return copy_cmd_incremental(c, cs, true);
}

static enum sessions_copy_outcome copy_cmd_refresh_from_pane(struct sessions_copy_mode *c, struct sessions_core *core,
                                                             const struct copy_cmd_state *cs) {
    (void)cs;
    if (c->viewmode) {
        return SESSIONS_COPY_NOTHING;
    }
    if (c->source == c->pane && sessions_native_ask_lines(core, c->pane)) {
        return SESSIONS_COPY_NOTHING; // they are taken when they come
    }
    sessions_copy_refresh_from(c, core);
    return SESSIONS_COPY_REDRAW;
}

// --- The table -----------------------------------------------------------------------------------

#define COPY_CMD(name, template, min, max, clear, f)                                                                   \
    {STR(name), STR(template), (min), (max), COPY_CLEAR_##clear, (f)}

// window_copy_cmd_table, in its order.
static const struct sessions_copy_command copy_cmd_table[] = {
    COPY_CMD("append-selection", "", 0, 0, ALWAYS, copy_cmd_append_selection),
    COPY_CMD("append-selection-and-cancel", "", 0, 0, ALWAYS, copy_cmd_append_selection_and_cancel),
    COPY_CMD("back-to-indentation", "", 0, 0, ALWAYS, copy_cmd_back_to_indentation),
    COPY_CMD("begin-selection", "", 0, 0, ALWAYS, copy_cmd_begin_selection),
    COPY_CMD("bottom-line", "", 0, 0, EMACS_ONLY, copy_cmd_bottom_line),
    COPY_CMD("cancel", "", 0, 0, ALWAYS, copy_cmd_cancel),
    COPY_CMD("clear-selection", "", 0, 0, ALWAYS, copy_cmd_clear_selection),
    COPY_CMD("copy-end-of-line", "CP", 0, 1, ALWAYS, copy_cmd_copy_end_of_line),
    COPY_CMD("copy-end-of-line-and-cancel", "CP", 0, 1, ALWAYS, copy_cmd_copy_end_of_line_and_cancel),
    COPY_CMD("copy-pipe-end-of-line", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe_end_of_line),
    COPY_CMD("copy-pipe-end-of-line-and-cancel", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe_end_of_line_and_cancel),
    COPY_CMD("copy-line", "CP", 0, 1, ALWAYS, copy_cmd_copy_line),
    COPY_CMD("copy-line-and-cancel", "CP", 0, 1, ALWAYS, copy_cmd_copy_line_and_cancel),
    COPY_CMD("copy-pipe-line", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe_line),
    COPY_CMD("copy-pipe-line-and-cancel", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe_line_and_cancel),
    COPY_CMD("copy-pipe-no-clear", "CP", 0, 2, NEVER, copy_cmd_copy_pipe_no_clear),
    COPY_CMD("copy-pipe", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe),
    COPY_CMD("copy-pipe-and-cancel", "CP", 0, 2, ALWAYS, copy_cmd_copy_pipe_and_cancel),
    COPY_CMD("copy-selection-no-clear", "CP", 0, 1, NEVER, copy_cmd_copy_selection_no_clear),
    COPY_CMD("copy-selection", "CP", 0, 1, ALWAYS, copy_cmd_copy_selection),
    COPY_CMD("copy-selection-and-cancel", "CP", 0, 1, ALWAYS, copy_cmd_copy_selection_and_cancel),
    COPY_CMD("cursor-down", "", 0, 0, EMACS_ONLY, copy_cmd_cursor_down),
    COPY_CMD("cursor-down-and-cancel", "", 0, 0, ALWAYS, copy_cmd_cursor_down_and_cancel),
    COPY_CMD("cursor-left", "", 0, 0, EMACS_ONLY, copy_cmd_cursor_left),
    COPY_CMD("cursor-right", "", 0, 0, EMACS_ONLY, copy_cmd_cursor_right),
    COPY_CMD("cursor-up", "", 0, 0, EMACS_ONLY, copy_cmd_cursor_up),
    COPY_CMD("cursor-centre-vertical", "", 0, 0, EMACS_ONLY, copy_cmd_centre_vertical),
    COPY_CMD("cursor-centre-horizontal", "", 0, 0, EMACS_ONLY, copy_cmd_centre_horizontal),
    COPY_CMD("end-of-line", "", 0, 0, EMACS_ONLY, copy_cmd_end_of_line),
    COPY_CMD("goto-line", "", 1, 1, EMACS_ONLY, copy_cmd_goto_line),
    COPY_CMD("halfpage-down", "", 0, 0, EMACS_ONLY, copy_cmd_halfpage_down),
    COPY_CMD("halfpage-down-and-cancel", "", 0, 0, ALWAYS, copy_cmd_halfpage_down_and_cancel),
    COPY_CMD("halfpage-up", "", 0, 0, EMACS_ONLY, copy_cmd_halfpage_up),
    COPY_CMD("history-bottom", "", 0, 0, EMACS_ONLY, copy_cmd_history_bottom),
    COPY_CMD("history-top", "", 0, 0, EMACS_ONLY, copy_cmd_history_top),
    COPY_CMD("jump-again", "", 0, 0, EMACS_ONLY, copy_cmd_jump_again),
    COPY_CMD("jump-backward", "", 1, 1, EMACS_ONLY, copy_cmd_jump_backward),
    COPY_CMD("jump-forward", "", 1, 1, EMACS_ONLY, copy_cmd_jump_forward),
    COPY_CMD("jump-reverse", "", 0, 0, EMACS_ONLY, copy_cmd_jump_reverse),
    COPY_CMD("jump-to-backward", "", 1, 1, EMACS_ONLY, copy_cmd_jump_to_backward),
    COPY_CMD("jump-to-forward", "", 1, 1, EMACS_ONLY, copy_cmd_jump_to_forward),
    COPY_CMD("jump-to-mark", "", 0, 0, ALWAYS, copy_cmd_jump_to_mark),
    COPY_CMD("next-prompt", "o", 0, 0, ALWAYS, copy_cmd_next_prompt),
    COPY_CMD("previous-prompt", "o", 0, 0, ALWAYS, copy_cmd_previous_prompt),
    COPY_CMD("middle-line", "", 0, 0, EMACS_ONLY, copy_cmd_middle_line),
    COPY_CMD("next-matching-bracket", "", 0, 0, ALWAYS, copy_cmd_next_matching_bracket),
    COPY_CMD("next-paragraph", "", 0, 0, EMACS_ONLY, copy_cmd_next_paragraph),
    COPY_CMD("next-space", "", 0, 0, EMACS_ONLY, copy_cmd_next_space),
    COPY_CMD("next-space-end", "", 0, 0, EMACS_ONLY, copy_cmd_next_space_end),
    COPY_CMD("next-word", "", 0, 0, EMACS_ONLY, copy_cmd_next_word),
    COPY_CMD("next-word-end", "", 0, 0, EMACS_ONLY, copy_cmd_next_word_end),
    COPY_CMD("other-end", "", 0, 0, EMACS_ONLY, copy_cmd_other_end),
    COPY_CMD("page-down", "", 0, 0, EMACS_ONLY, copy_cmd_page_down),
    COPY_CMD("page-down-and-cancel", "", 0, 0, ALWAYS, copy_cmd_page_down_and_cancel),
    COPY_CMD("page-up", "", 0, 0, EMACS_ONLY, copy_cmd_page_up),
    COPY_CMD("pipe-no-clear", "", 0, 1, NEVER, copy_cmd_pipe_no_clear),
    COPY_CMD("pipe", "", 0, 1, ALWAYS, copy_cmd_pipe),
    COPY_CMD("pipe-and-cancel", "", 0, 1, ALWAYS, copy_cmd_pipe_and_cancel),
    COPY_CMD("previous-matching-bracket", "", 0, 0, ALWAYS, copy_cmd_previous_matching_bracket),
    COPY_CMD("previous-paragraph", "", 0, 0, EMACS_ONLY, copy_cmd_previous_paragraph),
    COPY_CMD("previous-space", "", 0, 0, EMACS_ONLY, copy_cmd_previous_space),
    COPY_CMD("previous-word", "", 0, 0, EMACS_ONLY, copy_cmd_previous_word),
    COPY_CMD("rectangle-on", "", 0, 0, ALWAYS, copy_cmd_rectangle_on),
    COPY_CMD("rectangle-off", "", 0, 0, ALWAYS, copy_cmd_rectangle_off),
    COPY_CMD("rectangle-toggle", "", 0, 0, ALWAYS, copy_cmd_rectangle_toggle),
    COPY_CMD("refresh-from-pane", "", 0, 0, ALWAYS, copy_cmd_refresh_from_pane),
    COPY_CMD("scroll-bottom", "", 0, 0, ALWAYS, copy_cmd_scroll_bottom),
    COPY_CMD("scroll-down", "", 0, 0, EMACS_ONLY, copy_cmd_scroll_down),
    COPY_CMD("scroll-down-and-cancel", "", 0, 0, ALWAYS, copy_cmd_scroll_down_and_cancel),
    COPY_CMD("scroll-middle", "", 0, 0, ALWAYS, copy_cmd_scroll_middle),
    COPY_CMD("scroll-to-mouse", "e", 0, 0, EMACS_ONLY, copy_cmd_scroll_to_mouse),
    COPY_CMD("scroll-top", "", 0, 0, ALWAYS, copy_cmd_scroll_top),
    COPY_CMD("scroll-up", "", 0, 0, EMACS_ONLY, copy_cmd_scroll_up),
    COPY_CMD("search-again", "", 0, 0, ALWAYS, copy_cmd_search_again),
    COPY_CMD("search-backward", "", 0, 1, ALWAYS, copy_cmd_search_backward),
    COPY_CMD("search-backward-text", "", 0, 1, ALWAYS, copy_cmd_search_backward_text),
    COPY_CMD("search-backward-incremental", "", 1, 1, ALWAYS, copy_cmd_search_backward_incremental),
    COPY_CMD("search-forward", "", 0, 1, ALWAYS, copy_cmd_search_forward),
    COPY_CMD("search-forward-text", "", 0, 1, ALWAYS, copy_cmd_search_forward_text),
    COPY_CMD("search-forward-incremental", "", 1, 1, ALWAYS, copy_cmd_search_forward_incremental),
    COPY_CMD("search-reverse", "", 0, 0, ALWAYS, copy_cmd_search_reverse),
    COPY_CMD("select-line", "", 0, 0, ALWAYS, copy_cmd_select_line),
    COPY_CMD("select-word", "", 0, 0, ALWAYS, copy_cmd_select_word),
    // tmux's entry has clear 0, which is CLEAR_ALWAYS.
    COPY_CMD("selection-mode", "", 0, 1, ALWAYS, copy_cmd_selection_mode),
    COPY_CMD("set-mark", "", 0, 0, ALWAYS, copy_cmd_set_mark),
    COPY_CMD("start-of-line", "", 0, 0, EMACS_ONLY, copy_cmd_start_of_line),
    COPY_CMD("stop-selection", "", 0, 0, ALWAYS, copy_cmd_stop_selection),
    COPY_CMD("toggle-position", "", 0, 0, NEVER, copy_cmd_toggle_position),
    COPY_CMD("top-line", "", 0, 0, EMACS_ONLY, copy_cmd_top_line),
};

#define COPY_CMD_COUNT (sizeof copy_cmd_table / sizeof copy_cmd_table[0])

size_t sessions_copy_command_count(void) {
    return COPY_CMD_COUNT;
}

str sessions_copy_command_name(size_t i) {
    return copy_cmd_table[i].command;
}

static bool copy_cmd_is_alnum(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

STATUS enum status sessions_copy_parse_args(str template, size_t min, size_t max, const str *words, size_t nwords,
                                            struct sessions_copy_args *out, struct error *err) {
    *out = (struct sessions_copy_args){0};
    size_t i = 0;
    while (i < nwords) {
        str w = words[i];
        if (w.len < 2 || w.ptr[0] != '-') {
            break;
        }
        i++;
        if (w.len == 2 && w.ptr[1] == '-') {
            break;
        }
        for (size_t j = 1; j < w.len; j++) {
            char flag = w.ptr[j];
            if (flag == '?') {
                error_set(err, "%s", "");
                return status_failed;
            }
            if (!copy_cmd_is_alnum(flag)) {
                // The whole character, as the Rust's chars() named it.
                size_t n = copy_cmd_first_char_len(str_slice(w, j, w.len - j));
                error_set(err, "invalid flag -%.*s", (int)n, &w.ptr[j]);
                return status_failed;
            }
            if (str_find(template, str_slice(w, j, 1)) == template.len) {
                error_set(err, "unknown flag -%c", flag);
                return status_failed;
            }
            bool seen = false;
            for (size_t k = 0; k < out->nflags; k++) {
                seen = seen || out->flags[k] == flag;
            }
            if (!seen && out->nflags < sizeof out->flags) {
                out->flags[out->nflags] = flag;
                out->nflags++;
            }
        }
    }
    out->args = i < nwords ? &words[i] : nullptr;
    out->nargs = nwords - i;
    if (out->nargs < min) {
        error_set(err, "too few arguments (need at least %zu)", min);
        return status_failed;
    }
    if (out->nargs > max) {
        error_set(err, "too many arguments (need at most %zu)", max);
        return status_failed;
    }
    return status_ok;
}

// MOUSE_WHEEL: a wheel event, not a press, drag or release.
static bool copy_cmd_mouse_wheel(uint32_t b) {
    b &= 195;
    return b == 64 || b == 65;
}

// The mouse moved the cursor (window_copy_move_mouse).
static void copy_cmd_move_mouse(struct sessions_copy_mode *c, const struct sessions_core *core,
                                const struct sessions_mouse *m) {
    uint32_t s;
    uint32_t idx;
    uint32_t p;
    if (!sessions_mouse_pane(core, m, &s, &idx, &p) || p != c->pane) {
        return;
    }
    uint32_t x;
    uint32_t y;
    if (sessions_mouse_at(core, c->pane, m, false, &x, &y)) {
        sessions_copy_update_cursor(c, x, y);
    }
}

const struct sessions_copy_command *sessions_copy_command_find(str name) {
    for (size_t i = 0; i < COPY_CMD_COUNT; i++) {
        if (str_eq(copy_cmd_table[i].command, name)) {
            return &copy_cmd_table[i];
        }
    }
    return nullptr;
}

// A command by name, found (nullptr: none, which does nothing) and run with its arguments (nullptr:
// none), and
// what every command does after (window_copy_command's end).
static enum sessions_copy_outcome copy_cmd_run(struct sessions_copy_mode *c, struct sessions_core *core, str name,
                                               const struct sessions_copy_command *e,
                                               const struct sessions_copy_args *args,
                                               const struct sessions_mode_command *cmd) {
    const struct sessions_mouse *mouse = cmd->mouse != nullptr && cmd->mouse->valid ? cmd->mouse : nullptr;
    if (mouse != nullptr && !copy_cmd_mouse_wheel(mouse->b)) {
        copy_cmd_move_mouse(c, core, mouse);
    }

    enum sessions_copy_outcome action = SESSIONS_COPY_NOTHING;
    enum copy_cmd_clear clear = COPY_CLEAR_NEVER;
    if (e != nullptr && args != nullptr) {
        struct copy_cmd_state cs = {.args = args, .mouse = mouse, .client = cmd->client, .session = cmd->session};
        clear = e->clear;
        action = e->f(c, core, &cs);
    }

    if (!str_starts_with(name, STR("search-")) && c->searchmark != nullptr) {
        if (clear == COPY_CLEAR_EMACS_ONLY && c->keys == SESSIONS_MODE_KEYS_VI) {
            clear = COPY_CLEAR_NEVER;
        }
        if (clear != COPY_CLEAR_NEVER) {
            sessions_copy_clear_marks(c);
            c->searchx = -1;
            c->searchy = -1;
        }
        if (action == SESSIONS_COPY_NOTHING) {
            action = SESSIONS_COPY_REDRAW;
        }
    }
    c->prefix = 1;
    if (action != SESSIONS_COPY_CANCEL) {
        // The view (or, for Nothing, its first line with the indicator) draws again.
        c->dirty = true;
    }
    return action;
}

enum sessions_copy_outcome sessions_copy_run_command(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct sessions_copy_command *command,
                                                     const struct sessions_mode_command *cmd) {
    if (cmd->has_count) {
        c->prefix = cmd->count;
    }
    struct sessions_copy_args args;
    struct error err;
    if (sessions_copy_parse_args(command->template, command->min, command->max, cmd->words, cmd->nwords, &args,
                                 &err) != status_ok) {
        str why = error_text(&err);
        sessions_log_debug("window_copy_command: %.*s: %.*s", (int)command->command.len, command->command.ptr,
                           (int)why.len, why.ptr);
        return copy_cmd_run(c, core, command->command, nullptr, nullptr, cmd);
    }
    return copy_cmd_run(c, core, command->command, command, &args, cmd);
}

enum sessions_copy_outcome sessions_copy_run_words(struct sessions_copy_mode *c, struct sessions_core *core,
                                                   const struct sessions_mode_command *cmd) {
    if (cmd->has_count) {
        c->prefix = cmd->count;
    }
    if (cmd->nwords == 0) {
        return SESSIONS_COPY_NOTHING;
    }
    str command = cmd->words[0];
    const struct sessions_copy_command *e = sessions_copy_command_find(command);
    struct sessions_copy_args args;
    bool parsed = false;
    if (e != nullptr) {
        struct error err;
        const str *rest = cmd->nwords > 1 ? &cmd->words[1] : nullptr;
        if (sessions_copy_parse_args(e->template, e->min, e->max, rest, cmd->nwords - 1, &args, &err) != status_ok) {
            str why = error_text(&err);
            sessions_log_debug("window_copy_command: %.*s: %.*s", (int)command.len, command.ptr, (int)why.len,
                               why.ptr);
        } else {
            parsed = true;
        }
    }
    // An unknown command, or one whose words don't read, does nothing but what follows every one.
    return copy_cmd_run(c, core, command, parsed ? e : nullptr, parsed ? &args : nullptr, cmd);
}
