// UTF-8 characters as the grid keeps them (utf8.c, utf8-combined.c).
//
// A character the grid stores is a sessions_utf8_char: up to three bytes held inline, or the index
// of a longer sequence (a four-byte character or a combined one) in the process's table, with its
// size and width in the top bits. The table and the width overrides (codepoint-widths) are
// process-wide, as in tmux: an append-only intern table any grid's cells may name, so copying a
// cell between grids never translates it. Widths come from ix/uniseg where tmux's Windows build
// took them from utf8proc (private use counts 1, as there).
#ifndef SESSIONS_UTF8_H
#define SESSIONS_UTF8_H

#include "base.h"

// The most bytes one character (with whatever combines with it) can hold.
#define SESSIONS_UTF8_SIZE 32

// A character as the grid stores it (size, width and inline bytes or a table index).
typedef uint32_t sessions_utf8_char;

enum sessions_utf8_state : uint8_t {
    SESSIONS_UTF8_MORE,
    SESSIONS_UTF8_DONE,
    SESSIONS_UTF8_ERROR,
};

// An expanded character: its bytes, how many have arrived, how many it needs, and its width (0xff
// while the sequence is known to be invalid).
struct sessions_utf8_data {
    uint8_t data[SESSIONS_UTF8_SIZE];
    uint8_t have;
    uint8_t size;
    uint8_t width;
};

// The bytes it holds.
str sessions_utf8_bytes(const struct sessions_utf8_data *ud);
// A single one-column character (utf8_set).
struct sessions_utf8_data sessions_utf8_one(uint8_t ch);
// Copies another, zeroing what follows its bytes (utf8_copy).
void sessions_utf8_copy(struct sessions_utf8_data *to, const struct sessions_utf8_data *from);
// Opens a sequence on its first byte (utf8_open): MORE if it starts one, ERROR if not. C2-DF start
// a two-byte sequence, E0-EF three, F0-F4 four.
enum sessions_utf8_state sessions_utf8_open(struct sessions_utf8_data *ud, uint8_t ch);
// Appends a byte, closing the character if it is the last (utf8_append).
enum sessions_utf8_state sessions_utf8_append(struct sessions_utf8_data *ud, uint8_t ch);
// A character from a codepoint (utf8_fromwc), with its width; false for none.
bool sessions_utf8_from_codepoint(uint32_t wc, struct sessions_utf8_data *out);
// The first codepoint it holds (utf8_towc); false when it starts with no valid, non-NUL one.
bool sessions_utf8_codepoint(const struct sessions_utf8_data *ud, uint32_t *out);
// Ends in a zero width joiner (utf8_has_zwj).
bool sessions_utf8_has_zwj(const struct sessions_utf8_data *ud);
// Is a zero width joiner, U+200D (utf8_is_zwj).
bool sessions_utf8_is_zwj(const struct sessions_utf8_data *ud);
// Is variation selector 16, U+FE0F (utf8_is_vs).
bool sessions_utf8_is_vs(const struct sessions_utf8_data *ud);
// Is the Hangul filler U+3164 (utf8_is_hangul_filler).
bool sessions_utf8_is_hangul_filler(const struct sessions_utf8_data *ud);

// Rebuilds the width overrides from the defaults and the server's codepoint-widths items, U+XXXX=W
// or c=W, a bad one skipped (utf8_update_width_cache; the caller reads the option).
void sessions_utf8_update_width_cache(const str *items, size_t count);
// The width of a codepoint as a pane counts it: an override, else private use 1, else uniseg's
// monospace width.
uint32_t sessions_utf8_codepoint_width(uint32_t wc);

// A stored character from an expanded one (utf8_from_data). False when it can't be kept, with the
// stand-in stored in its place in *out (blanks of its width).
bool sessions_utf8_from_data(const struct sessions_utf8_data *ud, sessions_utf8_char *out);
// The expanded character a stored one names (utf8_to_data).
struct sessions_utf8_data sessions_utf8_to_data(sessions_utf8_char uc);
// A stored character from one ASCII byte (utf8_build_one), as a constant expression.
#define SESSIONS_UTF8_BUILD_ONE(ch) ((sessions_utf8_char)(1u << 24 | 2u << 29 | (uint8_t)(ch)))

// Whether two characters combine into one cell (utf8_should_combine): regional indicator pairs,
// and a skin tone modifier after the emoji it modifies.
bool sessions_utf8_should_combine(const struct sessions_utf8_data *with, const struct sessions_utf8_data *add);

enum sessions_hanguljamo_state : uint8_t {
    SESSIONS_HANGULJAMO_NOT_HANGULJAMO,
    SESSIONS_HANGULJAMO_CHOSEONG,
    SESSIONS_HANGULJAMO_COMPOSABLE,
    SESSIONS_HANGULJAMO_NOT_COMPOSABLE,
};

// Whether ud is a Hangul jamo and composes with the character before it, prev
// (hanguljamo_check_state).
enum sessions_hanguljamo_state sessions_hanguljamo_check_state(const struct sessions_utf8_data *prev,
                                                               const struct sessions_utf8_data *ud);

// vis(3)'s flags.
#define SESSIONS_VIS_OCTAL 0x01
#define SESSIONS_VIS_CSTYLE 0x02
#define SESSIONS_VIS_SP 0x04
#define SESSIONS_VIS_TAB 0x08
#define SESSIONS_VIS_NL 0x10
#define SESSIONS_VIS_WHITE (SESSIONS_VIS_SP | SESSIONS_VIS_TAB | SESSIONS_VIS_NL)
#define SESSIONS_VIS_SAFE 0x20
#define SESSIONS_VIS_NOSLASH 0x40
#define SESSIONS_VIS_GLOB 0x100
#define SESSIONS_VIS_DQ 0x200
#define SESSIONS_VIS_ALL 0x400

// vis(3) of one byte, appended to dst.
void sessions_utf8_vis(struct buf *dst, uint8_t c, int flag, uint8_t nextc);
// A string encoded as vis(3) does, keeping valid UTF-8 characters, appended to dst (utf8_strvis,
// utf8_stravis).
void sessions_utf8_strvis(struct buf *dst, str src, int flag);
// Whether a string holds nothing but printable ASCII and valid UTF-8, to its first NUL
// (utf8_isvalid).
bool sessions_utf8_isvalid(str s);
// The string, to its first NUL, with each UTF-8 character turned into _ for each column it takes,
// and anything not printable ASCII into _, appended to dst (utf8_sanitize).
void sessions_utf8_sanitize(struct buf *dst, str src);

// A list of characters.
struct sessions_utf8_list {
    struct allocator *a;
    struct sessions_utf8_data *items;
    size_t len;
    size_t cap;
};

void sessions_utf8_list_init(struct sessions_utf8_list *l, struct allocator *a);
void sessions_utf8_list_drop(struct sessions_utf8_list *l);
void sessions_utf8_list_push(struct sessions_utf8_list *l, const struct sessions_utf8_data *ud);

// The width of count characters (utf8_strwidth).
uint32_t sessions_utf8_strwidth(const struct sessions_utf8_data *s, size_t count);
// A string, to its first NUL, as a list of characters appended to out (utf8_fromcstr); a byte that
// starts no valid character stands alone, one column wide.
void sessions_utf8_fromcstr(str src, struct sessions_utf8_list *out);
// A list of characters as a string, appended to dst (utf8_tocstr).
void sessions_utf8_tocstr(struct buf *dst, const struct sessions_utf8_data *s, size_t count);
// The columns a string takes, to its first NUL: UTF-8 characters by their width, printable bytes
// one, control characters and stray high bytes none (utf8_cstrwidth).
uint32_t sessions_utf8_cstrwidth(str s);
// The string padded with spaces on the right (padcstr) or left (rpadcstr) to width columns,
// appended to dst.
void sessions_utf8_padcstr(struct buf *dst, str s, uint32_t width);
void sessions_utf8_rpadcstr(struct buf *dst, str s, uint32_t width);
// Whether a string holds a character (utf8_cstrhas).
bool sessions_utf8_cstrhas(str s, const struct sessions_utf8_data *ud);

#endif
