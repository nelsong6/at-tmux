// A session (struct session, session.c): its tabs by index (winlinks), the current one and the
// stack of last ones, options, environment, group. Winlinks (window.c's winlink_*) are kept in the
// session's map by index and named by (session, index); a tab lists the winlinks showing it.
#ifndef SESSIONS_SESSION_H
#define SESSIONS_SESSION_H

#include "base.h"
#include "language.h"

#include "sessions/ids.h"
#include "vt/map.h"
#include "sessions/options.h"
#include "sessions/sort.h"

struct sessions_core;
struct sessions_environment;

// A winlink's flags (WINLINK_*).
#define SESSIONS_WINLINK_BELL 0x1u
#define SESSIONS_WINLINK_ACTIVITY 0x2u
#define SESSIONS_WINLINK_SILENCE 0x4u
#define SESSIONS_WINLINK_ALERTFLAGS (SESSIONS_WINLINK_BELL | SESSIONS_WINLINK_ACTIVITY | SESSIONS_WINLINK_SILENCE)
// It is on its session's last-tab stack.
#define SESSIONS_WINLINK_VISITED 0x8u

// A session's flags (SESSION_*).
#define SESSIONS_SESSION_ALERTED 0x1u
#define SESSIONS_SESSION_CLOSING 0x2u
// new-session -H: left out of the sessions row.
#define SESSIONS_SESSION_HIDDEN 0x4u

// A tab in a session at an index (struct winlink): the session's map's entry, by index.
struct sessions_winlink {
    uint32_t idx;
    uint32_t tab;
    uint32_t flags;
};

struct sessions_session {
    uint32_t id;
    // Its place in the sessions row.
    uint32_t order;
    struct buf name;
    struct buf cwd;
    // In nanoseconds since the epoch.
    int64_t created;
    int64_t last_attached;
    int64_t activity;
    int64_t last_activity;
    // Index to winlink (struct sessions_winlink): tmux's winlinks tree.
    struct vt_map tabs;
    // The current winlink's index (curw); none only while it is being made or destroyed.
    bool has_current;
    uint32_t current;
    // The last-tab stack, most recent first (lastw).
    struct sessions_id_list last;
    int32_t statusat;
    uint32_t statuslines;
    struct sessions_options options;
    uint32_t flags;
    uint32_t attached;
    // The terminal's control characters it was made with (Unix: termios c_cc), copied into each
    // pane's terminal.
    bool has_tio;
    struct buf tio;
    // Its environment (chunk 5's), owned; nullptr until chunk 5 makes one.
    struct sessions_environment *environment;
};

struct sessions_winlink *sessions_session_winlink(const struct sessions_session *s, uint32_t idx);
// The current tab; false for none.
bool sessions_session_current_tab(const struct sessions_session *s, uint32_t *tab);
bool sessions_session_hidden(const struct sessions_session *s);
struct sessions_options *sessions_session_options(struct sessions_session *s);
// Frees a session the core's map held: what it owns, not its tabs.
void sessions_session_free(struct sessions_core *core, struct sessions_session *s);

// --- session.c ---------------------------------------------------------------------------------

// Still among the sessions.
bool sessions_session_alive(const struct sessions_core *core, uint32_t session);
// By name; false for none.
bool sessions_session_find(const struct sessions_core *core, str name, uint32_t *session);
// `$N`.
bool sessions_session_find_by_id_str(const struct sessions_core *core, str s, uint32_t *session);
// The sessions in name order, as tmux's sessions tree walks them (new, from core->a).
struct sessions_id_list sessions_session_by_name(const struct sessions_core *core);
// A session with no tabs yet. With no name (nullptr) it is named by its number (`<prefix>-N` or
// `N`), the number advanced past names in use. It takes environment and options (moved in) and
// tio (copied) when not nullptr.
uint32_t sessions_session_create(struct sessions_core *core, const str *prefix, const str *name, str cwd,
                                 struct sessions_environment *environment, struct sessions_options *options,
                                 const str *tio);
// The session leaves the world, its tabs unlinked from it.
void sessions_session_destroy(struct sessions_core *core, uint32_t session, bool notify_closed, const char *from);
// `:` and `.` become `_` and the rest is made printable, into out; false for empty.
bool sessions_session_check_name(str name, struct buf *out);
// lock-after-time passed.
void sessions_session_lock_timer(struct sessions_core *core, uint32_t session);
// Now, or from when has_from, and lock-after-time from then while attached.
void sessions_session_update_activity(struct sessions_core *core, uint32_t session, bool has_from, int64_t from);
// The session the sessions row shows as a client's: its own, or for a hidden one the first visible
// session in its group. session nullptr is none; false for none.
bool sessions_session_shown(const struct sessions_core *core, const uint32_t *session, uint32_t *out);
// The next and previous session in the sort's order, passing over hidden ones.
bool sessions_session_next_session(const struct sessions_core *core, uint32_t session,
                                   const struct sessions_sort_criteria *crit, uint32_t *out);
bool sessions_session_previous_session(const struct sessions_core *core, uint32_t session,
                                       const struct sessions_sort_criteria *crit, uint32_t *out);
// Links a tab into a session at idx (negative: the first free from -idx-1), told as tab-linked.
// Failed "index in use: N".
STATUS enum status sessions_session_attach(struct sessions_core *core, uint32_t session, uint32_t tab, int32_t idx,
                                           uint32_t *out, struct error *err);
// Unlinks the tab at idx; true if that left the session empty (and no keep-alive tab replaced it).
bool sessions_session_detach(struct sessions_core *core, uint32_t session, uint32_t idx);
// The session shows the tab.
bool sessions_session_has(const struct sessions_core *core, uint32_t session, uint32_t tab);
// The tab is linked outside this session (its group not counted).
bool sessions_session_is_linked(const struct sessions_core *core, uint32_t session, uint32_t tab);
// To the next and previous tab (with an alert, if alert), wrapping; the tab at idx; the last
// used: 0 moved, 1 already there, -1 none.
int32_t sessions_session_next(struct sessions_core *core, uint32_t session, bool alert);
int32_t sessions_session_previous(struct sessions_core *core, uint32_t session, bool alert);
int32_t sessions_session_select(struct sessions_core *core, uint32_t session, uint32_t idx);
int32_t sessions_session_last(struct sessions_core *core, uint32_t session);
// The tab at idx (none when idx is nullptr) becomes current, the old one pushed on the last stack.
int32_t sessions_session_set_current(struct sessions_core *core, uint32_t session, const uint32_t *idx);
// The group a session is in, its name into out; false for none.
bool sessions_session_group_contains(const struct sessions_core *core, uint32_t session, str *out);
bool sessions_session_group_find(const struct sessions_core *core, str name);
// The group by that name, made if needed.
void sessions_session_group_new(struct sessions_core *core, str name);
// A session joins a group, unless it is in one.
void sessions_session_group_add(struct sessions_core *core, str group, uint32_t session);
uint32_t sessions_session_group_count(const struct sessions_core *core, str group);
// Clients attached to its sessions.
uint32_t sessions_session_group_attached_count(const struct sessions_core *core, str group);
// A session takes its group's tabs; the group's other sessions take this one's.
void sessions_session_group_synchronize_to(struct sessions_core *core, uint32_t session);
void sessions_session_group_synchronize_from(struct sessions_core *core, uint32_t target);
// The session's tabs numbered again from base-index in order.
void sessions_session_renumber_windows(struct sessions_core *core, uint32_t session);
// Every pane of the session is told of a theme change; session nullptr is none.
void sessions_session_theme_changed(struct sessions_core *core, const uint32_t *session);
// Every pane's history to the session's history-limit.
void sessions_session_update_history(struct sessions_core *core, uint32_t session);

// --- window.c's winlinks -----------------------------------------------------------------------

// The first winlink (by index) showing the tab.
bool sessions_winlink_find_by_tab(const struct sessions_session *s, uint32_t tab, uint32_t *idx);
// The index winlink_add would take: a free idx, or for a negative one the first free from
// -idx-1. False when it is taken (or nothing is free).
bool sessions_winlink_free_index(const struct sessions_session *s, int32_t idx, uint32_t *out);
uint32_t sessions_winlink_count(const struct sessions_session *s);
// The tab linked into the session at idx (see free_index); false if the index can't be had.
bool sessions_winlink_add(struct sessions_core *core, uint32_t session, int32_t idx, uint32_t tab, uint32_t *out);
// An existing winlink shows another tab.
void sessions_winlink_set_tab(struct sessions_core *core, uint32_t session, uint32_t idx, uint32_t tab);
// Out of its session, its tab's reference with it.
void sessions_winlink_remove(struct sessions_core *core, uint32_t session, uint32_t idx);
// The next and previous index in the session; false for none.
bool sessions_winlink_next_index_of(const struct sessions_session *s, uint32_t idx, uint32_t *out);
bool sessions_winlink_previous_index_of(const struct sessions_session *s, uint32_t idx, uint32_t *out);
// n on (or back), wrapping.
uint32_t sessions_winlink_next_by_number(const struct sessions_session *s, uint32_t idx, uint32_t n);
uint32_t sessions_winlink_previous_by_number(const struct sessions_session *s, uint32_t idx, uint32_t n);
// To the front of the session's last stack, and out of it.
void sessions_winlink_stack_push(struct sessions_core *core, uint32_t session, uint32_t idx);
void sessions_winlink_stack_remove(struct sessions_core *core, uint32_t session, uint32_t idx);
// The tab's alerts are seen, in every session showing it.
void sessions_winlink_clear_flags(struct sessions_core *core, uint32_t session, uint32_t idx);
// Makes room at idx (or after it) by moving the run of tabs from there up one; the index made
// free, or false. idx nullptr is none.
bool sessions_winlink_shuffle_up(struct sessions_core *core, uint32_t session, const uint32_t *idx, bool before,
                                 uint32_t *out);

// A new session (session new's work, by a call): named name, its first tab named tab_name (nullptr: by its program)
// running program (nullptr: the default) natively or on a terminal; the client who asks (nullptr for none) goes to it
// unless detached or it isn't on a session. width and height (nullptr: the default size) are a detached one's size,
// as -x and -y give it. Its id into *session; failed with why for a name that isn't valid or is taken.
struct sessions_session_new_how {
    const uint32_t *client;
    str name;
    const str *tab_name;
    const struct lang_program *program;
    // Or its first pane's app's run, typed, in place of program's words (program's folder still its); nullptr: none.
    const struct lang_app_run *run;
    bool detached;
    bool native;
    const str *width;
    const str *height;
    // A session it joins the group of (session new -t; nullptr: none), and whether no list shows it (-H).
    const uint32_t *group_with;
    bool hidden;
};
STATUS enum status sessions_session_new(struct sessions_core *core, const struct sessions_session_new_how *how,
                                        uint32_t *session, struct error *err);
// Client client attaches to a session, by a call (kb ix-is-functions-commands-only-in-the-shell): the one
// named name, made for it first when create and there is none (empty with create: a new one, the next free
// name); empty without create: the best one there is. What `session new [-A -s name]` and `session attach
// [-t name]` did when a window's attach or a command client with no request built them as commands. Failed
// with why (no such session, no sessions, its terminal won't open).
struct sessions_session_attach_how {
    str name;
    bool create;
};
STATUS enum status sessions_session_attach_client(struct sessions_core *core, uint32_t client,
                                                  const struct sessions_session_attach_how *how, struct error *err);
// The system session made whole, its windows each a tab of it (the registry's system_session):
// nothing when it is there. Failed with why, and when the world has none.
STATUS enum status sessions_session_system(struct sessions_core *core, struct error *err);
// The session named name from now on (session rename's work); failed with why for a name that isn't valid or is
// another session's.
STATUS enum status sessions_session_rename(struct sessions_core *core, uint32_t session, str name, struct error *err);
// The session and its tabs gone (session kill's work).
void sessions_session_kill(struct sessions_core *core, uint32_t session);

#endif
