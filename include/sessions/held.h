// What the person does while a move holds the apps (held.c; ix/move calls it). From before the apps are held until they
// run again, no app is given a key, a click or a paste, and the core acts on none: each is kept, in order.
// - What the window reads is kept as the window sent it (its client's number and the record), and a key of the whole
//   desktop (Win) among it, so one that opens a menu or a tab does so once, in whichever build goes on, and what was
//   typed before it isn't given to that menu.
// - Each says what was in front as it was typed. Should something else than what the person did have put another there,
//   a key bound to nothing and a paste go to the pane they were typed at, and the rest is dropped.
// - What a call sends to a native pane (`pane send-keys`) is kept on the pane (native.c), and is in the pane's record.
// Off, this build's apps are given all of it. Carried through, the new build's are: the pane's from its record, the
// window's from what the old build says as its last act, before what the new window has read since.
#ifndef SESSIONS_HELD_H
#define SESSIONS_HELD_H

#include "base.h"
#include "platform/keys.h"

struct sessions_core;

// What has a window's keys: its tab's pane, or a menu, a popup, a question or a mode (copy mode) over it.
struct sessions_held_front {
    bool has_pane;
    bool over;
    uint32_t pane;
};

struct sessions_held_record {
    // The window it was typed in; none for a desktop's key and for what the other build's window read.
    bool has_client;
    uint32_t client;
    struct sessions_held_front front;
    // A key of the whole desktop, as the platform gave it, instead of a record.
    bool desktop;
    bool has_foreground;
    uint32_t foreground;
    platform_key_code key;
    struct buf record;
};

// The core's (restore.h's sessions_restore_state).
struct sessions_held {
    bool on;
    uint32_t begun; // how often it was
    bool giving;
    struct sessions_held_record *items; // those before given are acted on
    size_t given;
    size_t len;
    size_t cap;
};

// SESSIONS_TIMER_HELD fired: what still waits for a window is dropped (sessions_held_late).
#define SESSIONS_TIMER_HELD 29

void sessions_held_begin(struct sessions_core *core);
bool sessions_held_on(const struct sessions_core *core);
// The apps run again: given what was kept, in order. What waits for a window waits 5 s at most. Nothing when it isn't on.
void sessions_held_end(struct sessions_core *core);
// The same at a later pass of the loop, once what waits at the core's door is kept, and after that what the other build
// said (sessions_held_last's). A hold begun again meanwhile has it all, and goes on.
void sessions_held_end_after(struct sessions_core *core, str said);
void sessions_held_late(struct sessions_core *core);
// The window's record of client, kept: the registry's held_input acts on it later.
void sessions_held_keep(struct sessions_core *core, uint32_t client, str record);
// A key of the whole desktop, kept: false when no move holds the apps, and it is to be acted on.
bool sessions_held_desktop(struct sessions_core *core, platform_key_code key, bool has_foreground, uint32_t foreground);
// A window has attached: given what waits for one, if the apps run.
void sessions_held_attached(struct sessions_core *core);

// A build's last act, the old one's or a new one's that isn't ix after all: its window goes from the screen, so that
// what is typed next is the other one's, then what it sent that the loop hasn't taken yet is taken, and all that is kept
// is appended to w and forgotten here.
void sessions_held_last(struct sessions_core *core, struct buf *w);
// What the other build said so: before what is kept here, or after it.
void sessions_held_carried(struct sessions_core *core, str said, bool before);

void sessions_held_drop(struct allocator *a, struct sessions_held *h);

#endif
