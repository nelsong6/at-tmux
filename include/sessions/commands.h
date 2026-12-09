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
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/popup.h"
#include "sessions/world_shell.h"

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

// --- What chunk 15's commands share (the Rust's s7b_seams.rs) --------------------------------------

// The session, client, buffer, message, menu, popup, picker, palette and outside commands, each
// registered as the sessions piece's (the ix noun shared, as several pieces add verbs to it);
// false with why if one is refused.
STATUS enum status sessions_commands_register_s7b(struct sessions_registry *r, struct error *err);

// The command's target found with find flags and kept as the item's (cmdq_get_target); false (the
// item told why) when finding failed. With SESSIONS_FIND_CANFAIL nothing found is no failure.
bool sessions_commands_find(const struct sessions_core *core, struct sessions_item *item,
                            const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                            struct sessions_found *out);
// The same for -s, kept as the item's source (cmdq_get_source).
bool sessions_commands_find_source(const struct sessions_core *core, struct sessions_item *item,
                                   const struct lang_target *spec, enum sessions_target_kind kind, uint32_t flags,
                                   struct sessions_found *out);
// The client a command's -c or -t names, or the current one (CMD_CLIENT_CFLAG, CMD_CLIENT_TFLAG),
// kept as the item's target client; *has says whether there is one. False (the item told) when
// there is none and canfail (CMD_CLIENT_CANFAIL) isn't set.
bool sessions_commands_target_client(const struct sessions_core *core, struct sessions_item *item,
                                     const struct lang_target *spec, bool canfail, bool *has, uint32_t *client);
// The item told its request isn't this command's (s7b_seams.rs's wrong): an error.
enum sessions_cmd_result sessions_commands_wrong(struct sessions_item *item);
// The language's action (a menu item's, a switch's release) as the core's, into out
// (action_from_language): a request, or a handler the registry knows; false with why appended for
// an empty action, one with no request or a handler nobody registered.
bool sessions_commands_action(const struct sessions_core *core, const struct lang_action *action,
                              struct sessions_action *out, struct buf *why);
// Whether the item's run of commands repeats a key (CMDQ_STATE_REPEAT).
bool sessions_commands_repeating(const struct sessions_item *item);
// A typed target's text as tmux reads it (nullptr for none: *has false), appended to out; false
// (the item told "a target names nothing") for a target naming nothing.
bool sessions_commands_target_text(struct sessions_item *item, const struct lang_target *spec, bool *has,
                                   struct buf *out);

// A format tree for a context with the caller's variables added (format_create, format_defaults,
// format_add), FORMAT_VERBOSE when verbose; dropped with sessions_format_tree_drop.
struct sessions_format_tree;
struct sessions_format_context;
struct sessions_format_extra;
void sessions_commands_format_tree(struct sessions_format_tree *ft, const struct sessions_core *core,
                                   const struct sessions_format_context *ctx, const struct sessions_format_extra *extra,
                                   size_t nextra, bool verbose);
// A format expanded for a context with variables, through strftime first with time
// (format_expand_time), FORMAT_VERBOSE when verbose; appended to out.
void sessions_commands_expand(const struct sessions_core *core, const struct sessions_format_context *ctx,
                              const struct sessions_format_extra *extra, size_t nextra, str template, bool time,
                              bool verbose, struct buf *out);
// A tool's record of an object: the asked fields' values (answer_add_record, answer_query).
struct lang_record *sessions_commands_record(const struct sessions_core *core,
                                             const struct sessions_format_context *ctx,
                                             const struct lang_field_ref_list *fields);
// The template expanded for the item's target client and target (format_single_from_target),
// appended to out.
void sessions_commands_expand_from_target(const struct sessions_core *core, const struct sessions_item *item,
                                          str template, struct buf *out);

// A list command's run (session, client and buffer list): its request, the template a row prints
// with (the request's -F, else the default), and a tool's records when one asked (answer_list).
struct sessions_commands_list {
    const struct lang_list *r;
    str template;
    struct lang_answer *records;
};
void sessions_commands_list_start(const struct sessions_core *core, const struct sessions_item *item,
                                  const struct lang_list *r, const char *template, struct sessions_commands_list *l);
// One object: skipped when the filter is false, else printed with the template or a tool's record.
void sessions_commands_list_one(const struct sessions_core *core, struct sessions_item *item,
                                struct sessions_commands_list *l, const struct sessions_format_context *ctx,
                                const struct sessions_format_extra *extra, size_t nextra);
// The end: a tool's records as its answer.
void sessions_commands_list_end(struct sessions_item *item, struct sessions_commands_list *l);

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

// --- session (commands_session.c) ----------------------------------------------------------------

// A -x or -y value: "-" for the client's size (dflt with no client), else 1 to 65535, the error
// naming what ("width too small"); false with why.
STATUS enum status sessions_session_size_flag(str value, bool has_client, uint32_t client, uint32_t dflt,
                                              const char *what, uint32_t *out, struct error *err);
// A size as "%ux%u" reads it ("80x24"); false when it doesn't.
bool sessions_session_parse_size(str text, uint32_t *x, uint32_t *y);

// Where reorder puts a session: a place's name, or before (after) another session.
enum sessions_session_place {
    SESSIONS_SESSION_PLACE_FRONT,
    SESSIONS_SESSION_PLACE_BACK,
    SESSIONS_SESSION_PLACE_FORWARD,
    SESSIONS_SESSION_PLACE_BACKWARD,
    SESSIONS_SESSION_PLACE_AT,
};
// A place's name (front, back, forward, backward); false for any other.
bool sessions_session_place_from_name(str name, enum sessions_session_place *out);
// The sessions row of n with s (which it holds) moved to place, in place; other and after are
// SESSIONS_SESSION_PLACE_AT's.
void sessions_session_reorder_row(uint32_t *row, size_t n, uint32_t s, enum sessions_session_place place,
                                  uint32_t other, bool after);
// A typed target naming session s by its number (a's, for lang_free).
struct lang_target *sessions_session_target(struct allocator *a, uint32_t s);
// The menu of places for a session (or, with nullptr, the one the pick runs in), a typed menu open
// (a's, for lang_free): what reorder with no place opens (cmd_reorder_session_menu).
struct lang_menu_open *sessions_session_reorder_menu(struct allocator *a, const struct lang_target *source);
// A Claude state's option value: *value nullptr for done, which removes it; false for none.
bool sessions_session_status_value(enum lang_work_status status, const char **value);
// Whether a client with focus is looking at tab t (window_seen_by).
bool sessions_session_tab_seen(const struct sessions_core *core, uint32_t t);

extern const struct sessions_command_entry sessions_cmd_session_new;
extern const struct sessions_command_entry sessions_cmd_session_has;
extern const struct sessions_command_entry sessions_cmd_session_attach;
extern const struct sessions_command_entry sessions_cmd_session_kill;
extern const struct sessions_command_entry sessions_cmd_session_rename;
extern const struct sessions_command_entry sessions_cmd_session_list;
extern const struct sessions_command_entry sessions_cmd_session_restore;
extern const struct sessions_command_entry sessions_cmd_session_reorder;
extern const struct sessions_command_entry sessions_cmd_session_set_status;
extern const struct sessions_command_entry sessions_cmd_tab_set_status;
extern const struct sessions_command_entry sessions_cmd_session_lock;
extern const struct sessions_command_entry *const sessions_cmd_session_entries[];
extern const size_t sessions_cmd_session_entries_count;

// --- client (commands_client.c) ------------------------------------------------------------------

// How switch's -t text is found: a pane if it names one (`:`, `.`, `%` or the mouse's `=`), else a
// session, one with no client preferred.
void sessions_commands_switch_kind(const str *tflag, enum sessions_target_kind *kind, uint32_t *flags);
// A pane report's pane and report (`%N:report`), as cmd_refresh_report reads it; false when it
// isn't one. report points into value.
bool sessions_commands_pane_report(str value, uint32_t *pane, str *report);
// The pan after a move by adjust in dir (L, R, U or D), stopping at the tab's edges (pan_ox and
// pan_oy, unsigned as the C's).
void sessions_commands_pan_move(uint32_t *ox, uint32_t *oy, uint32_t sx, uint32_t sy, uint32_t osx, uint32_t osy,
                                char dir, uint32_t adjust);

extern const struct sessions_command_entry sessions_cmd_client_list;
extern const struct sessions_command_entry sessions_cmd_client_detach;
extern const struct sessions_command_entry sessions_cmd_client_suspend;
extern const struct sessions_command_entry sessions_cmd_client_switch;
extern const struct sessions_command_entry sessions_cmd_client_refresh;
extern const struct sessions_command_entry sessions_cmd_client_lock;
extern const struct sessions_command_entry sessions_cmd_ix_lock;
extern const struct sessions_command_entry *const sessions_cmd_client_entries[];
extern const size_t sessions_cmd_client_entries_count;

// --- buffer (commands_buffer.c) ------------------------------------------------------------------

// What a paste writes to a pane: data with each newline the separator, inside the bracketed
// paste's marks when bracket, appended to out.
void sessions_commands_paste_bytes(str data, str separator, bool bracket, struct buf *out);

extern const struct sessions_command_entry sessions_cmd_buffer_list;
extern const struct sessions_command_entry sessions_cmd_buffer_set;
extern const struct sessions_command_entry sessions_cmd_buffer_delete;
extern const struct sessions_command_entry sessions_cmd_buffer_load;
extern const struct sessions_command_entry sessions_cmd_buffer_save;
extern const struct sessions_command_entry sessions_cmd_buffer_show;
extern const struct sessions_command_entry sessions_cmd_buffer_paste;
extern const struct sessions_command_entry *const sessions_cmd_buffer_entries[];
extern const size_t sessions_cmd_buffer_entries_count;

// --- message (commands_message.c) ----------------------------------------------------------------

extern const struct sessions_command_entry sessions_cmd_message_show;
extern const struct sessions_command_entry sessions_cmd_message_list;
extern const struct sessions_command_entry *const sessions_cmd_message_entries[];
extern const size_t sessions_cmd_message_entries_count;

// --- menu, popup and picker (commands_menu.c) ------------------------------------------------------

// What a menu or popup's place is worked out from (cmd_display_menu_get_pos's inputs).
struct sessions_menu_pos_facts {
    // The client's terminal size.
    uint32_t tty_sx;
    uint32_t tty_sy;
    // The mouse event that ran the command, if any.
    bool has_mouse;
    uint32_t mouse_x;
    uint32_t mouse_y;
    // status_at_line: -1 for no status bar.
    int32_t status_at;
    // status_line_size.
    uint32_t status_lines;
    // status-position: 0 top.
    int64_t status_position;
    // The target tab's range on the status bar: its line and start column.
    bool has_tab_range;
    uint32_t tab_range_line;
    uint32_t tab_range_start;
    // tty_window_offset's ox and oy.
    uint32_t ox;
    uint32_t oy;
    // The target pane's offset and size.
    uint32_t pane_xoff;
    uint32_t pane_yoff;
    uint32_t pane_sx;
    uint32_t pane_sy;
};

// The popup_* format variables, their values kept beside them (so not to be copied).
#define SESSIONS_MENU_POS_VARS 20
struct sessions_menu_pos_vars {
    size_t n;
    struct sessions_format_extra v[SESSIONS_MENU_POS_VARS];
    char text[SESSIONS_MENU_POS_VARS][24];
};

// The popup_* format variables for a box of w by h (cmd_display_menu_get_pos), with the C's
// unsigned arithmetic where it had it.
void sessions_menu_cmd_pos_vars(const struct sessions_menu_pos_facts *f, uint32_t w, uint32_t h,
                                struct sessions_menu_pos_vars *v);
// strtol(p, NULL, 10): leading space, a sign and digits; 0 for none.
int64_t sessions_menu_cmd_strtol(str s);
// -x's letter (C, R, P, M, W) or -y's (C, P, M, S, W) as the variable it names, or the text as
// given; nullptr is C.
str sessions_menu_cmd_x_template(const str *x);
str sessions_menu_cmd_y_template(const str *y);
// A position's text expanded into out: one variable is read from v (empty when unset), a number
// is itself, anything else a format (left as it is with core nullptr).
void sessions_menu_cmd_expand_pos(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                  const struct sessions_menu_pos_vars *v, str template, struct buf *out);
// The box's top left from -x and -y once expanded: x kept inside the terminal, y given as the box's
// bottom.
void sessions_menu_cmd_place(str x, str y, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t *px,
                             uint32_t *py);
// A popup's close flags from -E, -EE, -k and -N; -1 keeps a popup being changed as it is.
int32_t sessions_popup_cmd_close_flags(enum lang_popup_close close, bool any_key, bool clear, bool modify);
// The words of the program a capability names: a path as it is, else the world's file with the
// role first; then args. False for a capability that expands to nothing.
bool sessions_commands_program_for_capability(const struct sessions_core *core, str capability,
                                              const struct lang_strs *args, struct sessions_words *out);
// A border's lines from -b by the option's choices, the default with no -b; false (the item told
// why) for a bad one.
bool sessions_menu_cmd_border_lines(const struct sessions_core *core, struct sessions_item *item, const char *option,
                                    bool has, str value, enum sessions_box_lines *out);
// A size from -w or -h (args_string_percentage) within min and the terminal's size; false (the
// item told "<what> <why>") for a bad one.
bool sessions_menu_cmd_size(struct sessions_item *item, const char *what, str value, int64_t min, uint32_t total,
                            uint32_t *out);

extern const struct sessions_command_entry sessions_cmd_menu_open;
extern const struct sessions_command_entry sessions_cmd_popup_open;
extern const struct sessions_command_entry sessions_cmd_picker_open;
extern const struct sessions_command_entry *const sessions_cmd_menu_entries[];
extern const size_t sessions_cmd_menu_entries_count;

// --- palette open (commands_palette.c) -----------------------------------------------------------

// One command's description in the manual: its first sentence and its section's tags.
struct sessions_palette_description {
    struct buf name;
    struct buf text;
    struct buf tags;
};

struct sessions_palette_descriptions {
    struct allocator *a;
    struct sessions_palette_description *items;
    size_t len;
    size_t cap;
};

// The manual the palette's descriptions come from (data/tmux.1, built in).
str sessions_palette_manual(void);
// Every command's description in a manual (palette-descriptions.c's main), into out (from a).
void sessions_palette_descriptions_of(struct allocator *a, str manual, struct sessions_palette_descriptions *out);
void sessions_palette_descriptions_drop(struct sessions_palette_descriptions *d);

// What a row runs.
enum sessions_palette_pick_kind {
    // Nothing: a folder.
    SESSIONS_PALETTE_PICK_NOTHING,
    // A typed action.
    SESSIONS_PALETTE_PICK_ACTION,
    // Words a person would type, parsed when the pick runs.
    SESSIONS_PALETTE_PICK_TEXT,
    // A template the typed text completes (%%), parsed when the pick runs.
    SESSIONS_PALETTE_PICK_TEMPLATE,
};

struct sessions_palette_pick {
    enum sessions_palette_pick_kind kind;
    struct sessions_action action; // SESSIONS_PALETTE_PICK_ACTION
    struct buf text;               // SESSIONS_PALETTE_PICK_TEXT, SESSIONS_PALETTE_PICK_TEMPLATE
};

// The palette being built and, once the popup closes, what its rows run.
struct sessions_palette {
    struct allocator *a;
    // The item that waits for the popup, whose state a pick runs with.
    uint64_t item;
    uint32_t tc;
    struct sessions_found target;
    struct buf rows;
    struct sessions_palette_pick *picks;
    size_t count;
    size_t cap;
    // The tags of the top-level rows being added.
    struct buf tags;
    struct sessions_palette_descriptions descriptions;
};

// An empty palette, and freed.
void sessions_palette_init(struct sessions_palette *p, struct allocator *a);
void sessions_palette_drop(struct sessions_palette *p);
// Adds a row (hint nullptr for none) running pick: its action and text taken.
void sessions_palette_add(struct sessions_palette *p, uint32_t depth, str name, str desc, const str *hint,
                          struct sessions_palette_pick pick);
// A pick of a kind with text (copied); one of nothing or an action has none.
struct sessions_palette_pick sessions_palette_pick_text(struct allocator *a, enum sessions_palette_pick_kind kind,
                                                        str text);
// Adds the words of s, split at any of seps, to a space-separated tag list, each once.
void sessions_palette_add_tags(struct buf *tags, str s, const char *seps);
// The palette's own substitution: %1 and the first %% take the text as typed, and %%% escapes
// the characters a double-quoted string acts on (escaped inside double quotes too).
void sessions_palette_template(str template, str text, struct buf *out);
// The required arguments in a usage, space separated: what is left once the bracketed (optional)
// parts are gone. False for none.
bool sessions_palette_required(str usage, struct buf *out);
// Removes the #[...] style directives from a name.
void sessions_palette_strip_styles(str s, struct buf *out);
// A name in a foreground colour as SGR codes around it; the name alone for the default.
void sessions_palette_sgr_fg(int32_t fg, str name, struct buf *out);
// A bound action's name cut for the name column (…), at a character's start.
void sessions_palette_cut_name(str command, struct buf *out);
// The pick a picker printed: the row's id below count and the text typed; false for no valid row.
bool sessions_palette_read_pick(str out, size_t count, size_t *id, struct buf *typed);

// The palette's answer as its popup closes: the picker's status and what it printed.
typedef void sessions_palette_closed(struct sessions_core *core, int32_t status, str out, void *data);
struct sessions_palette_callback {
    sessions_palette_closed *closed;
    void (*drop)(struct allocator *a, void *data);
    void *data;
};
// A popup running the picker with the rows piped to its standard input and its standard output
// read back (popup_display's stdio): the stub of fzt-automate's C port (src/unported.c), which
// opens none. cb is taken either way.
bool sessions_palette_pipes(struct sessions_core *core, uint32_t client, const struct sessions_popup_spec *spec,
                            const str *argv, size_t argc, const str *cwd, str rows,
                            const struct sessions_palette_callback *cb, uint64_t *id);

extern const struct sessions_command_entry sessions_cmd_palette_open;

#endif
