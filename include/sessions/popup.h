// Popups (popup.c): a program run in a box over a client, its output drawn there and the client's
// keys sent to it. The program is a job of the core's: one on a terminal of its own; the world's
// shell, an app of the world's in a floating pane of the job's (pane.h, ORD-856), sent the keys
// typed and drawing cells; or a resident's menu (sessions_job_run_resident, for `popup open -S`,
// the palette and the picker), which is sent the keys typed and draws cells (resident.h). A popup
// can be dragged, resized, given a menu (right-click on its border), turned into a pane, and closes
// as its flags say.
//
// Each popup lives in core->ui->popups by number; the overlay on its client names it, so the job's
// answers reach it by number.
#ifndef SESSIONS_POPUP_H
#define SESSIONS_POPUP_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "vt/colour.h"
#include "vt/grid.h"
#include "sessions/input.h"
#include "sessions/menu.h"
#include "vt/screen.h"
#include "vt/screen_write.h"

struct sessions_core;
struct sessions_environment;

// The popup's flags (POPUP_*).
#define SESSIONS_POPUP_CLOSEEXIT 0x1u
#define SESSIONS_POPUP_CLOSEEXITZERO 0x2u
// One of the core's own (the editor): its menu has no paste and no pane.
#define SESSIONS_POPUP_INTERNAL 0x4u
#define SESSIONS_POPUP_CLOSEANYKEY 0x8u
// Closes when the program succeeds or is cancelled (130, Escape in fzt).
#define SESSIONS_POPUP_CLOSEEXITCANCEL 0x10u

// A popup's answer when it closes (popup_close_cb): its program's status, and for a resident's
// menu the pick it ended with (nullptr for none) and what it gave as its output (empty for any
// other program). Both are borrowed for the call. Called at most once; drop (nullptr for none)
// frees data either way.
typedef void sessions_popup_closed(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick,
                                   str output, void *data);
typedef void sessions_popup_closed_drop(struct allocator *a, void *data);
struct sessions_popup_callback {
    sessions_popup_closed *closed;
    sessions_popup_closed_drop *drop;
    void *data;
};

// How a popup looks and where it goes (popup_display's arguments but the program's). Every pointer
// borrowed, nullptr for none.
struct sessions_popup_spec {
    uint32_t flags;
    enum vt_box_lines lines;
    // The item that waits for it to close.
    const uint64_t *item;
    uint32_t px;
    uint32_t py;
    uint32_t sx;
    uint32_t sy;
    const str *title;
    // The session whose current tab's options it takes; the client's if nullptr.
    const uint32_t *session;
    const str *style;
    const str *border_style;
};

// The program a popup runs (popup_display's shellcmd, argv, env and cwd): a command line for the
// world's shell, or the program's words. Every pointer borrowed, nullptr for none.
struct sessions_popup_run {
    const str *shell;
    const str *argv;
    size_t argc;
    const struct sessions_environment *environment;
    const str *cwd;
};

enum sessions_popup_drag : uint8_t {
    SESSIONS_POPUP_DRAG_OFF,
    SESSIONS_POPUP_DRAG_MOVE,
    SESSIONS_POPUP_DRAG_SIZE,
};

// A popup (struct popup_data).
struct sessions_popup {
    struct allocator *a;
    uint64_t id;
    // The item that waits for it to close (has_item).
    uint64_t item;
    // The program's parser (pd->ictx).
    struct vt_input_parser *ictx;
    struct sessions_popup_callback cb;
    struct buf title;
    struct buf style;
    struct buf border_style;
    struct vt_colour_palette palette;
    // The program's screen.
    struct vt_screen screen;
    // Its menu, while open (has_md).
    struct sessions_menu_data md;
    uint32_t client;
    uint32_t flags;
    // Its program, a job of the core's (has_job).
    uint32_t job;
    int32_t status;
    // Where and how big it is, and where and how big it was asked to be.
    uint32_t px;
    uint32_t py;
    uint32_t sx;
    uint32_t sy;
    uint32_t ppx;
    uint32_t ppy;
    uint32_t psx;
    uint32_t psy;
    uint32_t dx;
    uint32_t dy;
    uint32_t lx;
    uint32_t ly;
    uint32_t lb;
    struct vt_grid_cell border_cell;
    struct vt_grid_cell defaults;
    bool has_item;
    bool has_title;
    bool has_style;
    bool has_border_style;
    enum vt_box_lines border_lines;
    bool has_job;
    bool has_md;
    bool close;
    enum sessions_popup_drag dragging;
    // Its program is a resident's menu: what it was given while a paste goes on, and what its end
    // gave (its output, and its pick or nullptr).
    bool resident;
    bool pasting;
    struct buf paste;
    struct buf output;
    struct lang_picker_answer *pick;
};

// Whether a client shows a popup (popup_present).
bool sessions_popup_present(const struct sessions_core *core, uint32_t client);
// The client's popup's number, false if it shows none.
bool sessions_popup_of_client(const struct sessions_core *core, uint32_t client, uint64_t *id);
// Takes the item waiting for a client's popup to close, so closing it doesn't continue that item
// (popup_take_item); false for none.
bool sessions_popup_take_item(struct sessions_core *core, uint32_t client, uint64_t *item);
// Changes the client's popup: its title, styles, lines and flags (popup_modify), each nullptr (or
// lines VT_BOX_LINES_DEFAULT) to leave it. False if the client shows no popup.
bool sessions_popup_modify(struct sessions_core *core, uint32_t client, const str *title, const str *style,
                           const str *border_style, enum vt_box_lines lines, const uint32_t *flags);

// Runs a program in a popup on a client (popup_display): its number into *id, or false if it
// doesn't fit or the program can't start. stdio (nullptr for the terminal) pipes its standard
// input and output instead (the palette's rows and pick). cb is taken either way (nullptr for
// none).
bool sessions_popup_display(struct sessions_core *core, uint32_t client, const struct sessions_popup_spec *spec,
                            const struct sessions_popup_run *run, const struct platform_pty_stdio *stdio,
                            const struct sessions_popup_callback *cb, uint64_t *id);
// A popup whose program, argv[0], stays running and draws its menus (popup_display_resident,
// FZTA-25): the menu is argv[1..], run by the copy already running, in cwd (nullptr for none), with
// rows (copied) as its rows. The spec's title and styles are not used. cb is taken.
bool sessions_popup_display_resident(struct sessions_core *core, uint32_t client,
                                     const struct sessions_popup_spec *spec, const str *argv, size_t argc,
                                     const str *cwd, const struct lang_row *rows, size_t row_count,
                                     const struct sessions_popup_callback *cb, uint64_t *id);

// What a popup's program wrote: parsed into its screen (popup_job_update_cb).
void sessions_popup_program_output(struct sessions_core *core, uint64_t popup, str bytes);
// The status a program's wait status gives (WEXITSTATUS, WTERMSIG, else 0).
int32_t sessions_popup_exit_status(int32_t wait_status);
// A popup's program has ended with status (an exit code, or the signal that ended it)
// (popup_job_complete_cb): the popup closes if its flags say so.
void sessions_popup_program_ended(struct sessions_core *core, uint64_t popup, int32_t status);

// What the editor saved (has false if it failed, or saved nothing), and its data's free.
typedef void sessions_popup_edited(struct sessions_core *core, bool has, str saved, void *data);
// Edits text in a popup running the editor option (popup_editor) in the world's shell: done gets
// what was saved. False if there is no editor, the file can't be made or the popup can't open;
// data is dropped with drop (nullptr for none) either way.
bool sessions_popup_editor(struct sessions_core *core, uint32_t client, str text, sessions_popup_edited *done,
                           void *data, sessions_popup_closed_drop *drop);

// Every popup freed without answers (the server's end).
void sessions_popups_free_all(struct sessions_core *core);

#endif
