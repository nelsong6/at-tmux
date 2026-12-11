// Jobs (job.c): programs the server runs outside panes, each in a job of its own, their output
// gathered and their end told to whoever started them. A popup's program runs on a terminal of its
// own (SESSIONS_JOB_PTY); a resident's menu is a job with no process of its own; a resident itself
// is a kept job (SESSIONS_JOB_KEPT), no terminal and its output going nowhere. A popup's world
// shell is an app of the world's: its job has no process, the app running in a floating pane of
// the job's (pane.h), started through the registry's app starter (ORD-856).
//
// Every program is a role call (kb c-world-strangers-enforced): a command line runs in the world's
// shell, words as spawn's (sessions_spawn_program_words). A job without SESSIONS_JOB_PTY or
// SESSIONS_JOB_KEPT has its output captured, which a role's start refuses (a role's output goes to
// its log), so that start fails, saying so: nothing ported asks for one, since pipe-pane,
// run-shell and if-shell aren't ported (ORD-157). JOB_NOSHELL's direct start of a whole Windows
// command line is gone with it.
#ifndef SESSIONS_JOB_H
#define SESSIONS_JOB_H

#include "base.h"

#include "sessions/ids.h"
#include "vt/map.h"

#include "language.h"
#include "platform.h"

struct sessions_core;
struct sessions_environment;

#define SESSIONS_JOB_NOWAIT 0x1u
#define SESSIONS_JOB_KEEPWRITE 0x2u
#define SESSIONS_JOB_PTY 0x4u
// A popup's job: its programs are given the world's shell as SHELL.
#define SESSIONS_JOB_DEFAULTSHELL 0x8u
#define SESSIONS_JOB_SHOWSTDERR 0x10u
#define SESSIONS_JOB_HOLDSQUEUE 0x20u
// The command is a whole command line (pipe-pane's on Windows); it runs in the world's shell as
// any other.
#define SESSIONS_JOB_NOSHELL 0x40u
// Kept for its owner (sessions_job_start_kept): no terminal, its output going nowhere and its
// stdin the null device; its process's end is its end.
#define SESSIONS_JOB_KEPT 0x80u

enum sessions_job_state : uint8_t {
    SESSIONS_JOB_RUNNING,
    // Its process has exited; its output may still be coming.
    SESSIONS_JOB_DEAD,
    // Its output has ended; its process may still be running.
    SESSIONS_JOB_CLOSED,
};

// A job's update (new output) or completion, with its owner's data; and that data's free
// (job_free_cb), called as the job goes.
typedef void sessions_job_callback(struct sessions_core *core, uint32_t job, void *data);
typedef void sessions_job_free_callback(struct allocator *a, void *data);
// A resident's menu drew cells.
typedef void sessions_job_draw_callback(struct sessions_core *core, uint32_t job, const struct lang_draw *draw,
                                        void *data);

struct sessions_job_callbacks {
    // Each nullptr for none.
    sessions_job_callback *update;
    sessions_job_callback *complete;
    sessions_job_draw_callback *draw;
    sessions_job_free_callback *free;
    void *data;
};

struct sessions_job {
    struct allocator *a;
    // nullptr for none.
    struct platform_pty *pty;
    // The pick a resident's menu's end gave (nullptr for none) until its owner takes it.
    struct lang_picker_answer *pick;
    struct platform_started process;
    struct buf cmd;
    struct buf tty;
    // What it wrote and its owner has not taken yet (the event's input buffer).
    struct buf input;
    // What a job standing in for a process (recording, for tests) was written.
    struct buf recorded;
    struct sessions_job_callbacks cb;
    uint32_t id;
    uint32_t flags;
    // SESSIONS_JOB_HOLDSQUEUE's number, or 0.
    uint32_t queue_id;
    uint32_t pid;
    // The pane a popup showing it is over, plus one; 0 for none.
    uint32_t over_pane;
    // A resident's menu's size as it was last told.
    uint32_t menu_sx;
    uint32_t menu_sy;
    // The floating pane its app runs in (has_floating), a native pane in no tab.
    uint32_t floating_pane;
    struct platform_exit_status status;
    enum sessions_job_state state;
    bool has_pid;
    bool has_status;
    bool has_process;
    // A resident's menu standing in for a process (resident.h), numbered by the job, and whether it
    // has ended.
    bool has_menu;
    bool menu_ended;
    bool recording;
    bool has_floating;
};

struct sessions_jobs_entry {
    uint32_t id;
    struct sessions_job *job;
};

// All jobs (all_jobs): by number, and newest first as LIST_INSERT_HEAD kept them.
struct sessions_jobs {
    struct allocator *a;
    struct vt_map jobs;
    uint32_t next;
    uint32_t last_queue_id;
    struct sessions_id_list order;
};

struct sessions_jobs *sessions_jobs_new(struct allocator *a);
// Every job freed with what it holds, its process left alone (the server's end).
void sessions_jobs_drop(struct sessions_jobs *jobs);

// What to run (job_run's arguments). Every pointer borrowed, nullptr for none.
struct sessions_job_run {
    // A command line for the world's shell, or nullptr for argv's words.
    const str *cmd;
    const str *argv;
    size_t argc;
    const struct sessions_environment *environment;
    const uint32_t *session;
    const str *cwd;
    uint32_t flags;
    uint32_t sx;
    uint32_t sy;
    // Standard handles in place of the terminal's (a palette's piped rows and pick).
    const struct platform_pty_stdio *stdio;
};

// The job, nullptr for none.
struct sessions_job *sessions_job_get(const struct sessions_core *core, uint32_t id);

// job_start: a program's words, with no session, no shell line and no environment of its own.
bool sessions_job_start(struct sessions_core *core, const str *argv, size_t argc, const str *cwd,
                        const struct sessions_job_callbacks *cb, uint32_t flags, uint32_t sx, uint32_t sy,
                        uint32_t *id);
// job_run: starts a job, its number into *id; false if it can't start (cb's data then freed).
bool sessions_job_run(struct sessions_core *core, const struct sessions_job_run *r,
                      const struct sessions_job_callbacks *cb, uint32_t *id);
// A job kept for its owner (roles' residents, which talk over resident.proto, not their output):
// its words started with the world's environment plus env, waited for by nothing (JOB_NOWAIT),
// with no terminal, its output going nowhere and its stdin the null device (JOB_KEPT). cb's update
// is never called; complete is its process's end (status and pid in the job), after which the job
// is freed.
bool sessions_job_start_kept(struct sessions_core *core, const str *argv, size_t argc,
                             const struct sessions_environment *env, const struct sessions_job_callbacks *cb,
                             uint32_t *id);
// job_run_resident: a menu in a program's resident as a popup's job, no process, through the
// provider (resident.h): MenuStart with the job's number, its size, argv as its arguments, the rows
// (copied) and cwd (nullptr for none). False if there is no provider or it opened none.
bool sessions_job_run_resident(struct sessions_core *core, str program, const str *argv, size_t argc,
                               const str *cwd, const struct sessions_job_callbacks *cb, uint32_t sx, uint32_t sy,
                               const struct lang_row *rows, size_t row_count, uint32_t *id);
// What the popup was given (input taken, its menu number set here), to the resident's menu.
void sessions_job_resident_input(struct sessions_core *core, uint32_t id, struct lang_menu_input *input);
// What a resident's menu drew, for its popup (cb's draw).
void sessions_job_resident_draw(struct sessions_core *core, uint32_t id, const struct lang_draw *draw);
// A resident's menu ended (exit taken): its code is the job's status, its output the job's input
// and its pick kept, then the job completes and is freed.
void sessions_job_resident_exited(struct sessions_core *core, uint32_t id, struct lang_menu_exit *exit);
// Takes the pick a resident's menu ended with; nullptr for none (lang_free it).
struct lang_picker_answer *sessions_job_resident_take_pick(struct sessions_core *core, uint32_t id);
// job_is_resident.
bool sessions_job_is_resident(const struct sessions_core *core, uint32_t id);
// The floating pane a popup's app runs in into *pane; false for a job with none.
bool sessions_job_floating(const struct sessions_core *core, uint32_t id, uint32_t *pane);
// What a floating pane's app drew, for its popup (cb's draw).
void sessions_job_floating_draw(struct sessions_core *core, uint32_t id, const struct lang_draw *draw);
// A floating pane's app ended with status: the job completes and goes, its pane with it.
void sessions_job_floating_ended(struct sessions_core *core, uint32_t id, struct platform_exit_status status);
// Lets go of the floating pane, which a layout takes (a popup made into a pane), and the job goes;
// false for a job with none.
bool sessions_job_floating_release(struct sessions_core *core, uint32_t id, uint32_t *pane);
// job_transfer: the job's terminal (and process) for a pane; the job is gone. False for no job.
bool sessions_job_transfer(struct sessions_core *core, uint32_t id, bool *has_pid, uint32_t *pid, struct buf *tty,
                           struct platform_pty **pty);
// job_free: the job ends (its process told to stop) and goes.
void sessions_job_free(struct sessions_core *core, uint32_t id);
// job_resize: a terminal job (or resident menu) to a new size.
void sessions_job_resize(struct sessions_core *core, uint32_t id, uint32_t sx, uint32_t sy);
// What a job wrote (data not nullptr), or its output's end (job_read_callback, job_error_callback):
// the loop calls this for SESSIONS_SOURCE_JOB.
void sessions_job_output(struct sessions_core *core, uint32_t id, const str *data);
// Writes to the job: its terminal or its standard input. A resident's menu takes typed input only
// (sessions_job_resident_input), so bytes for one are dropped.
void sessions_job_write(struct sessions_core *core, uint32_t id, str data);
// Whether what was written to it is still on its way (a pipe-pane's backlog).
bool sessions_job_output_pending(const struct sessions_core *core, uint32_t id);
// Takes what the job wrote so far into out (its owner reads its input buffer).
void sessions_job_take_input(struct sessions_core *core, uint32_t id, struct buf *out);
// job_check_died: the loop saw a process exit; a job's completes once its output has ended. False
// if pid is no job's.
bool sessions_job_died(struct sessions_core *core, uint32_t pid, struct platform_exit_status status);
// job_set_pane: the pane a popup showing it is over, plus one (0 for none).
void sessions_job_set_pane(struct sessions_core *core, uint32_t id, uint32_t id_plus_one);
// job_has_pid: whether one of the pids is a running job's; the pane it is over plus one (0 for
// none) into *over, a resident's process answering with its menu's pane.
bool sessions_job_has_pid(const struct sessions_core *core, const uint32_t *pids, size_t count, uint32_t *over);
// job_get_pid, job_get_status: false for none.
bool sessions_job_pid(const struct sessions_core *core, uint32_t id, uint32_t *pid);
bool sessions_job_status(const struct sessions_core *core, uint32_t id, struct platform_exit_status *status);
// job_kill_all: every running job told to stop.
void sessions_job_kill_all(struct sessions_core *core);
// job_still_running: one the server waits for is running, or a popup's app in its floating pane,
// which the move can't carry.
bool sessions_job_still_running(const struct sessions_core *core);
// job_holds_queue: whether a client's IX_QUEUE_JOB value names a job of this server's that is still
// there (the global queue waits for it, so the client must never). The client's environment isn't
// ported, so its value is given.
bool sessions_job_holds_queue(const struct sessions_core *core, str value);
// job_print_summary: one line per job, each a buf appended to *lines (*count of them, the array
// from core->a; buf_drop each and the array).
void sessions_job_summary(const struct sessions_core *core, bool blank, struct buf **lines, size_t *count);

// A job standing in for a process that keeps what it is given, for tests that watch
// what reaches a job; and what it has been given.
uint32_t sessions_job_insert_recording(struct sessions_core *core);
str sessions_job_recorded(const struct sessions_core *core, uint32_t id);

#endif
