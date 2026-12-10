// Native panes (native.c, ORD-157 item 1): a world program that fills its pane with cells rather
// than writing terminal bytes. Its pane is made with -N (tab new, pane split, session new, and kept
// by a respawn or relaunch); its program is started as any pane's is, from the pane's words as a
// role call, but with no pseudo-console: its stdin, stdout and stderr are the null device, and the
// pane's pid is its process. It dials the world (IX) and speaks ix/language's pane.proto there, on
// imsg type LANG_MSG_PANE: PaneUp first, which sessions takes as its pane's when the caller is the
// pane's process (sessions_native_identify) and answers with PaneStarted, else PaneRefused (the
// program then draws with escape codes, as it would in any pane).
//
// What it draws (roles.proto's Draw, written by typed.h as a resident's menu is), its title, mouse
// mode, clipboard and bell land on the pane as a program's escape codes would; the person's keys,
// clicks, pastes, the pane's size and focus go to it typed. Its process's end is the pane's end, as
// any pane's (remain-on-exit and all). A connection that drops leaves the pane as it was drawn,
// and the program may dial again.
#ifndef SESSIONS_NATIVE_H
#define SESSIONS_NATIVE_H

#include "base.h"
#include "language.h"
#include "platform.h"

struct sessions_core;
struct sessions_mouse;
struct sessions_pane;

// Takes pane.proto's frames on the world's connections (core.c, once).
void sessions_native_register(struct sessions_core *core);

// Starts a native pane's program (spawn.c's spawn_start, in place of the pseudo-console): spawn's
// words with no terminal, its output nowhere. The pane's pid is set, and it runs.
STATUS enum status sessions_native_start(struct sessions_core *core, uint32_t pane, const struct platform_spawn *spawn,
                                         struct error *err);
// A native pane's program has ended, or is ended with its pane (kill: its job too): its connection,
// if it has one, is hung up once what was sent has gone, and the pane no longer runs. Nothing for a
// pane that isn't native; p may be out of the core's map already (a pane being freed).
void sessions_native_stop(struct sessions_core *core, struct sessions_pane *p, bool kill);

// The native pane whose program a connection's caller is, plus one, 0 for none: a running pane
// whose process is the caller (its pid). The one place a program is known as its pane's, so a
// start token (ORD-463) changes only this.
uint32_t sessions_native_identify(const struct sessions_core *core, const struct lang_caller_facts *caller);

// The person's input to a native pane, sent typed (nothing while it has no connection): a key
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
