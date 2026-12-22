// A picker an app opens over a pane, as a call (calls.h; kb ix-is-functions-commands-only-in-the-shell): picker open's
// work, with no request, nothing queued behind commands and nothing printed. The app waits for the pick on a queue of
// its own, never the core: the core opens the picker and returns, and the picker's close tells the queue.
#ifndef SESSIONS_CALLS_PICKER_H
#define SESSIONS_CALLS_PICKER_H

#include "sessions/calls.h"

// The picker: its app's run, typed (kb ix-names-concepts-not-words; the app of the world's table that takes its case
// draws it), its rows, over pane, in a box with no border lines when borderless (else popup-border-lines'), sized as
// picker open sizes it. The run and the rows are the caller's until it returns.
struct sessions_call_picker {
    uint32_t pane;
    const struct lang_app_run *run;
    const struct lang_row *rows;
    size_t nrows;
    bool borderless;
};
// What it closed with: the row picked (picked false for none: cancelled or closed), the text it printed or picked,
// and whether the pick was withdrawn. text is the caller's (initialised by the call).
struct sessions_call_picked {
    bool picked;
    uint32_t row;
    bool withdrawn;
    struct buf text;
};
// Opens it and waits until it closes. The wait ends as the picker goes: picked, cancelled, its pane closed (the app's
// own stopping closes it), or the core ending, which is sessions_call_no_core. A pane that has a menu up already, or
// a run no app draws, fails at once.
STATUS enum status sessions_call_picker(struct sessions_door_line *line, const struct sessions_call_picker *how,
                                        struct sessions_call_picked *out, struct sessions_call_error *err);

#endif
