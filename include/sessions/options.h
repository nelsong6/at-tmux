// Options (options.c and options-table.c). Each object holds its own; the table says each
// option's type, scope and default. at-defaults' values are defaults in the table, so
// `option set -u` returns to them.
//
// What changed from the C, and why:
// - An object's options have no parent pointer. Where tmux walked `oo->parent`, a function takes
//   the core and a place (the server, the global session or tab options, or a session's, tab's or
//   pane's own) and walks pane, tab, global tab options; session, global session options; as
//   options_create's parents were.
// - A command option (a hook, `default-client-command`) holds typed actions, never command text
//   (kb ordos-builtins-compiled-not-scripted); text is parsed once, where a person or a config
//   file typed it.
// - The batching of change reports (options_change_begin/end) and the hand-over's record of the
//   starting values live in the server's own options (their state), the one global tmux kept them
//   in.
// - Every call into an area that isn't this one goes through options_seams.c, so what options need
//   of the others is in one place.
#ifndef SESSIONS_OPTIONS_H
#define SESSIONS_OPTIONS_H

#include "base.h"

#include "sessions/key_bindings.h"
#include "sessions/map.h"
#include "sessions/style.h"
#include "sessions/wire.h"

struct sessions_core;
struct sessions_found;
struct sessions_format_tree;
struct sessions_format_value;

// An array option (OPTIONS_TABLE_IS_ARRAY): items by index.
#define SESSIONS_OPTION_IS_ARRAY 0x1u
// A hook: an array of commands run on an event.
#define SESSIONS_OPTION_IS_HOOK 0x2u
// A style: checked as one when set (unless it holds a format).
#define SESSIONS_OPTION_IS_STYLE 0x4u

// Where an option may live: server, session, tab, pane, or several (OPTIONS_TABLE_*).
#define SESSIONS_SCOPE_NONE 0x0u
#define SESSIONS_SCOPE_SERVER 0x1u
#define SESSIONS_SCOPE_SESSION 0x2u
#define SESSIONS_SCOPE_TAB 0x4u
#define SESSIONS_SCOPE_PANE 0x8u
#define SESSIONS_SCOPE_TAB_PANE (SESSIONS_SCOPE_TAB | SESSIONS_SCOPE_PANE)

// input-buffer-size's default (INPUT_BUF_DEFAULT_SIZE).
#define SESSIONS_INPUT_BUF_DEFAULT_SIZE 1048576
// default-terminal's default.
#define SESSIONS_TMUX_TERM "ordos-256color"

// An option's kind (enum options_table_type). Key, colour, flag and choice are numbers.
enum sessions_option_type {
    SESSIONS_OPTION_STRING,
    SESSIONS_OPTION_NUMBER,
    SESSIONS_OPTION_KEY,
    SESSIONS_OPTION_COLOUR,
    SESSIONS_OPTION_FLAG,
    SESSIONS_OPTION_CHOICE,
    SESSIONS_OPTION_COMMAND,
};

// An option as the table has it (struct options_table_entry; a piece's option_entry). Fields left
// out of an entry are zero or nullptr (none).
struct sessions_option_entry {
    const char *name;
    enum sessions_option_type kind;
    uint8_t scope;
    uint8_t flags;
    int64_t minimum;
    int64_t maximum;
    const char *const *choices;
    size_t choice_count;
    const char *default_str;
    int64_t default_num;
    const char *const *default_arr;
    size_t default_arr_count;
    const char *separator;
    const char *pattern;
    const char *text; // nullptr reads as ""
    const char *unit;
};

bool sessions_option_entry_is_array(const struct sessions_option_entry *e);

// The core's own options, sorted as options-table.c lists them (an option's place is its index).
extern const struct sessions_option_entry sessions_options_builtin[];
extern const size_t sessions_options_builtin_count;

// Another spelling of an option's name, and the option it is.
struct sessions_option_name_pair {
    const char *from;
    const char *to;
};
extern const struct sessions_option_name_pair sessions_options_other_names[];
extern const size_t sessions_options_other_name_count;

// A Claude window's state as a colour, unless @claude-style says otherwise: blue while working,
// amber while it needs the user (waiting or attention).
extern const char sessions_options_claude_style[];

enum sessions_option_value_kind {
    SESSIONS_VALUE_STRING,
    SESSIONS_VALUE_NUMBER,
    SESSIONS_VALUE_COMMANDS,
    SESSIONS_VALUE_ARRAY,
};

// A value (union options_value): text, a number (also a key, colour, flag or choice), commands,
// or an array's items (struct sessions_option_array_item by index). Only the member of its kind is
// used.
struct sessions_option_value {
    enum sessions_option_value_kind kind;
    struct buf string;
    int64_t number;
    struct sessions_actions commands;
    struct sessions_map array;
};

struct sessions_option_array_item {
    uint32_t idx;
    struct sessions_option_value value;
};

// One option an object holds (struct options_entry).
struct sessions_option_item {
    struct buf name;
    // nullptr for a user option (@name).
    const struct sessions_option_entry *table;
    struct sessions_option_value value;
};

bool sessions_option_item_is_array(const struct sessions_option_item *o);

// Which options: the server's, the global session or tab ones, or an object's own.
enum sessions_place_kind {
    SESSIONS_PLACE_SERVER,
    SESSIONS_PLACE_GLOBAL_SESSION,
    SESSIONS_PLACE_GLOBAL_TAB,
    SESSIONS_PLACE_SESSION,
    SESSIONS_PLACE_TAB,
    SESSIONS_PLACE_PANE,
};

struct sessions_place {
    enum sessions_place_kind kind;
    uint32_t id; // the session's, tab's or pane's
};

bool sessions_place_eq(struct sessions_place a, struct sessions_place b);
// Where these options are (option_where): the scope.
uint8_t sessions_place_scope(struct sessions_place p);
bool sessions_place_is_global(struct sessions_place p);

struct sessions_option_baseline;

// A place and an option changed there, held while a set is open.
struct sessions_option_change {
    struct sessions_place place;
    struct buf name;
};

// Changes held while a set is open, and the hand-over's record of how the globals started.
struct sessions_option_state {
    uint32_t changing;
    struct sessions_option_change *changes;
    size_t changes_len;
    size_t changes_cap;
    struct sessions_option_baseline *upgrade_start;
};

// An object's options (struct options): by name, sorted as strcmp sorts. Entries are
// { str name; struct sessions_option_item *item; }, the name the item's own.
struct sessions_options {
    struct allocator *a;
    struct sessions_map items;
    // Only the server's own options keep this: what tmux kept in options.c's globals.
    struct sessions_option_state state;
};

struct sessions_option_slot {
    str name;
    struct sessions_option_item *item;
};

void sessions_options_init(struct sessions_options *oo, struct allocator *a);
void sessions_options_drop(struct sessions_options *oo);

// Every option held here, by name (options_first, options_next).
size_t sessions_options_count(const struct sessions_options *oo);
const struct sessions_option_item *sessions_options_item_at(const struct sessions_options *oo, size_t i);

// The options at a place, or nullptr when its object doesn't exist.
const struct sessions_options *sessions_options_at(const struct sessions_core *core, struct sessions_place place);
struct sessions_options *sessions_options_at_mut(struct sessions_core *core, struct sessions_place place);
// The options a place's inherit from (options_get_parent): a pane's tab's, a tab's the global tab
// options, a session's the global session options; the globals none (false).
bool sessions_options_parent(const struct sessions_core *core, struct sessions_place place,
                             struct sessions_place *out);
// Another spelling's option (options_map_name), or the name itself.
str sessions_options_map_name(str name);
// Every option: the core's own table, then the pieces' (options_table, registry.c).
size_t sessions_options_table_count(const struct sessions_core *core);
const struct sessions_option_entry *sessions_options_table_at(const struct sessions_core *core, size_t i);
// The table's entry for an option (options_table_find), or nullptr.
const struct sessions_option_entry *sessions_options_table_find(const struct sessions_core *core, str name);

// The option these options hold themselves (options_get_only), by its name or its other spelling;
// nullptr for none.
const struct sessions_option_item *sessions_options_get_only(const struct sessions_options *oo, str name);
struct sessions_option_item *sessions_options_get_only_mut(struct sessions_options *oo, str name);

// The option at a place or inherited (options_get), and the place it was found at (found may be
// nullptr); nullptr for none.
const struct sessions_option_item *sessions_options_get_item(const struct sessions_core *core,
                                                             struct sessions_place place, str name,
                                                             struct sessions_place *found);
// A string option's value (options_get_string). Missing, or not a string, is fatal as in the C:
// the table guarantees every global holds it.
str sessions_options_get_string(const struct sessions_core *core, struct sessions_place place, str name);
// A number option's value: a number, key, colour, flag or choice (options_get_number).
int64_t sessions_options_get_number(const struct sessions_core *core, struct sessions_place place, str name);
// A command option's actions (options_get_command).
const struct sessions_actions *sessions_options_get_commands(const struct sessions_core *core,
                                                             struct sessions_place place, str name);

// Open a set: its changes are reported when the last one open closes (options_change_begin).
void sessions_options_change_begin(struct sessions_core *core);
// Close a set (options_change_end), reporting each option changed while it was open, once, in
// the order they first changed.
void sessions_options_change_end(struct sessions_core *core);

// An option as text (options_to_string), appended to out: an array whole (items joined by a
// space) when idx is nullptr, or one item ("" if it has none); a flag as on or off unless numeric.
void sessions_options_to_string(struct buf *out, const struct sessions_option_item *o, const uint32_t *idx,
                                bool numeric);
// A table option's default as text (options_default_to_string), appended to out.
void sessions_options_default_to_string(struct buf *out, const struct sessions_option_entry *entry);
// Make an option at a place its table default (options_default), then the world's own defaults
// (at-defaults, the registry's option_defaults) replace the table's where they have one, so
// `option set -u` returns to them.
void sessions_options_default(struct sessions_core *core, struct sessions_place place,
                              const struct sessions_option_entry *entry);
// The global options as the table makes them: every option at its default in the server's, the
// global session's or the global tab's options by its scope (tmux.c's start). The pieces register
// their options first.
void sessions_options_fill_globals(struct sessions_core *core);
// Make an empty option of the table's at a place, replacing any there (options_empty): an array
// option set item by item starts so.
void sessions_options_empty(struct sessions_core *core, struct sessions_place place,
                            const struct sessions_option_entry *entry);

// Clear an array (options_array_clear).
void sessions_options_array_clear(struct sessions_core *core, struct sessions_place place, str name);
// An array's item (options_array_get), or nullptr.
const struct sessions_option_value *sessions_options_array_get(const struct sessions_option_item *o, uint32_t idx);
// Set an array's item from text, or with value nullptr remove it (options_array_set): a string
// (appended to with append), a colour or commands, as the option holds.
STATUS enum status sessions_options_array_set(struct sessions_core *core, struct sessions_place place, str name,
                                              uint32_t idx, const str *value, bool append, struct error *err);
// Set a command array's item to typed actions as they are (a hook's, taken), at an index or, with
// idx nullptr, at the first free one (options_array_add_commands).
STATUS enum status sessions_options_array_add_commands(struct sessions_core *core, struct sessions_place place,
                                                       str name, const uint32_t *idx,
                                                       struct sessions_actions *commands, struct error *err);
// Set an array from text (options_array_assign): split at its separator (a space or comma by
// default), each part going at the first free index; with an empty separator the whole text is
// one item. Empty parts are skipped.
STATUS enum status sessions_options_array_assign(struct sessions_core *core, struct sessions_place place, str name,
                                                 str s, struct error *err);

// A name and its index, `name[3]` (options_parse): *name a view of s. False if malformed.
bool sessions_options_parse(str s, str *name, bool *has_idx, uint32_t *idx);
// An option by `name[idx]`, at a place only or inherited (options_parse_get); nullptr for none.
const struct sessions_option_item *sessions_options_parse_get(const struct sessions_core *core,
                                                              struct sessions_place place, str s, bool only,
                                                              bool *has_idx, uint32_t *idx);

enum sessions_option_match {
    SESSIONS_OPTION_MATCH_FOUND,
    // The start of more than one option's name.
    SESSIONS_OPTION_MATCH_AMBIGUOUS,
    SESSIONS_OPTION_MATCH_NONE,
};

// What an option name a person typed matches (options_match): its full name (a view of s or of
// the table) and index; a user option as typed.
enum sessions_option_match sessions_options_match_name(const struct sessions_core *core, str s, str *name,
                                                       bool *has_idx, uint32_t *idx);
// sessions_options_match_name, then the option at a place only or inherited (options_match_get):
// *out nullptr when the name matched but nothing holds it.
enum sessions_option_match sessions_options_match_get(const struct sessions_core *core,
                                                      struct sessions_place place, str s, bool only,
                                                      const struct sessions_option_item **out, bool *has_idx,
                                                      uint32_t *idx);

// Set a string option, or append to it with its separator (options_set_string). A user option is
// made if missing; another missing one is made at its default first.
void sessions_options_set_string(struct sessions_core *core, struct sessions_place place, str name, bool append,
                                 str value);
// Set a number option: a number, key, colour, flag or choice (options_set_number).
void sessions_options_set_number(struct sessions_core *core, struct sessions_place place, str name, int64_t value);
// Set a command option's actions (options_set_command), taken.
void sessions_options_set_commands(struct sessions_core *core, struct sessions_place place, str name,
                                   struct sessions_actions *value);

// What a command's flags and target say about where to set or show an option
// (options_scope_from_name's and options_scope_from_flags' inputs: -g, -p, -w, -s).
struct sessions_scope_flags {
    bool global;
    bool pane;
    bool window;
    bool server;
    // The command is a tab one (show-window-options, set-window-option): as -w.
    bool tab_command;
};

// Where a named option goes, by the table's scope for it (options_scope_from_name): the options
// and the scope. A user option goes by the flags alone. target is the -t given, or nullptr.
STATUS enum status sessions_options_scope_from_name(const struct sessions_core *core, struct sessions_scope_flags flags,
                                                    str name, const struct sessions_found *found, const str *target,
                                                    struct sessions_place *place, uint8_t *scope, struct error *err);
// Where an option goes by the command's flags alone (options_scope_from_flags): -s the server, -p
// the pane, -w (or a tab command) the tab, else the session; -g the global ones.
STATUS enum status sessions_options_scope_from_flags(struct sessions_scope_flags flags,
                                                     const struct sessions_found *found, const str *target,
                                                     struct sessions_place *place, uint8_t *scope, struct error *err);

// A choice's number (options_find_choice): the last that matches, as the C's loop leaves it.
STATUS enum status sessions_options_find_choice(const struct sessions_option_entry *entry, str value, int64_t *out,
                                                struct error *err);
// Set an option from the text a person gave (options_from_string), as its type reads it; value
// nullptr is allowed only for a flag or choice, which it toggles. entry is nullptr for a user
// option.
STATUS enum status sessions_options_from_string(struct sessions_core *core, struct sessions_place place,
                                                const struct sessions_option_entry *entry, str name, const str *value,
                                                bool append, struct error *err);
// Is a string option a format, so its value follows what the format reads (options_is_format)?
bool sessions_options_is_format(const struct sessions_core *core, struct sessions_place place, str name);
// Does only what draws outside panes read this option (options_outside_panes)?
bool sessions_options_outside_panes(str name);
// Apply an option set by a command (options_push_changes): each part of the world that keeps
// something worked out from it works it out again, then what shows it is redrawn.
void sessions_options_push_changes(struct sessions_core *core, str name);
// Unset an option (options_remove_or_default): a global one returns to its default, as one change;
// an object's own is removed; with idx, an array's item is removed.
STATUS enum status sessions_options_remove_or_default(struct sessions_core *core, struct sessions_place place,
                                                      str name, const uint32_t *idx, struct error *err);

// This build's option defaults that hold text (options_default_text): each string, command or
// array item default, named (an array's with its index), with 'c' for a command option's and 'o'
// for the rest.
struct sessions_option_default_text {
    struct buf name;
    char kind;
    const char *text;
};

struct sessions_option_default_texts {
    struct sessions_option_default_text *items;
    size_t len;
    size_t cap;
};

void sessions_options_default_texts(struct allocator *a, struct sessions_option_default_texts *out);
void sessions_options_default_texts_drop(struct allocator *a, struct sessions_option_default_texts *t);

// A string option read as a style (options_string_to_style): over the default cell, a value
// holding a format expanded first with the tree, if one is given (ft may be nullptr). False if the
// option isn't a string or doesn't parse.
bool sessions_options_string_to_style(const struct sessions_core *core, struct sessions_place place, str name,
                                      const struct sessions_format_tree *ft, struct sessions_style *out);
// An option's own value at a place, typed as the table says (option_typed): a number option as a
// number, a flag as a flag, the rest as text (a choice by its name, an array whole). False when the
// place holds none of its own. out is a format value (format.h), its text from a.
bool sessions_options_typed(struct allocator *a, const struct sessions_core *core, struct sessions_place place,
                            str name, struct sessions_format_value *out);

// --- options_seams.c: what options need of the other areas -----------------------------------

// options_from_string's checks on a value alone, nothing set (the C set it on options it then
// threw away): why the value doesn't suit the option. Command values are parsed with a.
STATUS enum status sessions_options_value_check(struct allocator *a, const struct sessions_option_entry *entry, str v,
                                               struct error *err);

// Commands from text a person or config file gave (cmd_parse_from_string, now words to typed
// requests), into out (initialised). Empty text is no commands, without asking the parser.
STATUS enum status sessions_options_parse_commands(struct allocator *a, str text, struct sessions_actions *out,
                                                   struct error *err);
// Commands as text, as `option show` prints them (cmd_list_print): requests in their words, a
// handler by its name, separated by " ; ".
void sessions_options_commands_to_text(struct buf *out, const struct sessions_actions *commands);
// A pane's screen takes the pane's `pane-hidden-text`, as the pane sees it (its own, its tab's or
// the global one): the texts its rows hide.
void sessions_options_pane_hidden_text(struct sessions_core *core, uint32_t pane);
// What options_push_changes did after a command set an option (options_seams.c says whose each
// part is).
void sessions_options_seams_push_changes(struct sessions_core *core, str name, bool outside_panes_only);

// --- options_upgrade.c: options across the move (options.c's HAVE_SERVER_UPGRADE part) --------

// Record the globals as they start (options_upgrade_baseline), their built-in settings applied
// and before any configuration: each global tree's options as text, by name.
void sessions_options_upgrade_baseline(struct sessions_core *core);
void sessions_options_baseline_drop(struct allocator *a, struct sessions_option_baseline *b);
// Save the options set at a place (not inherited ones) for the server's replacement, less global
// ones still as this build started (options_upgrade_save), as one object onto w. Numbers go as
// numbers, keys by name; strings, array items and commands as text, which is how they are set.
void sessions_options_upgrade_save(const struct sessions_core *core, struct sessions_place place, struct buf *w);
// Restore options saved by sessions_options_upgrade_save at a place (options_upgrade_restore). One
// the new build no longer has, or no longer of the same kind, is left out.
STATUS enum status sessions_options_upgrade_restore(struct sessions_core *core, struct sessions_place place,
                                                    struct sessions_wire_reader *r, struct error *err);

#endif
