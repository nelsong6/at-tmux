// A picture gone, told to the terminals through the in-band dialect (draw.rs's draw_dialect_drop),
// and what a backend sent its window, told to the taps.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/draw.h"

#include "sessions/core.h"
#include "sessions/registry.h"

void sessions_draw_dialect_drop(struct sessions_core *core, uint32_t picture) {
    const struct sessions_terminal_dialect *d = core->registry->dialect;
    if (d != nullptr && d->drop != nullptr) {
        d->drop(core, picture);
    }
}
