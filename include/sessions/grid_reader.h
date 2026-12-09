// A virtual cursor moving over a grid by characters, words and lines (grid-reader.c), for copy
// mode. Positions are absolute lines.
#ifndef SESSIONS_GRID_READER_H
#define SESSIONS_GRID_READER_H

#include "base.h"

#include "sessions/grid.h"

// Whitespace for word movement (WHITESPACE).
#define SESSIONS_WHITESPACE STR("\t ")

// struct grid_reader.
struct sessions_grid_reader {
    const struct sessions_grid *gd;
    uint32_t cx;
    uint32_t cy;
};

// grid_reader_start.
void sessions_grid_reader_start(struct sessions_grid_reader *gr, const struct sessions_grid *gd, uint32_t cx,
                                uint32_t cy);
// grid_reader_get_cursor.
void sessions_grid_reader_get_cursor(const struct sessions_grid_reader *gr, uint32_t *cx, uint32_t *cy);
// The length of the cursor's line (grid_reader_line_length).
uint32_t sessions_grid_reader_line_length(const struct sessions_grid_reader *gr);
// One position forward (grid_reader_cursor_right).
void sessions_grid_reader_cursor_right(struct sessions_grid_reader *gr, bool wrap, bool all);
// One position back (grid_reader_cursor_left).
void sessions_grid_reader_cursor_left(struct sessions_grid_reader *gr, bool wrap);
// grid_reader_cursor_down.
void sessions_grid_reader_cursor_down(struct sessions_grid_reader *gr);
// grid_reader_cursor_up.
void sessions_grid_reader_cursor_up(struct sessions_grid_reader *gr);
// grid_reader_cursor_start_of_line.
void sessions_grid_reader_cursor_start_of_line(struct sessions_grid_reader *gr, bool wrap);
// grid_reader_cursor_end_of_line.
void sessions_grid_reader_cursor_end_of_line(struct sessions_grid_reader *gr, bool wrap, bool all);
// Whether the character under the cursor is in a set; a tab's width when the set holds a tab
// (grid_reader_in_set).
uint32_t sessions_grid_reader_in_set(const struct sessions_grid_reader *gr, str set);
// The start of the next word (grid_reader_cursor_next_word).
void sessions_grid_reader_cursor_next_word(struct sessions_grid_reader *gr, str separators);
// The end of the next word (grid_reader_cursor_next_word_end).
void sessions_grid_reader_cursor_next_word_end(struct sessions_grid_reader *gr, str separators);
// Back to where the previous word begins (grid_reader_cursor_previous_word).
void sessions_grid_reader_cursor_previous_word(struct sessions_grid_reader *gr, str separators, bool already,
                                               bool stop_at_eol);
// Forward to a character; whether found (grid_reader_cursor_jump).
bool sessions_grid_reader_cursor_jump(struct sessions_grid_reader *gr, const struct sessions_utf8_data *jc);
// Back to a character; whether found (grid_reader_cursor_jump_back).
bool sessions_grid_reader_cursor_jump_back(struct sessions_grid_reader *gr, const struct sessions_utf8_data *jc);
// Back to the line's first non-blank character (grid_reader_cursor_back_to_indentation).
void sessions_grid_reader_cursor_back_to_indentation(struct sessions_grid_reader *gr);

#endif
