// Jobs: programs the server runs outside panes, their output gathered and their end told to whoever
// started them.
//
// From tmux's job.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/job.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/native.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "sessions/resident.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/world_shell.h"

// A resident's menus go through the provider that runs them (resident.h), nullptr for none.
static struct sessions_popup_provider *job_provider(const struct sessions_core *core) {
    return core->registry->popup_provider;
}

// A message (taken) for a menu the provider opened.
static void job_resident_send(struct sessions_core *core, struct lang_to_resident *message) {
    struct sessions_popup_provider *p = job_provider(core);
    if (p == nullptr) {
        lang_free(core->a, &lang_to_resident_desc, message);
        return;
    }
    p->send(core, p->self, message);
}

// A menu's start: its number the job's, the rows copied.
static bool job_resident_menu_start(struct sessions_core *core, str program, const str *argv, size_t argc,
                                    const str *cwd, uint32_t sx, uint32_t sy, const struct lang_row *rows,
                                    size_t row_count, uint32_t job) {
    struct sessions_popup_provider *p = job_provider(core);
    if (p == nullptr) {
        return false;
    }
    struct allocator *a = core->a;
    struct lang_menu_start *start = lang_new(a, &lang_menu_start_desc);
    start->menu = job;
    start->cols = sx;
    start->rows = sy;
    for (size_t i = 0; i < argc; i++) {
        lang_strs_push(a, &start->args, argv[i]);
    }
    for (size_t i = 0; i < row_count; i++) {
        const struct lang_row *from = &rows[i];
        struct lang_row *to = lang_list_push(a, &lang_row_desc, &start->items);
        to->depth = from->depth;
        to->id = from->id;
        to->name = lang_str_copy(a, from->name);
        to->description = lang_str_copy(a, from->description);
        to->hint = lang_str_copy(a, from->hint);
        for (size_t t = 0; t < from->tags.len; t++) {
            lang_strs_push(a, &to->tags, from->tags.items[t]);
        }
    }
    if (cwd != nullptr) {
        start->working_directory = lang_str_copy(a, *cwd);
    }
    return p->start(core, p->self, program, start);
}

static void job_resident_menu_resize(struct sessions_core *core, struct sessions_job *job, uint32_t sx, uint32_t sy) {
    // Told only when it differs from the size last sent (resident_resize).
    if (job->menu_ended || (job->menu_sx == sx && job->menu_sy == sy)) {
        return;
    }
    job->menu_sx = sx;
    job->menu_sy = sy;
    struct lang_menu_resize *r = lang_new(core->a, &lang_menu_resize_desc);
    r->menu = job->id;
    r->size = lang_new(core->a, &lang_resize_desc);
    r->size->cols = sx;
    r->size->rows = sy;
    struct lang_to_resident *m = lang_new(core->a, &lang_to_resident_desc);
    lang_to_resident_set_resize(m, r);
    job_resident_send(core, m);
}

// The popup is going: the menu is closed unless it has ended (resident_close).
static void job_resident_menu_stop(struct sessions_core *core, const struct sessions_job *job) {
    if (job->menu_ended) {
        return;
    }
    struct lang_menu_close *c = lang_new(core->a, &lang_menu_close_desc);
    c->menu = job->id;
    struct lang_to_resident *m = lang_new(core->a, &lang_to_resident_desc);
    lang_to_resident_set_close(m, c);
    job_resident_send(core, m);
}

static void job_resident_menu_set_pane(struct sessions_core *core, uint32_t job, uint32_t id_plus_one) {
    struct sessions_popup_provider *p = job_provider(core);
    if (p != nullptr) {
        p->set_pane(core, p->self, job, id_plus_one);
    }
}

static uint32_t job_resident_menu_over(const struct sessions_core *core, uint32_t job) {
    struct sessions_popup_provider *p = job_provider(core);
    return p == nullptr ? 0 : p->over(core, p->self, job);
}

struct sessions_jobs *sessions_jobs_new(struct allocator *a) {
    struct sessions_jobs *j = ALLOC_ZEROED(a, struct sessions_jobs, 1);
    j->a = a;
    VT_MAP_INIT(&j->jobs, a, struct sessions_jobs_entry, vt_map_compare_u32);
    return j;
}

// The job's memory and what it holds; its process is its caller's to end.
static void job_destroy(struct sessions_job *job) {
    struct allocator *a = job->a;
    if (job->cb.free != nullptr) {
        job->cb.free(a, job->cb.data);
    }
    if (job->pty != nullptr) {
        platform_pty_free(job->pty);
    }
    if (job->has_process && job->process.input != nullptr) {
        platform_child_input_free(job->process.input);
    }
    buf_drop(&job->cmd);
    buf_drop(&job->tty);
    buf_drop(&job->input);
    buf_drop(&job->recorded);
    lang_free(job->a, &lang_picker_answer_desc, job->pick);
    ALLOC_DROP(a, job, 1);
}

void sessions_jobs_drop(struct sessions_jobs *jobs) {
    struct allocator *a = jobs->a;
    for (size_t i = 0; i < vt_map_count(&jobs->jobs); i++) {
        const struct sessions_jobs_entry *e = vt_map_at(&jobs->jobs, i);
        job_destroy(e->job);
    }
    vt_map_drop(&jobs->jobs);
    sessions_id_list_drop(a, &jobs->order);
    ALLOC_DROP(a, jobs, 1);
}

struct sessions_job *sessions_job_get(const struct sessions_core *core, uint32_t id) {
    const struct sessions_jobs_entry *e = vt_map_find(&core->objects->jobs->jobs, &id);
    return e == nullptr ? nullptr : e->job;
}

static uint32_t job_next_id(struct sessions_core *core) {
    struct sessions_jobs *j = core->objects->jobs;
    uint32_t id = j->next;
    j->next++;
    return id;
}

// A new job, running, put in the map and the list (LIST_INSERT_HEAD).
static struct sessions_job *job_insert(struct sessions_core *core, uint32_t id, uint32_t flags,
                                       const struct sessions_job_callbacks *cb) {
    struct sessions_jobs *j = core->objects->jobs;
    struct sessions_job *job = ALLOC_ZEROED(core->a, struct sessions_job, 1);
    job->a = core->a;
    job->id = id;
    job->state = SESSIONS_JOB_RUNNING;
    job->flags = flags;
    buf_init(&job->cmd, core->a);
    buf_init(&job->tty, core->a);
    buf_init(&job->input, core->a);
    buf_init(&job->recorded, core->a);
    if (cb != nullptr) {
        job->cb = *cb;
    }
    bool added;
    struct sessions_jobs_entry *e = vt_map_put(&j->jobs, &id, &added);
    e->id = id;
    e->job = job;
    sessions_id_list_insert(core->a, &j->order, 0, id);
    return job;
}

static void job_free_data(struct sessions_core *core, const struct sessions_job_callbacks *cb) {
    if (cb != nullptr && cb->free != nullptr) {
        cb->free(core->a, cb->data);
    }
}

// The words as one line for the log and the summary (cmd_stringify_argv).
static void job_text(const struct sessions_job_run *r, struct buf *out) {
    if (r->cmd != nullptr) {
        buf_put(out, *r->cmd);
    } else {
        sessions_stringify_argv(r->argv, r->argc, out);
    }
}

bool sessions_job_start(struct sessions_core *core, const str *argv, size_t argc, const str *cwd,
                        const struct sessions_job_callbacks *cb, uint32_t flags, uint32_t sx, uint32_t sy,
                        uint32_t *id) {
    struct sessions_job_run r = {.argv = argv, .argc = argc, .cwd = cwd, .flags = flags, .sx = sx, .sy = sy};
    return sessions_job_run(core, &r, cb, id);
}

// Where a kept job's output goes: nowhere.
#ifdef _WIN32
#define JOB_NOWHERE "NUL"
#else
#define JOB_NOWHERE "/dev/null"
#endif

static uint16_t job_u16(uint32_t v) {
    return v > UINT16_MAX ? UINT16_MAX : (uint16_t)v;
}

// A popup's world shell, an app of the world's, in a floating pane of its own sx by sy: a native
// pane in no tab, started through the registry's app starter (ORD-856). Its pane into *pane.
static bool job_floating_start(struct sessions_core *core, uint32_t id, const struct platform_spawn *spawn,
                               uint32_t sx, uint32_t sy, uint32_t *pane, struct error *err) {
    uint32_t p = sessions_pane_create(core, SESSIONS_PANE_NO_TAB, sx, sy, 0);
    struct sessions_pane *wp = sessions_core_pane(core, p);
    wp->native = true;
    wp->floating = true;
    wp->floating_job = id;
    if (sessions_native_start(core, p, spawn, err) != status_ok) {
        sessions_pane_destroy(core, p);
        return false;
    }
    *pane = p;
    return true;
}

bool sessions_job_run(struct sessions_core *core, const struct sessions_job_run *r,
                      const struct sessions_job_callbacks *cb, uint32_t *id_out) {
    struct allocator *a = core->a;
    struct sessions_jobs *j = core->objects->jobs;
    // TERM isn't set while the startup config is read.
    struct sessions_environment *env = sessions_environment_for_session(core, r->session, !core->config_finished);
    if (r->environment != nullptr) {
        sessions_environment_copy_into(r->environment, env);
    }
    uint32_t queue_id = 0;
    if ((r->flags & SESSIONS_JOB_HOLDSQUEUE) != 0) {
        j->last_queue_id++;
        if (j->last_queue_id == 0) {
            j->last_queue_id = 1;
        }
        queue_id = j->last_queue_id;
        struct buf v;
        buf_init(&v, a);
        buf_format(&v, "%u-%u", platform_process_id(), queue_id);
        sessions_environment_set(env, STR("IX_QUEUE_JOB"), 0, buf_str(&v));
        buf_drop(&v);
    } else {
        sessions_environment_unset(env, STR("IX_QUEUE_JOB"));
    }

    struct buf text;
    buf_init(&text, a);
    job_text(r, &text);
    str cwd = r->cwd == nullptr ? STR("") : *r->cwd;
    sessions_log_debug("job_run: cmd=%.*s, cwd=%.*s", (int)text.len, text.ptr, (int)cwd.len, cwd.ptr);

    if (r->cwd != nullptr) {
        sessions_environment_set(env, STR("PWD"), 0, cwd);
    }
    if ((r->flags & SESSIONS_JOB_DEFAULTSHELL) != 0) {
        struct buf link;
        buf_init(&link, a);
        sessions_shell_link(&link);
        sessions_environment_set(env, STR("SHELL"), 0, buf_str(&link));
        buf_drop(&link);
    }

    // A command line runs in the world's shell (ORD-109); words are a role call as a pane's.
    struct sessions_words words;
    if (r->cmd != nullptr) {
        sessions_shell_line_words(a, *r->cmd, &words);
    } else {
        sessions_spawn_program_words(core, r->argv, r->argc, &words);
    }
    size_t nargs = words.count > 2 ? words.count - 2 : 0;
    str *args = nargs == 0 ? nullptr : ALLOC(a, str, nargs);
    for (size_t i = 0; i < nargs; i++) {
        args[i] = buf_str(&words.words[i + 2]);
    }
    struct platform_env_var *vars;
    size_t nvars;
    sessions_environment_for_program(env, a, &vars, &nvars);
    struct platform_spawn spawn = {
        .run = platform_run_role,
        .role = words.count > 1 ? buf_str(&words.words[1]) : STR(""),
        .args = args,
        .arg_count = nargs,
        .cwd = cwd,
        .env = vars,
        .env_count = nvars,
        .hidden = true,
    };

    uint32_t id = job_next_id(core);
    platform_source_id source = sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_JOB, .n = id});
    struct platform_pty *pty = nullptr;
    struct platform_started started = {0};
    struct error err;
    bool ok;
    // The world's shell on a popup's terminal is an app of the world's, in a floating pane.
    bool floating = (r->flags & SESSIONS_JOB_PTY) != 0 && r->stdio == nullptr && sessions_words_are_shell(&words);
    uint32_t pane = 0;
    if (floating) {
        ok = job_floating_start(core, id, &spawn, r->sx, r->sy, &pane, &err);
    } else if ((r->flags & SESSIONS_JOB_PTY) != 0) {
        ok = platform_pty_open(source, &spawn, job_u16(r->sx), job_u16(r->sy), r->stdio, core->reactor->queue, &pty,
                               &started, &err) == status_ok;
    } else if ((r->flags & SESSIONS_JOB_KEPT) != 0) {
        // A kept job talks over the world's connection, not its output: its stdout and stderr go
        // nowhere, its stdin is the null device, and nothing is read (a role's output never is).
        struct platform_file nowhere;
        ok = platform_file_open(STR(JOB_NOWHERE), platform_open_write, &nowhere, &err) == status_ok;
        if (ok) {
            spawn.log = &nowhere;
            ok = platform_process_start(source, &spawn, core->reactor->queue, &started, &err) == status_ok;
            platform_file_close(&nowhere);
        }
    } else {
        // A job whose output is read into the loop: nothing ported asks for one (pipe-pane, run-shell
        // and if-shell aren't ported), and the world gives a role no stdin a job could write.
        error_set(&err, "a job's output isn't captured (pipe-pane isn't ported)");
        ok = false;
    }
    if (vars != nullptr) {
        ALLOC_DROP(a, vars, nvars);
    }
    if (args != nullptr) {
        ALLOC_DROP(a, args, nargs);
    }
    sessions_words_drop(&words);
    sessions_environment_free(a, env);
    if (!ok) {
        str why = error_text(&err);
        sessions_log_debug("job_run: %.*s", (int)why.len, why.ptr);
        buf_drop(&text);
        job_free_data(core, cb);
        return false;
    }

    struct sessions_job *job = job_insert(core, id, r->flags, cb);
    job->queue_id = queue_id;
    buf_put(&job->cmd, buf_str(&text));
    buf_drop(&text);
    if (floating) {
        job->has_floating = true;
        job->floating_pane = pane;
        sessions_log_debug("run job %u: %.*s, app in floating pane %%%u", id, (int)job->cmd.len, job->cmd.ptr, pane);
        *id_out = id;
        return true;
    }
    job->has_pid = true;
    job->pid = started.pid;
    job->has_process = true;
    job->process = started;
    job->pty = pty;
    if (pty != nullptr) {
#ifdef _WIN32
        buf_put(&job->tty, STR("conpty"));
#else
        (void)platform_pty_path(pty, &job->tty);
#endif
    }
    sessions_log_debug("run job %u: %.*s, pid %u", id, (int)job->cmd.len, job->cmd.ptr, job->pid);
    *id_out = id;
    return true;
}

bool sessions_job_start_kept(struct sessions_core *core, const str *argv, size_t argc,
                             const struct sessions_environment *env, const struct sessions_job_callbacks *cb,
                             uint32_t *id) {
    struct sessions_job_run r = {
        .argv = argv, .argc = argc, .environment = env, .flags = SESSIONS_JOB_NOWAIT | SESSIONS_JOB_KEPT};
    return sessions_job_run(core, &r, cb, id);
}

bool sessions_job_run_resident(struct sessions_core *core, str program, const str *argv, size_t argc,
                               const str *cwd, const struct sessions_job_callbacks *cb, uint32_t sx, uint32_t sy,
                               const struct lang_row *rows, size_t row_count, uint32_t *id_out) {
    uint32_t id = job_next_id(core);
    if (!job_resident_menu_start(core, program, argv, argc, cwd, sx, sy, rows, row_count, id)) {
        job_free_data(core, cb);
        return false;
    }
    struct sessions_job *job = job_insert(core, id, SESSIONS_JOB_NOWAIT, cb);
    sessions_stringify_argv(argv, argc, &job->cmd);
    job->has_menu = true;
    job->menu_sx = sx;
    job->menu_sy = sy;
    sessions_log_debug("run job %u: %.*s, menu in %.*s", id, (int)job->cmd.len, job->cmd.ptr, (int)program.len,
                       program.ptr);
    *id_out = id;
    return true;
}

void sessions_job_resident_input(struct sessions_core *core, uint32_t id, struct lang_menu_input *input) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_menu || job->menu_ended) {
        lang_free(core->a, &lang_menu_input_desc, input);
        return;
    }
    input->menu = id;
    struct lang_to_resident *m = lang_new(core->a, &lang_to_resident_desc);
    lang_to_resident_set_input(m, input);
    job_resident_send(core, m);
}

// Runs a job's update (true) or complete callback.
static void job_call(struct sessions_core *core, uint32_t id, bool update) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    sessions_job_callback *f = update ? job->cb.update : job->cb.complete;
    if (f != nullptr) {
        f(core, id, job->cb.data);
    }
}

void sessions_job_resident_draw(struct sessions_core *core, uint32_t id, const struct lang_draw *draw) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_menu || job->menu_ended) {
        sessions_log_debug("resident drew for menu %u, not open", id);
        return;
    }
    if (job->cb.draw != nullptr) {
        job->cb.draw(core, id, draw, job->cb.data);
    }
}

void sessions_job_resident_exited(struct sessions_core *core, uint32_t id, struct lang_menu_exit *exit) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_menu || job->menu_ended) {
        lang_free(core->a, &lang_menu_exit_desc, exit);
        return;
    }
    sessions_log_debug("job died %u: %.*s, menu exit %d", id, (int)job->cmd.len, job->cmd.ptr, exit->code);
    // Ended: nothing more goes to it, its close neither.
    job->menu_ended = true;
    job->has_status = true;
    job->status = (struct platform_exit_status){.kind = platform_exit_code, .code = exit->code};
    buf_put(&job->input, exit->output);
    lang_free(core->a, &lang_picker_answer_desc, job->pick);
    job->pick = exit->pick;
    exit->pick = nullptr;
    lang_free(core->a, &lang_menu_exit_desc, exit);
    job_call(core, id, false);
    sessions_job_free(core, id);
}

struct lang_picker_answer *sessions_job_resident_take_pick(struct sessions_core *core, uint32_t id) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return nullptr;
    }
    struct lang_picker_answer *pick = job->pick;
    job->pick = nullptr;
    return pick;
}

bool sessions_job_is_resident(const struct sessions_core *core, uint32_t id) {
    const struct sessions_job *job = sessions_job_get(core, id);
    return job != nullptr && job->has_menu;
}

// Takes the job out of the map and the list; nullptr for none.
static struct sessions_job *job_take(struct sessions_core *core, uint32_t id) {
    struct sessions_jobs *j = core->objects->jobs;
    struct sessions_jobs_entry e;
    if (!vt_map_remove(&j->jobs, &id, &e)) {
        return nullptr;
    }
    sessions_id_list_remove(&j->order, id);
    return e.job;
}

bool sessions_job_floating(const struct sessions_core *core, uint32_t id, uint32_t *pane) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_floating) {
        return false;
    }
    *pane = job->floating_pane;
    return true;
}

void sessions_job_floating_draw(struct sessions_core *core, uint32_t id, const struct lang_draw *draw) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_floating) {
        return;
    }
    if (job->cb.draw != nullptr) {
        job->cb.draw(core, id, draw, job->cb.data);
    }
}

void sessions_job_floating_ended(struct sessions_core *core, uint32_t id, struct platform_exit_status status) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_floating) {
        return;
    }
    sessions_log_debug("job died %u: %.*s, its app ended", id, (int)job->cmd.len, job->cmd.ptr);
    job->has_status = true;
    job->status = status;
    job->state = SESSIONS_JOB_DEAD;
    // Its app has ended: the pane goes with the job without asking it to end.
    struct sessions_pane *wp = sessions_core_pane(core, job->floating_pane);
    if (wp != nullptr) {
        sessions_native_stop(core, wp, false);
    }
    job_call(core, id, false);
    sessions_job_free(core, id);
}

bool sessions_job_floating_release(struct sessions_core *core, uint32_t id, uint32_t *pane) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_floating) {
        return false;
    }
    *pane = job->floating_pane;
    job->has_floating = false;
    struct sessions_pane *wp = sessions_core_pane(core, *pane);
    if (wp != nullptr) {
        wp->floating = false;
        wp->floating_job = 0;
    }
    job = job_take(core, id);
    sessions_log_debug("release job %u's floating pane %%%u", id, *pane);
    job_destroy(job);
    return true;
}

bool sessions_job_transfer(struct sessions_core *core, uint32_t id, bool *has_pid, uint32_t *pid, struct buf *tty,
                           struct platform_pty **pty) {
    struct sessions_job *job = job_take(core, id);
    if (job == nullptr) {
        return false;
    }
    sessions_log_debug("transfer job %u: %.*s", id, (int)job->cmd.len, job->cmd.ptr);
    *has_pid = job->has_pid;
    *pid = job->pid;
    buf_put(tty, buf_str(&job->tty));
    *pty = job->pty;
    job->pty = nullptr;
    job_destroy(job);
    return true;
}

void sessions_job_free(struct sessions_core *core, uint32_t id) {
    struct sessions_job *job = job_take(core, id);
    if (job == nullptr) {
        return;
    }
    sessions_log_debug("free job %u: %.*s", id, (int)job->cmd.len, job->cmd.ptr);
    if (job->has_menu) {
        job_resident_menu_stop(core, job);
    }
    if (job->has_floating) {
        // Its app is asked to end, and its pane goes.
        sessions_pane_destroy(core, job->floating_pane);
    }
    if (job->has_process && job->has_pid) {
        platform_job_kill(job->process.job);
    }
    if (job->pty != nullptr) {
        platform_pty_close(job->pty);
    }
    job_destroy(job);
}

void sessions_job_resize(struct sessions_core *core, uint32_t id, uint32_t sx, uint32_t sy) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    if (job->has_menu) {
        job_resident_menu_resize(core, job, sx, sy);
        return;
    }
    if (job->has_floating) {
        struct sessions_pane *wp = sessions_core_pane(core, job->floating_pane);
        if (wp != nullptr) {
            wp->sx = sx;
            wp->sy = sy;
            vt_screen_resize(&wp->base, sx, sy, false);
            sessions_native_resize(core, job->floating_pane, sx, sy, 0, 0);
        }
        return;
    }
    if ((job->flags & SESSIONS_JOB_PTY) == 0) {
        return;
    }
    sessions_log_debug("resize job %u: %ux%u", id, sx, sy);
    if (job->pty != nullptr) {
        struct error err;
        if (platform_pty_resize(job->pty, job_u16(sx), job_u16(sy), 0, 0, &err) != status_ok) {
            str why = error_text(&err);
            sessions_log_debug("resize job %u: %.*s", id, (int)why.len, why.ptr);
        }
    }
}

void sessions_job_output(struct sessions_core *core, uint32_t id, const str *data) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    if (data != nullptr) {
        buf_put(&job->input, *data);
        job_call(core, id, true);
        return;
    }
    sessions_log_debug("job error %u: %.*s, pid %u", id, (int)job->cmd.len, job->cmd.ptr, job->pid);
    if (job->state == SESSIONS_JOB_DEAD) {
        job_call(core, id, false);
        sessions_job_free(core, id);
    } else {
        job->state = SESSIONS_JOB_CLOSED;
    }
}

void sessions_job_write(struct sessions_core *core, uint32_t id, str data) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    if (job->recording) {
        buf_put(&job->recorded, data);
        return;
    }
    if (job->has_menu || job->has_floating) {
        sessions_log_debug("job %u: %zu bytes for an app, which takes typed input", id, data.len);
        return;
    }
    if (job->pty != nullptr) {
        struct error err;
        if (platform_pty_write(job->pty, data, &err) != status_ok) {
            str why = error_text(&err);
            sessions_log_debug("job %u: write: %.*s", id, (int)why.len, why.ptr);
        }
    } else if (job->has_process && job->process.input != nullptr) {
        platform_child_input_write(job->process.input, data);
        if ((job->flags & SESSIONS_JOB_KEEPWRITE) == 0) {
            platform_child_input_close(job->process.input);
        }
    }
}

bool sessions_job_output_pending(const struct sessions_core *core, uint32_t id) {
    // The child's input writes on a thread of its own; nothing is held back here.
    (void)core;
    (void)id;
    return false;
}

void sessions_job_take_input(struct sessions_core *core, uint32_t id, struct buf *out) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    buf_put(out, buf_str(&job->input));
    buf_clear(&job->input);
}

bool sessions_job_died(struct sessions_core *core, uint32_t pid, struct platform_exit_status status) {
    struct sessions_jobs *j = core->objects->jobs;
    struct sessions_job *job = nullptr;
    for (size_t i = 0; i < j->order.len; i++) {
        struct sessions_job *candidate = sessions_job_get(core, j->order.items[i]);
        if (candidate->has_pid && candidate->pid == pid) {
            job = candidate;
            break;
        }
    }
    if (job == nullptr) {
        return false;
    }
    uint32_t id = job->id;
    sessions_log_debug("job died %u: %.*s, pid %u", id, (int)job->cmd.len, job->cmd.ptr, pid);
    job->has_status = true;
    job->status = status;
    if (job->pty != nullptr) {
        platform_pty_hangup(job->pty);
    }
    // A kept job has no output to end: its process's end is its end.
    if (job->state == SESSIONS_JOB_CLOSED || (job->flags & SESSIONS_JOB_KEPT) != 0) {
        job_call(core, id, false);
        sessions_job_free(core, id);
    } else {
        job->has_pid = false;
        job->state = SESSIONS_JOB_DEAD;
    }
    return true;
}

void sessions_job_set_pane(struct sessions_core *core, uint32_t id, uint32_t id_plus_one) {
    struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr) {
        return;
    }
    job->over_pane = id_plus_one;
    if (job->has_menu && !job->menu_ended) {
        job_resident_menu_set_pane(core, id, id_plus_one);
    }
}

bool sessions_job_has_pid(const struct sessions_core *core, const uint32_t *pids, size_t count, uint32_t *over) {
    const struct sessions_jobs *j = core->objects->jobs;
    for (size_t i = 0; i < j->order.len; i++) {
        const struct sessions_job *job = sessions_job_get(core, j->order.items[i]);
        if (!job->has_pid || job->state != SESSIONS_JOB_RUNNING) {
            continue;
        }
        bool listed = false;
        for (size_t k = 0; k < count; k++) {
            if (pids[k] == job->pid) {
                listed = true;
                break;
            }
        }
        if (!listed) {
            continue;
        }
        *over = job->over_pane;
        if (*over == 0) {
            *over = job_resident_menu_over(core, job->id);
        }
        return true;
    }
    return false;
}

bool sessions_job_pid(const struct sessions_core *core, uint32_t id, uint32_t *pid) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_pid) {
        return false;
    }
    *pid = job->pid;
    return true;
}

bool sessions_job_status(const struct sessions_core *core, uint32_t id, struct platform_exit_status *status) {
    const struct sessions_job *job = sessions_job_get(core, id);
    if (job == nullptr || !job->has_status) {
        return false;
    }
    *status = job->status;
    return true;
}

void sessions_job_kill_all(struct sessions_core *core) {
    const struct sessions_jobs *j = core->objects->jobs;
    for (size_t i = 0; i < vt_map_count(&j->jobs); i++) {
        const struct sessions_jobs_entry *e = vt_map_at(&j->jobs, i);
        if (e->job->has_pid && e->job->has_process) {
            platform_job_kill(e->job->process.job);
        }
    }
}

bool sessions_job_still_running(const struct sessions_core *core) {
    const struct sessions_jobs *j = core->objects->jobs;
    for (size_t i = 0; i < vt_map_count(&j->jobs); i++) {
        const struct sessions_jobs_entry *e = vt_map_at(&j->jobs, i);
        if (((e->job->flags & SESSIONS_JOB_NOWAIT) == 0 || e->job->has_floating) &&
            e->job->state == SESSIONS_JOB_RUNNING) {
            return true;
        }
    }
    return false;
}

// A decimal number with spaces around it (Rust's trim then parse); false for anything else or
// one past max.
static bool job_parse_number(str s, bool sign, uint64_t max, bool *negative, uint64_t *out) {
    size_t start = 0;
    size_t end = s.len;
    while (start < end && (s.ptr[start] == ' ' || s.ptr[start] == '\t' || s.ptr[start] == '\n' ||
                           s.ptr[start] == '\r')) {
        start++;
    }
    while (end > start &&
           (s.ptr[end - 1] == ' ' || s.ptr[end - 1] == '\t' || s.ptr[end - 1] == '\n' || s.ptr[end - 1] == '\r')) {
        end--;
    }
    *negative = false;
    if (start < end && (s.ptr[start] == '+' || (sign && s.ptr[start] == '-'))) {
        *negative = s.ptr[start] == '-';
        start++;
    }
    if (start == end) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = start; i < end; i++) {
        char c = s.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(c - '0');
        if (v > (max - d) / 10) {
            return false;
        }
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

bool sessions_job_holds_queue(const struct sessions_core *core, str value) {
    size_t dash = str_find(value, STR("-"));
    if (dash == value.len) {
        return false;
    }
    bool negative;
    uint64_t pid;
    uint64_t id;
    if (!job_parse_number(str_slice(value, 0, dash), true, INT64_MAX, &negative, &pid)) {
        return false;
    }
    bool id_negative;
    if (!job_parse_number(str_slice(value, dash + 1, value.len), false, UINT32_MAX, &id_negative, &id)) {
        return false;
    }
    if (negative || pid != platform_process_id() || id == 0) {
        return false;
    }
    const struct sessions_jobs *j = core->objects->jobs;
    for (size_t i = 0; i < vt_map_count(&j->jobs); i++) {
        const struct sessions_jobs_entry *e = vt_map_at(&j->jobs, i);
        if (e->job->queue_id == id) {
            return true;
        }
    }
    return false;
}

void sessions_job_summary(const struct sessions_core *core, bool blank, struct buf **lines, size_t *count) {
    const struct sessions_jobs *j = core->objects->jobs;
    size_t n = j->order.len + (blank && j->order.len != 0 ? 1 : 0);
    *count = n;
    *lines = n == 0 ? nullptr : ALLOC(core->a, struct buf, n);
    size_t at = 0;
    for (size_t i = 0; i < j->order.len; i++) {
        if (blank) {
            buf_init(&(*lines)[at], core->a);
            at++;
            blank = false;
        }
        const struct sessions_job *job = sessions_job_get(core, j->order.items[i]);
        int32_t status = 0;
        if (job->has_status) {
            switch (job->status.kind) {
            case platform_exit_code:
                status = job->status.code << 8;
                break;
            case platform_exit_signal:
                status = job->status.code;
                break;
            }
        }
        int fd = job->pty != nullptr || job->has_process ? 0 : -1;
        struct buf *line = &(*lines)[at];
        at++;
        buf_init(line, core->a);
        buf_format(line, "Job %zu: %.*s [fd=%d, pid=%lld, status=%d]", i, (int)job->cmd.len, job->cmd.ptr, fd,
                   job->has_pid ? (long long)job->pid : -1LL, status);
    }
}

uint32_t sessions_job_insert_recording(struct sessions_core *core) {
    uint32_t id = job_next_id(core);
    struct sessions_job *job = job_insert(core, id, SESSIONS_JOB_NOWAIT, nullptr);
    job->recording = true;
    return id;
}

str sessions_job_recorded(const struct sessions_core *core, uint32_t id) {
    const struct sessions_job *job = sessions_job_get(core, id);
    return job == nullptr ? STR("") : buf_str(&job->recorded);
}
