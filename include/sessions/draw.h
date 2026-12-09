// Drawing a client: the in-band dialect the escape-code terminal speaks (draw.rs).
//
// Chunk 10 ports this area; chunk 3 declared what the registry holds.
#ifndef SESSIONS_DRAW_H
#define SESSIONS_DRAW_H

#include "base.h"

// The in-band dialect the escape-code terminal speaks (the window link's).
struct sessions_terminal_dialect;
struct sessions_core;

// --- Unported (chunk 10) ------------------------------------------------------------------------

// A picture gone, told to each terminal that may hold it by the registry's dialect
// (draw_dialect_drop).
void sessions_draw_dialect_drop(struct sessions_core *core, uint32_t picture);

#endif
