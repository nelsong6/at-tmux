// fnmatch(3) with no flags (or FNM_CASEFOLD), over code points.
#include "sessions/fnmatch.h"

// The code point at i and its size in bytes; a byte that starts no valid sequence is itself.
static size_t fnm_decode(str s, size_t i, uint32_t *cp) {
    uint8_t b = (uint8_t)s.ptr[i];
    size_t n;
    uint32_t c;
    if (b < 0x80) {
        *cp = b;
        return 1;
    }
    if ((b & 0xe0) == 0xc0) {
        n = 2;
        c = b & 0x1f;
    } else if ((b & 0xf0) == 0xe0) {
        n = 3;
        c = b & 0x0f;
    } else if ((b & 0xf8) == 0xf0) {
        n = 4;
        c = b & 0x07;
    } else {
        *cp = b;
        return 1;
    }
    if (i + n > s.len) {
        *cp = b;
        return 1;
    }
    for (size_t k = 1; k < n; k++) {
        uint8_t x = (uint8_t)s.ptr[i + k];
        if ((x & 0xc0) != 0x80) {
            *cp = b;
            return 1;
        }
        c = (c << 6) | (x & 0x3f);
    }
    *cp = c;
    return n;
}

static uint32_t fnm_fold(uint32_t c, bool casefold) {
    if (casefold && c >= 'A' && c <= 'Z') {
        return c - 'A' + 'a';
    }
    return c;
}

// A bracket expression starting at i (after the '['): false if it never closes, else whether c
// matched it into *matched and where it ends (past the ']') into *end.
static bool fnm_class(str p, size_t i, uint32_t c, bool casefold, bool *matched, size_t *end) {
    bool negate = false;
    uint32_t cp;
    if (i < p.len) {
        size_t n = fnm_decode(p, i, &cp);
        if (cp == '!' || cp == '^') {
            negate = true;
            i += n;
        }
    }
    bool hit = false;
    bool first = true;
    uint32_t fc = fnm_fold(c, casefold);
    while (i < p.len) {
        uint32_t lo;
        size_t n0 = fnm_decode(p, i, &lo);
        if (lo == ']' && !first) {
            *matched = hit != negate;
            *end = i + n0;
            return true;
        }
        first = false;
        if (lo == '\\' && i + n0 < p.len) {
            i += n0;
            n0 = fnm_decode(p, i, &lo);
        }
        size_t k = i + n0;
        if (k < p.len) {
            uint32_t dash;
            size_t n1 = fnm_decode(p, k, &dash);
            if (dash == '-' && k + n1 < p.len) {
                uint32_t hi;
                size_t n2 = fnm_decode(p, k + n1, &hi);
                if (hi != ']') {
                    if (fnm_fold(lo, casefold) <= fc && fc <= fnm_fold(hi, casefold)) {
                        hit = true;
                    }
                    i = k + n1 + n2;
                    continue;
                }
            }
        }
        if (fnm_fold(lo, casefold) == fc) {
            hit = true;
        }
        i += n0;
    }
    return false;
}

static bool fnm_go(str p, size_t pi, str t, size_t ti, bool casefold) {
    if (pi == p.len) {
        return ti == t.len;
    }
    uint32_t pc;
    size_t pn = fnm_decode(p, pi, &pc);
    uint32_t tc = 0;
    size_t tn = ti < t.len ? fnm_decode(t, ti, &tc) : 0;
    switch (pc) {
    case '*':
        for (size_t at = ti;; at += fnm_decode(t, at, &tc)) {
            if (fnm_go(p, pi + pn, t, at, casefold)) {
                return true;
            }
            if (at == t.len) {
                return false;
            }
        }
    case '?':
        return ti < t.len && fnm_go(p, pi + pn, t, ti + tn, casefold);
    case '[': {
        if (ti == t.len) {
            return false;
        }
        bool matched;
        size_t end;
        if (!fnm_class(p, pi + pn, tc, casefold, &matched, &end)) {
            // An unclosed bracket is an ordinary character.
            return tc == '[' && fnm_go(p, pi + pn, t, ti + tn, casefold);
        }
        return matched && fnm_go(p, end, t, ti + tn, casefold);
    }
    case '\\':
        if (pi + pn < p.len) {
            uint32_t esc;
            size_t en = fnm_decode(p, pi + pn, &esc);
            return ti < t.len && fnm_fold(esc, casefold) == fnm_fold(tc, casefold) &&
                   fnm_go(p, pi + pn + en, t, ti + tn, casefold);
        }
        break;
    default:
        break;
    }
    return ti < t.len && fnm_fold(pc, casefold) == fnm_fold(tc, casefold) && fnm_go(p, pi + pn, t, ti + tn, casefold);
}

bool sessions_fnmatch(str pattern, str text, bool casefold) {
    return fnm_go(pattern, 0, text, 0, casefold);
}
