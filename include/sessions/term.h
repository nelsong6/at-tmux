// A terminal's description (tty-term.c, the Rust's tty/term.rs): its capabilities by
// enum sessions_term_code, from the built-in terminfo (terminfo.h, the same on every OS) or the
// window's own, with features and overrides applied; the named features (tty-features.c,
// features.rs); and line drawing (tty-acs.c, acs.rs).
//
// A capability's value is text: a \0 written in an override ends it, as the C's string did.
// Asking a number or flag for its string, or the reverse, was fatal in the C and is "", 0 or
// false here.
#ifndef SESSIONS_TERM_H
#define SESSIONS_TERM_H

#include "base.h"

#include "sessions/draw.h"
#include "sessions/utf8.h"
#include "platform/text.h"

// TERM_* flags.
#define SESSIONS_TERM_COLOURS256 0x1
#define SESSIONS_TERM_NOAM 0x2
#define SESSIONS_TERM_DECSLRM 0x4
#define SESSIONS_TERM_DECFRA 0x8
#define SESSIONS_TERM_RGBCOLOURS 0x10
#define SESSIONS_TERM_VT100LIKE 0x20
#define SESSIONS_TERM_SIXEL 0x40

// What a capability holds (enum tty_code_type); NONE for a value is a missing capability.
enum sessions_term_code_type : uint8_t {
    SESSIONS_TERM_CODE_NONE,
    SESSIONS_TERM_CODE_STRING,
    SESSIONS_TERM_CODE_NUMBER,
    SESSIONS_TERM_CODE_FLAG,
};

// One capability's value (struct tty_code): a string in text, a number or a flag (0 or 1) in
// number.
struct sessions_term_value {
    struct buf text;
    int32_t number;
    enum sessions_term_code_type type;
};

// Each code's name and type, by enum sessions_term_code (tty_term_codes).
struct sessions_term_code_entry {
    str name;
    enum sessions_term_code_type type;
};
extern const struct sessions_term_code_entry sessions_term_codes[SESSIONS_TTYC_COUNT];

// A terminal's description (struct tty_term).
struct sessions_term {
    struct allocator *a;
    struct buf name;
    // Indexed by enum sessions_term_code.
    struct sessions_term_value codes[SESSIONS_TTYC_COUNT];
    // The features applied (bits of sessions_term_features' order).
    int32_t features;
    // SESSIONS_TERM_* flags.
    int32_t flags;
    // The ACS character each line-drawing key maps to, 0 where none.
    uint8_t acs[256];
};

// What a terminal is described from beside its capabilities: the server's terminal-features and
// terminal-overrides (each item as the option holds it) and the client's COLORTERM.
struct sessions_term_options {
    const struct platform_buf_list *features;
    const struct platform_buf_list *overrides;
    str colorterm;
    bool has_colorterm;
};

// Describes a terminal from its capabilities (caps, each "name=value"), the features asked for
// (feat, which this adds to) and the server's options (tty_term_create). On failure the term is
// freed and err holds the C's cause.
STATUS enum status sessions_term_create(struct sessions_term *term, struct allocator *a, str name,
                                        const struct platform_buf_list *caps, int32_t *feat,
                                        const struct sessions_term_options *opts, str client_name, struct error *err);
// The window's terminal (tty-cells.c), built in: everything the window draws, so tty.c never takes
// a fallback for want of a capability, and no sixel. Its strings are empty: none is sent, each code
// becomes a cell operation (tty_term_create_cells).
void sessions_term_create_cells(struct sessions_term *term, struct allocator *a);
void sessions_term_free(struct sessions_term *term);

// The capabilities of terminal name (tty_term_read_list): the built-in table, whatever the name,
// each "name=value", appended to out. Also what a client sends the server (MSG_IDENTIFY_TERMINFO).
void sessions_term_read_list(str name, struct platform_buf_list *out);

// Applies name=value, name or name@ items, :-separated (tty_term_apply).
void sessions_term_apply(struct sessions_term *term, str capabilities, bool quiet);
// Applies terminal-overrides and works out the flags and ACS table that follow from the
// capabilities (tty_term_apply_overrides).
void sessions_term_apply_overrides(struct sessions_term *term, const struct platform_buf_list *overrides);

bool sessions_term_has(const struct sessions_term *term, enum sessions_term_code code);
// A string capability, "" when missing (tty_term_string).
str sessions_term_string(const struct sessions_term *term, enum sessions_term_code code);
// A string capability expanded with numbers or strings (tty_term_string_i and the rest), appended
// to out.
void sessions_term_string_i(const struct sessions_term *term, enum sessions_term_code code, int32_t a,
                            struct buf *out);
void sessions_term_string_ii(const struct sessions_term *term, enum sessions_term_code code, int32_t a, int32_t b,
                             struct buf *out);
void sessions_term_string_iii(const struct sessions_term *term, enum sessions_term_code code, int32_t a, int32_t b,
                              int32_t c, struct buf *out);
void sessions_term_string_s(const struct sessions_term *term, enum sessions_term_code code, str a, struct buf *out);
void sessions_term_string_ss(const struct sessions_term *term, enum sessions_term_code code, str a, str b,
                             struct buf *out);
// A number capability, 0 when missing (tty_term_number).
int32_t sessions_term_number(const struct sessions_term *term, enum sessions_term_code code);
// A flag capability, false when missing (tty_term_flag).
bool sessions_term_flag(const struct sessions_term *term, enum sessions_term_code code);
// One code as the log and server info show it (tty_term_describe), appended to out.
void sessions_term_describe(const struct sessions_term *term, enum sessions_term_code code, struct buf *out);

// The next :-separated item of an override or feature string, :: being a literal colon, moving
// offset past it (tty_term_override_next), appended to out. False at the end, or for an item past
// the C's 8191 bytes.
bool sessions_term_override_next(str s, size_t *offset, struct buf *out);
// Decodes vis(3) escapes (strunvis): \E, \a, \n, octal, \^X, \M-x and the rest, appended to out.
// False where the C returned -1.
bool sessions_term_strunvis(str src, struct buf *out);
// Strips terminfo padding ($<...>) from a string (tty_term_strip), appended to out.
void sessions_term_strip(str s, struct buf *out);

// --- Features (tty-features.c) ---------------------------------------------------------------------

// How many there are: a feature's bit is its index in the C's order.
#define SESSIONS_TERM_FEATURE_COUNT 20u

// Adds the features named in s, split at any of separators, to feat; an unknown name stops the
// rest (tty_add_features).
void sessions_term_features_add(int32_t *feat, str s, str separators);
// The names of the features in feat, comma-separated (tty_get_features), appended to out.
void sessions_term_features_names(int32_t feat, struct buf *out);
// Applies the features in feat the terminal hasn't yet; whether any were new (tty_apply_features).
bool sessions_term_features_apply(struct sessions_term *term, int32_t feat);
// The features a terminal named name (its XTVERSION or DA2 name) has (tty_default_features).
void sessions_term_features_defaults(int32_t *feat, str name, uint32_t version);

// --- Line drawing (tty-acs.c) ----------------------------------------------------------------------

// A border cell in the double, heavy or rounded style, by cell type (CELL_*: none, then the 12
// kinds a border cell can be; tty_acs_double_borders and the others).
struct sessions_utf8_data sessions_acs_double_borders(size_t cell_type);
struct sessions_utf8_data sessions_acs_heavy_borders(size_t cell_type);
struct sessions_utf8_data sessions_acs_rounded_borders(size_t cell_type);
// Whether this terminal draws lines with ACS rather than UTF-8 (tty_acs_needed): when U8 is present
// and zero, or the client isn't UTF-8. False with no terminal.
bool sessions_acs_needed(const struct sessions_term *term, bool client_utf8);
// What to send for ACS key ch (tty_acs_get): the terminal's ACS character when ACS is needed, else
// its UTF-8; false when it has neither.
bool sessions_acs_get(const struct sessions_term *term, bool client_utf8, uint8_t ch, str *out);
// The ACS key for a UTF-8 line-drawing character, if it is one (tty_acs_reverse_get).
bool sessions_acs_reverse_get(str s, uint8_t *key);

#endif
