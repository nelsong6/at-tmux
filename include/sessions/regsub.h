// Regular expression substitution (regsub.c): every match of a pattern in a text replaced, where
// `\0` to `\9` stand for the match's groups. Formats use it for `#{s/x/y/:...}`.
//
// The C compiled POSIX extended regular expressions; this uses PCRE2 (pcre2-world), whose syntax is
// a superset for the patterns formats use. One stated difference: after an empty match the C
// stepped on one byte, which split a UTF-8 character; this steps one character.
#ifndef SESSIONS_REGSUB_H
#define SESSIONS_REGSUB_H

#include "base.h"

// Replaces each match of pattern in text, appending the result to out (regsub); false, with
// nothing appended, if the pattern doesn't compile. icase is REG_ICASE. PCRE2's memory is a's.
bool sessions_regsub(struct allocator *a, str pattern, str with, str text, bool icase, struct buf *out);

#endif
