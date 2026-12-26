// A pane (struct window_pane, window.c): its program, terminal, screens, modes and options.
#ifndef SESSIONS_PANE_H
#define SESSIONS_PANE_H

#include "base.h"
#include "language.h"
#include "platform/keys.h"
#include "platform/pty.h"
#include "platform/reactor.h"

#include "vt/colour.h"
#include "vt/grid.h"
#include "vt/image_kitty.h"
#include "sessions/did.h"
#include "sessions/keys.h"
#include "sessions/layout.h"
#include "sessions/native.h"
#include "sessions/options.h"
#include "vt/screen.h"
#include "sessions/style.h"
#include "vt/input.h"

struct sessions_core;
struct sessions_sink;
struct sessions_mode;
struct sessions_environment;

// A pane's flags (PANE_*).
#define SESSIONS_PANE_REDRAW 0x1u
#define SESSIONS_PANE_FOCUSED 0x4u
// On its tab's last-pane stack.
#define SESSIONS_PANE_VISITED 0x8u
#define SESSIONS_PANE_CLOSING 0x10u
#define SESSIONS_PANE_INPUTOFF 0x40u
#define SESSIONS_PANE_CHANGED 0x80u
#define SESSIONS_PANE_EXITED 0x100u
#define SESSIONS_PANE_STATUSREADY 0x200u
#define SESSIONS_PANE_STATUSDRAWN 0x400u
#define SESSIONS_PANE_EMPTY 0x800u
#define SESSIONS_PANE_STYLECHANGED 0x1000u
#define SESSIONS_PANE_THEMECHANGED 0x2000u
#define SESSIONS_PANE_UNSEENCHANGES 0x4000u
#define SESSIONS_PANE_REDRAWSCROLLBAR 0x8000u
// This run has put something on its screen.
#define SESSIONS_PANE_DREW 0x10000u

// remain-on-exit's relaunch, and the exit code that asks for one at once (EX_TEMPFAIL).
#define SESSIONS_REMAIN_ON_EXIT_RELAUNCH 3
#define SESSIONS_REMAIN_ON_EXIT_AGAIN 75

// A resize waiting to reach the program (struct window_pane_resize).
struct sessions_pane_resize {
    uint32_t sx;
    uint32_t sy;
    uint32_t osx;
    uint32_t osy;
};

// The tab of a pane in none (a popup's floating pane).
#define SESSIONS_PANE_NO_TAB UINT32_MAX

struct sessions_pane {
    // Its fields run from the widest to the narrowest, so the struct packs; a has_ flag, with the
    // flags at the end, says its field holds something.
    struct allocator *a;
    struct sessions_options options;
    sessions_cell_id layout_cell;
    sessions_cell_id saved_layout_cell;

    // The app it runs, typed (kb ix-names-concepts-not-words): the app's name, then its own words, as
    // sessions_call_app_start's; none for the world's shell. Never ix.exe's path, never a command line
    // (a line a person gave is the shell's: shell -c <line>, or one word naming no app).
    struct buf *words;
    size_t nwords;
    size_t words_cap;
    // Or the app's run, typed (an AppRun), in place of words: the app of the table that takes its case runs it,
    // handed its values, and it has no name and no words. Its own, from a; nullptr for none.
    struct lang_app_run *run;
    struct buf shell;
    struct buf cwd;
    // What -e gave its program, or nullptr; the move's respawn gives it to the next copy.
    struct sessions_environment *start_environment;
    // session-set.c's command for it.
    struct buf session_set_command;

    // Its terminal's name ("conpty" on Windows, the pty's path on Unix).
    struct buf tty;
    int64_t dead_time;

    // Its terminal while its program's output can be read (tmux's fd != -1), or nullptr.
    struct platform_pty *pty;
    // A native pane (spawn -N, native.h): its program is a world app that draws cells on its
    // channel and has no terminal; kept for a respawn or relaunch. native_running stands for pty
    // while its app runs.
    bool native;
    bool native_running;
    // Its app's channel (lang_channel_pane): the core's outlet to it, and the channel's World and
    // id, or nullptr.
    struct lang_outlet *native_outlet;
    uint64_t native_world;
    uint32_t native_channel;
    // Of the mouse's buttons its app takes only the left one, without Ctrl. It says so on each channel, so no move carries it.
    bool native_left_only;
    // What was typed and pasted while its app runs with no channel yet (starting, or between two), sent once it
    // opens one; and all it is to be told while a move holds the apps (held.h), sent once they run again.
    struct lang_to_pane **typed_ahead;
    size_t ntyped_ahead;
    size_t typed_ahead_cap;
    // Its program is an app on a thread of the one process (the registry's app starter), with no
    // pid: its instance, while native_running.
    bool native_app;
    uint64_t native_instance;
    // How many times an app has started in it (a respawn's, a relaunch's), and whether the person has typed or
    // pasted to it: what tells a new server's fresh shell, which has no process to look at, from one in use
    // (session_set.c's set_fresh_session).
    uint32_t native_starts;
    bool typed;
    // The person has asked its app to close (sessions_native_close): how often the app had rested by then, whether
    // it hasn't been seen to rest since (asked), whether that was said to him (late), and whether he has typed to it
    // since he asked (used). wanted stays: an app that ends well goes, whatever remain-on-exit says.
    bool close_asked, close_late, close_wanted, close_used;
    size_t close_rests;
    // By what it was asked to close (did.h).
    struct sessions_by close_by;
    // The app that has the channel when it isn't the pane's own (one typed in its shell), and since when: the pane's
    // program by name once that has lasted (sessions_pane_front), so one open for a moment doesn't name the tab.
    struct buf front;
    uint64_t front_at;
    // Its program has set a title, and the pane's own is on the title stack.
    bool native_title_set;
    // The pictures its program stored, until it ends.
    struct sessions_native_images native_images;
    // A floating pane (ORD-856): a popup's app runs in it, in no tab (its tab SESSIONS_PANE_NO_TAB)
    // and no layout, and what it draws goes to the popup (its job's draw); floating_job is that job.
    // Its title and bell are no tab's, so they are passed over. The popup made into a pane puts it
    // in a layout, and it floats no more.
    bool floating;
    uint32_t floating_job;
    struct sessions_pane_resize *resize_queue;
    size_t nresize_queue;
    size_t resize_queue_cap;
    // The parser of what its program writes (ictx); nullptr after a respawn freed it.
    struct vt_input_parser *input;
    // A kitty graphics transmission still arriving in chunks (wp->kitty_data, kitty_keys).
    struct vt_kitty_state kitty;

    struct vt_screen base;
    // What a respawned pane showed before, drawn until its new program first changes the screen
    // (TMUX-193), or nullptr.
    struct vt_screen *held;
    struct vt_screen status_screen;
    size_t status_size;
    // Its modes, the current one first.
    struct sessions_mode **modes;
    size_t nmodes;
    size_t modes_cap;

    struct buf searchstr;
    // Its colours (colour_palette).
    struct vt_colour_palette palette;

    uint32_t id;
    uint32_t tab;
    // Higher is more recently active.
    uint32_t active_point;
    uint32_t sx;
    uint32_t sy;
    uint32_t xoff;
    uint32_t yoff;
    uint32_t flags;
    uint32_t sb_slider_y;
    uint32_t sb_slider_h;
    // Its program's process; none when it has none (an empty pane, a failed respawn).
    uint32_t pid;
    // The row of this pane its program asked the terminal's spare pixels to go above (at-protocol
    // spare-space, ATT-37), UINT32_MAX for none.
    uint32_t at_spare_row;
    // How its program ended, once it has (valid with PANE_STATUSREADY).
    struct platform_exit_status status;
    struct vt_grid_cell cached_cell;
    struct vt_grid_cell cached_active_cell;
    struct vt_grid_cell border_cell;
    // pane-scrollbars-style as read (its width and padding).
    struct sessions_style scrollbar_style;
    enum vt_theme last_theme;

    bool has_shell;
    bool has_cwd;
    bool has_session_set_command;
    bool has_pid;
    bool has_dead_time;
    bool has_searchstr;
    bool has_border_cell;
};

// What window_pane_create's struct holds before anything reads its options: in no map yet.
struct sessions_pane *sessions_pane_new(struct sessions_core *core, uint32_t id, uint32_t tab, uint32_t sx,
                                        uint32_t sy, uint32_t hlimit);
// Frees a pane the core's map held, and what it owns.
void sessions_pane_free(struct sessions_core *core, struct sessions_pane *p);

// tmux's `wp->fd != -1`: it has a terminal whose output is read.
bool sessions_pane_has_terminal(const struct sessions_pane *p);
// The screen it shows when no mode is over it: what a respawn held, else its own.
const struct vt_screen *sessions_pane_shown_screen(const struct sessions_pane *p);
// Its options, the tab it is in, its flags, palette and screen, and whether a mode is over it.
struct sessions_options *sessions_pane_options(struct sessions_pane *p);
uint32_t sessions_pane_tab_id(const struct sessions_pane *p);
void sessions_pane_add_flags(struct sessions_pane *p, uint32_t flags);
bool sessions_pane_has_modes(const struct sessions_pane *p);
struct vt_colour_palette *sessions_pane_palette(struct sessions_pane *p);
// Its palette rebuilt from its pane-colours (colour_palette_init and colour_palette_from_option), as
// when it is made or moves to another tab.
void sessions_pane_palette_init(struct sessions_core *core, uint32_t pane);
struct vt_screen *sessions_pane_base(struct sessions_pane *p);

// A pane with no program, its options under its tab's, titled with the host's name.
uint32_t sessions_pane_create(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, uint32_t hlimit);
// Told as PaneGone, its modes, terminal, parser and screens freed, and out of the world.
void sessions_pane_destroy(struct sessions_core *core, uint32_t pane);
// Its program has gone.
bool sessions_pane_destroy_ready(const struct sessions_core *core, uint32_t pane);
// Writes to its program.
void sessions_pane_write(struct sessions_core *core, uint32_t pane, str bytes);
// What its program wrote, or its end when data is nullptr (window_pane_read_callback,
// window_pane_error_callback).
void sessions_pane_output(struct sessions_core *core, uint32_t pane, const str *data);
// The program's terminal takes the size.
void sessions_pane_send_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy);
// A new size for its screen (and its mode's), the program told later from the resize queue.
void sessions_pane_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy);
// Keep drawing what it shows while its program is replaced (TMUX-193); its own screen again.
void sessions_pane_hold(struct sessions_core *core, uint32_t pane);
void sessions_pane_release(struct sessions_core *core, uint32_t pane);
// Once its program has put something on its screen, the run has drawn and a held pane is released.
void sessions_pane_release_drawn(struct sessions_core *core, uint32_t pane);
// A mode over the pane (or brought to the front if it has one of that kind; the new one is then
// freed). False if it is already the current one (and mode is freed).
bool sessions_pane_set_mode(struct sessions_core *core, uint32_t pane, struct sessions_mode *mode);
// The current mode ends; the next (if any) shows at the pane's size. And every mode.
void sessions_pane_reset_mode(struct sessions_core *core, uint32_t pane);
void sessions_pane_reset_mode_all(struct sessions_core *core, uint32_t pane);
// Pasted text to its program, and to the panes it is synchronized with.
void sessions_pane_paste(struct sessions_core *core, uint32_t pane, platform_key_code key, str buf);
// A key (or mouse event) for the pane; failed when not sent. client, session and winlink are
// nullptr for none.
STATUS enum status sessions_pane_key(struct sessions_core *core, uint32_t pane, const uint32_t *client,
                                     const uint32_t *session, const uint32_t *winlink, platform_key_code key,
                                     const struct sessions_mouse *mouse);
// Not hidden by its tab being zoomed to another.
bool sessions_pane_visible(const struct sessions_core *core, uint32_t pane);
bool sessions_pane_exited(const struct sessions_core *core, uint32_t pane);
// A dead pane with remain-on-exit relaunch showing its relaunch line.
bool sessions_pane_relaunches(const struct sessions_core *core, uint32_t pane);
// Its ended program exited 75 with remain-on-exit relaunch.
bool sessions_pane_asks_relaunch(const struct sessions_core *core, uint32_t pane);
// The first visible line (1-based) holding term (a glob, or a PCRE2 regex), 0 for none.
uint32_t sessions_pane_search(const struct sessions_core *core, uint32_t pane, str term, bool regex, bool ignore);
// Its place and size with its scrollbar (if shown), without its borders.
void sessions_pane_full_size_offset(const struct sessions_core *core, uint32_t pane, uint32_t *xoff, uint32_t *yoff,
                                    uint32_t *sx, uint32_t *sy);
// cursor-style and cursor-colour from its options.
void sessions_pane_default_cursor(struct sessions_core *core, uint32_t pane);

enum sessions_pane_mode : uint8_t {
    SESSIONS_PANE_MODE_NONE,
    SESSIONS_PANE_MODE_COPY,
};
// Copy mode or none.
enum sessions_pane_mode sessions_pane_mode(const struct sessions_core *core, uint32_t pane);
// Never on the alternate screen; always, or while in a mode.
bool sessions_pane_show_scrollbar(const struct sessions_core *core, uint32_t pane, int64_t sb_option);
// Its style's, else an attached client's.
int32_t sessions_pane_get_bg(const struct sessions_core *core, uint32_t pane);
int32_t sessions_pane_get_bg_client(const struct sessions_core *core, uint32_t pane);
int32_t sessions_pane_get_fg(const struct sessions_core *core, uint32_t pane);
// From its background if that isn't the default, else the clients' if they agree; pane nullptr is
// none.
enum vt_theme sessions_pane_get_theme(const struct sessions_core *core, const uint32_t *pane);
// A program that asked (mode 2031) is told a new theme.
void sessions_pane_send_theme_update(struct sessions_core *core, const uint32_t *pane);
// Focus in or out told to a program that asked (and as hooks), once it changes.
void sessions_pane_update_focus(struct sessions_core *core, uint32_t pane);
// Output taken from its console by a move, read as though it had arrived.
void sessions_pane_upgrade_feed(struct sessions_core *core, uint32_t pane, str bytes);
// Kept across a move.
void sessions_pane_next_ids(const struct sessions_core *core, uint32_t *tab, uint32_t *pane);
void sessions_pane_set_next_ids(struct sessions_core *core, uint32_t tab, uint32_t pane);
// A client's standard input read into an empty pane (split -I): *reading true when it is read (the
// item waits), false when there is nothing to read.
STATUS enum status sessions_pane_start_input(struct sessions_core *core, uint32_t pane, struct sessions_sink *sink,
                                             bool *reading, struct error *err);

// --- What a key calls, and the command for it too (kb ix-is-functions-commands-only-in-the-shell)

// The pane becomes active, for client (nullptr for none) when it keeps its own (pane select's work).
void sessions_pane_select(struct sessions_core *core, const uint32_t *client, uint32_t pane);
// A border dragged with the mouse resizes the panes beside it, for as long as the drag lasts (pane
// resize -M).
struct sessions_mouse;
void sessions_pane_resize_by_mouse(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m);
// The mouse event a key carries, to the pane under the mouse, as its program asked for the mouse (pane
// send-keys -M's work); client is who clicked (nullptr for none). False when the mouse is over no pane.
bool sessions_pane_pass_mouse(struct sessions_core *core, const uint32_t *client, platform_key_code key,
                              const struct sessions_mouse *mouse);
// A key for the pane, count times, as typed (pane send-keys' work for one key): in a mode, the mode's table's
// binding for it runs. client is who presses it (nullptr for none).
void sessions_pane_press(struct sessions_core *core, const uint32_t *client, uint32_t pane, platform_key_code key,
                         uint32_t count);
// How copy mode is entered (pane copy-mode's flags): the mouse a drag starts from or a scrollbar is dragged with,
// and what it does past entering.
struct sessions_pane_copy_how {
    uint32_t source;  // the pane whose screen it shows: pane itself, mostly
    bool cancel;      // every mode the pane has is left instead
    bool mouse_drag;  // a selection starts at the mouse (the drag's pane, when it is the client's session's)
    bool exit_at_bottom;
    bool hide_position;
    bool page_up;
    bool page_down;
    bool scroll_to_mouse; // to where the scrollbar's slider is dragged
    const struct sessions_mouse *mouse;
};
// Copy mode entered in the pane as how says (pane copy-mode's work), for client (nullptr for none).
void sessions_pane_copy_mode(struct sessions_core *core, const uint32_t *client, uint32_t pane,
                             const struct sessions_pane_copy_how *how);

// --- What a menu pick calls, and the command for it too

// The marked pane becomes this one, or none when it was this one (pane select -m's work).
void sessions_pane_mark(struct sessions_core *core, uint32_t pane);
// Which pane a pane trades places with (pane swap's work).
enum sessions_pane_swap_with {
    SESSIONS_PANE_SWAP_UP,
    SESSIONS_PANE_SWAP_DOWN,
    SESSIONS_PANE_SWAP_MARKED,
    // The active pane of its tab (the mouse's Ctrl+click: pane swap -s @).
    SESSIONS_PANE_SWAP_ACTIVE,
};
void sessions_pane_swap_near(struct sessions_core *core, uint32_t pane, enum sessions_pane_swap_with with);
// A new pane beside it, right or below, running the default program (pane split's work); client is who asks
// (nullptr for none). Failed with why.
STATUS enum status sessions_pane_split(struct sessions_core *core, const uint32_t *client, uint32_t pane, bool right,
                                      struct error *err);
// A pane split off another, running a program of its own (pane split's work with a program): below pane, or right of
// it; program nullptr runs the default, natively or on a terminal, with the shell in its place when it can't start if
// keep_shell_on_failure. The new pane into *made (nullptr: not wanted); failed with why.
struct sessions_pane_split_how {
    const uint32_t *client;
    uint32_t pane;
    bool right;
    const struct lang_program *program;
    // Or its app's run, typed, in place of program's words (program's folder and environment still its); nullptr: none.
    const struct lang_app_run *run;
    bool native;
    bool keep_shell_on_failure;
    // cells wide (or high) when has_size, else half; detached: the pane split stays the active one.
    bool has_size;
    uint32_t cells;
    bool detached;
};
STATUS enum status sessions_pane_split_with(struct sessions_core *core, const struct sessions_pane_split_how *how,
                                           uint32_t *made, struct error *err);
// Its tab zoomed to it, or unzoomed when it is (pane resize -Z's work).
void sessions_pane_zoom_toggle(struct sessions_core *core, uint32_t pane);
// Copy mode over the pane, showing source's text (the pane itself, mostly) (pane copy-mode's work): whether it was
// set.
bool sessions_pane_copy_mode_enter(struct sessions_core *core, uint32_t pane, uint32_t source, bool exit_at_bottom,
                                   bool hide_position);
// Text typed into the pane, as it is (pane send-keys -l's work), for client (nullptr for none).
void sessions_pane_type(struct sessions_core *core, const uint32_t *client, uint32_t pane, str text);
// Its program ended and started again (pane respawn -k's work): program nullptr runs its own words again, else
// those, natively or on a terminal. Failed with why.
STATUS enum status sessions_pane_respawn(struct sessions_core *core, const uint32_t *client, uint32_t pane,
                                         const struct lang_program *program, bool native, struct error *err);
// The same as a shell's exec asks it: program natively, with the shell's umask (nullptr: it has set none).
STATUS enum status sessions_pane_exec(struct sessions_core *core, uint32_t pane, const struct lang_program *program,
                                      const uint32_t *umask, struct error *err);
// Its program ended and run started there typed (an AppRun: its app found by run's case), natively, in its own
// folder; it holds run from then on. Failed with why.
STATUS enum status sessions_pane_respawn_run(struct sessions_core *core, uint32_t pane, const struct lang_app_run *run,
                                             struct error *err);
// The app a pane runs, as a person or a log reads it, appended to out: its words' first (its app's name), a typed
// run's case (FeedView), else its shell.
void sessions_pane_program(const struct sessions_pane *p, struct buf *out);
// The same as a person reads it, a tab's name: a typed run's is its app's own name ("shell" for a ShellResume).
void sessions_pane_app(const struct sessions_core *core, const struct sessions_pane *p, struct buf *out);
// The app that took the pane from its own, "" for none; *wait is how long until it counts, in milliseconds, 0 once it does.
str sessions_pane_front(const struct sessions_pane *p, uint64_t *wait);
// Its typed run replaced by a copy of run (nullptr: none); a run given drops its words, which it holds in place of.
void sessions_pane_set_run(struct sessions_pane *p, const struct lang_app_run *run);

#endif
