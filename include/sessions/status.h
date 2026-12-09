// The status line (status.c): each client's lines, the message shown over them, the prompt, the
// timer that draws them again, and where on the client they are; and the screen interface's own
// state (what status.c keeps in globals).
#ifndef SESSIONS_STATUS_H
#define SESSIONS_STATUS_H

#include "base.h"

#include "sessions/command.h"
#include "sessions/format_draw.h"
#include "sessions/grid.h"
#include "sessions/key_bindings.h"
#include "sessions/map.h"
#include "sessions/prompt.h"
#include "sessions/screen.h"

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

// What a prompt does after an answer (the input callback's return, and status_prompt_update).
enum sessions_prompt_next : uint8_t {
    SESSIONS_PROMPT_NEXT_CLOSE,
    SESSIONS_PROMPT_NEXT_KEEP,
    // Asks the next question: a new prompt and line (the callback filled next_prompt and
    // next_input), the history from the start.
    SESSIONS_PROMPT_NEXT_UPDATE,
};

// A prompt's answer (prompt_input_cb): the client, the text (nullptr if cancelled) and whether it
// is the end (false for an incremental prompt's change). For an update it fills next_prompt and
// next_input.
typedef enum sessions_prompt_next sessions_prompt_input(struct sessions_core *core, uint32_t client, void *data,
                                                        const str *text, bool done, struct buf *next_prompt,
                                                        struct buf *next_input);
// Frees a prompt's data (prompt_free_cb).
typedef void sessions_prompt_data_drop(struct allocator *a, void *data);

// A client's prompt (struct client's prompt_* fields).
struct sessions_status_prompt {
    // The question, drawn as a format (prompt_string).
    struct buf text;
    struct sessions_prompt_editor editor;
    // What the prompt was asked for (prompt_formats' state): its target.
    struct sessions_found target;
    // Its answer and that answer's data; on_input is nullptr while it runs.
    sessions_prompt_input *on_input;
    void *data;
    sessions_prompt_data_drop *drop;
    // Which prompt this is, so an answer that asks another can tell.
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
    struct sessions_screen screen;
    // The screen a message or prompt draws on while it shows (sl->active when it isn't
    // sl->screen), while has_active, and how many hold it.
    struct sessions_screen active;
    uint32_t references;
    // The prompt's cursor column, set as it draws (c->prompt_cursor).
    uint32_t prompt_cursor;
    // The style the lines were last drawn with (sl->style).
    struct sessions_grid_cell style;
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
    // Every prompt's history (status_prompt_hlist), shared by all clients.
    struct sessions_prompt_history history;
    // Each client's status line (struct sessions_ui_client_entry by client), made the first time
    // it is asked for, gone at status_free.
    struct sessions_map clients;
    // A relayout for the sessions row waits for the loop (status_sessions_changed).
    bool sessions_relayout;
    // The number the next prompt is known by.
    uint64_t next_prompt;
    // Open popups (struct sessions_ui_popup_entry by number); each is on its client's overlay.
    struct sessions_map popups;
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

// --- The prompt ---------------------------------------------------------------------------------

// Asks prompt on a client, its line starting as input (status_prompt_set): each answer goes to
// on_input with data (taken; drop frees it, nullptr for none). Takes any overlay, message and
// prompt off the client first. flags are SESSIONS_PROMPT_*.
void sessions_status_prompt_set(struct sessions_core *core, uint32_t client, const struct sessions_found *target,
                                str prompt, str input, uint32_t flags, enum sessions_prompt_kind kind,
                                sessions_prompt_input *on_input, void *data, sessions_prompt_data_drop *drop);
// Asks the next question on the same prompt (status_prompt_update).
void sessions_status_prompt_update(struct sessions_core *core, uint32_t client, str prompt, str input);
// The prompt's vi mode is command (prompt_mode == PROMPT_COMMAND).
bool sessions_status_prompt_command_mode(const struct sessions_core *core, uint32_t client);
// A kind's history, oldest first.
const struct sessions_prompt_lines *sessions_status_prompt_history(const struct sessions_core *core,
                                                                   enum sessions_prompt_kind kind);
// Clears a kind's history, or every kind's with kind nullptr.
void sessions_status_prompt_clear_history(struct sessions_core *core, const enum sessions_prompt_kind *kind);
// Draws the prompt over the status line (status_prompt_redraw): whether it changed.
bool sessions_status_prompt_redraw(struct sessions_core *core, uint32_t client);

// Asks prompt on the item's client; on y (or Enter with default_yes) runs action (taken) with the
// item's state (cmd-confirm-before.c with a typed action). The item does not wait.
enum sessions_cmd_result sessions_status_confirm(struct sessions_core *core, const struct sessions_item *item,
                                                 str prompt, bool default_yes, struct sessions_action *action);

// How a prompt reads its answer (command-prompt's -1, -N, -i).
struct sessions_prompt_ask {
    bool one_key;
    bool numeric;
    bool incremental;
};

// What a prompt's answer runs: compiled code given the answer, adding the actions to run with the
// item's state to out. A built-in never builds command text from an answer.
typedef void sessions_prompt_answered(struct sessions_core *core, const struct sessions_item *item, str text,
                                      struct sessions_actions *out);

// Asks prompt on the item's client, starting with initial, of kind (its history's name); each
// answer (each change, if incremental) runs answered (cmd-command-prompt.c with compiled answer
// code). The item does not wait.
enum sessions_cmd_result sessions_status_ask(struct sessions_core *core, const struct sessions_item *item, str prompt,
                                             str initial, str kind, struct sessions_prompt_ask how,
                                             sessions_prompt_answered *answered);

// --- Completion (prompt_complete.c) ---------------------------------------------------------------

// Completes word, which starts at character offset of the prompt's line (status_prompt_complete):
// the text to put in its place appended to out, or false (perhaps having opened a menu of
// choices). prompt is the prompt's question.
bool sessions_prompt_complete(struct sessions_core *core, uint32_t client, str prompt,
                              const struct sessions_prompt_editor *editor, str word, size_t offset, struct buf *out);
// The longest common prefix of a list, at a character boundary, appended to out
// (status_prompt_complete_prefix); false for an empty list.
bool sessions_prompt_complete_prefix(const struct buf *list, size_t count, struct buf *out);

#endif
