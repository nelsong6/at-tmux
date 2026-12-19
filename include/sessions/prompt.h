// The answer line's editor (status.c's status_prompt_*): its keys and each kind's history.
//
// The editor touches nothing of the core: what a key needs from it (options, the top paste buffer,
// the history) comes in a struct sessions_prompt_env, and what the key asks of the
// prompt's owner (an answer, closing) comes back as steps, in the order status.c makes those calls.
#ifndef SESSIONS_PROMPT_H
#define SESSIONS_PROMPT_H

#include "base.h"
#include "platform.h"

#include "vt/utf8.h"

struct sessions_core;

// The prompt's flags (tmux.h's PROMPT_*), the same numbers.
// One key is the answer (copy mode's jumps).
#define SESSIONS_PROMPT_SINGLE 0x1u
// Digits only; any other key answers and is passed on (the repeat count).
#define SESSIONS_PROMPT_NUMERIC 0x2u
// Each change is an answer, prefixed =, - or + (copy mode's searches).
#define SESSIONS_PROMPT_INCREMENTAL 0x4u
// The next key is taken as typed (C-v).
#define SESSIONS_PROMPT_QUOTENEXT 0x40u

// What a prompt asks for (enum prompt_type): each kind keeps a history of its own.
enum sessions_prompt_kind : uint8_t {
    SESSIONS_PROMPT_COMMAND,
    SESSIONS_PROMPT_SEARCH,
    SESSIONS_PROMPT_TARGET,
    SESSIONS_PROMPT_WINDOW_TARGET,
};
#define SESSIONS_PROMPT_KINDS 4

// A kind by its name (status_prompt_type); false for one that isn't.
bool sessions_prompt_kind_from_name(str name, enum sessions_prompt_kind *out);
// Its name (status_prompt_type_string).
str sessions_prompt_kind_name(enum sessions_prompt_kind kind);

// A list of lines, oldest first.
struct sessions_prompt_lines {
    struct buf *items;
    size_t len;
    size_t cap;
};

// Every prompt's history, a list per kind (status_prompt_hlist), shared by all clients and kept in
// the history file.
struct sessions_prompt_history {
    struct allocator *a;
    struct sessions_prompt_lines lists[SESSIONS_PROMPT_KINDS];
};

void sessions_prompt_history_init(struct sessions_prompt_history *h, struct allocator *a);
void sessions_prompt_history_drop(struct sessions_prompt_history *h);
// Adds a line, keeping at most limit (status_prompt_add_history): the same line twice in a row is
// kept once.
void sessions_prompt_history_add(struct sessions_prompt_history *h, str line, enum sessions_prompt_kind kind,
                                 size_t limit);
// A line of the history file, kind:line (status_prompt_add_typed_history); a line with no kind, or
// one that isn't, is a command line whole (an older file's).
void sessions_prompt_history_add_typed(struct sessions_prompt_history *h, str line, size_t limit);
// The history file's text (status_prompt_save_history), appended to out: each kind's lines in order.
void sessions_prompt_history_file_text(const struct sessions_prompt_history *h, struct buf *out);
// Reads a history file's text (status_prompt_load_history): one entry per line, the last with or
// without its newline.
void sessions_prompt_history_load_text(struct sessions_prompt_history *h, str text, size_t limit);
// What the history file is, from the history-file option (status_prompt_find_history_file),
// appended to out: false for none (empty), the path when absolute, under home when it starts ~/
// (false with no home), and false otherwise.
bool sessions_prompt_history_path(str option, const str *home, struct buf *out);

// What follows an answer.
enum sessions_prompt_close : uint8_t {
    // The prompt closes whatever the answer says (a key prompt, a numeric prompt's end).
    SESSIONS_PROMPT_CLOSE_ALWAYS,
    // It closes unless the answer keeps it open (the input callback returned non-zero).
    SESSIONS_PROMPT_CLOSE_UNLESS_KEPT,
    // It stays (an incremental change).
    SESSIONS_PROMPT_CLOSE_NEVER,
};

enum sessions_prompt_step_kind : uint8_t {
    // Calls the prompt's answer with the text (none when cancelled); done is false for an
    // incremental prompt's change.
    SESSIONS_PROMPT_STEP_ANSWER,
    // Closes the prompt (status_prompt_clear).
    SESSIONS_PROMPT_STEP_CLEAR,
};

struct sessions_prompt_step {
    enum sessions_prompt_step_kind kind;
    bool has_text;
    struct buf text;
    bool done;
    enum sessions_prompt_close close;
};

#define SESSIONS_PROMPT_STEPS_MAX 4

// What a key did: its steps, in order; whether the status line needs drawing again; whether the
// key was not the prompt's and goes on to the bindings (status_prompt_key's 1).
struct sessions_prompt_outcome {
    struct sessions_prompt_step steps[SESSIONS_PROMPT_STEPS_MAX];
    size_t nsteps;
    bool redraw;
    bool pass_on;
};

void sessions_prompt_outcome_drop(struct sessions_prompt_outcome *out);

// What a key needs from the world outside the prompt.
struct sessions_prompt_host {
    void *self;
    // The newest paste buffer's bytes appended to out (paste_get_top); false for none.
    bool (*paste_top)(void *self, struct buf *out);
};

struct sessions_prompt_env {
    // The word-separators option.
    str separators;
    // The prompt-history-limit option.
    size_t history_limit;
    struct sessions_prompt_history *history;
    const struct sessions_prompt_host *host;
};

// A prompt's line: its characters, the cursor (an index into them), and the state keys change (the
// client's prompt_* fields).
struct sessions_prompt_editor {
    struct allocator *a;
    struct vt_utf8_list buffer;
    size_t index;
    uint32_t flags;
    enum sessions_prompt_kind kind;
    // What C-w cut, which C-y puts back before the paste buffer (prompt_saved).
    bool has_saved;
    struct vt_utf8_list saved;
    // An incremental prompt's starting text, which C-r and C-s on an empty line bring back.
    bool has_last;
    struct buf last;
    // Where each kind's history stands (prompt_hindex).
    size_t hindex[SESSIONS_PROMPT_KINDS];
};

// A line holding text, the cursor at its end; an incremental prompt starts empty and keeps text for
// C-r and C-s (status_prompt_set).
void sessions_prompt_editor_init(struct sessions_prompt_editor *e, struct allocator *a, str text, uint32_t flags,
                                 enum sessions_prompt_kind kind);
void sessions_prompt_editor_drop(struct sessions_prompt_editor *e);
// The line as text, appended to out (utf8_tocstr).
void sessions_prompt_editor_text(const struct sessions_prompt_editor *e, struct buf *out);
// Replaces the line, the cursor at its end, history back at the start (status_prompt_update).
void sessions_prompt_editor_set_text(struct sessions_prompt_editor *e, str text);
// The cursor's column and the line's width, in columns.
void sessions_prompt_editor_cursor_width(const struct sessions_prompt_editor *e, uint32_t *cursor, uint32_t *width);
// Forward past the next word (status_prompt_forward_word, M-f): spaces first, then the word.
void sessions_prompt_editor_forward_word(struct sessions_prompt_editor *e, str separators);
// Back to the start of the word (status_prompt_backward_word).
void sessions_prompt_editor_backward_word(struct sessions_prompt_editor *e, str separators);
// A key typed at the prompt (status_prompt_key); out is filled (dropped with
// sessions_prompt_outcome_drop).
void sessions_prompt_editor_key(struct sessions_prompt_editor *e, platform_key_code key,
                                const struct sessions_prompt_env *env, struct sessions_prompt_outcome *out);
// A paste buffer's characters, up to the first control character, DEL or byte that starts no
// character (status_prompt_paste's loop), appended to out.
void sessions_prompt_paste_characters(str data, struct vt_utf8_list *out);

#endif
