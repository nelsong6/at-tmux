// Styles (style.c): fg=colour,bg=colour,bright,... with the status line's extras (fill, align,
// list, range, width, pad, the default stack).
//
// style_add, style_apply and the scrollbar style read an option's style through
// options_string_to_style; here they take that style, already read, so the screen doesn't depend
// on options: nullptr is an option that gives none.
#ifndef SESSIONS_STYLE_H
#define SESSIONS_STYLE_H

#include "base.h"

#include "sessions/grid.h"

enum sessions_style_align : uint8_t {
    SESSIONS_STYLE_ALIGN_DEFAULT,
    SESSIONS_STYLE_ALIGN_LEFT,
    SESSIONS_STYLE_ALIGN_CENTRE,
    SESSIONS_STYLE_ALIGN_RIGHT,
    SESSIONS_STYLE_ALIGN_ABSOLUTE_CENTRE,
};

enum sessions_style_list : uint8_t {
    SESSIONS_STYLE_LIST_OFF,
    SESSIONS_STYLE_LIST_ON,
    SESSIONS_STYLE_LIST_FOCUS,
    SESSIONS_STYLE_LIST_LEFT_MARKER,
    SESSIONS_STYLE_LIST_RIGHT_MARKER,
    SESSIONS_STYLE_LIST_COLLAPSE,
    SESSIONS_STYLE_LIST_FOCUS_ONLY,
};

enum sessions_style_range_type : uint8_t {
    SESSIONS_STYLE_RANGE_NONE,
    SESSIONS_STYLE_RANGE_LEFT,
    SESSIONS_STYLE_RANGE_RIGHT,
    SESSIONS_STYLE_RANGE_PANE,
    SESSIONS_STYLE_RANGE_WINDOW,
    SESSIONS_STYLE_RANGE_SESSION,
    SESSIONS_STYLE_RANGE_USER,
};

enum sessions_style_default_type : uint8_t {
    SESSIONS_STYLE_DEFAULT_BASE,
    SESSIONS_STYLE_DEFAULT_PUSH,
    SESSIONS_STYLE_DEFAULT_POP,
    SESSIONS_STYLE_DEFAULT_SET,
};

// A user range's string: at most 15 bytes, as tmux's char[16].
#define SESSIONS_STYLE_RANGE_STRING 16

// A clickable range of a status line (struct style_range); end is not included. string holds
// string_len bytes.
struct sessions_style_range {
    enum sessions_style_range_type type;
    uint32_t argument;
    char string[SESSIONS_STYLE_RANGE_STRING];
    uint8_t string_len;
    uint32_t start;
    uint32_t end;
};

#define SESSIONS_STYLE_WIDTH_DEFAULT (-1)
#define SESSIONS_STYLE_PAD_DEFAULT (-1)

#define SESSIONS_PANE_SCROLLBARS_DEFAULT_PADDING 0
#define SESSIONS_PANE_SCROLLBARS_DEFAULT_WIDTH 1
#define SESSIONS_PANE_SCROLLBARS_CHARACTER ' '

// A style (struct style). range_string holds range_string_len bytes.
struct sessions_style {
    struct sessions_grid_cell gc;
    bool ignore;
    int32_t fill;
    enum sessions_style_align align;
    enum sessions_style_list list;
    enum sessions_style_range_type range_type;
    uint32_t range_argument;
    char range_string[SESSIONS_STYLE_RANGE_STRING];
    uint8_t range_string_len;
    int32_t width;
    int32_t pad;
    enum sessions_style_default_type default_type;
};

// The default style (style_default): note its cell's underscore colour is 0, as in tmux.
struct sessions_style sessions_style_default(void);
// A style from a cell (style_set).
struct sessions_style sessions_style_from_cell(const struct sessions_grid_cell *gc);
// Adds a style's text onto sy, base giving what default means (style_parse). On error the style is
// left as it was and the error says which word failed.
STATUS enum status sessions_style_parse(struct sessions_style *sy, const struct sessions_grid_cell *base, str in,
                                        struct error *err);
// Whether a style's text parses over the default cell.
bool sessions_style_parses(str in);
// The style as text, default for none of it, appended to out (style_tostring).
void sessions_style_tostring(const struct sessions_style *sy, struct buf *out);
// Puts an option's style on a cell: its colours where not the default, its attributes added
// (style_add, the option already read; nullptr takes the default style).
void sessions_style_add(struct sessions_grid_cell *gc, const struct sessions_style *sy);
// The same over the default cell (style_apply).
void sessions_style_apply(struct sessions_grid_cell *gc, const struct sessions_style *sy);
// The scrollbar's style from pane-scrollbars-style as read (style_set_scrollbar_style_from_option).
struct sessions_style sessions_style_scrollbar(const struct sessions_style *sy);

#endif
