// The objects: sessions, tabs, panes, layout and sizes (session.c, window.c, layout.c,
// resize.c, sort.c), what tmux kept for them in globals, and what they need of the rest (alerts.c,
// job.c, spawn.c, the objects' seams).
//
// Chunk 4 ported the objects; chunk 5's functions here are stubs in src/unported.c until it lands.
#ifndef SESSIONS_OBJECTS_H
#define SESSIONS_OBJECTS_H

#include "base.h"

#include "sessions/ids.h"
#include "sessions/layout.h"
#include "sessions/map.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/resize.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/tab.h"
#include "sessions/utf8.h"

struct sessions_core;
struct sessions_item;
// The jobs (job.c's all_jobs), chunk 5's.
struct sessions_jobs;

// A session group (struct session_group): its sessions in the order they joined, the groups map's
// entry by name.
struct sessions_session_group {
    str name;
    struct buf owned;
    struct sessions_id_list members;
};

// Names made printable (needs' VIS_SAMPLE: utf8_stravis with VIS_OCTAL|VIS_CSTYLE|VIS_TAB|VIS_NL).
#define SESSIONS_OBJECTS_VIS (SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE | SESSIONS_VIS_TAB | SESSIONS_VIS_NL)

// How spawn makes a tab or pane (SPAWN_*), chunk 5's; the layout and tabs read two of them.
#define SESSIONS_SPAWN_KILL 0x1u
#define SESSIONS_SPAWN_DETACHED 0x2u
#define SESSIONS_SPAWN_RESPAWN 0x4u
#define SESSIONS_SPAWN_BEFORE 0x8u
#define SESSIONS_SPAWN_NONOTIFY 0x10u
#define SESSIONS_SPAWN_FULLSIZE 0x20u
#define SESSIONS_SPAWN_EMPTY 0x40u
#define SESSIONS_SPAWN_ZOOM 0x80u
#define SESSIONS_SPAWN_SHELLFALLBACK 0x100u

// Who else owns processes the world started (roles' started record): given pids, the pane a popup
// showing one is over, plus one (0 for none), if one is theirs.
typedef uint32_t sessions_process_owner(const struct sessions_core *core, const uint32_t *pids, size_t count);
// The piece numbering the environment's changes (requests): the last one's number.
typedef uint64_t sessions_environment_number_fn(const struct sessions_core *core);

// What tmux kept for the objects in globals (core->objects).
struct sessions_objects_state {
    struct allocator *a;
    // Session groups by name (struct sessions_session_group).
    struct sessions_map groups;
    uint32_t next_session_order;
    uint32_t next_active_point;
    // Tabs whose alerts are to be checked, in the order queued, and whether the check is.
    struct sessions_id_list alerts;
    bool alerts_fired;
    // nullptr until chunk 5 makes them.
    struct sessions_jobs *jobs;
    sessions_process_owner **process_owners;
    size_t nprocess_owners;
    size_t process_owners_cap;
    // nullptr for none.
    sessions_environment_number_fn *environment_number;
};

struct sessions_objects_state *sessions_objects_state_new(struct allocator *a);
void sessions_objects_state_drop(struct allocator *a, struct sessions_objects_state *st);
// environment_number: 0 with no piece numbering them.
uint64_t sessions_objects_environment_number(const struct sessions_core *core);

// Timers the objects own (SESSIONS_SOURCE_TIMER's timer_kind).
// A tab's monitor-silence timer (alerts_timer): n is the tab.
#define SESSIONS_TIMER_ALERTS_SILENCE 1
// The alerts check at the end of this turn (alerts_callback).
#define SESSIONS_TIMER_ALERTS_CHECK 2
// A tab's automatic name, once NAME_INTERVAL has passed (name_time_callback).
#define SESSIONS_TIMER_NAME 3
// A session's lock-after-time (session_lock_timer): n is the session.
#define SESSIONS_TIMER_SESSION_LOCK 4
// A pane whose respawn couldn't start closes as a real exit would (spawn_pane_died).
#define SESSIONS_TIMER_PANE_DIED 5
// A resident menu's input sent at the end of the turn (job_resident_flush): n is the job.
#define SESSIONS_TIMER_JOB_FLUSH 6

// Arms one of the objects' timers, after_ms from now; and cancels it.
void sessions_objects_arm(struct sessions_core *core, uint8_t kind, uint32_t n, uint64_t after_ms);
void sessions_objects_disarm(struct sessions_core *core, uint8_t kind, uint32_t n);
// One of the objects' timers fired; the server's loop calls this for the kinds above.
void sessions_objects_timer(struct sessions_core *core, uint8_t kind, uint32_t n);

// strtonum of the number after an id's sigil (`$3`, `@4`, `%5`); false for anything else.
bool sessions_parse_id(str s, char sigil, uint32_t *out);

// A pane's scrollbar style from pane-scrollbars-style (window_pane_style_from_options's part;
// chunk 5's needs, brought here with the panes).
void sessions_needs_pane_style_from_options(struct sessions_core *core, uint32_t pane);

// The objects' option reads at the place tmux read them (options_get_number on a pane's, tab's,
// session's or the global options; missing or wrong-typed is fatal there, as in C). session nullptr
// reads the global session options. Strings are views of the option's value.
int64_t sessions_opts_server_number(const struct sessions_core *core, str name);
str sessions_opts_server_string(const struct sessions_core *core, str name);
int64_t sessions_opts_session_number(const struct sessions_core *core, const uint32_t *session, str name);
str sessions_opts_session_string(const struct sessions_core *core, const uint32_t *session, str name);
int64_t sessions_opts_tab_number(const struct sessions_core *core, uint32_t tab, str name);
str sessions_opts_tab_string(const struct sessions_core *core, uint32_t tab, str name);
// The global tab options alone (global_w_options).
int64_t sessions_opts_global_tab_number(const struct sessions_core *core, str name);
int64_t sessions_opts_pane_number(const struct sessions_core *core, uint32_t pane, str name);
str sessions_opts_pane_string(const struct sessions_core *core, uint32_t pane, str name);
// A session's array option's string items in order (update-environment), as views into *out (*count
// of them, the array from core->a; nullptr for none).
void sessions_opts_session_array(const struct sessions_core *core, const uint32_t *session, str name, str **out,
                                 size_t *count);
// options_set_number on a tab's own options.
void sessions_opts_set_tab_number(struct sessions_core *core, uint32_t tab, str name, int64_t value);
// Whether an object's own options hold name (options_get_only).
bool sessions_opts_has_own(const struct sessions_core *core, struct sessions_place place, str name);

// --- Unported (chunk 5) -------------------------------------------------------------------------

// The objects' empty world until chunk 5: these answer as a world with no clients, no hooks and
// nothing to tell (see src/unported.c's empty-world section).

// The window bar's Claude state seen again (window_status_seen).
void sessions_needs_window_status_seen(struct sessions_core *core);
// The tab queued for its alerts (alerts_queue).
void sessions_alerts_queue(struct sessions_core *core, uint32_t tab, uint32_t flags);
// Control notifications and their hooks (notify.c).
void sessions_notify_session(struct sessions_core *core, const char *name, uint32_t session);
void sessions_notify_session_tab(struct sessions_core *core, const char *name, uint32_t session, uint32_t tab);
void sessions_notify_tab(struct sessions_core *core, const char *name, uint32_t tab);
void sessions_notify_pane(struct sessions_core *core, const char *name, uint32_t pane);

// These fault until chunk 5; no test of chunk 4 reaches them.

// Every session's silence timers set again (alerts_reset_all).
void sessions_alerts_reset_all(struct sessions_core *core);
// A tab's monitor-silence timer fired (alerts_timer), and the end-of-turn alerts check.
void sessions_alerts_silence_timer(struct sessions_core *core, uint32_t tab);
void sessions_alerts_callback(struct sessions_core *core);
// An environment and what it owns (environ_free).
void sessions_environment_free(struct allocator *a, struct sessions_environment *env);
// A job and its process (job_free); bytes to a job's input; whether it has output not yet read.
void sessions_job_free(struct sessions_core *core, uint32_t job);
void sessions_job_write(struct sessions_core *core, uint32_t job, str data);
bool sessions_job_output_pending(const struct sessions_core *core, uint32_t job);
// A resident menu's input sent (job_resident_flush).
void sessions_job_resident_flush(struct sessions_core *core, uint32_t job);
// A pane whose respawn couldn't start closes as a real exit would (spawn_pane_died).
void sessions_spawn_pane_died(struct sessions_core *core, uint32_t pane);
// remain-on-exit relaunch's respawn of a pane in a session's winlink (spawn's relaunch), for an
// item or none.
STATUS enum status sessions_spawn_relaunch(struct sessions_core *core, struct sessions_item *item, uint32_t session,
                                           uint32_t idx, uint32_t pane, struct error *err);
// keep-alive-window's replacement tab in an emptied session (spawn_window with its name): its
// index into *idx; failed if it couldn't start.
STATUS enum status sessions_spawn_keep_alive_window(struct sessions_core *core, uint32_t session, str name,
                                                    uint32_t *idx, struct error *err);
// A key for a pane's mode (the mode's key function, through the seams).
void sessions_needs_mode_key(struct sessions_core *core, uint32_t pane, uint32_t client,
                             const uint32_t *session, const uint32_t *winlink, platform_key_code key,
                             const struct sessions_mouse *mouse);
// A client's standard input read into an empty pane (split -I): whether it is being read.
STATUS enum status sessions_needs_pane_read_client_stdin(struct sessions_core *core, uint32_t pane,
                                                         struct sessions_item *item, bool *reading,
                                                         struct error *err);

#endif
