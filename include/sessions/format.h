// Formats: #{...} expansion over the world's state (format.c).
//
// Chunk 7 ports this area; chunk 3 declared what the options and the registry use. Its functions
// here are stubs in src/unported.c until then.
#ifndef SESSIONS_FORMAT_H
#define SESSIONS_FORMAT_H

#include "base.h"

struct sessions_core;
// What a format is expanded for: client, session, tab, pane (format.rs's Context).
struct sessions_format_context;
// A format tree (struct format_tree): its context and the variables it has been given.
struct sessions_format_tree;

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

// --- Unported (chunk 7) -------------------------------------------------------------------------

// A format expanded with the tree, appended to out (format_expand).
void sessions_format_tree_expand(const struct sessions_format_tree *ft, str fmt, struct buf *out);
// format_single (format_create_defaults with format_defaults): fmt expanded for a client, session,
// tab and pane (each nullptr for none), appended to out.
void sessions_format_expand_context(struct sessions_core *core, const uint32_t *client, const uint32_t *session,
                                    const uint32_t *tab, const uint32_t *pane, str fmt, struct buf *out);

#endif
