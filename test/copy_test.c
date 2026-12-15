// Copy mode's engine against grids written by hand (ui/copy/tests.rs and commands.rs's parse
// tests): movement, selection, the copied text, search, the commands and the drawn view, each
// checked against what tmux's C does with the same grid.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/copy.h"

// A grid of sx columns with lines written from line 0, the last sy showing and the rest history;
// wrapped marks lines that run on into the next.
static void t_grid(struct vt_grid *gd, uint32_t sx, uint32_t sy, const char *const *lines, uint32_t n,
                   const uint32_t *wrapped, size_t nwrapped) {
    uint32_t hsize = n > sy ? n - sy : 0;
    struct allocator *a = alloc_heap();
    vt_grid_init(gd, a, sx, sy, 1000);
    vt_grid_adjust_lines(gd, hsize + sy);
    gd->hsize = hsize;
    for (uint32_t y = 0; y < n; y++) {
        struct vt_utf8_list list;
        vt_utf8_list_init(&list, a);
        vt_utf8_fromcstr(str_from(lines[y]), &list);
        uint32_t x = 0;
        for (size_t i = 0; i < list.len; i++) {
            struct vt_grid_cell gc = vt_grid_default_cell;
            gc.data = list.items[i];
            vt_grid_set_cell(gd, x, y, &gc);
            for (uint32_t j = 1; j < list.items[i].width; j++) {
                vt_grid_set_padding(gd, x + j, y);
            }
            x += list.items[i].width;
        }
        vt_utf8_list_drop(&list);
    }
    for (size_t i = 0; i < nwrapped; i++) {
        vt_grid_get_line(gd, wrapped[i])->flags |= VT_GRID_LINE_WRAPPED;
    }
}

// Copy mode over a backing of gd (taken), its view the grid's size, the cursor at the top left.
static struct sessions_copy_mode *t_mode(struct vt_grid *gd, enum sessions_mode_keys keys) {
    struct allocator *a = alloc_heap();
    struct sessions_copy_mode *c = ALLOC_ZEROED(a, struct sessions_copy_mode, 1);
    c->a = a;
    c->kind = SESSIONS_COPY_KIND_COPY;
    c->pane = 1;
    c->source = 1;
    c->prefix = 1;
    vt_screen_init(&c->backing, a, gd->sx, gd->sy, 0);
    vt_grid_drop(&c->backing.grid);
    c->backing.grid = *gd;
    vt_screen_init(&c->screen, a, gd->sx, gd->sy, 0);
    c->cursordrag = SESSIONS_COPY_DRAG_NONE;
    c->modekeys = keys;
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    buf_init(&c->separators, a);
    c->searchtype = SESSIONS_COPY_SEARCH_OFF;
    buf_init(&c->searchstr, a);
    c->searchcount = -1;
    c->searchall = true;
    c->searchx = -1;
    c->searchy = -1;
    c->searcho = -1;
    c->jumptype = SESSIONS_COPY_JUMP_OFF;
    c->keys = keys;
    c->wrap_search = true;
    buf_init(&c->pane_search, a);
    return c;
}

static struct sessions_copy_mode *t_mode_of(uint32_t sx, uint32_t sy, const char *const *lines, uint32_t n,
                                            const uint32_t *wrapped, size_t nwrapped, enum sessions_mode_keys keys) {
    struct vt_grid gd;
    t_grid(&gd, sx, sy, lines, n, wrapped, nwrapped);
    return t_mode(&gd, keys);
}

// The selection's text is want.
static void check_text(const char *file, int line, const struct sessions_copy_mode *c, const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    (void)sessions_copy_get_selection(c, &b);
    if (!str_eq(buf_str(&b), str_from(want))) {
        test_harness_fail(file, line, "copied \"%.*s\", want \"%s\"", (int)b.len, buf_str(&b).ptr, want);
    }
    buf_drop(&b);
}

#define CHECK_TEXT(c, want) check_text(__FILE__, __LINE__, (c), (want))

// The search match at the cursor is want.
static void check_match(const char *file, int line, const struct sessions_copy_mode *c, const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    if (!sessions_copy_match_at_cursor(c, &b)) {
        test_harness_fail(file, line, "no match at the cursor, want \"%s\"", want);
    } else if (!str_eq(buf_str(&b), str_from(want))) {
        test_harness_fail(file, line, "match \"%.*s\", want \"%s\"", (int)b.len, buf_str(&b).ptr, want);
    }
    buf_drop(&b);
}

#define CHECK_MATCH(c, want) check_match(__FILE__, __LINE__, (c), (want))

// n lines, prefix then the line's number ("line 0" to "line 9").
static void t_numbered(char storage[10][8], const char *lines[10], str prefix, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        for (size_t k = 0; k < prefix.len; k++) {
            storage[i][k] = prefix.ptr[k];
        }
        storage[i][prefix.len] = (char)('0' + i);
        storage[i][prefix.len + 1] = '\0';
        lines[i] = storage[i];
    }
}

TEST(selection_copies_from_start_to_cursor) {
    static const char *const lines[] = {"hello world", "second line", "third"};
    struct sessions_copy_mode *d = t_mode_of(20, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cx = 6;
    d->cy = 0;
    sessions_copy_start_selection(d);
    d->cx = 3;
    d->cy = 1;
    sessions_copy_update_selection(d, true, false);
    // emacs leaves out the cursor's character.
    CHECK_TEXT(d, "world\nsec");
    // vi keeps it.
    d->keys = SESSIONS_MODE_KEYS_VI;
    CHECK_TEXT(d, "world\nseco");
    sessions_copy_free(d);
}

TEST(selection_backwards_and_trailing_spaces) {
    static const char *const lines[] = {"abc   ", "def", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cx = 2;
    d->cy = 1;
    sessions_copy_start_selection(d);
    d->cx = 1;
    d->cy = 0;
    sessions_copy_update_selection(d, true, false);
    // From (1,0) to (2,1); the first line's trailing spaces are not copied.
    CHECK_TEXT(d, "bc\nde");
    sessions_copy_free(d);
}

TEST(wrapped_line_copies_without_newline) {
    static const char *const lines[] = {"abcde", "fgh", ""};
    static const uint32_t wrapped[] = {0};
    struct sessions_copy_mode *d = t_mode_of(5, 3, lines, 3, wrapped, 1, SESSIONS_MODE_KEYS_EMACS);
    sessions_copy_start_selection(d);
    d->cx = 3;
    d->cy = 1;
    sessions_copy_update_selection(d, true, false);
    CHECK_TEXT(d, "abcdefgh");
    sessions_copy_free(d);
}

TEST(rectangle_takes_columns) {
    static const char *const lines[] = {"abcdef", "ghijkl", "mnopqr"};
    struct sessions_copy_mode *d = t_mode_of(10, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->rectflag = true;
    d->cx = 1;
    sessions_copy_start_selection(d);
    d->cx = 4;
    d->cy = 2;
    sessions_copy_update_selection(d, true, false);
    // The start's column in, the cursor's out (emacs).
    CHECK_TEXT(d, "bcd\nhij\nnop");
    sessions_copy_free(d);
}

TEST(cursor_moves_and_keeps_end_of_line) {
    static const char *const lines[] = {"long line here", "ab", "another long"};
    struct sessions_copy_mode *d = t_mode_of(20, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cx = 14;
    sessions_copy_cursor_down(d, false);
    // At the end of the short line.
    CHECK(d->cx == 2 && d->cy == 1);
    sessions_copy_cursor_down(d, false);
    // At the end of the next, as it was at the end of the first.
    CHECK(d->cx == 12 && d->cy == 2);
    sessions_copy_cursor_up(d, false);
    sessions_copy_cursor_up(d, false);
    CHECK(d->cx == 14 && d->cy == 0);
    sessions_copy_free(d);
}

TEST(scrolling_into_history) {
    char storage[10][8];
    const char *lines[10];
    t_numbered(storage, lines, STR("line "), 10);
    struct sessions_copy_mode *d = t_mode_of(10, 3, lines, 10, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    CHECK(sessions_copy_hsize(d) == 7);
    sessions_copy_cursor_up(d, false);
    CHECK(d->oy == 1 && d->cy == 0);
    // A page of a 3-line view is one line (sy - 2).
    sessions_copy_pageup1(d, false);
    CHECK(d->oy == 2);
    for (int i = 0; i < 6; i++) {
        sessions_copy_pageup1(d, false);
    }
    CHECK(d->oy == 7);
    CHECK(!sessions_copy_pagedown1(d, false, false));
    CHECK(d->oy == 6);
    // Paged to the bottom with scroll_exit, the mode ends.
    for (int i = 0; i < 5; i++) {
        CHECK(!sessions_copy_pagedown1(d, false, true));
    }
    CHECK(sessions_copy_pagedown1(d, false, true));
    CHECK(d->oy == 0);
    sessions_copy_free(d);
}

TEST(words_move_by_separators) {
    static const char *const lines[] = {"one two-three four", ""};
    struct sessions_copy_mode *d = t_mode_of(30, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    sessions_copy_cursor_next_word(d, STR(" -"));
    CHECK(d->cx == 4);
    sessions_copy_cursor_next_word_end(d, STR(" -"), false);
    // emacs: just after the word.
    CHECK(d->cx == 7);
    sessions_copy_cursor_previous_word(d, STR(" -"), true);
    CHECK(d->cx == 4);
    sessions_copy_free(d);
}

TEST(jump_to_character) {
    static const char *const lines[] = {"abc,def,ghi", ""};
    struct sessions_copy_mode *d = t_mode_of(30, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->has_jumpchar = true;
    d->jumpchar = vt_utf8_one(',');
    sessions_copy_cursor_jump(d);
    CHECK(d->cx == 3);
    sessions_copy_cursor_jump(d);
    CHECK(d->cx == 7);
    sessions_copy_cursor_jump_back(d);
    CHECK(d->cx == 3);
    d->cx = 0;
    sessions_copy_cursor_jump_to(d);
    CHECK(d->cx == 2);
    sessions_copy_free(d);
}

TEST(text_search_up_and_down) {
    static const char *const lines[] = {"foo bar", "baz foo", "nothing", "end foo"};
    struct sessions_copy_mode *d = t_mode_of(20, 4, lines, 4, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cy = 3;
    sessions_copy_set_searchstr(d, STR("foo"));
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 4 && d->cy == 1);
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 0 && d->cy == 0);
    // Round to the bottom.
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 4 && d->cy == 3);
    // Down in emacs leaves the cursor after the match.
    d->cx = 0;
    d->cy = 0;
    CHECK(sessions_copy_search_down(d, false));
    CHECK(d->cx == 3 && d->cy == 0);
    CHECK_MATCH(d, "foo");
    sessions_copy_free(d);
}

TEST(search_counts_every_match) {
    static const char *const lines[] = {"foo bar", "baz foo", "nothing", "end foo"};
    struct sessions_copy_mode *d = t_mode_of(20, 4, lines, 4, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cy = 2;
    sessions_copy_set_searchstr(d, STR("foo"));
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->searchcount == 3);
    CHECK(!d->searchmore);
    sessions_copy_free(d);
}

TEST(search_ignores_case_for_lower_case) {
    static const char *const lines[] = {"Hello there", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    d->cy = 1;
    sessions_copy_set_searchstr(d, STR("hello"));
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 0 && d->cy == 0);
    d->cy = 1;
    sessions_copy_set_searchstr(d, STR("HELLO"));
    sessions_copy_clear_marks(d);
    CHECK(!sessions_copy_search_up(d, false));
    sessions_copy_free(d);
}

TEST(regex_search_and_marks) {
    static const char *const lines[] = {"ab12 cd345", "x9", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    d->cy = 2;
    sessions_copy_set_searchstr(d, STR("[0-9]+"));
    CHECK(sessions_copy_search_up(d, true));
    CHECK(d->cx == 1 && d->cy == 1);
    CHECK(sessions_copy_search_up(d, true));
    CHECK(d->cx == 7 && d->cy == 0);
    CHECK(d->searchmark != nullptr);
    if (d->searchmark != nullptr) {
        const uint8_t *marks = d->searchmark;
        // Each match marked with its own number.
        CHECK(marks[2] != 0);
        CHECK(marks[2] == marks[3]);
        CHECK(marks[7] != marks[2]);
        CHECK(marks[4] == 0);
    }
    CHECK_MATCH(d, "345");
    sessions_copy_free(d);
}

TEST(regex_across_a_wrapped_line) {
    static const char *const lines[] = {"abcde", "fghij", "klm"};
    static const uint32_t wrapped[] = {0};
    struct sessions_copy_mode *d = t_mode_of(5, 3, lines, 3, wrapped, 1, SESSIONS_MODE_KEYS_VI);
    d->cy = 2;
    sessions_copy_set_searchstr(d, STR("d.*g"));
    CHECK(sessions_copy_search_up(d, true));
    CHECK(d->cx == 3 && d->cy == 0);
    CHECK_MATCH(d, "defg");
    sessions_copy_free(d);
}

TEST(caret_matches_only_at_a_line_start) {
    static const char *const lines[] = {"aa aa", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    d->cy = 1;
    sessions_copy_set_searchstr(d, STR("^aa"));
    CHECK(sessions_copy_search_up(d, true));
    CHECK(d->cx == 0 && d->cy == 0);
    // The only match again, round the grid.
    CHECK(sessions_copy_search_up(d, true));
    CHECK(d->cx == 0 && d->cy == 0);
    sessions_copy_free(d);
}

TEST(wide_characters_search_and_copy) {
    static const char *const lines[] = {"a\xe6\x97\xa5\xe6\x9c\xac" "b", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    d->cy = 1;
    sessions_copy_set_searchstr(d, STR("\xe6\x9c\xac" "b"));
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 3 && d->cy == 0);
    sessions_copy_clear_marks(d);
    d->cx = 0;
    d->cy = 0;
    sessions_copy_start_selection(d);
    d->cx = 5;
    sessions_copy_update_selection(d, true, false);
    CHECK_TEXT(d, "a\xe6\x97\xa5\xe6\x9c\xac" "b");
    sessions_copy_free(d);
}

TEST(search_string_cells) {
    struct vt_grid g;
    CHECK(sessions_copy_search_grid(alloc_heap(), STR("a\xe6\x97\xa5\tb"), &g));
    CHECK(g.sx == 5);
    struct vt_grid_cell gc;
    vt_grid_get_cell(&g, 1, 0, &gc);
    CHECK(gc.data.width == 2);
    vt_grid_get_cell(&g, 2, 0, &gc);
    CHECK((gc.flags & VT_GRID_FLAG_PADDING) != 0);
    vt_grid_get_cell(&g, 3, 0, &gc);
    CHECK(gc.data.data[0] == '\t');
    vt_grid_drop(&g);
    struct vt_grid none;
    CHECK(!sessions_copy_search_grid(alloc_heap(), STR("\x01\x02"), &none));
}

TEST(other_end_swaps) {
    static const char *const lines[] = {"abcdef", "ghijkl", ""};
    struct sessions_copy_mode *d = t_mode_of(20, 3, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cx = 1;
    sessions_copy_start_selection(d);
    d->cx = 3;
    d->cy = 1;
    sessions_copy_update_selection(d, true, false);
    sessions_copy_other_end(d);
    CHECK(d->cx == 1 && d->cy == 0);
    CHECK(d->cursordrag == SESSIONS_COPY_DRAG_SEL);
    // Moving now moves the start.
    sessions_copy_cursor_right(d, false);
    sessions_copy_update_selection(d, true, false);
    CHECK_TEXT(d, "cdef\nghi");
    sessions_copy_free(d);
}

TEST(select_line_and_word) {
    static const char *const lines[] = {"  alpha beta gamma", ""};
    struct sessions_copy_mode *d = t_mode_of(30, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->cx = 9;
    d->lineflag = SESSIONS_COPY_LINE_LEFT_RIGHT;
    d->selflag = SESSIONS_COPY_SEL_WORD;
    buf_put(&d->separators, STR(" "));
    d->dx = d->cx;
    d->dy = 0;
    sessions_copy_cursor_previous_word(d, STR(" "), false);
    CHECK(d->cx == 8);
    d->selrx = d->cx;
    d->selry = 0;
    sessions_copy_start_selection(d);
    sessions_copy_cursor_next_word_end(d, STR(" "), true);
    CHECK_TEXT(d, "beta");
    sessions_copy_free(d);
}

TEST(mark_jumps_back_and_forth) {
    char storage[10][8];
    const char *lines[10];
    t_numbered(storage, lines, STR("line "), 10);
    struct sessions_copy_mode *d = t_mode_of(10, 3, lines, 10, nullptr, 0, SESSIONS_MODE_KEYS_EMACS);
    d->mx = 2;
    d->my = 1;
    d->cx = 4;
    d->cy = 2;
    sessions_copy_jump_to_mark(d);
    CHECK(d->cx == 2 && d->cy == 0 && d->oy == 6);
    CHECK(d->mx == 4 && d->my == 9);
    sessions_copy_jump_to_mark(d);
    CHECK(d->cx == 4 && sessions_copy_cursor_line(d) == 9);
    sessions_copy_free(d);
}

TEST(prompts_by_line_flags) {
    char storage[10][8];
    const char *lines[10];
    t_numbered(storage, lines, STR("l"), 6);
    struct vt_grid gd;
    t_grid(&gd, 10, 3, lines, 6, nullptr, 0);
    vt_grid_get_line(&gd, 1)->flags |= VT_GRID_LINE_START_PROMPT;
    vt_grid_get_line(&gd, 4)->flags |= VT_GRID_LINE_START_PROMPT;
    struct sessions_copy_mode *d = t_mode(&gd, SESSIONS_MODE_KEYS_EMACS);
    d->cy = 2;
    sessions_copy_cursor_prompt(d, false, false);
    CHECK(sessions_copy_cursor_line(d) == 4);
    sessions_copy_cursor_prompt(d, false, false);
    CHECK(sessions_copy_cursor_line(d) == 1);
    CHECK(d->cy == 0 && d->oy == 2);
    sessions_copy_free(d);
}

// A step of a copy-mode regress script: send-keys -X a command, copy-selection, or a check of what
// buffer show prints.
enum t_step_kind : uint8_t {
    T_X,
    T_COPY,
    T_SHOWS,
};

struct t_step {
    enum t_step_kind kind;
    const char *text;
};

#define X(c) {T_X, (c)}
#define COPY {T_COPY, nullptr}
#define SHOWS(s) {T_SHOWS, (s)}

// s without its trailing newlines, as the shell's command substitution leaves it.
static str t_trim(str s) {
    while (s.len != 0 && s.ptr[s.len - 1] == '\n') {
        s.len--;
    }
    return s;
}

// Runs a copy-mode regress script (entry's regress/copy-mode-test-*.sh) on the grid its pane
// holds: copy-mode-test.txt printed into a 40x10 pane with tab-size manual (a tab one cell of its
// width), the cursor left at row 9 column 15. buffer show is the text the last copy-selection that
// copied anything copied, read where the paste buffer would take it. Its checks compare as the
// shell's [ "$(a)" = "$(b)" ] does: command substitution drops trailing newlines from both.
static void t_run_script(const char *file, int line, enum sessions_mode_keys keys, const char *separators,
                         const struct t_step *steps, size_t nsteps) {
    static const char *const lines[] = {
        "A line of words", "", "Another line...", "... @nd then $ym_bols[]{}", " ?? 500xyz",
    };
    struct vt_grid gd;
    t_grid(&gd, 40, 10, lines, 5, nullptr, 0);
    struct vt_grid_cell tab = vt_grid_default_cell;
    vt_grid_set_tab(&tab, 8);
    vt_grid_set_cell(&gd, 0, 1, &tab);
    for (uint32_t x = 1; x < 8; x++) {
        vt_grid_set_padding(&gd, x, 1);
    }
    str indented = STR("Indented line");
    for (size_t i = 0; i < indented.len; i++) {
        struct vt_grid_cell gc = vt_grid_default_cell;
        gc.data = vt_utf8_one((uint8_t)indented.ptr[i]);
        vt_grid_set_cell(&gd, 8 + (uint32_t)i, 1, &gc);
    }

    // word-separators as the table makes it, or as the script sets it.
    struct sessions_core *core = world_core();
    if (separators != nullptr) {
        sessions_options_set_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION},
                                    STR("word-separators"), false, str_from(separators));
    }
    struct sessions_copy_mode *d = t_mode(&gd, keys);
    d->cx = 14;
    d->cy = 8;

    struct buf buffer;
    buf_init(&buffer, alloc_heap());
    struct buf got;
    buf_init(&got, alloc_heap());
    uint32_t session = 1;
    for (size_t n = 0; n < nsteps; n++) {
        switch (steps[n].kind) {
        case T_X: {
            str word = str_from(steps[n].text);
            struct sessions_mode_command cmd = {.words = &word, .nwords = 1, .session = &session};
            (void)sessions_copy_run_words(d, core, &cmd);
            break;
        }
        case T_COPY:
            // copy-selection: the selection's text into a new buffer, then no selection.
            buf_clear(&got);
            if (sessions_copy_get_selection(d, &got)) {
                buf_clear(&buffer);
                buf_put(&buffer, buf_str(&got));
            }
            sessions_copy_clear_selection(d);
            break;
        case T_SHOWS: {
            str have = t_trim(buf_str(&buffer));
            str want = t_trim(str_from(steps[n].text));
            if (!str_eq(have, want)) {
                test_harness_fail(file, line, "step %zu: copied \"%.*s\", want \"%.*s\"", n, (int)have.len, have.ptr,
                                (int)want.len, want.ptr);
            }
            break;
        }
        }
    }
    buf_drop(&got);
    buf_drop(&buffer);
    sessions_copy_free(d);
    sessions_core_drop(core);
}

// entry/regress/copy-mode-test-emacs.sh.
TEST(copy_mode_test_emacs) {
    static const struct t_step steps[] = {
        X("history-top"),
        X("start-of-line"),
        // previous-word and previous-space don't go past the start of the text.
        X("begin-selection"),
        X("previous-word"),
        X("previous-space"),
        X("previous-word"),
        COPY,
        SHOWS(""),
        // next-word-end doesn't skip one-letter words.
        X("next-word-end"),
        X("begin-selection"),
        X("previous-word"),
        COPY,
        SHOWS("A"),
        // next-word-end wraps round indented line breaks.
        X("next-word"),
        X("next-word"),
        X("next-word"),
        X("begin-selection"),
        X("next-word-end"),
        X("next-word-end"),
        COPY,
        SHOWS("words\n\tIndented"),
        // next-word wraps round unindented line breaks.
        X("next-word"),
        X("begin-selection"),
        X("next-word"),
        COPY,
        SHOWS("line\n"),
        // next-word-end treats periods as letters.
        X("next-word"),
        X("begin-selection"),
        X("next-word-end"),
        COPY,
        SHOWS("line..."),
        // previous-word and next-word treat periods as letters.
        X("previous-word"),
        X("begin-selection"),
        X("next-word"),
        COPY,
        SHOWS("line...\n"),
        // previous-space and next-space treat periods as letters.
        X("previous-space"),
        X("begin-selection"),
        X("next-space"),
        COPY,
        SHOWS("line...\n"),
        // next-word and next-word-end treat other symbols as letters.
        X("begin-selection"),
        X("next-word"),
        X("next-word"),
        X("next-word-end"),
        X("next-word-end"),
        COPY,
        SHOWS("... @nd then $ym_bols[]{}"),
        // previous-word treats other symbols as letters, and next-word wraps round for indented
        // symbols.
        X("previous-word"),
        X("begin-selection"),
        X("next-word"),
        COPY,
        SHOWS("$ym_bols[]{}\n "),
        // next-word-end treats digits as letters.
        X("next-word-end"),
        X("begin-selection"),
        X("next-word-end"),
        COPY,
        SHOWS(" 500xyz"),
        // previous-word treats digits as letters.
        X("begin-selection"),
        X("previous-word"),
        COPY,
        SHOWS("500xyz"),
        // next-word and next-word-end stop at the end of the text.
        X("begin-selection"),
        X("next-word"),
        X("next-word-end"),
        X("next-word"),
        X("next-space"),
        X("next-space-end"),
        COPY,
        SHOWS("500xyz"),
    };
    t_run_script(__FILE__, __LINE__, SESSIONS_MODE_KEYS_EMACS, "", steps, sizeof steps / sizeof steps[0]);
}

// entry/regress/copy-mode-test-vi.sh (mode-keys vi, word-separators its default).
TEST(copy_mode_test_vi) {
    static const struct t_step steps[] = {
        X("history-top"),
        X("start-of-line"),
        // previous-word and previous-space don't go past the start of the text.
        X("begin-selection"),
        X("previous-word"),
        X("previous-space"),
        X("previous-word"),
        COPY,
        SHOWS("A"),
        // next-word-end skips one-letter words; previous-word doesn't skip longer ones.
        X("next-word-end"),
        X("begin-selection"),
        X("previous-word"),
        COPY,
        SHOWS("line"),
        // next-word-end wraps round indented line breaks.
        X("next-word"),
        X("next-word"),
        X("begin-selection"),
        X("next-word-end"),
        X("next-word-end"),
        COPY,
        SHOWS("words\n\tIndented"),
        // next-word wraps round unindented line breaks.
        X("next-word"),
        X("begin-selection"),
        X("next-word"),
        COPY,
        SHOWS("line\nA"),
        // next-word-end doesn't treat periods as letters.
        X("next-word"),
        X("begin-selection"),
        X("next-word-end"),
        COPY,
        SHOWS("line"),
        // next-space-end treats periods as letters.
        X("previous-word"),
        X("begin-selection"),
        X("next-space-end"),
        COPY,
        SHOWS("line..."),
        // previous-space and next-space treat periods as letters.
        X("previous-space"),
        X("begin-selection"),
        X("next-space"),
        COPY,
        SHOWS("line...\n."),
        // next-word and next-word-end don't treat other symbols as letters.
        X("begin-selection"),
        X("next-word"),
        X("next-word"),
        X("next-word-end"),
        X("next-word-end"),
        COPY,
        SHOWS("... @nd then"),
        // next-space wraps round for indented symbols.
        X("next-space"),
        X("begin-selection"),
        X("next-space"),
        COPY,
        SHOWS("$ym_bols[]{}\n ?"),
        // next-word-end treats digits as letters.
        X("next-word-end"),
        X("begin-selection"),
        X("next-word-end"),
        COPY,
        SHOWS("? 500xyz"),
        // previous-word treats digits as letters.
        X("begin-selection"),
        X("previous-word"),
        COPY,
        SHOWS("500xyz"),
        // next-word, next-word-end, next-space and next-space-end stop at the end of the text.
        X("begin-selection"),
        X("next-word"),
        X("next-word-end"),
        X("next-word"),
        X("next-space"),
        X("next-space-end"),
        COPY,
        SHOWS("500xyz"),
    };
    t_run_script(__FILE__, __LINE__, SESSIONS_MODE_KEYS_VI, nullptr, steps, sizeof steps / sizeof steps[0]);
}

// The view drawn through the writer: the backing's text on the mode's screen, a search match in
// copy-mode-match-style, the match at the cursor in copy-mode-current-match-style, and a $ where
// the cursor is past its line's end.
TEST(render_draws_matches_and_the_end_marker) {
    struct sessions_core *core = world_core();
    static const char *const lines[] = {"ab foo foo", "x"};
    struct sessions_copy_mode *d = t_mode_of(10, 2, lines, 2, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    d->hide_position = true;
    d->cy = 1;
    sessions_copy_set_searchstr(d, STR("foo"));
    CHECK(sessions_copy_search_up(d, false));
    CHECK(d->cx == 7 && d->cy == 0);
    sessions_copy_render(d, core);

    const struct vt_grid *g = &d->screen.grid;
    char text[11];
    for (uint32_t x = 0; x < 10; x++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(g, x, 0, &gc);
        text[x] = (char)gc.data.data[0];
    }
    text[10] = '\0';
    CHECK_STR_EQ(str_from(text), STR("ab foo foo"));
    struct vt_grid_cell plain;
    struct vt_grid_cell other;
    struct vt_grid_cell current;
    vt_grid_get_cell(g, 0, 0, &plain);
    vt_grid_get_cell(g, 3, 0, &other);
    vt_grid_get_cell(g, 7, 0, &current);
    struct sessions_copy_styles styles;
    sessions_copy_styles_read(core, d->pane, &styles);
    CHECK(plain.fg == 8 && plain.bg == 8);
    CHECK(other.fg == styles.matched.fg && other.bg == styles.matched.bg);
    CHECK(current.fg == styles.current.fg && current.bg == styles.current.bg);
    CHECK(styles.matched.bg != styles.current.bg);
    CHECK(d->screen.cx == 7 && d->screen.cy == 0);

    // The cursor past the end of its line: a $ in the last column.
    sessions_copy_clear_marks(d);
    d->cx = 10;
    d->cy = 1;
    sessions_copy_render(d, core);
    struct vt_grid_cell end;
    vt_grid_get_cell(&d->screen.grid, 9, 1, &end);
    CHECK(end.data.data[0] == '$');
    sessions_copy_free(d);
    sessions_core_drop(core);
}

// The position indicator, copy-mode-position-format with copy mode's own fields added (ORD-778:
// the first field faulted), drawn at the right of the view's top row: [line/pane history].
TEST(render_draws_the_position_at_the_top_right) {
    struct sessions_core *core = world_core();
    world_tab(core, world_session(core, 0, "a", 1), 1, 1, "w", 1, 1);
    static const char *const lines[] = {"one", "two", "three"};
    struct sessions_copy_mode *d = t_mode_of(12, 2, lines, 3, nullptr, 0, SESSIONS_MODE_KEYS_VI);
    sessions_copy_render(d, core);
    char text[13];
    for (uint32_t x = 0; x < 12; x++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(&d->screen.grid, x, 0, &gc);
        text[x] = (char)gc.data.data[0];
    }
    text[12] = '\0';
    CHECK_STR_EQ(str_from(text), STR("two    [0/0]"));
    sessions_copy_free(d);
    sessions_core_drop(core);
}

// --- The commands' arguments (commands.rs's parse tests) ---------------------------------------

// Parses words with a template, min and max.
static bool t_parse(const char *template, size_t min, size_t max, const str *words, size_t n,
                    struct sessions_copy_args *out) {
    struct error err;
    return sessions_copy_parse_args(str_from(template), min, max, words, n, out, &err) == status_ok;
}

TEST(flags_then_arguments) {
    struct sessions_copy_args c;
    const str w1[] = {STR("-CP"), STR("cmd"), STR("pre")};
    CHECK(t_parse("CP", 0, 2, w1, 3, &c));
    CHECK(c.nflags == 2 && c.flags[0] == 'C' && c.flags[1] == 'P');
    CHECK(c.nargs == 2 && str_eq(c.args[0], STR("cmd")) && str_eq(c.args[1], STR("pre")));
    const str w2[] = {STR("-C"), STR("-P")};
    CHECK(t_parse("CP", 0, 1, w2, 2, &c));
    CHECK(c.nflags == 2 && c.flags[0] == 'C' && c.flags[1] == 'P');
    CHECK(c.nargs == 0);
}

TEST(a_dash_argument_needs_its_double_dash) {
    struct sessions_copy_args c;
    // As tmux: an incremental search's answer starts with - or +, so it comes after --.
    const str w1[] = {STR("-abc")};
    CHECK(!t_parse("", 1, 1, w1, 1, &c));
    const str w2[] = {STR("--"), STR("-abc")};
    CHECK(t_parse("", 1, 1, w2, 2, &c));
    CHECK(c.nargs == 1 && str_eq(c.args[0], STR("-abc")));
    // A lone - is an argument.
    const str w3[] = {STR("-")};
    CHECK(t_parse("", 1, 1, w3, 1, &c));
    CHECK(c.nargs == 1 && str_eq(c.args[0], STR("-")));
    // + needs nothing.
    const str w4[] = {STR("+abc")};
    CHECK(t_parse("", 1, 1, w4, 1, &c));
    CHECK(c.nargs == 1 && str_eq(c.args[0], STR("+abc")));
}

TEST(counts_are_checked) {
    struct sessions_copy_args c;
    CHECK(!t_parse("", 1, 1, nullptr, 0, &c));
    const str w1[] = {STR("x")};
    CHECK(!t_parse("", 0, 0, w1, 1, &c));
    const str w2[] = {STR("-x")};
    CHECK(!t_parse("o", 0, 0, w2, 1, &c));
}
