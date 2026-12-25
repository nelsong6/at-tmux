// The one state: what tmux keeps in globals (sessions, windows, window_panes, clients,
// global_options, key_tables, paste buffers, global_environ, the runs that wait, ...), as one
// struct the loop owns. A function that needs state takes the core.
//
// Each area keeps its state behind a pointer to its own type, so this header needs only their
// names; an area not yet ported leaves its pointer nullptr.
#ifndef SESSIONS_CORE_H
#define SESSIONS_CORE_H

#include "base.h"

#include "sessions/did.h"
#include "sessions/events.h"
#include "sessions/ids.h"
#include "vt/map.h"
#include "platform/reactor.h"

struct sessions_session;
struct sessions_tab;
struct sessions_pane;
struct sessions_client;
struct sessions_options;
struct sessions_environment;
struct sessions_key_tables;
struct sessions_paste_buffers;
struct sessions_hooks;
struct sessions_runs;
struct sessions_registry;
struct sessions_server_state;
struct sessions_objects_state;
struct sessions_restore_state;
struct sessions_commands_state;
struct sessions_ui_state;
struct sessions_pieces;
struct sessions_door_state;

// The objects' maps' entries, by number.
struct sessions_core_session_entry {
    uint32_t id;
    struct sessions_session *session;
};
struct sessions_core_tab_entry {
    uint32_t id;
    struct sessions_tab *tab;
};
struct sessions_core_pane_entry {
    uint32_t id;
    struct sessions_pane *pane;
};
struct sessions_core_client_entry {
    uint32_t id;
    struct sessions_client *client;
};

struct sessions_core {
    struct allocator *a;
    struct vt_map sessions;
    struct vt_map tabs;
    struct vt_map panes;
    struct vt_map clients;
    struct sessions_next_ids next;

    // Server (-s), session (-g) and tab/pane (-gw) global options; objects hold their own.
    struct sessions_options *global_options;
    struct sessions_options *global_session_options;
    struct sessions_options *global_tab_options;
    struct sessions_environment *environment;
    struct sessions_key_tables *bindings;
    struct sessions_paste_buffers *buffers;
    struct sessions_hooks *hooks;
    struct sessions_runs *runs;
    struct sessions_registry *registry;
    struct platform_reactor *reactor;
    // server.c, server-client.c, cfg.c and file.c's globals: the exit flag, the marked pane, the
    // numbered and timed message log, config causes, file streams, the ACL.
    struct sessions_server_state *server;
    // session.c, window.c, alerts.c, job.c and paste.c's globals: session groups, the next session
    // order, the alerts queue, jobs, the marked pane, paste counters.
    struct sessions_objects_state *objects;
    // handover.c's and session-set.c's process globals.
    struct sessions_restore_state *restore;
    // The commands' own globals: tab new -W's waits, wait-for's channels, config load's
    // client-less depth, sound play's player job.
    struct sessions_commands_state *commands;
    // status.c's globals: the prompt history every client shares, the sessions row's pending
    // relayout.
    struct sessions_ui_state *ui;
    // Each piece's own world-wide state, by type (pieces.h).
    struct sessions_pieces *pieces;
    // The door the apps' Worlds in process post through (door.h), or nullptr until asked for.
    struct sessions_door_state *door;
    // By what the core acts now, and how many such calls there have been (did.h).
    struct sessions_by by;
    uint64_t acts;
    // The folder ix's shell is in, while a function typed there is called (calls.h); empty: none is. Borrowed.
    str typed_in;
    // The startup config is being read (sessions_cfg_start).
    bool config_reading;
    // When the core was made, in nanoseconds since the epoch.
    int64_t start_time;
};

// An empty world, from a: no sessions, the global options empty (sessions_options_fill_globals
// fills them), no bindings until the built-ins are added, and a reactor of its own.
struct sessions_core *sessions_core_new(struct allocator *a);
// Frees the core and everything it holds.
void sessions_core_drop(struct sessions_core *core);

// An object by number, or nullptr.
struct sessions_session *sessions_core_session(const struct sessions_core *core, uint32_t id);
struct sessions_tab *sessions_core_tab(const struct sessions_core *core, uint32_t id);
struct sessions_pane *sessions_core_pane(const struct sessions_core *core, uint32_t id);
struct sessions_client *sessions_core_client(const struct sessions_core *core, uint32_t id);

// Raises an event to every listener, in registration order. What a listener does may raise another: that one is told to
// all of them there and then, in the middle of this one. (Until 25 December 2026 nobody heard it: a hand-over that ended in
// a loop pass's end was taken for a kill.)
void sessions_core_raise(struct sessions_core *core, const struct sessions_event *event);

#endif
