// A tab's automatic name (names.c): automatic-rename-format expanded against the tab and its active
// pane, at most once per NAME_INTERVAL while its active pane changes.
#ifndef SESSIONS_NAMES_H
#define SESSIONS_NAMES_H

#include "base.h"

struct sessions_core;

// NAME_INTERVAL, in milliseconds.
#define SESSIONS_NAME_INTERVAL_MS 500u

// name_time_expired: how long until a tab named at last (none: has_last false) may be named again,
// at now (both on the monotonic clock, in milliseconds); false if it may now.
bool sessions_names_time_left(bool has_last, uint64_t last, uint64_t now, uint64_t *left);
// check_window_name: the loop calls it for each tab on its way out of a pass.
void sessions_names_check(struct sessions_core *core, uint32_t tab);
// default_window_name: from what its active pane runs, else its shell, appended to out.
void sessions_names_default(const struct sessions_core *core, uint32_t tab, struct buf *out);
// parse_window_name: the program's name from a command line, appended to out: the first word (quotes
// and a leading `exec`, spaces and dashes taken off), trailing characters that are neither letters,
// digits nor punctuation dropped, and a path's last part.
void sessions_names_parse(str input, struct buf *out);

#endif
