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

// --- The entries ---------------------------------------------------------------------------------------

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
extern const struct sessions_command_entry *const sessions_cmd_tab_entries[];
extern const size_t sessions_cmd_tab_entries_count;
extern const struct sessions_command_entry *const sessions_cmd_layout_entries[];
extern const size_t sessions_cmd_layout_entries_count;

#endif
