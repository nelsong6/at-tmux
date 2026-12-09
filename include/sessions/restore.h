// Restore: the session set and the hand-over (session-set.c, handover.c).
//
// Chunk 17 ports this area; chunk 3 declared what the registry holds.
#ifndef SESSIONS_RESTORE_H
#define SESSIONS_RESTORE_H

#include "base.h"

// One part of what the move carries to the new build, a piece's (handover.rs's HandoverPart).
struct sessions_handover_part;
struct sessions_core;

// --- Unported (chunk 17) ------------------------------------------------------------------------

// The set's snapshot told: the last session closed, a tab gone, a pane's program wrote
// (session-set.c's triggers).
void sessions_restore_set_closed(struct sessions_core *core);
void sessions_restore_set_tab_destroyed(struct sessions_core *core, uint32_t tab);
void sessions_restore_set_output(struct sessions_core *core);
// A move to a new build is under way (handover's in progress).
bool sessions_restore_handing_over(const struct sessions_core *core);

#endif
