// The double and heavy border sets (tty-acs.c, the Rust's tty/acs.rs) the pane borders, popups and
// menus are drawn in. The line drawing a program does is vt/acs.h's.
#ifndef SESSIONS_ACS_H
#define SESSIONS_ACS_H

#include "base.h"

#include "vt/utf8.h"

// A border cell in the double, heavy or rounded style, by cell type (CELL_*: none, then the 12
// kinds a border cell can be; tty_acs_double_borders and the others).
struct vt_utf8_data sessions_acs_double_borders(size_t cell_type);
struct vt_utf8_data sessions_acs_heavy_borders(size_t cell_type);

#endif
