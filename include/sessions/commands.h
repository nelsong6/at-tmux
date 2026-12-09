// The core's commands (the cmd-*.c files; the Rust's commands/): one file per noun, each with its
// entries. Chunk 14 ports pane, tab, layout and bar (and session close and copy-name, whose C was
// one function with the pane's and tab's); the rest are chunks 15 and 16's.
//
// Each command reads its typed request into the C's arguments by name, then runs the C's body.
// Not ported: pipe-pane (no caller outside sessions; it fails clearly, as run-shell and if-shell
// were dropped), choose-tree's `tab find`.
#ifndef SESSIONS_COMMANDS_H
#define SESSIONS_COMMANDS_H

#include "base.h"
#include "language.h"

#include "sessions/command.h"

struct sessions_core;
struct sessions_registry;

// new-window -W's wait: a client switched to the new tab once its pane has drawn, the command
// waiting until then (struct new_window_draw).
struct sessions_new_tab_draw {
    uint64_t item;
    // The item's own client, whose going drops the wait.
    bool has_item_client;
    uint32_t item_client;
    uint32_t pane;
    // The client switched once the pane draws (referenced while it waits).
    uint32_t client;
    uint32_t session;
};

// The commands' own state (core->commands).
struct sessions_commands_state {
    struct allocator *a;
    struct sessions_new_tab_draw *draws;
    size_t ndraws;
    size_t draws_cap;
};

struct sessions_commands_state *sessions_commands_state_new(struct allocator *a);
void sessions_commands_state_free(struct sessions_commands_state *st);

// The pane, tab, layout and bar commands (and session close and copy-name), each registered as
// the sessions piece's; false with why if one is refused.
STATUS enum status sessions_commands_register_s7a(struct sessions_registry *r, struct error *err);

// --- What every command reads ---------------------------------------------------------------------

// A target's session, winlink index, tab and pane, as cmd_find_state holds them.
struct sessions_at {
    uint32_t s;
    uint32_t idx;
    uint32_t t;
    uint32_t p;
};

// The command's -t for its kind (the entry's .target, which cmdq_fire_command found before the
// C's exec), kept as the item's target; false (the item told why) unless every level is there.
bool sessions_commands_target(const struct sessions_core *core, struct sessions_item *item,
                              const struct lang_target *spec, enum sessions_target_kind kind, struct sessions_at *out);
// The same, the found state as it is (a tab index that names no tab yet).
bool sessions_commands_target_found(const struct sessions_core *core, struct sessions_item *item,
                                    const struct lang_target *spec, enum sessions_target_kind kind,
                                    struct sessions_found *out);
// -s found as the entry's .source, the marked pane its default with default_marked
// (CMD_FIND_DEFAULT_MARKED); every level there.
bool sessions_commands_source(const struct sessions_core *core, struct sessions_item *item,
                              const struct lang_target *spec, enum sessions_target_kind kind, bool default_marked,
                              struct sessions_at *out);
// cmd_find_target with flags, nothing kept on the item.
bool sessions_commands_resolve(const struct sessions_core *core, struct sessions_item *item,
                               const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                               struct sessions_found *out);

// One name and value (-e, -o).
struct sessions_command_pair {
    str name;
    str value;
};

// A command's program as the C's arguments: its words, folder, -e and -o, each borrowed from the
// request but for remain-on-exit's value, which is static.
struct sessions_command_program {
    const str *argv;
    size_t argc;
    bool has_cwd;
    str cwd;
    struct sessions_command_pair *environment;
    size_t nenvironment;
    struct sessions_command_pair *options;
    size_t noptions;
};

// A typed program (nullptr for none) into the C's arguments (-c, -e and argv): its keep as the
// remain-on-exit option first, then the request's own -o (options, nullptr for none) sorted by
// name; arrays from a, freed with sessions_command_program_drop.
void sessions_command_program_from(struct allocator *a, const struct lang_program *program,
                                   const struct lang_pairs *options, struct sessions_command_program *out);
void sessions_command_program_drop(struct allocator *a, struct sessions_command_program *p);

// args_string_percentage: a number in [min, max], or `N%` of curval; why not ("empty", "too
// small", "too large", "invalid").
STATUS enum status sessions_string_percentage(str s, int64_t min, int64_t max, int64_t curval, int64_t *out,
                                              struct error *err);

// The commands' print of a format for an object: the template expanded for the client, session,
// tab and pane (format_single), then given to the item.
void sessions_commands_print_format(const struct sessions_core *core, struct sessions_item *item, str template,
                                    const uint32_t *client, uint32_t session, uint32_t tab, const uint32_t *pane);

// cmdq_insert_hook of a hook by name after the item, with found as its target.
void sessions_commands_insert_hook(struct sessions_core *core, const struct sessions_item *item,
                                   const uint32_t *session, const struct sessions_found *found, const char *name);

// --- tab new -W's waits -----------------------------------------------------------------------------

// Whether a pane has a -W wait on it (wp->draw_wait != NULL).
bool sessions_new_tab_draw_waiting(const struct sessions_core *core, uint32_t pane);
// new-window -W's waits for a pane's first drawing given up, saying why (new_tab_draw_end).
void sessions_new_tab_draw_end(struct sessions_core *core, uint32_t pane, const char *why);
// A pane that drew lets a new-window -W waiting for it go on (new_tab_draw_check).
void sessions_new_tab_draw_check(struct sessions_core *core, uint32_t pane);
// A client has gone: a new-window -W it was waiting in is given up (new_tab_draw_client_lost).
void sessions_new_tab_draw_client_lost(struct sessions_core *core, uint32_t client);

// cmd_new_window_program_name: a program's name, the last part of its path, less .exe on Windows.
str sessions_tab_program_name(str path);

// --- bar toggles -------------------------------------------------------------------------------------

// Which bar a toggle is for: both (the status line), the tab bar, the session bar.
enum sessions_bar : uint8_t {
    SESSIONS_BAR_BOTH,
    SESSIONS_BAR_TAB,
    SESSIONS_BAR_SESSION,
};

// One option a toggle sets.
struct sessions_bar_set {
    const char *name;
    int64_t value;
};

// What a toggle sets, in the order the C set them (at most 3, their count returned), given
// whether the session shows a status line, `status` and each bar's option now.
size_t sessions_bar_toggle(enum sessions_bar bar, uint32_t statuslines, int64_t status, int64_t tab_bar,
                           int64_t session_bar, struct sessions_bar_set out[3]);

// --- The pane commands' shared parts ----------------------------------------------------------------

struct sessions_spawn_context;

// Flags set and cleared on a pane, if it is there.
void sessions_commands_pane_flags(struct sessions_core *core, uint32_t pane, uint32_t set, uint32_t clear);
// A pane's look changed: its tab's borders and status drawn again.
void sessions_commands_pane_changed(struct sessions_core *core, uint32_t pane);
// A size argument (-l, -x, -y) read by sessions_string_percentage against curval; false with the
// item told "<what> <why>".
bool sessions_commands_size(struct sessions_item *item, const char *what, str text, int64_t curval, int32_t *out);
// A program's -o pane options: checked alone with pane nullptr (before the pane is made), else set
// on the pane; a user option (@name) is only set. Why one isn't a pane option or its value doesn't
// read.
STATUS enum status sessions_commands_pane_options(struct sessions_core *core,
                                                  const struct sessions_command_program *prog, const uint32_t *pane,
                                                  struct error *err);
// spawn_pane for the item with the program's words, folder and environment: the new pane, or why.
STATUS enum status sessions_commands_spawn_pane(struct sessions_core *core, const struct sessions_item *item,
                                                struct sessions_spawn_context *sc,
                                                const struct sessions_command_program *prog, uint32_t *pane,
                                                struct error *err);

// --- pane capture, display and adopt's parts -----------------------------------------------------------

// capture-pane's -S and -E: each a line (negative counts back into the history), or all of it.
struct sessions_capture_lines {
    bool has_start;
    int32_t start;
    bool has_end;
    int32_t end;
    bool start_all;
    bool end_all;
};
// The first and last line of the grid to capture, top first.
void sessions_capture_range(const struct sessions_capture_lines *l, uint32_t hsize, uint32_t sy, uint32_t *top,
                            uint32_t *bottom);
// cmd_capture_pane_pending: what the parser holds back, appended to out; with escape each byte that
// isn't printable (or is a backslash) as \ooo.
void sessions_capture_pending(str pending, bool escape, struct buf *out);

// cmd_display_panes_key: a digit picks pane 0 to 9, a letter 10 to 35; false for another key or
// one with a modifier.
bool sessions_display_key_index(platform_key_code key, uint32_t *index);
// display-panes' template as an action: `handler <name>` names a compiled handler (true, its name
// a view of the template); anything else is `pane select`.
bool sessions_display_handler(str template, str *name);

// The part of a pane (offset off, size) a view (view_off, view_size) shows: its offset in the view
// and size; false for none.
bool sessions_visible_part(uint32_t off, uint32_t size, uint32_t view_off, uint32_t view_size, uint32_t *o,
                           uint32_t *n);

// A client's view of its tab (tty_window_offset) and its status line's place.
struct sessions_pane_view {
    uint32_t ox;
    uint32_t oy;
    uint32_t sx;
    uint32_t sy;
    bool statustop;
    uint32_t statuslines;
};

// One thing display-panes draws over a pane: text in the pane's colour as the foreground, or a
// block of the big digits in it as the background.
struct sessions_pane_number {
    bool block;
    uint32_t x;
    uint32_t y;
    uint8_t len;
    char text[31];
};
struct sessions_pane_numbers {
    struct sessions_pane_number *items;
    size_t len;
    size_t cap;
};
// cmd_display_panes_draw_pane's layout for pane number pane at xoff,yoff of psx by psy: its number
// in big digits (or small if they don't fit), its size top right and its letter (panes 10 to 34)
// under the digits, appended to out (from a). digit is the clock's table.
void sessions_pane_number_cells(struct allocator *a, uint32_t pane, uint32_t xoff, uint32_t yoff, uint32_t psx,
                                uint32_t psy, const struct sessions_pane_view *view,
                                bool (*digit)(uint32_t digit, uint32_t row, uint32_t col),
                                struct sessions_pane_numbers *out);
void sessions_pane_numbers_drop(struct allocator *a, struct sessions_pane_numbers *l);

// cmd_adopt_pane_draw's bytes: a captured screen with each newline a CR LF, appended to out.
void sessions_adopt_screen_bytes(str in, struct buf *out);

// --- The entries ---------------------------------------------------------------------------------------

extern const struct sessions_command_entry sessions_cmd_pane_split;
extern const struct sessions_command_entry sessions_cmd_pane_kill;
extern const struct sessions_command_entry sessions_cmd_pane_close;
extern const struct sessions_command_entry sessions_cmd_tab_close;
extern const struct sessions_command_entry sessions_cmd_session_close;
extern const struct sessions_command_entry sessions_cmd_pane_select;
extern const struct sessions_command_entry sessions_cmd_pane_last;
extern const struct sessions_command_entry sessions_cmd_pane_swap;
extern const struct sessions_command_entry sessions_cmd_pane_join;
extern const struct sessions_command_entry sessions_cmd_pane_move;
extern const struct sessions_command_entry sessions_cmd_pane_break;
extern const struct sessions_command_entry sessions_cmd_pane_resize;
extern const struct sessions_command_entry sessions_cmd_pane_respawn;
extern const struct sessions_command_entry sessions_cmd_pane_capture;
extern const struct sessions_command_entry sessions_cmd_pane_clear_history;
extern const struct sessions_command_entry sessions_cmd_pane_send_keys;
extern const struct sessions_command_entry sessions_cmd_pane_send_prefix;
extern const struct sessions_command_entry sessions_cmd_pane_pipe;
extern const struct sessions_command_entry sessions_cmd_pane_copy_mode;
extern const struct sessions_command_entry sessions_cmd_pane_clock;
extern const struct sessions_command_entry sessions_cmd_pane_display;
extern const struct sessions_command_entry sessions_cmd_pane_adopt;
extern const struct sessions_command_entry sessions_cmd_pane_export;

extern const struct sessions_command_entry sessions_cmd_tab_new;
extern const struct sessions_command_entry sessions_cmd_tab_kill;
extern const struct sessions_command_entry sessions_cmd_tab_unlink;
extern const struct sessions_command_entry sessions_cmd_tab_select;
extern const struct sessions_command_entry sessions_cmd_tab_next;
extern const struct sessions_command_entry sessions_cmd_tab_previous;
extern const struct sessions_command_entry sessions_cmd_tab_last;
extern const struct sessions_command_entry sessions_cmd_tab_move;
extern const struct sessions_command_entry sessions_cmd_tab_link;
extern const struct sessions_command_entry sessions_cmd_tab_swap;
extern const struct sessions_command_entry sessions_cmd_tab_rename;
extern const struct sessions_command_entry sessions_cmd_tab_rotate;
extern const struct sessions_command_entry sessions_cmd_tab_resize;
extern const struct sessions_command_entry sessions_cmd_tab_respawn;
extern const struct sessions_command_entry sessions_cmd_tab_reopen;
extern const struct sessions_command_entry sessions_cmd_tab_copy_name;
extern const struct sessions_command_entry sessions_cmd_session_copy_name;
extern const struct sessions_command_entry sessions_cmd_tab_toggle_single;
extern const struct sessions_command_entry sessions_cmd_tab_list;
extern const struct sessions_command_entry sessions_cmd_pane_list;

extern const struct sessions_command_entry sessions_cmd_layout_select;
extern const struct sessions_command_entry sessions_cmd_layout_next;
extern const struct sessions_command_entry sessions_cmd_layout_previous;
extern const struct sessions_command_entry sessions_cmd_bar_toggle;
extern const struct sessions_command_entry sessions_cmd_bar_toggle_tab;
extern const struct sessions_command_entry sessions_cmd_bar_toggle_session;

// Each noun's entries, in the Rust's order.
extern const struct sessions_command_entry *const sessions_cmd_pane_entries[];
extern const size_t sessions_cmd_pane_entries_count;
extern const struct sessions_command_entry *const sessions_cmd_tab_entries[];
extern const size_t sessions_cmd_tab_entries_count;
extern const struct sessions_command_entry *const sessions_cmd_layout_entries[];
extern const size_t sessions_cmd_layout_entries_count;

#endif
