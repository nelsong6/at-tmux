// Restore: the session set and the hand-over (session-set.c, handover.c).
//
// Chunk 17 ports this area; chunk 3 declared what the registry holds.
#ifndef SESSIONS_RESTORE_H
#define SESSIONS_RESTORE_H

#include "base.h"

// One part of what the move carries to the new build, a piece's (handover.rs's HandoverPart).
struct sessions_handover_part;
struct sessions_core;
struct sessions_item;
struct sessions_actions;

// --- Unported (chunk 17) ------------------------------------------------------------------------

// The set's timers fired, by kind (20 to 24); the restore stopped as the server ends
// (session_set_stop); whether a command waiting for a restore runs now (session_set_hold: the
// queue outlet's restore_hold).
void sessions_restore_set_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
void sessions_restore_set_stop(struct sessions_core *core);
STATUS enum status sessions_restore_set_hold(struct sessions_core *core, const struct sessions_item *item,
                                             uint32_t client, bool *wait, struct error *err);

// What the move registers as its state (the server_restore field), appended to out; nothing with
// none.
void sessions_restore_set_status(const struct sessions_core *core, struct buf *out);

// The set's snapshot told: the last session closed, a tab gone, a pane's program wrote
// (session-set.c's triggers).
void sessions_restore_set_closed(struct sessions_core *core);
void sessions_restore_set_tab_destroyed(struct sessions_core *core, uint32_t tab);
void sessions_restore_set_output(struct sessions_core *core);
// A move to a new build is under way (handover's in progress).
bool sessions_restore_handing_over(const struct sessions_core *core);
// The set's snapshot told something changed (session_set_changed).
void sessions_restore_set_changed(struct sessions_core *core);
// A set's program that couldn't start, its cause kept for the restore's report
// (session_set_start_failed).
void sessions_restore_set_start_failed(struct sessions_core *core, str cause);

// A client attached or resized: the set is offered soon, once the client is sized
// (session_set_offer_soon).
void sessions_restore_set_offer_soon(struct sessions_core *core);

// What the last restore this server ran did (session_set_restore_last); false for none.
bool sessions_restore_set_last(const struct sessions_core *core, str *out);
// Rebuilds the n saved servers paths name (snapshot files, relative to @session-set-dir) beside
// this server's sessions, shown on client (nullptr: none), and returns; item (nullptr: none),
// whose client is item_client, waits until the restore has ended (session_set_restore). Why not.
STATUS enum status sessions_restore_set_restore(struct sessions_core *core, const str *paths, size_t n,
                                                const uint32_t *client, const uint64_t *item,
                                                const uint32_t *item_client, struct error *err);

// The actions that bring back the tab closed last (and on each call the one before it), shown on
// the client if show (session_set_reopen), into out (taken by the caller); why not.
STATUS enum status sessions_restore_set_reopen(struct sessions_core *core, bool show, struct sessions_actions *out,
                                               struct error *err);


// The pane takes the program and screen another server handed on in the pane file
// (server_upgrade_import_pane, split -M); why not.
STATUS enum status sessions_restore_import_pane(struct sessions_core *core, uint32_t pane, str file,
                                                struct error *err);
// The pane's program and screen handed to the server server_pid through the pane file
// (server_upgrade_export_pane, pane export); why not.
STATUS enum status sessions_restore_export_pane(struct sessions_core *core, uint32_t pane, uint32_t server_pid,
                                                str file, struct error *err);

#endif
