// fnmatch(3) with no flags (or FNM_CASEFOLD): `*`, `?`, `[...]` (`!` or `^` negating, ranges)
// and `\` escapes, over code points.
#ifndef SESSIONS_FNMATCH_H
#define SESSIONS_FNMATCH_H

#include "base.h"

// Whether text matches pattern; casefold folds ASCII letters.
bool sessions_fnmatch(str pattern, str text, bool casefold);

#endif
