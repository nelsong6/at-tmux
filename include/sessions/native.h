// Native panes (native.c, ORD-157 item 1): a world program that fills its pane with cells rather
// than writing terminal bytes. Its pane is made with -N (tab new, pane split, session new, and kept
// by a respawn or relaunch); its words name a world app, which the registry's app starter runs on
// a thread of the one process (ORD-565), in the pane, with no pseudo-console and no pid. Words that
// name no app are refused: a pane runs a world app, Claude Code or the world's shell, nothing else
// (kb c-world-strangers-enforced (1)).
//
// The app's World opens a channel of kind lang_channel_pane through the core's door, speaking
// ix/language's pane.proto: the channel is its pane's when the app's pane (the World's caller) is a
// native pane, and is answered with PaneStarted, else PaneRefused and ended. Its Draws are frames it
// publishes (the core draws the latest), and keys, clicks, pastes, sizes and the focus go to it on
// the channel, copied into the app's heap. (A program in a process of its own once dialled the
// world with pane.proto on LANG_MSG_PANE; that went with ORD-565's cleanup.)
//
// What it draws (roles.proto's Draw, written by typed.h as a resident's menu is), its title, mouse
// mode, clipboard and bell land on the pane as a program's escape codes would; the person's keys,
// clicks, pastes, the pane's size and focus go to it typed. Its app's end is the pane's end, as
// any pane's (remain-on-exit and all). A channel that closes leaves the pane as it was drawn, and
// the app may open another.
//
// Its pictures: ImageStore keeps one on the pane by the program's id (a second store of an id
// replaces its pixels), and a Draw's ImagePlace shows cells of it at the pane's cells as a kitty
// kept image (image_kitty.h): one placement an id, so placing it again moves it, and text written
// over it draws it again. ImageDrop forgets it and takes it off the screen; the program's end
// forgets them all and leaves what was placed until the screen is cleared.
#ifndef SESSIONS_NATIVE_H
#define SESSIONS_NATIVE_H

#include "base.h"
#include "language.h"
#include "platform.h"
#include "vt/image_sixel.h"
#include "vt/screen_write.h"

struct sessions_core;
struct sessions_mouse;
struct sessions_pane;

// A picture a native pane's program stored: its pixels, width by height of bpp bytes, rows top
// down, and the cells the whole of it fills.
struct sessions_native_image {
    uint32_t id;
    struct buf pixels;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t cols;
    uint32_t rows;
};

// A pane's stored pictures (pane.h's native_images), in no order; all zero is none.
struct sessions_native_images {
    struct sessions_native_image *items;
    size_t len;
    size_t cap;
};

// Keeps a stored picture (native_image.c, counter code: the pixels are the program's), replacing
// one with its id; false, with why, if it is in no format known, empty, past 4096 pixels square, its
// pixels aren't width by height, or it fills more cells than it has pixels.
bool sessions_native_image_store(struct allocator *a, struct sessions_native_images *s,
                                 const struct lang_image_store *store, str *why);
// Forgets a stored picture; nothing if there is none with id.
void sessions_native_image_drop(struct sessions_native_images *s, uint32_t id);
// Forgets them all.
void sessions_native_images_drop(struct allocator *a, struct sessions_native_images *s);

// The part of a stored picture a placement shows: its pixels (pw by ph, bpp bytes each) and their
// sixel at the picture's own cell size.
struct sessions_native_cut {
    struct buf pixels;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    struct vt_sixel_image sixel;
};
// Cuts the cells place shows (src_col, src_row, and cols by rows of them, 0 to the picture's edge)
// from the picture it names, into out, whose pixels are then the caller's to drop and its sixel to
// give away; false (out untouched) if there is no such picture or the cells are outside it.
bool sessions_native_image_cut(struct allocator *a, const struct sessions_native_images *s,
                               const struct lang_image_place *place, struct sessions_native_cut *out);

// typed.h's place for a native pane's Draw (input_pane.c), data its pane: shows the cells at the
// pane's cells, leaving the cursor where it was; a placement of a picture not stored, or at a cell
// outside the pane, is passed over.
void sessions_native_place(struct vt_screen_write *w, struct vt_write_target *h,
                           const struct lang_image_place *place, void *data);

// Takes the pane channels apps open (core.c, once).
void sessions_native_register(struct sessions_core *core);

// Starts a native pane's app (spawn.c's spawn_start, job.c's popup), typed: how names the app and
// its words (sessions_call_app_start's shape: the app, never a file or a command line) and its pane,
// on a thread in the pane, which has no pid (native_app). An app the registry's app starter knows
// no app by (or with no starter, as in a test's core) fails with *known false, err "<app> isn't a
// world app; run it from the shell"; one that won't start fails with the starter's error.
struct sessions_app_starting;
STATUS enum status sessions_native_start_app(struct sessions_core *core, const struct sessions_app_starting *how,
                                             bool *known, struct error *err);
// The same from a role spawn (spawn's role and args): kept only while ix/entry's taken_start still
// builds a platform_spawn for a moved app's pane; it goes once that passes the typed app. Words it
// knows as no app fail, err "<words> isn't a world app; run it from the shell".
STATUS enum status sessions_native_start(struct sessions_core *core, uint32_t pane, const struct platform_spawn *spawn,
                                         struct error *err);
// A native pane runs instance, an app in process its starter took over rather than started in it
// (a command the pane's held back app ran, carried by the move; kb c-world-shell-children-and-move):
// keys go to it, closing the pane ends it, and sessions_native_app_ended for it ends the pane.
// Its starter's sessions_native_start in the pane, once the command has ended, replaces it.
void sessions_native_hold(struct sessions_core *core, uint32_t pane, uint64_t instance);
// A native pane's program has ended, or is ended with its pane (kill: its app asked to end, or a
// process an older build started, carried by the move, its job ended): its channel, if it has one,
// is ended, and the pane no longer runs. Nothing for a
// pane that isn't native; p may be out of the core's map already (a pane being freed).
void sessions_native_stop(struct sessions_core *core, struct sessions_pane *p, bool kill);
// A native pane's app in the one process has ended, posted to the loop by its starter: the pane's
// program has ended with status, as a process's exit would say (remain-on-exit and all). Nothing
// when the pane has gone, or runs another instance now (a respawn's).
void sessions_native_app_ended(struct sessions_core *core, uint32_t pane, uint64_t instance,
                               struct platform_exit_status status);

// The person closes a native pane (Ctrl+W, the tab's or session's Close): its app is asked, and does what its quit key
// does; its end closes the pane (kb ctrl-w-asks-the-app-to-close). Nothing is ended by time. An app that hasn't got
// round to it within a second is said not to answer, and only then does asking again let the pane go without it.
// Until then asking again asks again: the app may have closed only a list it had up, or be showing its own ending.
// False for a pane with no app to ask, or one he closes without it: it is the caller's to end.
bool sessions_native_close(struct sessions_core *core, uint32_t pane);
// A second has passed since it was asked.
void sessions_native_close_late(struct sessions_core *core, uint32_t pane);

// Asks a native pane's app for the lines it keeps, which the pane hasn't: it is the one owner of its
// scrollback. They come to copy mode (sessions_copy_take_lines). False for a pane with none to ask.
bool sessions_native_ask_lines(struct sessions_core *core, uint32_t pane);

// The person's input to a native pane, sent typed (nothing while it has no channel): a key
// (input_pane.c's in place of its bytes), a click at (x, y) in the pane, a paste, its focus.
void sessions_native_key(struct sessions_core *core, uint32_t pane, platform_key_code key);
void sessions_native_mouse(struct sessions_core *core, uint32_t pane, const struct sessions_mouse *m, uint32_t x,
                           uint32_t y);
void sessions_native_paste(struct sessions_core *core, uint32_t pane, str text);
void sessions_native_focus(struct sessions_core *core, uint32_t pane, bool focused);
// The pane's new size, in cells and each cell's pixels.
void sessions_native_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy, uint32_t xpixel,
                            uint32_t ypixel);

#endif
