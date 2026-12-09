// Formats (format.c): #{...} expansion over the world's state, kept for what draws (the status
// bars, a tab's name, `message show`, `-F` on list commands), never for logic in a binding.
//
// What changed from tmux's C, as the Rust had it:
// - A tree names its client, session, winlink, tab, pane and paste buffer by number and reads the
//   core; expanding reads, never changes, the world.
// - `#(command)` runs nothing and expands to nothing: formats only draw, no world format uses one,
//   and the regress cases expect what a job's first, still empty, result gave.
// - strftime is this component's (format_time.h), printing what each platform's C library printed.
//
// Drawing expanded text and measuring it is format_draw.h; times are format_time.h.
#ifndef SESSIONS_FORMAT_H
#define SESSIONS_FORMAT_H

#include "base.h"

#include "sessions/keys.h"
#include "sessions/map.h"

struct sessions_answer_fields;
struct sessions_core;
struct sessions_item;
struct sessions_winlink_ref;

// What a format is expanded for (struct format_place): the tree's client, session, tab and pane,
// each has_ saying it is there.
struct sessions_format_context {
    bool has_client;
    bool has_session;
    bool has_tab;
    bool has_pane;
    uint32_t client;
    uint32_t session;
    uint32_t tab;
    uint32_t pane;
};

// A registered format variable: its text for a context into out, or false for none.
typedef bool sessions_format_callback(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                      struct buf *out);

enum sessions_format_value_kind {
    SESSIONS_FORMAT_TEXT,
    SESSIONS_FORMAT_NUMBER,
    SESSIONS_FORMAT_FLAG,
    // Seconds since the epoch.
    SESSIONS_FORMAT_TIME,
    SESSIONS_FORMAT_PANE,
    SESSIONS_FORMAT_TAB,
    SESSIONS_FORMAT_SESSION,
};

// A variable's value as its function types it (struct format_value): has false is no value here
// (no pane, say). Only the member of its kind is used; text is owned.
struct sessions_format_value {
    enum sessions_format_value_kind kind;
    bool has;
    struct buf text;
    int64_t number; // NUMBER and TIME
    bool flag;
    uint32_t id; // PANE, TAB and SESSION
};

// The value as #{...} shows it (format_value_text), appended to out: a number in decimal, a flag 1
// or 0, a time its seconds, ids as tmux writes them (%1, @1, $1); false if there is none.
bool sessions_format_value_text(const struct sessions_format_value *v, struct buf *out);

// A tree's flags (FORMAT_*).
#define SESSIONS_FORMAT_TREE_STATUS 0x1u
#define SESSIONS_FORMAT_TREE_FORCE 0x2u
#define SESSIONS_FORMAT_TREE_NOJOBS 0x4u
#define SESSIONS_FORMAT_TREE_VERBOSE 0x8u
#define SESSIONS_FORMAT_TREE_LAST 0x10u
#define SESSIONS_FORMAT_TREE_JOBEVENT 0x20u
// Tags: none, or a pane's or tab's (FORMAT_PANE|id, FORMAT_WINDOW|id).
#define SESSIONS_FORMAT_TAG_NONE 0u
#define SESSIONS_FORMAT_TAG_PANE 0x80000000u
#define SESSIONS_FORMAT_TAG_WINDOW 0x40000000u

// What a tree was made for (enum format_type).
enum sessions_format_type {
    SESSIONS_FORMAT_TYPE_UNKNOWN,
    SESSIONS_FORMAT_TYPE_SESSION,
    SESSIONS_FORMAT_TYPE_TAB,
    SESSIONS_FORMAT_TYPE_PANE,
};

struct sessions_format_tree;

// A variable a function gives (format_add_cb): its text into out, or false for none ("").
typedef bool sessions_format_entry_callback(const struct sessions_format_tree *ft, struct buf *out);

enum sessions_format_entry_kind {
    SESSIONS_FORMAT_ENTRY_TEXT,
    SESSIONS_FORMAT_ENTRY_TIME,
    SESSIONS_FORMAT_ENTRY_CALLBACK,
};

// A variable a caller added (struct format_entry), the tree's entries' entry by key: text, a time
// in seconds, or a function giving text.
struct sessions_format_entry {
    str key; // a view of owned
    struct buf owned;
    enum sessions_format_entry_kind kind;
    struct buf text;
    int64_t time;
    sessions_format_entry_callback *callback;
};

// A mouse event a tree's command item ran with (the tree's struct mouse_event): where it was,
// which pane it was over, and where the client's status lines are (statusat -1 for none).
struct sessions_format_mouse {
    bool valid;
    bool has_pane;
    uint32_t x;
    uint32_t y;
    uint32_t b;
    uint32_t pane;
    int32_t statusat;
    uint32_t statuslines;
    // The event as the client read it, for the commands' mouse functions.
    struct sessions_mouse event;
};

// A format tree (struct format_tree): what a format is expanded against. Made with
// sessions_format_tree_init (or _init_defaults), dropped with sessions_format_tree_drop.
struct sessions_format_tree {
    const struct sessions_core *core;
    enum sessions_format_type type;
    // format_defaults' client (ft->c), session, winlink (session, index), tab and pane.
    bool has_c;
    bool has_s;
    bool has_wl;
    bool has_w;
    bool has_wp;
    // The newest paste buffer, by name.
    bool has_pb;
    // The client the tree was made for (ft->client).
    bool has_client;
    uint32_t c;
    uint32_t s;
    uint32_t wl_session;
    uint32_t wl_idx;
    uint32_t w;
    uint32_t wp;
    uint32_t client;
    struct buf pb;
    uint32_t flags;
    uint32_t tag;
    struct sessions_format_mouse m;
    // struct sessions_format_entry by key.
    struct sessions_map entries;
};

// A new tree (format_create): for a client (nullptr for none), run by a command item or not
// (nullptr), with a tag and flags. A client below the server's level runs nothing (server-low.c).
void sessions_format_tree_init(struct sessions_format_tree *ft, const struct sessions_core *core,
                               const uint32_t *client, const struct sessions_item *item, uint32_t tag,
                               uint32_t flags);
// A tree with its defaults (format_create_defaults): made for the item's client.
void sessions_format_tree_init_defaults(struct sessions_format_tree *ft, const struct sessions_core *core,
                                        const struct sessions_item *item, const uint32_t *c, const uint32_t *s,
                                        const struct sessions_winlink_ref *wl, const uint32_t *wp);
void sessions_format_tree_drop(struct sessions_format_tree *ft);
// Set what the tree is for (format_defaults): what isn't given comes from what is, the session
// from the client, the winlink its current one, the pane its tab's active one.
void sessions_format_defaults(struct sessions_format_tree *ft, const uint32_t *c, const uint32_t *s,
                              const struct sessions_winlink_ref *wl, const uint32_t *wp);
// The tree's tab (format_defaults_window).
void sessions_format_set_tab(struct sessions_format_tree *ft, uint32_t tab);
// Add a variable's text (format_add), a time in seconds (format_add_tv), or a function giving its
// text (format_add_cb).
void sessions_format_add(struct sessions_format_tree *ft, str key, str value);
void sessions_format_add_time(struct sessions_format_tree *ft, str key, int64_t seconds);
void sessions_format_add_callback(struct sessions_format_tree *ft, str key, sessions_format_entry_callback *cb);
// Merge another tree's added text variables (format_merge).
void sessions_format_merge(struct sessions_format_tree *ft, const struct sessions_format_tree *from);
// The tree's pane (format_get_pane); false for none.
bool sessions_format_tree_pane(const struct sessions_format_tree *ft, uint32_t *pane);
// The context a registered field is given (struct format_place).
struct sessions_format_context sessions_format_tree_context(const struct sessions_format_tree *ft);
// Each variable and its value (format_each): the fields with a value, then the tree's own.
void sessions_format_each(const struct sessions_format_tree *ft, void (*cb)(void *arg, str key, str value),
                          void *arg);

// A format expanded with the tree, appended to out (format_expand).
void sessions_format_tree_expand(const struct sessions_format_tree *ft, str fmt, struct buf *out);
// A format passed through strftime first, then expanded (format_expand_time).
void sessions_format_tree_expand_time(const struct sessions_format_tree *ft, str fmt, struct buf *out);
// A field's value, typed as its function gives it (format_field), its text from a (out->text
// initialised by the caller): false if key is not a field.
bool sessions_format_field(const struct sessions_format_tree *ft, str key, struct allocator *a,
                           struct sessions_format_value *out);
// A variable's value as #{key} shows it (format_lookup), appended to out: a user option, a
// variable added to the tree or a field; false for none.
bool sessions_format_lookup(const struct sessions_format_tree *ft, str key, struct buf *out);

// The tree as the language's answers read it: a field is sessions_format_field, a user option
// sessions_format_lookup. The tree must outlive out.
void sessions_format_answer_fields(const struct sessions_format_tree *ft, struct sessions_answer_fields *out);

// Is this true (format_true): anything but "" and "0".
bool sessions_format_is_true(str s);
// The first of end's bytes outside any #{...} and past escapes (format_skip): its offset, or false.
bool sessions_format_skip(str s, str end, size_t *at);
// The idx'th single-character alias's variable as a format (#W is #{tab_name}), appended to out,
// and its letter, 0 for an unused one (format_alias_text); false past the last.
bool sessions_format_alias_text(uint32_t idx, char *letter, struct buf *out);

// Expand a single format for a target (format_single): a tree with its defaults, the command
// item's client its own (item nullptr for none); appended to out.
void sessions_format_single(const struct sessions_core *core, const struct sessions_item *item, str fmt,
                            const uint32_t *c, const uint32_t *s, const struct sessions_winlink_ref *wl,
                            const uint32_t *wp, struct buf *out);
// A format expanded for a context, as sessions_format_single with no item.
void sessions_format_expand(const struct sessions_core *core, const struct sessions_format_context *ctx, str fmt,
                            struct buf *out);
// A format expanded for a context, strftime's sequences too (format_create, format_defaults,
// format_expand_time): what pipe-pane expands its command with.
void sessions_format_expand_time(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                 str fmt, struct buf *out);
// A variable of the caller's own added to a tree before it expands (format_add before
// format_expand).
struct sessions_format_extra {
    str key;
    str value;
};
// A format expanded for a context with the caller's variables: a list command's per-row fields,
// `command list -F`'s command_list_name and the rest.
void sessions_format_expand_with(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                 const struct sessions_format_extra *extra, size_t nextra, str fmt,
                                 struct buf *out);
// format_single (format_create_defaults with format_defaults): fmt expanded for a client, session,
// tab and pane (each nullptr for none), appended to out.
void sessions_format_expand_context(const struct sessions_core *core, const uint32_t *client,
                                    const uint32_t *session, const uint32_t *tab, const uint32_t *pane, str fmt,
                                    struct buf *out);
// Runs run(arg) with every format tree made meanwhile, on this thread, about the paste buffer name
// (format_defaults_paste_buffer): `buffer list` expands each row with it, where every other tree
// has the newest. name must outlive the call.
void sessions_format_with_buffer(str name, void (*run)(void *arg), void *arg);

// The core's format variables (format.c's format_cb_* and its table, format-fields.h): each a
// function of the tree giving a typed value, sorted by name. The language's field list is the view
// of these a tool gets.
size_t sessions_format_field_count(void);
const char *sessions_format_field_name(size_t i);
// Where a field is in the table (format_table_get); false for none.
bool sessions_format_field_find(str name, size_t *i);
// The i'th field's value for a tree (out->text initialised by the caller).
void sessions_format_field_get(size_t i, const struct sessions_format_tree *ft, struct sessions_format_value *out);

#endif
