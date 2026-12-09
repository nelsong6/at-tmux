// Jobs (job.c): programs the server runs outside panes, each in a job of its own, their output
// gathered and their end told to whoever started them. A popup's program runs on a terminal of its
// own (SESSIONS_JOB_PTY); a resident's menu is a job with no process of its own.
//
// Every program is a role call (kb c-world-strangers-enforced): a command line runs in the world's
// shell, words as spawn's (sessions_spawn_program_words). A job without SESSIONS_JOB_PTY has its
// output captured, which a role's start refuses (a role's output goes to its log), so that start is
// a stub of chunk 14's (pipe-pane) until the world says how a role's output reaches its asker
// (ORD-157). JOB_NOSHELL's direct start of a whole Windows command line is gone with it.
#ifndef SESSIONS_JOB_H
#define SESSIONS_JOB_H

#include "base.h"

#include "sessions/ids.h"
#include "sessions/map.h"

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

struct sessions_job_callbacks {
    // Each nullptr for none.
    sessions_job_callback *update;
    sessions_job_callback *complete;
    sessions_job_free_callback *free;
    void *data;
};

struct sessions_job {
    struct allocator *a;
    uint32_t id;
    enum sessions_job_state state;
    uint32_t flags;
    // SESSIONS_JOB_HOLDSQUEUE's number, or 0.
    uint32_t queue_id;
    struct buf cmd;
    bool has_pid;
    uint32_t pid;
    // The pane a popup showing it is over, plus one; 0 for none.
    uint32_t over_pane;
    struct buf tty;
    bool has_status;
    struct platform_exit_status status;
    // nullptr for none.
    struct platform_pty *pty;
    bool has_process;
    struct platform_started process;
    // What it wrote and its owner has not taken yet (the event's input buffer).
    struct buf input;
    // A resident's menu standing in for a process (resident.c), and what the popup wrote to it this
    // turn.
    bool has_menu;
    uint64_t menu;
    struct buf menu_output;
    struct sessions_job_callbacks cb;
};

struct sessions_jobs_entry {
    uint32_t id;
    struct sessions_job *job;
};

// All jobs (all_jobs): by number, and newest first as LIST_INSERT_HEAD kept them.
struct sessions_jobs {
    struct allocator *a;
    struct sessions_map jobs;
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
// A job kept open for its owner (roles' residents): its words started with the world's
// environment plus env, waited for by nothing (JOB_NOWAIT), its standard input kept open
// (JOB_KEEPWRITE). on_output gets what it writes as it comes (cb's update; take it with
// sessions_job_take_input), on_exit its end.
bool sessions_job_start_kept(struct sessions_core *core, const str *argv, size_t argc,
                             const struct sessions_environment *env, const struct sessions_job_callbacks *cb,
                             uint32_t *id);
// job_run_resident: a menu in a program's resident as a popup's job, no process; what the popup
// writes goes to the menu at the end of the turn, what it draws comes back as output. False if
// the resident started none.
bool sessions_job_run_resident(struct sessions_core *core, str program, const str *argv, size_t argc,
                               const str *cwd, const struct sessions_job_callbacks *cb, uint32_t sx, uint32_t sy,
                               str stdin_bytes, uint32_t *id);
// job_resident_flush: what the popup wrote this turn, to the menu.
void sessions_job_resident_flush(struct sessions_core *core, uint32_t id);
// popup_program_output: what a resident's menu drew, for its popup.
void sessions_job_resident_output(struct sessions_core *core, uint32_t id, str data);
// popup_program_exited: a resident's menu ended; the job completes and is freed.
void sessions_job_resident_exited(struct sessions_core *core, uint32_t id, int32_t status);
// job_is_resident.
bool sessions_job_is_resident(const struct sessions_core *core, uint32_t id);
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
// Writes to the job: its terminal, its standard input, or a resident menu this turn.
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
// job_still_running: one the server waits for is running.
bool sessions_job_still_running(const struct sessions_core *core);
// job_holds_queue: whether a client's IX_QUEUE_JOB value names a job of this server's that is still
// there (the global queue waits for it, so the client must never). The client's environment isn't
// ported, so its value is given.
bool sessions_job_holds_queue(const struct sessions_core *core, str value);
// job_print_summary: one line per job, each a buf appended to *lines (*count of them, the array
// from core->a; buf_drop each and the array).
void sessions_job_summary(const struct sessions_core *core, bool blank, struct buf **lines, size_t *count);

// A job standing in for a process that keeps what it is given (a resident's menu's), for tests that
// watch what reaches a job; and what it has been given.
uint32_t sessions_job_insert_recording(struct sessions_core *core);
str sessions_job_recorded(const struct sessions_core *core, uint32_t id);

// --- Unported (chunk 14) ------------------------------------------------------------------------

// A job's program started with its output read into the loop as id and its stdin a child input
// (job_run without JOB_PTY: run-shell, if-shell, #() in formats, pipe-pane). platform_process_start
// refuses a role with no log, so this faults until the world says how a role's output reaches
// its asker (ORD-157); pipe-pane's chunk owns it.
STATUS enum status sessions_job_start_captured(platform_source_id id, const struct platform_spawn *spawn,
                                               struct platform_queue *to_loop, struct platform_started *started,
                                               struct error *err);

#endif
