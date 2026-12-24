// What the person does while a move holds the apps (held.c; ix/move calls it). From before the apps are held until they
// run again, no app is given a key, a click or a paste, and the core acts on none: each is kept, in order.
// - What the window reads is kept as the window sent it (its client's number and the record), so a key that would open
//   a menu or a tab does so once, in whichever build goes on.
// - What a call sends to a native pane (`pane send-keys`) is kept on the pane (native.c), and is in the pane's record.
// Off, this build's apps are given all of it. Carried through, the new build's are: the pane's from its record, the
// window's from what the old build says as its last act, before what the new window has read since.
#ifndef SESSIONS_HELD_H
#define SESSIONS_HELD_H

#include "base.h"

struct sessions_core;

struct sessions_held_record {
    uint32_t client;
    struct buf record;
};

struct sessions_held_list {
    struct sessions_held_record *items;
    size_t len;
    size_t cap;
};

// The core's (restore.h's sessions_restore_state).
struct sessions_held {
    bool on;
    struct sessions_held_list typed;
    // The old build's window's: the first window that attaches here is given it.
    struct sessions_held_list carried;
};

void sessions_held_begin(struct sessions_core *core);
bool sessions_held_on(const struct sessions_core *core);
// The apps run again: given what was kept, in order. Nothing when it isn't on.
void sessions_held_end(struct sessions_core *core);
// The window's record of client, kept: the registry's held_input acts on it later.
void sessions_held_keep(struct sessions_core *core, uint32_t client, str record);
// A window has attached: given what the old build's window had read, if the apps run.
void sessions_held_attached(struct sessions_core *core, uint32_t client);

// The old build's last act: its window goes from the screen, so that what is typed next is the new one's, then what it
// sent that the loop hasn't taken yet is taken, and all that is kept of the window's appended to w.
void sessions_held_last(struct sessions_core *core, struct buf *w);
// The new build: what those were, however many the old one said, one after the other.
void sessions_held_carried(struct sessions_core *core, str said);

void sessions_held_drop(struct allocator *a, struct sessions_held *h);

#endif
