// Line drawing (tty-acs.c, the Rust's tty/acs.rs): the VT100 line-drawing characters a program
// draws with as the UTF-8 the window shows, and the double, heavy and rounded border sets the
// pane borders, popups and menus are drawn in.
#ifndef SESSIONS_ACS_H
#define SESSIONS_ACS_H

#include "base.h"

#include "vt/utf8.h"

// A border cell in the double, heavy or rounded style, by cell type (CELL_*: none, then the 12
// kinds a border cell can be; tty_acs_double_borders and the others).
struct vt_utf8_data sessions_acs_double_borders(size_t cell_type);
struct vt_utf8_data sessions_acs_heavy_borders(size_t cell_type);
struct vt_utf8_data sessions_acs_rounded_borders(size_t cell_type);
// The UTF-8 a line-drawing key ch draws (tty_acs_get for a UTF-8 client); false when it is none.
bool sessions_acs_get(uint8_t ch, str *out);

#endif
