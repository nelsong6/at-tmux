// The status line (status.c): each client's lines, the message shown over them, the question
// asked there and its answer line, the timer that draws them again, and where on the client they are;
// and the screen interface's own state (what status.c keeps in globals).
#ifndef SESSIONS_STATUS_H
#define SESSIONS_STATUS_H

#include "base.h"

#include "sessions/command.h"
#include "sessions/format_draw.h"
#include "vt/grid.h"
#include "sessions/key_bindings.h"
#include "vt/map.h"
#include "sessions/prompt.h"
#include "vt/screen.h"

struct sessions_core;

// The screen interface's timers (SESSIONS_SOURCE_TIMER's timer_kind; the objects have 1 to 6).
// A client's status-interval (status_timer_callback): n is the client.
#define SESSIONS_TIMER_STATUS 16
// A client's message's display-time (status_message_callback): n is the client.
#define SESSIONS_TIMER_MESSAGE 17
// The sessions row's relayout at the next loop pass (status_sessions_relayout).
#define SESSIONS_TIMER_SESSIONS_RELAYOUT 18
// A pane's clock, each second (window_clock_timer_callback): n is the pane.
#define SESSIONS_TIMER_CLOCK 19

// Arms one of the screen interface's timers, after ms milliseconds, and disarms one.
void sessions_ui_arm(struct sessions_core *core, uint8_t kind, uint32_t n, uint64_t ms);
void sessions_ui_disarm(struct sessions_core *core, uint8_t kind, uint32_t n);

// The most lines a status line has (STATUS_LINES_LIMIT).
#define SESSIONS_STATUS_LINES_LIMIT 5

// One line as last drawn (struct status_line_entry): its expanded format and the ranges a click
// finds.
struct sessions_status_entry {
    bool has_expanded;
    struct buf expanded;
    struct sessions_style_ranges ranges;
};

// How a question reads its answer: one key, the character it types (copy mode's jumps); digits,
// answered at the first other key, which then goes on as a key (the repeat count); or each change
// as it is typed, prefixed = for a new search and - or + (C-r, C-s) for the next match up or down
// (copy mode's searches).
struct sessions_prompt_ask {
    bool one_key;
    bool numeric;
    bool incremental;
};

// What an answer calls: compiled code given the answer and who asked, which does the work itself.
struct sessions_key_press;
typedef void sessions_prompt_answered(struct sessions_core *core, const struct sessions_key_press *press, str text);

// A client's question and its answer line (struct client's prompt_* fields).
struct sessions_status_prompt {
    // The question, with a space after it.
    struct buf question;
    // Its line, how it is answered (the editor's flags) and its kind's history.
    struct sessions_prompt_editor editor;
    // Who asked, and what each answer calls; answering while it runs.
    struct sessions_key_press press;
    sessions_prompt_answered *answered;
    bool answering;
    // Which question this is, so an answer that asks another can tell.
    uint64_t serial;
};

// A client's status line and what is shown over it (struct status_line, with the message and
// prompt struct client holds).
struct sessions_client_status {
    // The prompt; nullptr for none.
    struct sessions_status_prompt *prompt;
    // The message (the client's message_* fields), while has_message.
    struct buf message;
    struct sessions_status_entry entries[SESSIONS_STATUS_LINES_LIMIT];
    // The lines as the status formats draw them (sl->screen), while has_screen.
    struct vt_screen screen;
    // The screen a message or prompt draws on while it shows (sl->active when it isn't
    // sl->screen), while has_active, and how many hold it.
    struct vt_screen active;
    uint32_t references;
    // The prompt's cursor column, set as it draws (c->prompt_cursor).
    uint32_t prompt_cursor;
    // The style the lines were last drawn with (sl->style).
    struct vt_grid_cell style;
    bool has_screen;
    bool has_active;
    bool has_message;
    // Keys go on to the pane while the message shows.
    bool message_ignore_keys;
    // The message is drawn as plain text, its #[...] not styles.
    bool message_ignore_styles;
    // The interval timer is running.
    bool timer;
};

struct sessions_ui_client_entry {
    uint32_t client;
    struct sessions_client_status *status;
};

struct sessions_popup;

struct sessions_ui_popup_entry {
    uint64_t id;
    struct sessions_popup *popup;
};

// The screen interface's own state (core->ui).
struct sessions_ui_state {
    // Each kind's answers (status_prompt_hlist), shared by all clients: Up and Down bring them back.
    struct sessions_prompt_history history;
    // Each client's status line (struct sessions_ui_client_entry by client), made the first time
    // it is asked for, gone at status_free.
    struct vt_map clients;
    // A relayout for the sessions row waits for the loop (status_sessions_changed).
    bool sessions_relayout;
    // The number the next prompt is known by.
    uint64_t next_prompt;
    // Open popups (struct sessions_ui_popup_entry by number); each is on its client's overlay.
    struct vt_map popups;
    uint64_t next_popup;
};

struct sessions_ui_state *sessions_ui_state_new(struct allocator *a);
// Frees it and everything it holds (the core's end).
void sessions_ui_state_free(struct sessions_core *core);

// A client's status, made the first time it's asked for; and the one it has, or nullptr.
struct sessions_client_status *sessions_status_of(struct sessions_core *core, uint32_t client);
const struct sessions_client_status *sessions_status_get(const struct sessions_core *core, uint32_t client);

// The interval timer fired (status_timer_callback).
void sessions_status_timer_fired(struct sessions_core *core, uint32_t client);
// Whether session draws the sessions row (status_sessions_row): the status line and the session
// bar are on, and the server has more than one session that isn't hidden.
bool sessions_status_sessions_row(const struct sessions_core *core, uint32_t session);
// Lays the clients out again for the sessions row (status_sessions_relayout).
void sessions_status_sessions_relayout(struct sessions_core *core);
// Keeps the status line's lines while a message or prompt draws over a copy (status_push_screen),
// and goes back to them once nothing holds the copy (status_pop_screen).
void sessions_status_push_screen(struct sessions_core *core, uint32_t client);
void sessions_status_pop_screen(struct sessions_core *core, uint32_t client);
// Shows a message (status_message_set), or with no client records it in the message log. delay
// -1 is display-time, 0 until a key, else milliseconds.
void sessions_status_message_set_for(struct sessions_core *core, const uint32_t *client, int64_t delay,
                                     bool ignore_styles, bool ignore_keys, bool no_freeze, str text);
// The message's text, while one shows; false for none.
bool sessions_status_message_text(const struct sessions_core *core, uint32_t client, str *out);
// Draws the status lines into the client's status screen (status_redraw): whether they changed.
bool sessions_status_redraw(struct sessions_core *core, uint32_t client);
// Draws the message over the status line (status_message_redraw): whether it changed.
bool sessions_status_message_redraw(struct sessions_core *core, uint32_t client);

// --- The answer line ------------------------------------------------------------------------------

// Asks question on the client of press, its line starting as initial (an incremental question
// starts empty, initial kept for C-r and C-s), Up and Down bringing back kind's history ("search"
// or "command"). Each answer (each change, if incremental) calls answered then and there, for where
// it was asked (kb ix-is-functions-commands-only-in-the-shell). Takes any overlay and message off
// the client first. False, with nothing asked, with no client, a kind that isn't, or a question
// already up.
bool sessions_status_ask(struct sessions_core *core, const struct sessions_key_press *press, str question, str initial,
                         str kind, struct sessions_prompt_ask how, sessions_prompt_answered *answered);
// Draws the question and its line over the status line: whether it changed.
bool sessions_status_prompt_redraw(struct sessions_core *core, uint32_t client);

#endif
