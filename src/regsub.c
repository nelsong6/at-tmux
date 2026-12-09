// Regular expression substitution: every match of a pattern replaced, `\0` to `\9` standing for the
// match's groups.
//
// From tmux's regsub.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/regsub.h"

#include "pcre2_world.h"

// Group i's text, if the match set it to something.
static bool regsub_group(str text, const PCRE2_SIZE *ov, uint32_t ngroups, uint32_t i, str *out) {
    if (i >= ngroups) {
        return false;
    }
    PCRE2_SIZE so = ov[(size_t)2 * i];
    PCRE2_SIZE eo = ov[(size_t)2 * i + 1];
    if (so == PCRE2_UNSET || eo == PCRE2_UNSET || eo <= so) {
        return false;
    }
    *out = str_slice(text, so, eo - so);
    return true;
}

// What with turns a match into: `\N` is group N's text when the group matched something, any other
// `\x` is `x`, and a trailing `\` is dropped (regsub_expand). text is what was matched against.
static void regsub_expand(struct buf *out, str with, str text, const PCRE2_SIZE *ov, uint32_t ngroups) {
    for (size_t i = 0; i < with.len; i++) {
        char c = with.ptr[i];
        if (c != '\\') {
            buf_put_byte(out, c);
            continue;
        }
        if (i + 1 == with.len) {
            // C wrote the terminating NUL and stopped.
            break;
        }
        i++;
        char d = with.ptr[i];
        str group;
        if (d >= '0' && d <= '9' && regsub_group(text, ov, ngroups, (uint32_t)(d - '0'), &group)) {
            buf_put(out, group);
        } else {
            buf_put_byte(out, d);
        }
    }
}

// The length of the UTF-8 character text starts at i with: 1 for a byte that starts none.
static size_t regsub_char_len(str text, size_t i) {
    if (i >= text.len) {
        return 1;
    }
    unsigned char b = (unsigned char)text.ptr[i];
    size_t n = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 1;
    if (i + n > text.len) {
        return 1;
    }
    for (size_t k = 1; k < n; k++) {
        if (((unsigned char)text.ptr[i + k] & 0xC0) != 0x80) {
            return 1;
        }
    }
    return n;
}

bool sessions_regsub(struct allocator *a, str pattern, str with, str text, bool icase, struct buf *out) {
    if (text.len == 0) {
        return true;
    }
    pcre2_general_context *gc = pcre2_world_context(a);
    pcre2_compile_context *cc = pcre2_compile_context_create(gc);
    int errcode;
    PCRE2_SIZE erroff;
    uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | (icase ? PCRE2_CASELESS : 0);
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)pattern.ptr, pattern.len, options, &errcode, &erroff, cc);
    if (code == nullptr) {
        pcre2_compile_context_free(cc);
        pcre2_general_context_free(gc);
        return false;
    }
    pcre2_match_data *md = pcre2_match_data_create_from_pattern(code, nullptr);

    size_t end = text.len;
    size_t start = 0;
    size_t last = 0;
    bool empty = false;
    bool anchored = str_starts_with(pattern, STR("^"));
    while (start <= end) {
        // The C matched against text + start, so anchors see start as the beginning.
        str rest = str_slice(text, start, end - start);
        int rc = pcre2_match(code, (PCRE2_SPTR)rest.ptr, rest.len, 0, 0, md, nullptr);
        if (rc < 0) {
            buf_put(out, rest);
            break;
        }
        uint32_t ngroups = pcre2_get_ovector_count(md);
        const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        size_t so = ov[0];
        size_t eo = ov[1];

        // The text since the last match.
        buf_put(out, str_slice(text, last, start + so - last));

        // After an empty match, a later or non-empty one is expanded; an empty one at the same
        // place steps on one character first.
        if (empty || start + so != last || so != eo) {
            regsub_expand(out, with, rest, ov, (uint32_t)rc < ngroups ? (uint32_t)rc : ngroups);
            last = start + eo;
            start += eo;
            empty = false;
        } else {
            last = start + eo;
            start += eo + regsub_char_len(text, start + eo);
            empty = true;
        }

        // Anchored to the start: one replacement, then the rest as it is.
        if (anchored) {
            if (start <= end) {
                buf_put(out, str_slice(text, start, end - start));
            }
            break;
        }
    }

    pcre2_match_data_free(md);
    pcre2_code_free(code);
    pcre2_compile_context_free(cc);
    pcre2_general_context_free(gc);
    return true;
}
