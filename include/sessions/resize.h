// Tab sizes from the clients showing them (resize.c): largest, smallest, latest or manual
// (tab-size), aggressive-resize, per-client tab sizes, and the cell size in pixels.
#ifndef SESSIONS_RESIZE_H
#define SESSIONS_RESIZE_H

#include "base.h"

struct sessions_core;

// A tab to a size (clamped; unzoomed meanwhile), never smaller than its layout, redrawn and told.
void sessions_resize_window(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, int32_t xpixel,
                            int32_t ypixel);
// The size a new tab starts at: the creating client's for latest, else from the clients, else
// default-size, else 80x24; clamped. client and tab nullptr are none, kind nullptr is tab-size's.
void sessions_resize_default_window_size(const struct sessions_core *core, const uint32_t *client, uint32_t session,
                                         const uint32_t *tab, const int64_t *kind, uint32_t *sx, uint32_t *sy,
                                         uint32_t *xpixel, uint32_t *ypixel);
// sscanf("%ux%u"); false when it doesn't read two numbers.
bool sessions_resize_parse_size(str v, uint32_t *sx, uint32_t *sy);
// Whether the clients know a cell size other than the tab's.
bool sessions_resize_cell_changed(uint32_t wx, uint32_t wy, uint32_t x, uint32_t y);
// A tab's size from its clients, now or (unless manual) at the next resize pass.
void sessions_resize_recalculate_size(struct sessions_core *core, uint32_t tab, bool now);
// Every window's size worked out again (recalculate_sizes), and now.
void sessions_resize_recalculate_sizes(struct sessions_core *core);
void sessions_resize_recalculate_sizes_now(struct sessions_core *core, bool now);

#endif
