// What the person does in ix (did.c), one line of ix.log each: a tab opened, closed, switched to, split, and a row
// picked in one of sessions' own menus (kb ix-records-what-nelson-does). The main menu's other picks are lines of
// ix/fzt-automate's.
//
// A line says which tab, what runs in it, where he came from, and by what: a key, the mouse, a menu's row, a command
// typed in ix's shell, or the app that asked for it. It never holds what a tab or a pane is titled, which may be a
// mail's subject, nor what he typed. What nobody did has no line: the tabs a restore or a move brings back, and those
// that go as ix ends.
//
// No key waits for the disk: a line is copied, and the log's own thread writes it (sessions_log_event_later).
#ifndef SESSIONS_DID_H
#define SESSIONS_DID_H

#include "base.h"

#include "platform/keys.h"

struct sessions_action;
struct sessions_core;
struct sessions_found;
struct sessions_key_event;

enum sessions_by_kind {
    SESSIONS_BY_NOBODY,
    SESSIONS_BY_KEY,
    SESSIONS_BY_MOUSE,
    SESSIONS_BY_MENU,
    SESSIONS_BY_COMMAND,
    SESSIONS_BY_APP,
    // The program in the tab ended.
    SESSIONS_BY_ITSELF,
};

// By what the core is doing what it does now (core->by), as long as that call lasts.
struct sessions_by {
    enum sessions_by_kind kind;
    // The key, the click or the wheel; PLATFORM_KEYC_NONE for one that isn't told, an answer's.
    platform_key_code key;
    // Which call it is: what one call does to the tabs is told in one line.
    uint64_t act;
    // The row, the command or the app, cut to fit.
    char with[48];
    size_t len;
};

// From here on the core acts by this. What it acted by until now, which its caller puts back.
struct sessions_by sessions_by_set(struct sessions_core *core, enum sessions_by_kind kind, platform_key_code key,
                                   str with);

// The timer of the second below.
#define SESSIONS_TIMER_DID 30
// to is in front in place of from (nullptr: none, or it has gone). Told once it has stayed there for a second, so a key
// held down is one line, for where he ended.
void sessions_did_front(struct sessions_core *core, const uint32_t *from, uint32_t to);
// What waits for that second is told now, before what comes next.
void sessions_did_rested(struct sessions_core *core);
// A new tab, and a new pane beside from in its tab.
void sessions_did_opened(struct sessions_core *core, uint32_t tab);
void sessions_did_split(struct sessions_core *core, const uint32_t *from, uint32_t pane);
// He asks for a pane to close. Its app may take its time to, and its tab's line still says by what.
void sessions_did_ask_to_close(struct sessions_core *core, uint32_t pane);
// A pane's program has ended: from here on the core acts by that, or by what asked it to. As sessions_by_set.
struct sessions_by sessions_did_end(struct sessions_core *core, uint32_t pane);
// Runs a row of a menu of sessions' own that he picked, as sessions_action_run_now, and tells it.
void sessions_did_pick(struct sessions_core *core, const uint32_t *client, const struct sessions_found *current,
                       const struct sessions_key_event *event, struct sessions_action *action);

void sessions_did_register(struct sessions_core *core);

#endif
