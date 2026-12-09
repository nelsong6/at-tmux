// The built-in terminfo (ix/platform's terminfo.rs, which moved here; win32-terminfo.c):
// xterm-256color's capabilities and tparm, compiled in instead of ncurses, on every OS, so no
// machine needs a terminfo database. The escape-code client's terminal description (term.c) reads
// it, and a client sends it to the server as its capabilities.
#ifndef SESSIONS_TERMINFO_H
#define SESSIONS_TERMINFO_H

#include "base.h"

enum sessions_terminfo_kind : uint8_t {
    SESSIONS_TERMINFO_STRING,
    SESSIONS_TERMINFO_NUMBER,
    SESSIONS_TERMINFO_FLAG,
};

// A capability's value: a string, a number or a flag (number 0 or 1).
struct sessions_terminfo_value {
    str string;
    int32_t number;
    enum sessions_terminfo_kind kind;
};

struct sessions_terminfo_entry {
    str name;
    struct sessions_terminfo_value value;
};

// The table, in the C's order (tty_term_read_list reads it in order).
extern const struct sessions_terminfo_entry sessions_terminfo_table[];
extern const size_t sessions_terminfo_count;

// A capability by name (win32_terminfo_find); false for none.
bool sessions_terminfo_find(str name, struct sessions_terminfo_value *out);

// The capabilities as tty_term_read_list made them for every terminal name: "value" text for
// entry i, numbers and flags in decimal, appended to out. The built-in table is the same whatever
// the terminal's name.
void sessions_terminfo_value_text(size_t i, struct buf *out);

// One tparm argument: a number, or a string (Hls's two, %s).
struct sessions_tparm_arg {
    int64_t number;
    str string;
    bool is_string;
};

// Expands a parameterised capability (tparm): %p1-%p9, %d, %c, %s, %{nn}, %i, %%, + - * /, < > =,
// !, and %? %t %e %; conditionals. A parameter not given is 0; an unknown sequence is written as
// it is; the output stops short of the C's 4096-byte buffer as the C's did. Appended to out.
void sessions_tparm(str cap, const struct sessions_tparm_arg *args, size_t count, struct buf *out);

#endif
