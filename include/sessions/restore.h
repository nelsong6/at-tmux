// Restore: the session set and the hand-over (session-set.c, handover.c).
//
// The session set (session_set.c): a server whose global option @session-set-dir is set keeps its
// set in sessions' save (ix/save), everything needed to rebuild its sessions, tabs and panes after a
// reboot or a crash, written whenever something it holds changes. The set an earlier server of the
// same name left is the previous set, set aside in the save: rebuilt unasked in a new server's fresh
// session, or offered to the first client to attach; a restore is a job of steps, one a tab, each
// typed requests run off the global queue. The save keeps the tabs destroyed too, for `tab reopen`,
// and an archive of earlier sets. The folder's files from before the save are read into it once.
//
// The hand-over (handover.c): the part each piece writes into the move to a new build, the
// process state the move keeps beside the parts' bytes, and the time the encoding carries (the
// rest of the encoding is wire.h's).
#ifndef SESSIONS_RESTORE_H
#define SESSIONS_RESTORE_H

#include "base.h"
#include "language.h"
#include "platform/ipc.h"
#include "platform/reactor.h"
#include "platform/text.h"
#include "save.h"

#include "vt/colour.h"
#include "sessions/command.h"
#include "sessions/held.h"
#include "sessions/key_bindings.h"
#include "sessions/layout.h"
#include "sessions/registry.h"
#include "vt/screen.h"
#include "vt/wire.h"

struct sessions_core;
struct sessions_sink;
struct sessions_actions;
struct sessions_pane;
struct sessions_registry;

// --- The hand-over ----------------------------------------------------------------------------------

// One piece's part of the move (struct handover_part). The old build's calls come first (busy,
// prepare, quiesce, save, then resume or failed if the move doesn't happen); the new build's after
// (restore, adopt, start once the old build has gone, moved once everything is up). Every call is
// optional but save and restore; each gets the part's self.
struct sessions_handover_part {
    // "sessions", "roles".
    const char *name;
    // The version this build writes, and the oldest it reads.
    uint32_t version;
    uint32_t oldest;
    // Restoring from nothing is allowed.
    bool may_start_empty;
    void *self;
    // What would be lost if the move happened now, appended to why: true if anything.
    bool (*busy)(const struct sessions_core *core, void *self, struct buf *why);
    // Before the new build starts.
    STATUS enum status (*prepare)(struct sessions_core *core, void *self, struct error *err);
    // Stop taking input.
    STATUS enum status (*quiesce)(struct sessions_core *core, void *self, struct error *err);
    STATUS enum status (*save)(struct sessions_core *core, void *self, struct buf *w, struct error *err);
    // The move failed: tell whoever waits.
    void (*failed)(struct sessions_core *core, void *self, str cause);
    STATUS enum status (*restore)(struct sessions_core *core, void *self, struct vt_wire_reader *r,
                                  uint32_t version, struct error *err);
    // Hold what must outlive the old build.
    STATUS enum status (*adopt)(struct sessions_core *core, void *self, struct error *err);
    // The old build has gone.
    void (*start)(struct sessions_core *core, void *self);
    // Everything is up.
    void (*moved)(struct sessions_core *core, void *self);
    // The move failed: carry on.
    void (*resume)(struct sessions_core *core, void *self);
};

// What a short or malformed read says.
#define SESSIONS_HANDOVER_SHORT "the hand-over is short or malformed"

// A time as seconds and microseconds since the epoch (upw_time), from nanoseconds since the epoch;
// none (has false, or before the epoch) as zero, tmux's unset timeval.
void sessions_wire_put_time(struct buf *w, bool has, int64_t ns);
// The same read back (upr_time): false for zero.
bool sessions_wire_get_time(struct vt_wire_reader *r, int64_t *ns);

// The new build's process, which the platform copies handles into (struct handover_child). On Linux
// and macOS the new build is started from this one after the parts are saved and inherits every
// descriptor at the same number: a part lists each it hands over with sessions_handover_keep_fd.
struct sessions_handover_child {
    bool has_pid;
    uint32_t pid;
    // Its process handle on Windows, as the platform gives it.
    bool has_process;
    uint64_t process;
};

// handover.c's process state: what one build hands the next beside the parts' bytes.
struct sessions_handover_state {
    // The new build being handed to, while a move saves.
    struct sessions_handover_child child;
    // The descriptors the new build inherits at the same number (Unix).
    int32_t *kept_fds;
    size_t kept_len;
    size_t kept_cap;
    // The records the platform keeps across a move (the names port, the jobs not yet told, the
    // ended processes): names[i]'s value is values[i].
    struct platform_buf_list platform_names;
    struct platform_buf_list platform_values;
};

void sessions_handover_state_init(struct sessions_handover_state *h, struct allocator *a);
void sessions_handover_state_drop(struct allocator *a, struct sessions_handover_state *h);
void sessions_handover_keep_fd(struct allocator *a, struct sessions_handover_state *h, int32_t fd);
void sessions_handover_kept_reset(struct sessions_handover_state *h);
// A platform record by name; false for none.
bool sessions_handover_platform_get(const struct sessions_handover_state *h, str name, str *value);
void sessions_handover_platform_set(struct sessions_handover_state *h, str name, str value);
void sessions_handover_platform_remove(struct sessions_handover_state *h, str name);
// Every platform record gone.
void sessions_handover_platform_clear(struct sessions_handover_state *h);

// --- The session set's snapshot ---------------------------------------------------------------------

#define SESSIONS_SET_CLOSED_MAX 25
#define SESSIONS_SET_ARCHIVE_MAX 50
#define SESSIONS_SET_VERSION "ix-session-set 1"
// The world's own file, first in a saved start command: whichever build runs it again.
#define SESSIONS_SET_WORLD "ix"
// The session the world makes for the apps it keeps (entry's entry_programs_system_session).
#define SESSIONS_SET_SYSTEM "system"

// Where a snapshot's marks, effect and panes are in a window line, and in a closed-windows line;
// each pane is a folder, session, program, start command, and "1" for a native pane (ORD-490).
#define SESSIONS_SET_WINDOW_MARKS 11u
#define SESSIONS_SET_WINDOW_EFFECT 12u
#define SESSIONS_SET_WINDOW_PANES 13u
#define SESSIONS_SET_CLOSED_MARKS 8u
#define SESSIONS_SET_CLOSED_EFFECT 9u
#define SESSIONS_SET_CLOSED_PANES 10u
// A pane's session that is the world's shell's save: this, then its id.
#define SESSIONS_SET_SHELL_ID "shell:"
// A pane's start command that is its app's run, typed (pane.h's run): this, then the run's encoding in base64.
#define SESSIONS_SET_RUN "run:"
#define SESSIONS_SET_PANE_FIELDS 5u

// A tab's place in its session, and its flags in the reopen line.
#define SESSIONS_SET_CURRENT 0x1u
#define SESSIONS_SET_LAST 0x2u
#define SESSIONS_SET_AUTONAME 0x1u
#define SESSIONS_SET_ZOOMED 0x2u

// The ambience effect's tab option (ATT-43), saved in a field of its own.
#define SESSIONS_SET_AMBIENCE_EFFECT_OPTION "@ambience-effect"
// The wait-for channel signalled while the restore has ended (home-sync waits on it at sign-in);
// latched, so a wait after it returns at once, until a restore runs again.
#define SESSIONS_SET_RESTORED_CHANNEL "ix-restored"

// The set's timers (SESSIONS_SOURCE_TIMER kinds): write the snapshot, look up what each pane
// runs, the restore's next step, offer the previous set.
#define SESSIONS_TIMER_SET_FLUSH 20
#define SESSIONS_TIMER_SET_PROGRAMS 21
#define SESSIONS_TIMER_SET_STEP 22
#define SESSIONS_TIMER_SET_OFFER 24

// The names of the two functions the offer's menu calls, by which the registry has them.
#define SESSIONS_SET_OFFER_RESTORE "session-set-restore"
#define SESSIONS_SET_OFFER_FRESH "session-set-start-fresh"

// A snapshot read back (struct ss_snap): its header and its window lines, split into fields.
struct sessions_set_snap {
    int64_t start;
    int64_t pid;
    int64_t seen;
    int64_t closed;
    int64_t stopped;
    int64_t restoring;
    struct buf attached;
    struct buf socket;
    struct platform_buf_list *windows;
    size_t nwindows;
    size_t windows_cap;
};

void sessions_set_snap_init(struct sessions_set_snap *snap, struct allocator *a);
void sessions_set_snap_drop(struct sessions_set_snap *snap);
// ss_snap_read's parse into snap (initialised): false if the text is not a snapshot.
bool sessions_set_parse_snap(str data, struct sessions_set_snap *snap);

// strtoll(s, NULL, 10): leading spaces, a sign, then digits; 0 when none.
int64_t sessions_set_strtoll(str s);
// ss_field: a field appended to out after a tab, with tabs, newlines, returns and backslashes
// escaped; none is empty.
void sessions_set_field(struct buf *out, const str *s);
// ss_unfield: field's escapes undone, appended to out.
void sessions_set_unfield(str s, struct buf *out);
// ss_split: a line's fields, appended to out.
void sessions_set_split(str line, struct platform_buf_list *out);
// ss_fields_ok: is n a good field count for a window line (marks at marks)?
bool sessions_set_fields_ok(size_t n, size_t marks);
// ss_closed_read's parse: the old closed-windows' lines, newest first, without its version line,
// appended to out; nothing for a file that isn't this world's.
void sessions_set_parse_closed(str data, struct buf *out);
// The set's files kept before its save, read once into s (sessions' save, opened, with nothing carried yet): from
// dir (@session-set-dir, nullptr for none) live/<socket>.set as the set, live/<socket>-previous.set set aside,
// live/<socket>-previous.tried, closed-windows and the newest SESSIONS_SET_ARCHIVE_MAX of archive/*.set, and the answer
// lines' history from the file history names (nullptr for none). Every file is only read: none is written, moved or
// removed. The save is marked carried.
// The tabs closed, newest first, appended to out: a line each, its fields with a tab between (sessions_call_tabs_closed);
// nothing when @session-set-dir is unset.
void sessions_restore_set_closed_text(struct sessions_core *core, struct buf *out);
// The answer lines' history kept in sessions' save, as the history file's text (kind:line lines), appended to text:
// false when the save can't be read.
bool sessions_restore_history_read(struct sessions_core *core, struct buf *text);
// The history, as that text, kept in the save in place of what it held.
void sessions_restore_history_write(struct sessions_core *core, str text);
STATUS enum status sessions_set_carry(struct allocator *a, struct save_file *s, const str *dir, str socket,
                                      const str *history, struct error *err);

// ss_program_name: a program's name from its path: the file name without ".exe", appended to out.
void sessions_set_program_name(str path, struct buf *out);
// What resumes an agent's session by its saved ID: Codex's (codex:<id>) through codex, the program and its words, as a
// new program from a; a Claude session's and the world's shell's (shell:<id>) are a program with no words, their pane's
// run sessions_set_resume_run's; nullptr for no ID.
struct lang_program *sessions_set_resume_program(struct allocator *a, str id);
// A Claude session's saved ID resumed in folder: claude-harness's window, typed (ClaudeHarnessWindow, its resume and
// dir); the world's shell's (shell:<id>), the shell taking up that save (ShellResume, with folder where that is a Windows
// one's place here); as a new run from a; nullptr for no ID or Codex's.
struct lang_app_run *sessions_set_resume_run(struct allocator *a, str folder, bool windows, str id);
// ss_add_program: a pane's program in folder, as a new program from a: its agent resumed, else its
// start command rerun (its app and words; ix.exe's token an older build wrote first is dropped), else
// the shell. *rerun says whether it reruns a start command.
struct lang_program *sessions_set_pane_program(struct allocator *a, str folder, str id, str start, bool *rerun);
// A pane's start command that is its app's run typed (SESSIONS_SET_RUN), as a new run from a; nullptr for any other
// (or one that can't be read, which comes back as a shell). sessions_set_pane_program gives it no words and rerun.
struct lang_app_run *sessions_set_pane_run(struct allocator *a, str start);
// A pane's start command for its app's run typed, appended to out (SESSIONS_SET_RUN, then its encoding).
void sessions_set_run_start(const struct lang_app_run *run, struct buf *out);
// ss_add_marks and ss_add_effect: a tab's saved marks (name=value lines) and effect as options.
void sessions_set_tab_options(struct allocator *a, str marks, str effect, struct lang_pairs *out);
// ss_marks_relaunch: do a tab's saved marks say remain-on-exit relaunch?
bool sessions_set_marks_relaunch(str marks);

// The tab a restore's step makes: its session, name, index (none: the session's current tab, for one
// put in a session that was there) and how many panes; and what its panes ran that came back as shells.
struct sessions_set_step_window {
    struct buf session;
    struct buf name;
    struct buf lost;
    bool has_idx;
    uint32_t idx;
    uint32_t panes;
};

// The pane a step or a reopen makes active, by its place in its tab (`pane select`, then
// `pane resize -Z` if it was zoomed); no idx is the session's current tab.
struct sessions_set_select {
    struct buf session;
    bool has_idx;
    uint32_t idx;
    uint32_t pane;
    bool zoomed;
};

// One thing a restore or a reopen does, as plain data: each is a call of the function that does the work when it
// runs, its session found by name and its tab by index then (kb ix-is-functions-commands-only-in-the-shell). Where
// is session (and idx, when has_idx; else the session's current tab).
enum sessions_set_do_kind {
    // A detached session named session, of width x height (each "" for the default), in folder text.
    SESSIONS_SET_DO_SESSION_NEW,
    // A tab opened in session, at idx (or after or before it), running program, with options, natively or not; app
    // (text) an app with one place, whose tab is moved in when it is open.
    SESSIONS_SET_DO_TAB_OPEN,
    // Where's active pane keeps its program's failure on screen (remain-on-exit failed).
    SESSIONS_SET_DO_KEEP_FAILURE,
    // Where's active pane split, the new one below it running program, natively or not.
    SESSIONS_SET_DO_PANE_SPLIT,
    // Where's layout set from text.
    SESSIONS_SET_DO_LAYOUT,
    // Where named text.
    SESSIONS_SET_DO_TAB_RENAME,
    // Where made its session's current tab.
    SESSIONS_SET_DO_TAB_SELECT,
    // Where's tab killed.
    SESSIONS_SET_DO_TAB_KILL,
    SESSIONS_SET_DO_SESSION_KILL,
    // Session named text from now on.
    SESSIONS_SET_DO_SESSION_RENAME,
    // The client named text (none: the one the reopen is for) shown session's current tab.
    SESSIONS_SET_DO_CLIENT_SWITCH,
    // The pane select names made active, and zoomed if it was.
    SESSIONS_SET_DO_SELECT,
};

struct sessions_set_do {
    enum sessions_set_do_kind kind;
    struct buf session;
    bool has_idx;
    uint32_t idx;
    bool after;
    bool before;
    bool detached;
    bool native;
    struct buf text;
    struct buf width;
    struct buf height;
    struct lang_program *program;
    // Or its app's run, typed, in place of program's words (program's folder still its); nullptr: none.
    struct lang_app_run *run;
    struct lang_pairs options;
    // SESSIONS_SET_DO_SELECT: which pane, by its place in where's tab.
    uint32_t pane;
    bool zoomed;
};

struct sessions_set_dos {
    struct sessions_set_do *items;
    size_t len;
    size_t cap;
};

void sessions_set_dos_drop(struct allocator *a, struct sessions_set_dos *dos);
// What a do does, done by calls (client: who it is for, nullptr for none); failed with why. Nothing is queued.
STATUS enum status sessions_set_do_run(struct sessions_core *core, const struct sessions_set_do *d, const uint32_t *client,
                                       struct error *err);

// One step of a restore (struct ss_step): what it does, the tab it makes if it makes one, and the pane to make
// active once that is done.
struct sessions_set_step {
    struct sessions_set_dos dos;
    bool has_window;
    struct sessions_set_step_window window;
    bool has_select;
    struct sessions_set_select select;
};

struct sessions_set_steps {
    struct sessions_set_step *items;
    size_t len;
    size_t cap;
};

void sessions_set_steps_drop(struct allocator *a, struct sessions_set_steps *steps);

// What a restore makes: its steps, the sessions it makes and the session to show.
struct sessions_set_plan {
    struct sessions_set_steps steps;
    struct platform_buf_list made;
    bool has_show;
    struct buf show;
};

void sessions_set_plan_drop(struct allocator *a, struct sessions_set_plan *plan);
// The sessions a snapshot saved, in the order of their tabs, primary first, appended to out.
void sessions_set_snap_sessions(const struct sessions_set_snap *snap, struct platform_buf_list *out);
// Whether a session name is taken, for sessions_set_plan_make.
typedef bool sessions_set_taken(const void *arg, str name);
// ss_restore: the steps that rebuild the n saved servers in snaps beside this server's sessions,
// shown on client (nullptr: none), into plan (zeroed). A name taken gets "-2" and up; each
// snapshot's primary session is made first. The system session isn't made twice: with one there, each
// of its apps' tabs (marked @<app>-window) is made only when it isn't open, and the rest are added to it. replace (nullptr: none) is a session (a lone shell)
// that goes once the set is made: it steps aside first as aside so the set's sessions keep their
// names, and a replace named primary stays as that if the set has no primary.
void sessions_set_plan_make(struct allocator *a, const struct sessions_set_snap *snaps, size_t n,
                            sessions_set_taken *taken, const void *arg, const str *replace, str aside,
                            const str *client, uint32_t base, struct sessions_set_plan *plan);
// Before a restore's plan: snaps holding the system session, which this world has none of yet, have the world make it
// first (its owner's call, sessions_session_system), so the plan joins it: its apps' windows are the world's, their
// runs typed, and the set's other tabs of it are put in beside them; an app's window is never made again from what was
// saved (kb ix-names-concepts-not-words). A world with no system session restores it as any session.
void sessions_set_system_first(struct sessions_core *core, const struct sessions_set_snap *snaps, size_t nsnaps);
// This server's set as the save writes it (set_write's snapshot text, nothing closed or stopped), appended to out.
void sessions_set_snapshot(struct sessions_core *core, struct buf *out);
// What brings back a closed-windows line's tab (its fields f), into out: indexes are its session's tab indexes
// (nullptr if the session has gone).
void sessions_set_reopen_dos(struct allocator *a, const struct platform_buf_list *f, const uint32_t *indexes,
                             size_t nindexes, bool has_session, uint32_t base, bool show, struct sessions_set_dos *out);

// How the server that saved a set ended, as the offer says it (struct ss_ended).
struct sessions_set_ended {
    const char *title;
    const char *logged;
    bool has_line;
    struct buf line;
    bool has_report;
    struct buf report;
};

void sessions_set_ended_drop(struct sessions_set_ended *e);
// ss_ended: how the server that saved a set lost while the PC stayed up ended, into e.
void sessions_set_ended_make(struct allocator *a, enum sessions_ending_how how, const str *report, const str *crash,
                             int64_t stopped, struct sessions_set_ended *e);
// The offer's lines before Restore and Start fresh: how the server ended, when the set was saved
// (when as "%I:%M %p", day as today, yesterday or "%A %b %d"), and its sessions with their tabs and
// Claude panes, appended to out. "" is a separator.
void sessions_set_offer_lines(const struct sessions_set_snap *snap, const struct sessions_set_ended *ended, str when,
                              str day, struct platform_buf_list *out);

// --- The session set's state ------------------------------------------------------------------------

// A restore in progress (struct ss_job).
struct sessions_set_job {
    struct sessions_set_steps steps;
    size_t next;
    uint32_t total;
    uint32_t done;
    uint32_t failed;
    struct buf failures;
    // Programs that came back as shells.
    struct buf shells;
    struct buf elsewhere; // sessions_restore_set_started_elsewhere's
    struct platform_buf_list files;
    struct sessions_set_snap *snaps;
    size_t nsnaps;
    // The run of the function that started it, which waits for its end, and its client.
    bool has_run;
    uint64_t run;
    bool has_run_client;
    uint32_t run_client;
    // Restoring the set offered.
    bool previous;
    // The session a restore with no offer replaces.
    bool has_fresh;
    struct buf fresh;
    // A restore with no offer of a set lost while the PC stayed up, not by a reboot, and how its server ended: a crash,
    // when the flight record can't say.
    bool lost;
    enum sessions_ending_how how;
};

// session-set.c's globals, the wider fields first. Each has_X says whether X holds anything.
struct sessions_set_state {
    struct sessions_set_job *job;
    struct buf attached;
    struct buf show;
    struct buf last_sessions;
    struct buf job_last;
    // The client the old build was showing the offer on, by name, until it is shown here.
    struct buf offer_carried;
    uint32_t offer_client;
    bool stopped;
    bool pending;
    bool written;
    bool programs_pending;
    bool set_aside;
    bool new_server;
    // The server's start commands ran.
    bool started_seen;
    bool has_attached;
    bool has_show;
    bool has_last_sessions;
    bool has_job_last;
    bool has_offer_client;
    bool offer_pending;
    // This server took over a running one (upgrade-server): the world wasn't lost, so it rebuilds
    // nothing unasked. Not set where that one had no session yet: it is as one that starts.
    bool upgraded;
    bool has_offer_carried;
    // The set's save (ix/save's "sessions", src/session_set.c's set_save), opened the first time it is needed;
    // refused when it couldn't be (another world holds it, or none of its saves is whole), until the next start.
    struct save_file *save;
    bool save_refused;
    // The set home kept, come while a restore ran (sessions_restore_set_came_back): its name in the archive, rebuilt
    // as that restore ends.
    struct buf came_back;
    bool has_came_back;
    // The loop's line ix/save gives the set home kept on, when it comes after the save's open found none (set_save).
    struct sessions_door_line *came_line;
};

// --- The move's own parts (server_upgrade.c) ------------------------------------------------------

struct sessions_copy_pending;
struct sessions_environment;

// Bytes kept for a pane across the move: what its program hadn't taken when its terminal stopped,
// or what the old build kept for it.
struct sessions_upgrade_bytes {
    struct buf data;
    uint32_t pane;
};

// A copy mode read, applied once its tab is whole.
struct sessions_upgrade_copy {
    struct sessions_copy_pending *pending;
    uint32_t pane;
};


// Sessions' and the platform's parts' state across the move (server-upgrade.c's statics).
struct sessions_upgrade_state {
    struct allocator *a;
    // Input the old build kept for a pane's program, given first once this build reads its terminal.
    struct sessions_upgrade_bytes *inputs;
    size_t ninputs;
    size_t inputs_cap;
    // What the old build's terminals hadn't taken when stopped, kept for the record.
    struct sessions_upgrade_bytes *unsent;
    size_t nunsent;
    size_t unsent_cap;
    struct sessions_upgrade_copy *copies;
    size_t ncopies;
    size_t copies_cap;
    // The platform part's restore read these, for its adopt.
    struct platform_listener_handoff pipes;
    struct sessions_handover_part platform_part;
    struct sessions_handover_part sessions_part;
    bool has_pipes;
    // The panes being read are a version 1 sessions part's, whose Windows consoles are programs of
    // their own (OpenConsole.exe, conhost.exe).
    bool old_consoles;
};

void sessions_upgrade_state_init(struct sessions_upgrade_state *st, struct allocator *a);
void sessions_upgrade_state_drop(struct sessions_upgrade_state *st);
// server_upgrade_register: the core's own parts, the platform's then sessions', into the registry.
void sessions_upgrade_register(struct sessions_core *core);

// A client's record (upgrade_save_client's fields), as a build before this one wrote it for a command
// client it carried on its connection; this build writes none, and reads one only to close it.
// On Windows peer (and tty) carry the connection; on Unix the descriptors are at the same numbers.
struct sessions_client_record {
    struct buf peer;
    struct buf tty;
    struct buf term_name;
    struct buf term_type;
    struct buf ttyname;
    struct buf cwd;
    struct platform_buf_list term_caps;
    // A name with no value clears it.
    struct sessions_environment *environment;
    uint64_t flags;
    int64_t created;
    int64_t activity;
    uint32_t peer_fd;
    uint32_t tty_fd;
    uint32_t out_fd;
    uint32_t pid;
    uint32_t term_features;
    uint32_t sx;
    uint32_t sy;
    uint32_t xpixel;
    uint32_t ypixel;
    uint32_t theme;
    // UINT32_MAX for none.
    uint32_t session;
    uint32_t last_session;
    uint32_t pause_age;
    uint32_t id;
    // The terminal's reported colours, -1 unknown.
    int32_t fg;
    int32_t bg;
    bool has_tty;
    bool has_tty_fd;
    bool has_out_fd;
    bool has_term_name;
    bool has_term_type;
    bool has_ttyname;
    bool has_cwd;
    bool has_created;
    bool has_activity;
    // Control mode's own record: never in the world, and refused when read.
    bool has_control;
};

void sessions_client_record_init(struct sessions_client_record *rec, struct allocator *a);
void sessions_client_record_drop(struct sessions_client_record *rec);
void sessions_client_record_write(const struct sessions_client_record *rec, struct buf *w);
// A native pane's part of its record (native.h, ORD-490): its flags, a u32 that was a connection's
// client (0 now, passed over), each stored picture, and its app's run typed (pane.h's run) when it has one. Read into pane, a record from before has none and leaves it not native; a
// picture that can't be kept again is passed over, as a store would be. False if it is short.
void sessions_upgrade_save_native(struct buf *o, const struct sessions_pane *wp);
bool sessions_upgrade_restore_native(struct sessions_core *core, struct vt_wire_reader *o, uint32_t pane);
// False with the reader's error set if it doesn't read, or holds a control client's record.
bool sessions_client_record_read(struct vt_wire_reader *r, struct sessions_client_record *rec);
// A client's record from a build before this one, which carried a command client on its
// connection: nothing in the world is one now, so its connection and any terminal of its own are
// closed, and nothing is made of it.
void sessions_upgrade_client_record_close(const struct sessions_client_record *rec);

// What upgrade_busy asks of a client.
struct sessions_upgrade_client_facts {
    str name;
    str key_table;
    // "popup" or "menu" over it, or nullptr.
    const char *overlay;
    // Dead, exiting or suspended.
    bool closing;
    bool tool;
    // A window asked for its clipboard (OSC 52 query or input requests waiting).
    bool clipboard_asked;
    bool attached;
    // It waits on a channel, and only that.
    bool waits_on_channel;
    bool connecting;
    bool prompt;
};

// upgrade_busy's client half, in the C's order: why appended to why, and true if busy.
bool sessions_upgrade_client_busy(const struct sessions_upgrade_client_facts *f, struct buf *why);
// upgrade_busy: what would be lost or cut off if the server changed hands now, appended to why.
bool sessions_upgrade_busy(const struct sessions_core *core, struct buf *why);

// The records, each as the C wrote it.
void sessions_upgrade_save_environ(struct buf *w, const struct sessions_environment *env);
STATUS enum status sessions_upgrade_restore_environ(struct vt_wire_reader *r, struct sessions_environment *env,
                                                    struct error *err);
// The tab stops as bit_alloc's bits (column x is bit x%8 of byte x/8), appended to out, and back
// into out's sx columns.
void sessions_upgrade_tabs_bits(const bool *tabs, size_t ntabs, uint32_t sx, struct buf *out);
void sessions_upgrade_tabs_from_bits(str bits, uint32_t sx, bool *out);
// A wait status as the C kept it (WEXITSTATUS in the second byte, a signal in the first).
uint32_t sessions_upgrade_status_raw(struct platform_exit_status s);
struct platform_exit_status sessions_upgrade_status_from_raw(uint32_t raw);
void sessions_upgrade_save_palette(struct buf *w, const struct vt_colour_palette *p);
// A palette of 256 colours or none.
STATUS enum status sessions_upgrade_restore_palette(struct vt_wire_reader *r, struct vt_colour_palette *p,
                                                    struct error *err);
void sessions_upgrade_save_screen(struct buf *w, const struct vt_screen *s);
// Into a screen made at the pane's size; a cursor or region outside it fails the reader.
STATUS enum status sessions_upgrade_restore_screen(struct vt_wire_reader *r, struct vt_screen *s,
                                                   struct error *err);
void sessions_upgrade_save_layout(struct buf *w, const struct sessions_layout *l, sessions_cell_id lc);
// A tree of at most 100 levels whose leaves are this tab's panes with no cell, each once.
STATUS enum status sessions_upgrade_restore_layout(struct sessions_core *core, struct vt_wire_reader *r,
                                                   uint32_t tab, sessions_cell_id parent, uint32_t depth,
                                                   sessions_cell_id *out, struct error *err);
// The side panel an older build kept for a client, read past (AGT-49): false if it doesn't read.
bool sessions_upgrade_skip_panel(struct vt_wire_reader *r);
// Every table's bindings, then this build's defaults (upgrade_save_keys).
void sessions_upgrade_save_keys(const struct sessions_core *core, struct buf *w);
// This build's bindings replaced by the old server's; one still a default stays this build's
// default, and a default new in this build is added (upgrade_restore_keys).
STATUS enum status sessions_upgrade_restore_keys(struct sessions_core *core, struct vt_wire_reader *r,
                                                 struct error *err);
// An action as the record carries it: a request's line, a compiled function's name, a sequence joined by " ; ".
void sessions_upgrade_action_text(struct allocator *a, const struct sessions_action *action, struct buf *out);
// An action from the record's text (a binding's or a hook's): the call of the compiled function this build has by that
// name (the stable name the old build wrote for one that called it, resolved once, here), else the functions the words
// name (the function's name and its arguments, as it is written). Why not.
STATUS enum status sessions_upgrade_action_from_text(const struct sessions_core *core, str text,
                                                     struct sessions_action *out, struct error *err);

// The restore and hand-over state: handover.c's process records and session-set.c's.
struct sessions_restore_state {
    struct sessions_handover_state handover;
    struct sessions_set_state set;
    struct sessions_upgrade_state upgrade;
    // What the person does while a move holds the apps.
    struct sessions_held held;
    // This build is taking a server over and hasn't started reading yet (server_upgrading).
    bool upgrading;
};

struct sessions_restore_state *sessions_restore_state_new(struct allocator *a);
// Frees the state (core.c, after the queue whose items may wait on a restore).
void sessions_restore_state_free(struct allocator *a, struct sessions_restore_state *st);
// The set's functions (the offer's two), registered by their names as the core's own.
void sessions_restore_register(struct sessions_registry *r);

// --- What the rest of the core calls ----------------------------------------------------------------

// The set's timers fired, by kind (20 to 24); the restore stopped as the server ends
// (session_set_stop).
void sessions_restore_set_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
void sessions_restore_set_stop(struct sessions_core *core);

// What the restore has done so far (#{server_restore}), appended to out; nothing with none.
void sessions_restore_set_status(const struct sessions_core *core, struct buf *out);

// The set's snapshot told: the last session closed, a tab gone, a pane's program wrote
// (session-set.c's triggers).
void sessions_restore_set_closed(struct sessions_core *core);
void sessions_restore_set_tab_destroyed(struct sessions_core *core, uint32_t tab);
void sessions_restore_set_output(struct sessions_core *core);
// A move to a new build is under way (world_handing_over).
bool sessions_restore_handing_over(const struct sessions_core *core);
// The set's snapshot told something changed (session_set_changed).
void sessions_restore_set_changed(struct sessions_core *core);
// A pane's program couldn't start, so it is a shell (`tab new -R`): the restore says so at its end,
// and a reopen now (session_set_start_failed).
void sessions_restore_set_start_failed(struct sessions_core *core, str cause);
// A pane's own folder isn't there, and its program started in another: which, and instead of what. Said as the above is, for any
// pane.
void sessions_restore_set_started_elsewhere(struct sessions_core *core, str where);

// A client attached or resized: the set is offered soon, once the client is sized
// (session_set_offer_soon).
void sessions_restore_set_offer_soon(struct sessions_core *core);

// The person types: a set on its way back unasked, as ix starts, is put back first.
void sessions_restore_set_typed(struct sessions_core *core);

// What the last restore this server ran did (session_set_restore_last); false for none.
bool sessions_restore_set_last(const struct sessions_core *core, str *out);
// Whether a restore is running (session_set_restoring).
bool sessions_restore_set_restoring(const struct sessions_core *core);
// Rebuilds the n saved servers paths name (archived sets by name, as archive/<name> or <name>, else
// snapshot files, relative to @session-set-dir) beside
// this server's sessions, shown on client (nullptr: none), and returns; the run numbered run (nullptr: none), whose
// client is run_client, waits until the restore has ended (session_set_restore). Why not.
STATUS enum status sessions_restore_set_restore(struct sessions_core *core, const str *paths, size_t n,
                                                const uint32_t *client, const uint64_t *run,
                                                const uint32_t *run_client, struct error *err);

// The set home kept, come after this server started without it (backend 4.4): ix opened at once with home out of
// reach, and what was done meanwhile is this server's own. kept is that save's bytes, sessions' Save (gen/save). Its
// set goes in the archive first, by its name, so `session restore` brings it again whatever becomes of this; its tabs
// are then rebuilt beside the sessions there now, never in place of them; its tabs closed go after this server's (they
// are older), and its answer lines before this run's. One the archive has by its name already came, and this server's
// own set is its own: nothing is done for either, nor for a set with no tabs. One that comes while a restore runs is
// rebuilt as that one ends. Why not: no @session-set-dir, a save that can't be read or kept.
//
// Its caller is ix/save's save_on_came, given by the set's save as it opens, through the loop. Nothing waits for it
// as the server starts.
STATUS enum status sessions_restore_set_came_back(struct sessions_core *core, str kept, struct error *err);

// The tab closed last (and on each call the one before it) brought back, for client (nullptr for none), shown on it if
// show (session_set_reopen): done by calls, nothing queued or printed. Why not.
STATUS enum status sessions_restore_set_reopen(struct sessions_core *core, const uint32_t *client, bool show,
                                               struct error *err);

// session_set_queue_started: the session set's start on the loop's next pass, after what runs before it, with what the
// server calls as it starts (start, nullptr for nothing), called then.
void sessions_restore_set_started_later(struct sessions_core *core, void (*start)(struct sessions_core *core));

// ss_offer_try: rebuild the previous set unasked in a new server's fresh session (after a reboot or
// a crash), or offer it on the first client that can show it.
void sessions_restore_set_offer_try(struct sessions_core *core);
// Whether client shows the offer: the hand-over carries it rather than wait on it.
bool sessions_restore_set_offer_shown_on(const struct sessions_core *core, uint32_t client);
// The name of the client showing the offer, for the hand-over to carry; false for none.
bool sessions_restore_set_offer_carry(const struct sessions_core *core, str *name);
// This server took over a running one; offer (nullptr or empty: none) names the client the old one
// was showing the offer on, shown it again once the hand-over is done.
void sessions_restore_set_upgraded(struct sessions_core *core, const str *offer);
// The hand-over is done: the offer the old build was showing, shown again.
void sessions_restore_set_moved(struct sessions_core *core);

// The pane takes the program and screen another server handed on in the pane file
// (server_upgrade_import_pane, split -M); why not.
STATUS enum status sessions_restore_import_pane(struct sessions_core *core, uint32_t pane, str file,
                                                struct error *err);
// The pane's program and screen handed to the server server_pid through the pane file
// (server_upgrade_export_pane, pane export); why not.
STATUS enum status sessions_restore_export_pane(struct sessions_core *core, uint32_t pane, uint32_t server_pid,
                                                str file, struct error *err);

#endif
