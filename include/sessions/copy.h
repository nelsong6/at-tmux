// Copy mode (window-copy.c; the Rust's ui/copy): a pane's history shown as text the person moves
// through, searches and selects. tmux's view mode, a command's output printed over a pane, is gone:
// nothing is printed over a tab (kb ix-is-functions-commands-only-in-the-shell).
//
// The mode keeps its own copy of what it shows (backing): the pane's screen as it was when the mode
// started. screen is what the pane shows
// meanwhile: the visible part of backing with the search matches, the mark and the position
// indicator drawn in, the selection on it for the drawers to paint.
//
// Positions: cx, cy are the cursor on the shown screen, oy how far the view is scrolled up into the
// history; a line of backing is absolute (history first), so the cursor's line is hsize + cy - oy.
//
// Where this differs from tmux:
// - The view is drawn whole after each command; tmux rewrote only the lines it judged changed.
// - copy-pipe* copies without running a command, and pipe* copies nothing: the world runs no
//   shell for them (kb ordos-shells-not-trusted). copy-command is not read.
// - A buffer prefix and a search string are taken as written, not expanded as formats.
// - Regular expressions are PCRE2's (leftmost-first, Perl classes), where tmux used POSIX extended
//   ones (leftmost-longest).
#ifndef SESSIONS_COPY_H
#define SESSIONS_COPY_H

#include "base.h"

#include "vt/grid.h"
#include "vt/screen.h"
#include "sessions/ui.h"
#include "vt/utf8.h"
#include "vt/wire.h"

struct sessions_core;
struct sessions_mouse;

// How long a search may look for its marks before giving up (WINDOW_COPY_SEARCH_TIMEOUT), and how
// long it marks the whole history before marking only what shows (WINDOW_COPY_SEARCH_ALL_TIMEOUT),
// in milliseconds.
#define SESSIONS_COPY_SEARCH_TIMEOUT_MS 10000
#define SESSIONS_COPY_SEARCH_ALL_TIMEOUT_MS 200
// The longest run of wrapped lines a regular expression is matched across
// (WINDOW_COPY_SEARCH_MAX_LINE).
#define SESSIONS_COPY_SEARCH_MAX_LINE 2000
// How often a drag held at the top or bottom edge scrolls (WINDOW_COPY_DRAG_REPEAT_TIME), in ms.
#define SESSIONS_COPY_DRAG_REPEAT_MS 50

// mode-keys (MODEKEY_EMACS, MODEKEY_VI), by the option's number.
enum sessions_mode_keys : uint8_t {
    SESSIONS_MODE_KEYS_EMACS,
    SESSIONS_MODE_KEYS_VI,
};

// Which way the last search went (WINDOW_COPY_OFF, _SEARCHUP, _SEARCHDOWN).
enum sessions_copy_search_type : uint8_t {
    SESSIONS_COPY_SEARCH_OFF,
    SESSIONS_COPY_SEARCH_UP,
    SESSIONS_COPY_SEARCH_DOWN,
};

// The last jump to a character (WINDOW_COPY_JUMP*).
enum sessions_copy_jump : uint8_t {
    SESSIONS_COPY_JUMP_OFF,
    SESSIONS_COPY_JUMP_FORWARD,
    SESSIONS_COPY_JUMP_BACKWARD,
    SESSIONS_COPY_JUMP_TO_FORWARD,
    SESSIONS_COPY_JUMP_TO_BACKWARD,
};

// Which end of the selection follows the cursor (CURSORDRAG_*): none (the selection is apart from
// the cursor), the end, or the start. The numbers are what the move carries.
enum sessions_copy_cursor_drag : uint8_t {
    SESSIONS_COPY_DRAG_NONE,
    SESSIONS_COPY_DRAG_ENDSEL,
    SESSIONS_COPY_DRAG_SEL,
};

// Selecting whole lines (LINE_SEL_*).
enum sessions_copy_line_sel : uint8_t {
    SESSIONS_COPY_LINE_NONE,
    SESSIONS_COPY_LINE_LEFT_RIGHT,
    SESSIONS_COPY_LINE_RIGHT_LEFT,
};

// What one step of the selection takes (SEL_*).
enum sessions_copy_sel_mode : uint8_t {
    SESSIONS_COPY_SEL_CHAR,
    SESSIONS_COPY_SEL_WORD,
    SESSIONS_COPY_SEL_LINE,
};

// What a command leaves for the caller (enum window_copy_cmd_action): it moved something (at
// least the position indicator is drawn again), it changed what shows, or the mode is over.
enum sessions_copy_outcome : uint8_t {
    SESSIONS_COPY_NOTHING,
    SESSIONS_COPY_REDRAW,
    SESSIONS_COPY_CANCEL,
};

// Copy mode over a pane (struct window_copy_mode_data with its window_mode_entry).
// Everything it holds is from a.
struct sessions_copy_mode {
    struct allocator *a;
    // The pane it is over (wme->wp) and the pane whose screen it copied (wme->swp).
    uint32_t pane;
    uint32_t source;
    // A count given before the next command (wme->prefix, send-keys -N).
    uint32_t prefix;

    // What the pane shows while the mode is on, with the selection on it for the drawers.
    struct vt_screen screen;
    // What the mode shows from.
    struct vt_screen backing;

    // The lines its pane's app keeps were asked for as the mode started, and haven't come; and a page up
    // was, which waits for them.
    bool awaits_lines;
    bool awaits_page_up;
    uint32_t oy;

    uint32_t selx;
    uint32_t sely;
    uint32_t endselx;
    uint32_t endsely;
    enum sessions_copy_cursor_drag cursordrag;

    // mode-keys when the mode started (the selection's).
    enum sessions_mode_keys modekeys;
    enum sessions_copy_line_sel lineflag;
    bool rectflag;
    bool scroll_exit;
    bool hide_position;
    enum sessions_copy_sel_mode selflag;
    struct buf separators;

    // Where a drag or word or line selection started.
    uint32_t dx;
    uint32_t dy;
    // Where the selection goes back to when a word or line selection changes direction.
    uint32_t selrx;
    uint32_t selry;
    uint32_t endselrx;
    uint32_t endselry;

    uint32_t cx;
    uint32_t cy;
    // The column on the last line moved through with text, and that line's length.
    uint32_t lastcx;
    uint32_t lastsx;

    // The mark.
    uint32_t mx;
    uint32_t my;
    bool showmark;

    enum sessions_copy_search_type searchtype;
    // The last search went down.
    bool searchdirection;
    bool searchregex;
    bool has_searchstr;
    struct buf searchstr;
    // Each cell of the shown screen's match number, 0 for none (searchmark), nsearchmark of them;
    // nullptr for no marks.
    uint8_t *searchmark;
    size_t nsearchmark;
    int32_t searchcount;
    bool searchmore;
    bool searchall;
    int32_t searchx;
    int32_t searchy;
    int32_t searcho;
    uint8_t searchgen;
    // A search took too long, so marks stay off until the next search command.
    bool timeout;

    enum sessions_copy_jump jumptype;
    bool has_jumpchar;
    struct vt_utf8_data jumpchar;

    // The options the commands read, as they are when a command starts.
    enum sessions_mode_keys keys;
    bool wrap_search;
    // The pane's search string and kind (wp->searchstr, wp->searchregex), which a search sets and
    // the next copy mode starts from; written back to the pane after each command.
    bool has_pane_search;
    struct buf pane_search;
    bool pane_search_regex;

    // Something changed what shows; drawn before the command returns.
    bool dirty;
    // A drag is held at an edge, so the drag timer repeats it.
    bool drag_timer;
};

// --- Starting and ending -------------------------------------------------------------------------

// Copy mode over pane, showing source's screen (window_copy_init): the cursor where the source's
// was, scroll_exit (-e) leaving the mode at the bottom, hide_position (-H) without the position
// indicator. A source other than the pane itself is trimmed of its empty last lines. From core->a.
struct sessions_copy_mode *sessions_copy_init_copy(const struct sessions_core *core, uint32_t pane, uint32_t source,
                                                   bool scroll_exit, bool hide_position);
// A mode's data freed.
void sessions_copy_free(struct sessions_copy_mode *c);
// A pane's mode entry for the data (taken).
struct sessions_mode *sessions_copy_mode_entry(struct allocator *a, struct sessions_copy_mode *c);
// window_copy_mode over pane, its text from source, as a mode entry for sessions_pane_set_mode.
struct sessions_mode *sessions_copy_mode_new(const struct sessions_core *core, uint32_t pane, uint32_t source,
                                             bool scroll_exit, bool hide_position);
// The pane's current mode if it is copy mode, else nullptr.
const struct sessions_copy_mode *sessions_copy_of(const struct sessions_core *core, uint32_t pane);

// --- What other areas call -----------------------------------------------------------------------

// The scrollbar dragged to my, sl_mpos rows into its slider (window_copy_scroll): the pane made
// active and its view moved to match.
void sessions_copy_scroll(struct sessions_core *core, uint32_t pane, int32_t sl_mpos, uint32_t my, bool scroll_exit);
// Up a page or half a page (window_copy_pageup), and down, leaving at the bottom with scroll_exit
// (window_copy_pagedown).
void sessions_copy_pageup(struct sessions_core *core, uint32_t pane, bool half_page);
void sessions_copy_pagedown(struct sessions_core *core, uint32_t pane, bool half_page, bool scroll_exit);
// The mouse pressed in a pane in copy mode to start a selection (window_copy_start_drag); client
// nullptr for none. Its drag goes to sessions_copy_drag_update and _release from here.
void sessions_copy_start_drag(struct sessions_core *core, const uint32_t *client, const struct sessions_mouse *m);
void sessions_copy_drag_update(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m);
void sessions_copy_drag_release(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m);
// A count for the mode's next command (wme->prefix, send-keys -N with no keys): false if the pane
// isn't in copy mode.
bool sessions_copy_set_prefix(struct sessions_core *core, uint32_t pane, uint32_t n);

// --- The hand-over (window-copy.c's HAVE_SERVER_UPGRADE part) ------------------------------------

// A copy mode on its way across (struct window_copy_upgrade).
struct sessions_copy_pending;
// Whether the hand-over can carry the pane as it is (window_copy_upgrade_carries): no mode, or copy
// mode alone over its own pane.
bool sessions_copy_upgrade_carries(const struct sessions_core *core, uint32_t pane);
// Writes the pane's mode (window_copy_upgrade_save): a u32 saying whether there is one, then its
// fields and its backing grid as one object. The first field was view mode's flag: written 0, and
// read and passed over, so a move from a build that had view mode reads the same format.
void sessions_copy_upgrade_save(const struct sessions_core *core, struct buf *w, uint32_t pane);
// Reads what sessions_copy_upgrade_save wrote (window_copy_upgrade_read): *out nullptr if it had
// no mode. False leaves the reader's error set.
bool sessions_copy_upgrade_read(const struct sessions_core *core, struct vt_wire_reader *r, uint32_t pane,
                                struct sessions_copy_pending **out);
// Puts the pane back in its mode where it was, once its tab is whole (window_copy_upgrade_apply);
// takes u.
void sessions_copy_upgrade_apply(struct sessions_core *core, uint32_t pane, struct sessions_copy_pending *u);
// A pending mode never applied.
void sessions_copy_pending_free(struct allocator *a, struct sessions_copy_pending *u);

// --- The engine, for the commands and the tests --------------------------------------------------

// The history above what the view can show, and the cursor's line in backing.
uint32_t sessions_copy_hsize(const struct sessions_copy_mode *c);
uint32_t sessions_copy_cursor_line(const struct sessions_copy_mode *c);

// Copy mode's commands (window_copy_cmd_table's, kb ix-is-functions-commands-only-in-the-shell): a key, the
// mouse, a menu entry or a prompt's answer holds the one it calls, and calls it by sessions_copy_call, with no
// name looked up and no words read.
struct sessions_copy_command;
extern const struct sessions_copy_command sessions_copy_cmd_append_selection;
extern const struct sessions_copy_command sessions_copy_cmd_append_selection_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_back_to_indentation;
extern const struct sessions_copy_command sessions_copy_cmd_begin_selection;
extern const struct sessions_copy_command sessions_copy_cmd_bottom_line;
extern const struct sessions_copy_command sessions_copy_cmd_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_clear_selection;
extern const struct sessions_copy_command sessions_copy_cmd_copy_end_of_line;
extern const struct sessions_copy_command sessions_copy_cmd_copy_end_of_line_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_end_of_line;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_end_of_line_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_copy_line;
extern const struct sessions_copy_command sessions_copy_cmd_copy_line_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_line;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_line_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_no_clear;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe;
extern const struct sessions_copy_command sessions_copy_cmd_copy_pipe_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_copy_selection_no_clear;
extern const struct sessions_copy_command sessions_copy_cmd_copy_selection;
extern const struct sessions_copy_command sessions_copy_cmd_copy_selection_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_down;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_down_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_left;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_right;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_up;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_centre_vertical;
extern const struct sessions_copy_command sessions_copy_cmd_cursor_centre_horizontal;
extern const struct sessions_copy_command sessions_copy_cmd_end_of_line;
extern const struct sessions_copy_command sessions_copy_cmd_goto_line;
extern const struct sessions_copy_command sessions_copy_cmd_halfpage_down;
extern const struct sessions_copy_command sessions_copy_cmd_halfpage_down_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_halfpage_up;
extern const struct sessions_copy_command sessions_copy_cmd_history_bottom;
extern const struct sessions_copy_command sessions_copy_cmd_history_top;
extern const struct sessions_copy_command sessions_copy_cmd_jump_again;
extern const struct sessions_copy_command sessions_copy_cmd_jump_backward;
extern const struct sessions_copy_command sessions_copy_cmd_jump_forward;
extern const struct sessions_copy_command sessions_copy_cmd_jump_reverse;
extern const struct sessions_copy_command sessions_copy_cmd_jump_to_backward;
extern const struct sessions_copy_command sessions_copy_cmd_jump_to_forward;
extern const struct sessions_copy_command sessions_copy_cmd_jump_to_mark;
extern const struct sessions_copy_command sessions_copy_cmd_next_prompt;
extern const struct sessions_copy_command sessions_copy_cmd_previous_prompt;
extern const struct sessions_copy_command sessions_copy_cmd_middle_line;
extern const struct sessions_copy_command sessions_copy_cmd_next_matching_bracket;
extern const struct sessions_copy_command sessions_copy_cmd_next_paragraph;
extern const struct sessions_copy_command sessions_copy_cmd_next_space;
extern const struct sessions_copy_command sessions_copy_cmd_next_space_end;
extern const struct sessions_copy_command sessions_copy_cmd_next_word;
extern const struct sessions_copy_command sessions_copy_cmd_next_word_end;
extern const struct sessions_copy_command sessions_copy_cmd_other_end;
extern const struct sessions_copy_command sessions_copy_cmd_page_down;
extern const struct sessions_copy_command sessions_copy_cmd_page_down_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_page_up;
extern const struct sessions_copy_command sessions_copy_cmd_pipe_no_clear;
extern const struct sessions_copy_command sessions_copy_cmd_pipe;
extern const struct sessions_copy_command sessions_copy_cmd_pipe_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_previous_matching_bracket;
extern const struct sessions_copy_command sessions_copy_cmd_previous_paragraph;
extern const struct sessions_copy_command sessions_copy_cmd_previous_space;
extern const struct sessions_copy_command sessions_copy_cmd_previous_word;
extern const struct sessions_copy_command sessions_copy_cmd_rectangle_on;
extern const struct sessions_copy_command sessions_copy_cmd_rectangle_off;
extern const struct sessions_copy_command sessions_copy_cmd_rectangle_toggle;
extern const struct sessions_copy_command sessions_copy_cmd_refresh_from_pane;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_bottom;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_down;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_down_and_cancel;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_middle;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_to_mouse;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_top;
extern const struct sessions_copy_command sessions_copy_cmd_scroll_up;
extern const struct sessions_copy_command sessions_copy_cmd_search_again;
extern const struct sessions_copy_command sessions_copy_cmd_search_backward;
extern const struct sessions_copy_command sessions_copy_cmd_search_backward_text;
extern const struct sessions_copy_command sessions_copy_cmd_search_backward_incremental;
extern const struct sessions_copy_command sessions_copy_cmd_search_forward;
extern const struct sessions_copy_command sessions_copy_cmd_search_forward_text;
extern const struct sessions_copy_command sessions_copy_cmd_search_forward_incremental;
extern const struct sessions_copy_command sessions_copy_cmd_search_reverse;
extern const struct sessions_copy_command sessions_copy_cmd_select_line;
extern const struct sessions_copy_command sessions_copy_cmd_select_word;
extern const struct sessions_copy_command sessions_copy_cmd_selection_mode;
extern const struct sessions_copy_command sessions_copy_cmd_set_mark;
extern const struct sessions_copy_command sessions_copy_cmd_start_of_line;
extern const struct sessions_copy_command sessions_copy_cmd_stop_selection;
extern const struct sessions_copy_command sessions_copy_cmd_toggle_position;
extern const struct sessions_copy_command sessions_copy_cmd_top_line;
// Runs one: cmd's arguments are its own (none for nullptr), and its count, client, session and mouse. Arguments of
// the wrong number do nothing but what follows every command (window_copy_command).
enum sessions_copy_outcome sessions_copy_run_command(struct sessions_copy_mode *c, struct sessions_core *core,
                                                     const struct sessions_copy_command *command,
                                                     const struct sessions_mode_command *cmd);
// A key in copy mode (kb ix-is-functions-commands-only-in-the-shell): the command run in
// the pane's mode, drawn after, the mode left if it cancels. False when the pane is in neither.
bool sessions_copy_call(struct sessions_core *core, uint32_t pane, const struct sessions_copy_command *command,
                        const struct sessions_mode_command *cmd);
// After the pause, what is selected in the pane's copy mode is copied and the mode left
// (copy-pipe-and-cancel), as a double or triple click does once the selection has shown.
void sessions_copy_copy_after(struct sessions_core *core, uint32_t pane, uint64_t ms);

// Drawing (window_copy_write_line and its callers).
void sessions_copy_render(struct sessions_copy_mode *c, const struct sessions_core *core);
void sessions_copy_flush(struct sessions_copy_mode *c, struct sessions_core *core);
// The cells copy mode draws with (style_apply of its styles, with NOPALETTE).
struct sessions_copy_styles {
    struct vt_grid_cell position;
    struct vt_grid_cell matched;
    struct vt_grid_cell current;
    struct vt_grid_cell mark;
    struct vt_grid_cell selection;
};
void sessions_copy_styles_read(const struct sessions_core *core, uint32_t pane, struct sessions_copy_styles *out);
// The fields copy mode adds to a format (window_copy_formats), each given to add.
void sessions_copy_formats_each(const struct sessions_copy_mode *c, const struct sessions_core *core,
                                void (*add)(void *arg, str key, str value), void *arg);

// Moving (window-copy.c's cursor, page, paragraph, jump, word, prompt and scroll functions).
bool sessions_copy_scroll1(struct sessions_copy_mode *c, struct sessions_core *core, int32_t sl_mpos, uint32_t my,
                           bool scroll_exit);
void sessions_copy_pageup1(struct sessions_copy_mode *c, bool half_page);
bool sessions_copy_pagedown1(struct sessions_copy_mode *c, bool half_page, bool scroll_exit);
void sessions_copy_previous_paragraph(struct sessions_copy_mode *c);
void sessions_copy_next_paragraph(struct sessions_copy_mode *c);
void sessions_copy_scroll_to(struct sessions_copy_mode *c, uint32_t px, uint32_t py, bool no_redraw);
void sessions_copy_goto_line(struct sessions_copy_mode *c, str linestr);
void sessions_copy_update_cursor(struct sessions_copy_mode *c, uint32_t cx, uint32_t cy);
void sessions_copy_cursor_start_of_line(struct sessions_copy_mode *c);
void sessions_copy_cursor_back_to_indentation(struct sessions_copy_mode *c);
void sessions_copy_cursor_end_of_line(struct sessions_copy_mode *c);
void sessions_copy_other_end(struct sessions_copy_mode *c);
void sessions_copy_cursor_left(struct sessions_copy_mode *c);
void sessions_copy_cursor_right(struct sessions_copy_mode *c, bool all);
void sessions_copy_cursor_up(struct sessions_copy_mode *c, bool scroll_only);
void sessions_copy_cursor_down(struct sessions_copy_mode *c, bool scroll_only);
void sessions_copy_cursor_jump(struct sessions_copy_mode *c);
void sessions_copy_cursor_jump_back(struct sessions_copy_mode *c);
void sessions_copy_cursor_jump_to(struct sessions_copy_mode *c);
void sessions_copy_cursor_jump_to_back(struct sessions_copy_mode *c);
void sessions_copy_cursor_next_word(struct sessions_copy_mode *c, str separators);
void sessions_copy_next_word_end_pos(const struct sessions_copy_mode *c, str separators, uint32_t *px, uint32_t *py);
void sessions_copy_cursor_next_word_end(struct sessions_copy_mode *c, str separators, bool no_reset);
void sessions_copy_previous_word_pos(const struct sessions_copy_mode *c, str separators, uint32_t *px, uint32_t *py);
void sessions_copy_cursor_previous_word(struct sessions_copy_mode *c, str separators, bool already);
void sessions_copy_cursor_prompt(struct sessions_copy_mode *c, bool down, bool start_output);
void sessions_copy_scroll_up(struct sessions_copy_mode *c, uint32_t ny);
void sessions_copy_scroll_down(struct sessions_copy_mode *c, uint32_t ny);
void sessions_copy_rectangle_set(struct sessions_copy_mode *c, bool rectflag);
void sessions_copy_jump_to_mark(struct sessions_copy_mode *c);

// The selection (window-copy.c's selection functions).
void sessions_copy_start_selection(struct sessions_copy_mode *c);
bool sessions_copy_update_selection(struct sessions_copy_mode *c, bool may_redraw, bool no_reset);
bool sessions_copy_set_selection(struct sessions_copy_mode *c, bool may_redraw, bool no_reset);
void sessions_copy_clear_selection(struct sessions_copy_mode *c);
// The selected text, or with none the search match at the cursor, appended to out
// (window_copy_get_selection); false for none.
bool sessions_copy_get_selection(const struct sessions_copy_mode *c, struct buf *out);
void sessions_copy_copy_selection(const struct sessions_copy_mode *c, struct sessions_core *core, const str *prefix,
                                  bool set_paste, bool set_clip);
void sessions_copy_append_selection(const struct sessions_copy_mode *c, struct sessions_core *core);

// Searching (window-copy.c's search functions).
bool sessions_copy_search_up(struct sessions_copy_mode *c, bool regex);
bool sessions_copy_search_down(struct sessions_copy_mode *c, bool regex);
bool sessions_copy_search_marks(struct sessions_copy_mode *c, const struct vt_grid *ssp, bool regex,
                                bool visible_only);
void sessions_copy_clear_marks(struct sessions_copy_mode *c);
// The index in searchmark of a position of backing, if it is on the view.
bool sessions_copy_search_mark_at(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, size_t *at);
void sessions_copy_match_start_end(const struct sessions_copy_mode *c, size_t at, size_t *start, size_t *end);
// The text of the match at the cursor, or just before it, appended to out; false for none.
bool sessions_copy_match_at_cursor(const struct sessions_copy_mode *c, struct buf *out);
// The search string as cells, laid out as tmux writes it into a one-line screen; false if it is no
// cells wide. gd is from a; drop it with vt_grid_drop.
bool sessions_copy_search_grid(struct allocator *a, str s, struct vt_grid *gd);

// Shared between copy mode's files.
// A number option of the pane's tab (the global tab's for a pane that's gone).
int64_t sessions_copy_tab_number(const struct sessions_core *core, uint32_t pane, str name);
enum sessions_mode_keys sessions_copy_mode_keys(const struct sessions_core *core, uint32_t pane);
// word-separators, the session's when there is one, else the global value.
str sessions_copy_word_separators(const struct sessions_core *core, const uint32_t *session);
// The view's size.
uint32_t sessions_copy_sx(const struct sessions_copy_mode *c);
uint32_t sessions_copy_sy(const struct sessions_copy_mode *c);
// A line of backing's length (window_copy_find_length).
uint32_t sessions_copy_find_length(const struct sessions_copy_mode *c, uint32_t py);
// Whether a cell of backing is one of set's characters (window_copy_in_set).
bool sessions_copy_in_set(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, str set);
void sessions_copy_set_searchstr(struct sessions_copy_mode *c, str s);
// After a size change (window_copy_size_changed).
void sessions_copy_size_changed(struct sessions_copy_mode *c);
// backing taken again from the source pane (refresh-from-pane).
void sessions_copy_refresh_from(struct sessions_copy_mode *c, const struct sessions_core *core);
// Copy mode has started over pane: a native pane's app is asked for the lines it keeps.
void sessions_copy_ask_lines(struct sessions_core *core, uint32_t pane);
// The lines pane's app keeps came (sessions_native_ask_lines): copy mode over it shows from them, where it was
// among them, and then does the page up it was asked for before they came.
void sessions_copy_take_lines(struct sessions_core *core, uint32_t pane, const struct lang_lines *lines);
void sessions_copy_arm_drag_timer(struct sessions_copy_mode *c, struct sessions_core *core);
void sessions_copy_disarm_drag_timer(struct sessions_copy_mode *c, struct sessions_core *core);
// A drag started in this mode's own pane.
void sessions_copy_start_drag_here(struct sessions_copy_mode *c, struct sessions_core *core, const uint32_t *client,
                                   const struct sessions_mouse *m);
void sessions_copy_redraw_selection(struct sessions_copy_mode *c, uint32_t old_y);
// data kept as a paste buffer and given to the clipboard (window_copy_copy_buffer).
void sessions_copy_copy_buffer(const struct sessions_copy_mode *c, struct sessions_core *core, const str *prefix,
                               str data, bool set_paste, bool set_clip);
// Cells first to last of line py as text, appended to out (window_copy_stringify).
void sessions_copy_stringify(const struct vt_grid *gd, uint32_t py, uint32_t first, uint32_t last,
                             struct buf *out);

#endif
