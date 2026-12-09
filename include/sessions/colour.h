// Colours (colour.c) and attributes (attributes.c): a colour is an int32_t as tmux holds it, 0-7
// and 90-97 the 16 colours, 8 default, 9 terminal, a 256-colour index with SESSIONS_COLOUR_FLAG_256,
// 0xRRGGBB with SESSIONS_COLOUR_FLAG_RGB, -1 none.
#ifndef SESSIONS_COLOUR_H
#define SESSIONS_COLOUR_H

#include "base.h"

#define SESSIONS_COLOUR_FLAG_256 0x01000000
#define SESSIONS_COLOUR_FLAG_RGB 0x02000000

// Whether a colour is the default or the terminal's (COLOUR_DEFAULT).
#define SESSIONS_COLOUR_DEFAULT(c) ((c) == 8 || (c) == 9)

// A cell's attributes (GRID_ATTR_*). Anything above 0xff is stored in an extended cell.
#define SESSIONS_ATTR_BRIGHT 0x1
#define SESSIONS_ATTR_DIM 0x2
#define SESSIONS_ATTR_UNDERSCORE 0x4
#define SESSIONS_ATTR_BLINK 0x8
#define SESSIONS_ATTR_REVERSE 0x10
#define SESSIONS_ATTR_HIDDEN 0x20
#define SESSIONS_ATTR_ITALICS 0x40
#define SESSIONS_ATTR_CHARSET 0x80
#define SESSIONS_ATTR_STRIKETHROUGH 0x100
#define SESSIONS_ATTR_UNDERSCORE_2 0x200
#define SESSIONS_ATTR_UNDERSCORE_3 0x400
#define SESSIONS_ATTR_UNDERSCORE_4 0x800
#define SESSIONS_ATTR_UNDERSCORE_5 0x1000
#define SESSIONS_ATTR_OVERLINE 0x2000
#define SESSIONS_ATTR_NOATTR 0x4000
#define SESSIONS_ATTR_ALL_UNDERSCORE                                                                                   \
    (SESSIONS_ATTR_UNDERSCORE | SESSIONS_ATTR_UNDERSCORE_2 | SESSIONS_ATTR_UNDERSCORE_3 | SESSIONS_ATTR_UNDERSCORE_4 | \
     SESSIONS_ATTR_UNDERSCORE_5)

// A client's theme, as its background colour says (enum client_theme).
enum sessions_theme : uint8_t {
    SESSIONS_THEME_UNKNOWN,
    SESSIONS_THEME_LIGHT,
    SESSIONS_THEME_DARK,
};

// The nearest colour of xterm's 256 to an RGB one (colour_find_rgb): the nearer of the 6x6x6
// cube's and the 24 greys'.
int32_t sessions_colour_find_rgb(uint8_t r, uint8_t g, uint8_t b);
// An RGB colour (colour_join_rgb).
int32_t sessions_colour_join_rgb(uint8_t r, uint8_t g, uint8_t b);
// A colour's red, green and blue (colour_split_rgb).
void sessions_colour_split_rgb(int32_t c, uint8_t *r, uint8_t *g, uint8_t *b);
// A colour as RGB, or -1 for one that has none (colour_force_rgb).
int32_t sessions_colour_force_rgb(int32_t c);
// A colour's name, appended to out (colour_tostring).
void sessions_colour_tostring(struct buf *out, int32_t c);
// The theme a background colour gives (colour_totheme).
enum sessions_theme sessions_colour_totheme(int32_t c);
// OpenBSD's strtonum: a whole decimal number between min and max. The error is "invalid", "too
// small" or "too large".
STATUS enum status sessions_strtonum(str s, int64_t min, int64_t max, int64_t *out, struct error *err);
// A colour from its name, -1 if it names none (colour_fromstring).
int32_t sessions_colour_fromstring(str s);
// A 256-colour index as RGB (colour_256toRGB).
int32_t sessions_colour_rgb_of_256(int32_t c);
// A 256-colour index as one of the 16 (colour_256to16).
int32_t sessions_colour_to_16_of_256(int32_t c);
// A colour by its X11 name, grey or gray with a percentage among them (colour_byname).
int32_t sessions_colour_byname(str name);
// A colour as an X11 program sends one (OSC 4, 10, 11): rgb:RR/GG/BB, #RRGGBB, r,g,b, the 16-bit
// forms, cmyk: and cmy:, or a name (colour_parseX11).
int32_t sessions_colour_parse_x11(str p);

// A pane's colours (struct colour_palette): its default foreground and background, the colours
// its program set (OSC 4) and those pane-colours sets, each 256 colours or none.
struct sessions_colour_palette {
    struct allocator *a;
    int32_t fg;
    int32_t bg;
    int32_t *palette;
    int32_t *default_palette;
};

// A new palette (colour_palette_init).
void sessions_colour_palette_init(struct sessions_colour_palette *p, struct allocator *a);
void sessions_colour_palette_drop(struct sessions_colour_palette *p);
// Forgets what the program set (colour_palette_clear).
void sessions_colour_palette_clear(struct sessions_colour_palette *p);
// The colour a palette gives colour n, or -1 (colour_palette_get).
int32_t sessions_colour_palette_get(const struct sessions_colour_palette *p, int32_t n);
// Sets colour n (-1 unsets it); whether anything changed (colour_palette_set).
bool sessions_colour_palette_set(struct sessions_colour_palette *p, int32_t n, int32_t c);
// One of pane-colours' items: an index and its colour.
struct sessions_colour_item {
    uint32_t n;
    int32_t c;
};
// Builds the defaults from pane-colours' items (colour_palette_from_option; the caller reads the
// option).
void sessions_colour_palette_from_option(struct sessions_colour_palette *p, const struct sessions_colour_item *items,
                                         size_t count);

// A colour from 0xRRGGBB (draw_colour_rgb).
int32_t sessions_draw_colour_rgb(uint32_t rgb);
// A colour from a 256-colour index (draw_colour_indexed).
int32_t sessions_draw_colour_indexed(uint32_t idx);

// Attributes' names, comma separated, none for none, appended to out (attributes_tostring).
void sessions_attributes_tostring(struct buf *out, uint16_t a);
// Attributes from names separated by space, comma or |; false if any is unknown
// (attributes_fromstring's -1).
bool sessions_attributes_fromstring(str s, uint16_t *out);

#endif
