// The server's loop and start (server.h): the sessions role, its socket, the loop that hands each
// input to its owner and then runs the queue and draws, a client's connection accepted, a child's
// exit, the signals, and the end.
//
// From tmux's server.c and tmux.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/server.h"

#include "sessions/acl.h"
#include "sessions/cfg.h"
#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/dispatch.h"
#include "sessions/draw.h"
#include "sessions/environment.h"
#include "sessions/events.h"
#include "sessions/file.h"
#include "sessions/format_time.h"
#include "sessions/ids.h"
#include "vt/image.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/key_bindings.h"
#include "sessions/log.h"
#include "sessions/low.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/proto.h"
#include "sessions/door.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/session.h"
#include "sessions/start.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

#include "platform/core.h"
#include "platform/crash.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/jobs.h"
#include "platform/process.h"
#include "platform/reactor.h"
#include "platform/signal.h"
#include "platform/thread.h"
#include "platform/tty.h"

#include "language.h"

// Inputs handled in one pass of the loop before the queue, redraws and output run.
#define SERVER_PASS_INPUTS 256
// The hourly tidy (server_tidy_event).
#define SERVER_TIDY_MS 3600000u

// The entry's registration (every piece and the built-ins), run as the server starts.
static void (*server_register)(struct sessions_core *core);

void sessions_set_register(void (*f)(struct sessions_core *core)) {
    server_register = f;
}

str sessions_socket_path(const struct sessions_core *core) {
    return buf_str(&core->server->socket_path);
}

str sessions_version(void) {
    return STR(SESSIONS_VERSION);
}

// ---- the platform's upward calls

static void server_upcall_fatal(str text) {
    sessions_log_fatalx(text);
}

static uint32_t server_upcall_level(void) {
    int32_t level = sessions_log_level();
    return level > 0 ? (uint32_t)level : 0;
}

static void server_upcall_crashed(const struct platform_crash_facts *facts) {
    sessions_client_hooks_crashed(str_from(facts->what));
}

static void server_upcall_fields(enum logline_level level, str message, const struct platform_log_field *fields,
                                 size_t count) {
    // platform's fields are logline's: key and value.
    struct logline_field own[16];
    size_t n = count < 16 ? count : 16;
    for (size_t i = 0; i < n; i++) {
        own[i] = (struct logline_field){.key = fields[i].key, .value = fields[i].value};
    }
    sessions_log_platform_fields(level, message, own, n);
}

// Hands the platform its upward calls, first thing in either role (platform.c's table): its lines
// go to this process's log, its debug lines to the -v log, the -v count it passes on to a server
// it launches, and fatal and a crash end as sessions' own. Then the crash handlers, Windows' full
// speed and the console in UTF-8, as tmux.c main set for every role.
static void server_platform_upcalls(void) {
    static const struct platform_upcalls calls = {
        .log = sessions_log_platform_line,
        .log_fields = server_upcall_fields,
        .debug = sessions_log_debug_line,
        .log_level = server_upcall_level,
        .fatal = server_upcall_fatal,
        .crashed = server_upcall_crashed,
    };
    platform_set_upcalls(&calls);
    platform_crash_install();
    platform_full_speed();
    platform_tty_init_utf8();
}

// ---- the socket

// The world's socket (mod.rs socket_path): -S, -L, the world IX names, the world that claims this
// process, or "default".
STATUS static enum status server_socket_path(const struct sessions_start_options *o, struct buf *out,
                                             struct error *err) {
    if (o->has_path) {
        buf_put(out, buf_str(&o->path));
        return status_ok;
    }
    if (o->has_label) {
        return sessions_make_label(buf_str(&o->label), out, err);
    }
    struct platform_caller_facts f;
    platform_caller_facts(alloc_heap(), &f);
    if (lang_world_in(buf_str(&f.ix), out)) {
        platform_caller_facts_drop(&f);
        return status_ok;
    }
    struct lang_caller_facts facts = {
        .tty = buf_str(&f.tty),
        .working_directory = buf_str(&f.working_directory),
        .parent_pids = {f.parent_pids.items, f.parent_pids.len},
        .pid = f.pid,
    };
    struct lang_mine mine = {0};
    struct lang_world_error werr;
    enum status st;
    if (lang_world_connect_caller(alloc_heap(), buf_str(&f.ix), &facts, &mine, &werr) == status_ok) {
        st = sessions_make_label(buf_str(&mine.name), out, err);
        lang_mine_drop(&mine);
    } else {
        st = sessions_make_label(STR("default"), out, err);
    }
    platform_caller_facts_drop(&f);
    return st;
}

void sessions_server_update_socket(struct sessions_core *core) {
#ifdef _WIN32
    (void)core;
#else
    bool n = false;
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (e->session->attached != 0) {
            n = true;
        }
    }
    int8_t now = n ? 1 : 0;
    if (core->server->socket_attached == now) {
        return;
    }
    // The socket's execute bits said whether a session is attached (tmux's ls -l mark): the
    // platform has no call to change a file's mode, so only the state is kept (ORD-340).
    core->server->socket_attached = now;
#endif
}

// A build handed over serves under the name the build before gave its world (-S), which that build
// may have named otherwise. It serves under this build's own name for the same label, where the
// world's language dials it, and closes the one carried over; when the two are the same nothing
// moves (server_own_endpoint).
static void server_own_endpoint(struct sessions_core *core) {
    struct sessions_server_state *s = core->server;
    struct buf old;
    buf_init(&old, core->a);
    buf_put(&old, buf_str(&s->socket_path));
    struct buf own;
    buf_init(&own, core->a);
    struct error err;
    if (sessions_make_label(sessions_socket_label(buf_str(&old)), &own, &err) != status_ok) {
        sessions_log_debug("upgrade: no socket of this build's for %.*s: %s", (int)old.len, old.ptr, err.text);
    } else if (!str_eq(buf_str(&own), buf_str(&old))) {
        sessions_log_debug("upgrade: serving at %.*s, not %.*s", (int)own.len, own.ptr, (int)old.len, old.ptr);
        struct sessions_log_field fields[] = {
            {STR("step"), STR("serving under this build's name"), false},
            {STR("at"), buf_str(&own), false},
            {STR("not"), buf_str(&old), false},
        };
        sessions_log_event(STR("upgrade-server takes over"), fields, 3);
        bool moved = false;
#ifdef _WIN32
        if (platform_listener_rename(s->listener, buf_str(&own), &err) == status_ok) {
            moved = true;
        } else {
            sessions_log_debug("upgrade: can't make the pipes for %.*s: %s", (int)own.len, own.ptr, err.text);
        }
#else
        struct platform_queue *q = platform_reactor_sender(core->reactor);
        struct platform_listener *l = nullptr;
        if (platform_listener_listen(buf_str(&own), q, &l, &err) == status_ok) {
            platform_listener_free(s->listener);
            s->listener = l;
            (void)platform_file_remove(buf_str(&old), &err);
            moved = true;
        } else {
            sessions_log_debug("upgrade: %s", err.text);
        }
        platform_queue_unref(q);
#endif
        if (moved) {
            buf_clear(&s->socket_path);
            buf_put(&s->socket_path, buf_str(&own));
            sessions_log_set_socket(buf_str(&own));
        }
    }
    buf_drop(&own);
    buf_drop(&old);
}

#ifndef _WIN32
// The socket made again (SIGUSR1 on Unix: recreate_socket).
static void server_recreate_socket(struct sessions_core *core) {
    struct sessions_server_state *s = core->server;
    if (s->listener == nullptr) {
        return;
    }
    platform_listener_free(s->listener);
    s->listener = nullptr;
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct error err;
    if (platform_listener_listen(buf_str(&s->socket_path), q, &s->listener, &err) == status_ok) {
        sessions_server_update_socket(core);
    } else {
        sessions_log_debug("error creating server socket for %.*s (%s)", (int)s->socket_path.len,
                           s->socket_path.ptr, err.text);
    }
    platform_queue_unref(q);
}
#endif

// ---- the start

// key-table: every client goes back to its default table (options_push_changes).
static void server_option_applied(struct sessions_core *core, const struct sessions_event *event, void *data) {
    (void)data;
    if (event->kind != SESSIONS_EVENT_OPTION_APPLIED || !str_eq(event->option_applied.name, STR("key-table"))) {
        return;
    }
    size_t n = vt_map_count(&core->clients);
    uint32_t *ids = n > 0 ? ALLOC(core->a, uint32_t, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        ids[i] = ((const struct sessions_core_client_entry *)vt_map_at(&core->clients, i))->id;
    }
    for (size_t i = 0; i < n; i++) {
        sessions_client_set_key_table(core, ids[i], nullptr);
    }
    if (ids != nullptr) {
        ALLOC_DROP(core->a, ids, n);
    }
}

// The global environment is the server's own (tmux.c main's environ loop): PWD is the folder it
// runs in. Then the global options at their defaults and the hand-over's record of them, and the
// editor's keys (tmux_options_init, tmux_main). No shell is read: the world's is the only one.
static void server_init(struct sessions_core *core) {
    struct platform_env_snapshot env;
    platform_env_snapshot(core->a, &env);
    for (size_t i = 0; i < env.len; i++) {
        sessions_environment_set(core->environment, env.vars[i].name, 0, env.vars[i].value);
    }
    platform_env_snapshot_drop(&env);
    struct buf cwd;
    buf_init(&cwd, core->a);
    if (sessions_find_cwd(&cwd)) {
        sessions_environment_set(core->environment, STR("PWD"), 0, buf_str(&cwd));
    }
    buf_drop(&cwd);
    sessions_options_fill_globals(core);
    struct buf editor;
    buf_init(&editor, core->a);
    if (platform_env(platform_env_visual, &editor) || platform_env(platform_env_editor, &editor)) {
        struct sessions_place server = {SESSIONS_PLACE_SERVER, 0};
        sessions_options_set_string(core, server, STR("editor"), false, buf_str(&editor));
        str name = buf_str(&editor);
        size_t start = 0;
        for (size_t i = 0; i < name.len; i++) {
            if (name.ptr[i] == '/') {
                start = i + 1;
            }
        }
        name = str_slice(name, start, name.len - start);
        // MODEKEY_VI or MODEKEY_EMACS.
        int64_t keys = str_find(name, STR("vi")) != name.len ? 1 : 0;
        sessions_options_set_number(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                    STR("status-keys"), keys);
        sessions_options_set_number(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_TAB, 0}, STR("mode-keys"),
                                    keys);
    }
    buf_drop(&editor);
    sessions_options_upgrade_baseline(core);
    sessions_registry_listen(core->registry, (struct sessions_listener){server_option_applied, nullptr});
}

// What the queue delivers to the server.
static void server_outlet_print(struct sessions_core *core, uint32_t client, str text) {
    sessions_client_print(core, &client, true, text);
}

static void server_outlet_error(struct sessions_core *core, uint32_t client, str text) {
    struct buf line;
    buf_init(&line, core->a);
    buf_put(&line, text);
    buf_put_byte(&line, '\n');
    sessions_file_error(core, &client, buf_str(&line));
    buf_drop(&line);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->retval = 1;
    }
}

static void server_outlet_failed(struct sessions_core *core, const str *command, str message) {
    (void)core;
    struct sessions_log_field fields[] = {
        {STR("command"), command != nullptr ? *command : STR(""), command == nullptr},
        {STR("error"), message, false},
    };
    sessions_log_message(STR("command failed"), fields, 2);
}

static const struct sessions_queue_outlet server_outlet = {
    .print = server_outlet_print,
    .error = server_outlet_error,
    .status = sessions_status_message_set,
    .message = sessions_server_add_message,
    .config_cause = sessions_cfg_add_cause,
    .failed = server_outlet_failed,
    .restore_hold = sessions_restore_set_hold,
    .changed = sessions_restore_set_changed,
};

// The server's start (server_start): the socket (or the move's), the loop, and the end. Its exit
// status.
static int32_t server_start(struct sessions_start_options *o, str path) {
    sessions_log_set_socket(path);
    sessions_log_set_crash_hook(sessions_client_hooks_crashed);
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct sessions_server_state *s = core->server;
    buf_put(&s->socket_path, path);
    s->client_flags = o->flags;
    s->keep_empty = o->keep_empty;
    for (size_t i = 0; i < o->config_files.len; i++) {
        platform_buf_list_push(&s->cfg_files, buf_str(&o->config_files.items[i]));
    }
    s->cfg_quiet = !o->config_named;
    // Started by a move to a new build (--upgrade).
    bool handed = o->has_upgrade;
    if (server_register != nullptr) {
        server_register(core);
    }
    core->registry->gate = sessions_low_gate;
    core->queue->has_outlet = true;
    core->queue->outlet = server_outlet;
    server_init(core);
    // The world's built-in bindings, kept as each table's defaults (key_bindings_init, before a
    // handover is read or a client comes).
    sessions_key_bindings_init(core, handed);
    sessions_log_open(STR("server"));
    // At -vv every byte a terminal is sent goes to tmux-out-<pid>.log too.
    if (sessions_log_level() > 1) {
        sessions_tty_out_create_log();
    }
    sessions_log_debug("server started (%u): version %s, socket %.*s, protocol %u", platform_process_id(),
                       SESSIONS_VERSION, (int)path.len, path.ptr, SESSIONS_PROTOCOL_VERSION);

    struct buf cause;
    buf_init(&cause, core->a);
    if (handed) {
        if (core->registry->restore != nullptr) {
            (void)core->registry->restore(core, buf_str(&o->upgrade));
        }
        if (s->listener != nullptr) {
            server_own_endpoint(core);
        } else {
            buf_put(&cause, STR("can't take the server over"));
        }
    } else {
        struct platform_queue *q = platform_reactor_sender(core->reactor);
        struct error err;
        if (platform_listener_listen(path, q, &s->listener, &err) != status_ok) {
            buf_format(&cause, "error creating server socket for %.*s (%s)", (int)path.len, path.ptr, err.text);
        }
        platform_queue_unref(q);
    }
    if (s->listener != nullptr) {
        sessions_server_update_socket(core);
    }
    // A server a person started in the foreground keeps serving with no session; one a client
    // launched (its starter's pipe, --listening, or a starter reading stdout, --launched) ends
    // with its last session.
#ifdef _WIN32
    bool keep = o->keep_empty;
#else
    bool keep = !(o->launched || o->has_listening) || o->keep_empty;
#endif
    if (keep) {
        sessions_options_set_number(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0}, STR("exit-empty"), 0);
    } else {
        // Its first session is its starter's command, still to come: the world's own apps wake the
        // loop as they start, before the starter connects, and would find it empty.
        s->awaits_starter = true;
    }
    if (cause.len > 0) {
        struct error err;
        error_set(&err, "%.*s\n", (int)cause.len, cause.ptr);
        (void)platform_stderr_write(error_text(&err), &err);
        buf_drop(&cause);
        sessions_core_drop(core);
        return 1;
    }
    buf_drop(&cause);
    platform_reactor_timer(core->reactor,
                           sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER,
                                                                           SESSIONS_TIMER_CLIENT_TIDY, 0}),
                           SERVER_TIDY_MS);
    sessions_acl_init(core);
    struct sessions_event started = {.kind = SESSIONS_EVENT_SERVER_STARTED};
    started.server_started.handed_over = handed;
    sessions_core_raise(core, &started);
    struct sessions_event listening = {.kind = SESSIONS_EVENT_LISTENING};
    sessions_core_raise(core, &listening);
    // The starter waits to hear it listens: on its pipe (--listening) or stdout (--launched).
    if (o->has_listening) {
        struct platform_file w;
        if (platform_inherited_writer(o->listening, &w)) {
            struct error err;
            (void)platform_file_write_all(w, STR("listening\n"), &err);
            platform_file_close(&w);
        }
    } else if (o->launched) {
        struct error err;
        (void)platform_stdout_write(STR("listening\n"), &err);
    }
    if (handed) {
        struct sessions_log_field fields[] = {
            {STR("step"), STR("listening"), false},
            {STR("at"), buf_str(&s->socket_path), false},
        };
        sessions_log_event(STR("upgrade-server takes over"), fields, 2);
    }
    sessions_log_debug("server loop enter");
    for (;;) {
        struct platform_input in = platform_reactor_next(core->reactor);
        sessions_server_handle(core, &in);
        // What else waits, but one pass's worth at most (libevent ran the events active at the
        // pass, then the loop callback): a pane flooding output never empties the queue.
        for (size_t i = 0; i < SERVER_PASS_INPUTS; i++) {
            if (!platform_reactor_try_next(core->reactor, &in)) {
                break;
            }
            sessions_server_handle(core, &in);
        }
        if (sessions_server_loop(core)) {
            break;
        }
    }
    sessions_log_debug("server loop exit");
    sessions_job_kill_all(core);
    sessions_status_prompt_save_history(core);
    if (s->listener != nullptr) {
        platform_listener_free(s->listener);
        s->listener = nullptr;
    }
#ifdef _WIN32
    platform_jobs_end_all();
#endif
    struct sessions_event ending = {.kind = SESSIONS_EVENT_SERVER_ENDING};
    // Why it ended, as the C's EVENT_SERVER_ENDING text: what flight's line says.
    ending.server_ending.why = s->exit ? STR("told to exit") : STR("its last session closed");
    sessions_core_raise(core, &ending);
    sessions_core_drop(core);
    return 0;
}

// Prints text to stdout or stderr.
static void server_say(str text, bool to_stderr) {
    struct error err;
    if (to_stderr) {
        (void)platform_stderr_write(text, &err);
    } else {
        (void)platform_stdout_write(text, &err);
    }
}

// Parses the command line both roles start from: -1 to go on, else the status to exit with.
static int32_t server_parse(const str *args, size_t count, struct sessions_start_options *o) {
    struct error err;
    if (sessions_start_parse(args, count, o, &err) != status_ok) {
        server_say(error_text(&err), true);
        return 1;
    }
    if (o->has_exit) {
        server_say(buf_str(&o->exit_text), false);
        return o->exit_status;
    }
    return -1;
}

int32_t sessions_run(const str *args, size_t count, str log_path) {
    server_platform_upcalls();
    sessions_log_open_record(log_path);
    struct sessions_start_options o;
    sessions_start_options_init(&o, alloc_heap());
    int32_t status = server_parse(args, count, &o);
    if (status < 0) {
        o.flags |= SESSIONS_CLIENT_NOFORK;
        struct buf path;
        buf_init(&path, alloc_heap());
        struct error err;
        if (server_socket_path(&o, &path, &err) != status_ok) {
            struct buf line;
            buf_init(&line, alloc_heap());
            buf_format(&line, "%s\n", err.text);
            server_say(buf_str(&line), true);
            buf_drop(&line);
            status = 1;
        } else {
            for (int32_t i = 0; i < o.verbose; i++) {
                sessions_log_add_level();
            }
            status = server_start(&o, buf_str(&path));
        }
        buf_drop(&path);
    }
    sessions_start_options_drop(&o);
    sessions_log_end();
    return status;
}

int32_t sessions_command(const str *args, size_t count, str log_path) {
    server_platform_upcalls();
    sessions_log_open_record(log_path);
    struct sessions_start_options o;
    sessions_start_options_init(&o, alloc_heap());
    int32_t status = server_parse(args, count, &o);
    if (status < 0 && (o.flags & SESSIONS_CLIENT_NOFORK) != 0) {
        sessions_start_options_drop(&o);
        return sessions_run(args, count, log_path);
    }
    if (status < 0) {
        for (int32_t i = 0; i < o.verbose; i++) {
            sessions_log_add_level();
        }
        struct buf path;
        buf_init(&path, alloc_heap());
        struct error err;
        if (server_socket_path(&o, &path, &err) != status_ok) {
            struct buf line;
            buf_init(&line, alloc_heap());
            buf_format(&line, "%s\n", err.text);
            server_say(buf_str(&line), true);
            buf_drop(&line);
            status = 1;
        } else {
            status = sessions_cli_main(&o, buf_str(&path));
        }
        buf_drop(&path);
    }
    sessions_start_options_drop(&o);
    sessions_log_end();
    return status;
}

// ---- the loop

// A timer fired: the server's own, or the objects', or another area's (by its kind).
static void server_timer(struct sessions_core *core, platform_source_id id) {
    struct sessions_source src;
    if (!sessions_source_decode(id, &src) || src.kind != SESSIONS_SOURCE_TIMER) {
        return;
    }
    uint8_t kind = src.timer_kind;
    uint32_t n = src.n;
    switch (kind) {
    case SESSIONS_TIMER_CLIENT_REPEAT:
        sessions_client_repeat_timer(core, n);
        return;
    case SESSIONS_TIMER_CLIENT_CLICK:
        sessions_client_click_timer(core, n);
        return;
    case SESSIONS_TIMER_CLIENT_HOLD:
        sessions_client_hold_timer(core, n);
        return;
    case SESSIONS_TIMER_CLIENT_OVERLAY:
        sessions_client_clear_overlay(core, n);
        return;
    case SESSIONS_TIMER_CLIENT_TIDY:
        sessions_server_tidy(core);
        return;
    case SESSIONS_TIMER_CLIENT_PANE_RESIZE:
        sessions_server_resize_timer(core, n);
        return;
    case SESSIONS_TIMER_CLIENT_REDRAW:
        sessions_log_debug("redraw timer fired");
        core->server->redraw_deferred = false;
        return;
    case SESSIONS_TIMER_CLIENT_ACCEPT:
        return;
    case SESSIONS_TIMER_TAB_OFFSET:
        sessions_tty_update_window_offset(core, n);
        return;
    default:
        break;
    }
    // Each area's kinds: the objects 1-6, the queue's delay 16, the UI 16-19, restore 20-24, copy
    // mode's drag 25, flight 32 and other pieces' through the registry, the terminal 0x70-0x7f.
    if (kind >= 1 && kind <= 6) {
        sessions_objects_timer(core, kind, n);
    } else if (kind == SESSIONS_TIMER_QUEUE_DELAY && sessions_queue_timer(core, n)) {
        return;
    } else if (kind >= 16 && kind <= 19) {
        sessions_ui_timer(core, kind, n);
    } else if (kind >= 20 && kind <= 24) {
        sessions_restore_set_timer(core, kind, n);
    } else if (kind == SESSIONS_TIMER_COPY_DRAG) {
        sessions_copy_drag_timer(core, n);
    } else if (kind >= 0x70 && kind <= 0x7f) {
        sessions_tty_timer(core, kind, n);
    } else {
        for (size_t i = 0; i < core->registry->timers.len; i++) {
            const struct sessions_registry_timer *t = &core->registry->timers.items[i];
            if (t->kind == kind) {
                t->fire(core, n);
                return;
            }
        }
        sessions_log_debug("a timer of kind %u (%u) has no owner here", kind, n);
    }
}

void sessions_server_tidy(struct sessions_core *core) {
    // Formats run no #() jobs (they only draw), so there are none to tidy (server_tidy_event).
    platform_reactor_timer(core->reactor,
                           sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER,
                                                                           SESSIONS_TIMER_CLIENT_TIDY, 0}),
                           SERVER_TIDY_MS);
}

// A signal (server_signal).
static void server_signal(struct sessions_core *core, int32_t sig) {
    sessions_log_debug("server_signal: %d", sig);
    switch (sig) {
    case PLATFORM_SIGINT:
    case PLATFORM_SIGTERM:
        core->server->exit = true;
        sessions_server_send_exit(core);
        return;
    case PLATFORM_SIGUSR1: {
#ifdef _WIN32
        // What a pane runs changed (its job told the naming thread).
        size_t n = vt_map_count(&core->sessions);
        uint32_t *ids = n > 0 ? ALLOC(core->a, uint32_t, n) : nullptr;
        for (size_t i = 0; i < n; i++) {
            ids[i] = ((const struct sessions_core_session_entry *)vt_map_at(&core->sessions, i))->id;
        }
        for (size_t i = 0; i < n; i++) {
            sessions_server_status_session(core, ids[i]);
        }
        if (ids != nullptr) {
            ALLOC_DROP(core->a, ids, n);
        }
#else
        server_recreate_socket(core);
        sessions_server_update_socket(core);
#endif
        return;
    }
#ifndef _WIN32
    case PLATFORM_SIGUSR2:
        sessions_log_toggle(STR("server"));
        return;
#endif
    default:
        return;
    }
}

void sessions_server_handle(struct sessions_core *core, struct platform_input *in) {
    switch (in->kind) {
    case platform_input_connected: {
        if (core->server->listener != nullptr) {
            platform_listener_connection_handled(core->server->listener);
        }
        sessions_server_accept(core, platform_input_take_connection(in));
        break;
    }
    case platform_input_client_frame: {
        struct sessions_source src;
        if (sessions_source_decode(platform_input_source(in), &src) && src.kind == SESSIONS_SOURCE_CLIENT) {
            struct sessions_client *c = sessions_core_client(core, src.n);
            if (c != nullptr) {
                if (c->has_peer) {
                    platform_connection_frame_handled(c->peer.conn);
                }
                const struct platform_bytes *b = platform_input_bytes(in);
                str bytes = {(const char *)b->ptr, b->len};
                sessions_dispatch_read(core, src.n, b->end ? nullptr : &bytes);
            }
        }
        break;
    }
    case platform_input_pane_output:
    case platform_input_job_output: {
        // A terminal's output: a pane's, or a job's that runs on a terminal (a popup's).
        struct sessions_source src;
        if (sessions_source_decode(platform_input_source(in), &src)) {
            const struct platform_bytes *b = platform_input_bytes(in);
            str bytes = {(const char *)b->ptr, b->len};
            const str *data = b->end ? nullptr : &bytes;
            if (src.kind == SESSIONS_SOURCE_PANE && in->kind == platform_input_pane_output) {
                sessions_pane_output(core, src.n, data);
            } else if (src.kind == SESSIONS_SOURCE_JOB) {
                sessions_job_output(core, src.n, data);
            }
        }
        break;
    }
    case platform_input_exited:
        sessions_server_child_exited(core, platform_input_exited_pid(in), platform_input_exit_status(in));
        break;
    case platform_input_timer:
        server_timer(core, platform_input_timer_id(in));
        break;
    case platform_input_global_key: {
        bool has_foreground = false;
        uint32_t foreground = 0;
        uint64_t at = 0;
        uint64_t key = platform_input_key(in, &has_foreground, &foreground, &at);
        sessions_key_bindings_global(core, key, has_foreground, foreground);
        break;
    }
    case platform_input_signal:
        server_signal(core, platform_input_signal_number(in));
        break;
    case platform_input_wake:
    // Only the world's shell's programs are stopped (platform_shell_start); the core starts none
    // through it yet.
    case platform_input_stopped:
        break;
    }
    platform_input_free(in);
}

// Clients whose peer was marked bad go once marked (proc_event_cb's PEER_BAD): what they were sent
// is already written.
static void server_reap_peers(struct sessions_core *core) {
    size_t n = vt_map_count(&core->clients);
    if (n == 0) {
        return;
    }
    uint32_t *bad = ALLOC(core->a, uint32_t, n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_peer && e->client->peer.bad) {
            bad[count++] = e->id;
        }
    }
    for (size_t i = 0; i < count; i++) {
        sessions_client_lost(core, bad[i]);
    }
    ALLOC_DROP(core->a, bad, n);
}

static void server_take_report(void *arg, str text) {
    sessions_server_add_message(arg, text);
}

bool sessions_server_loop(struct sessions_core *core) {
    struct sessions_event pass = {.kind = SESSIONS_EVENT_LOOP_PASS};
    sessions_core_raise(core, &pass);
    // What the apps in process sent since the last pass (door.h).
    sessions_door_run(core);
    sessions_file_run_done(core);
    sessions_queue_run(core);
    sessions_server_client_loop(core);
    // Pictures gone since the last pass: the dialect tells each terminal holding one to drop it
    // (draw_dialect_drop, which the C called as each went).
    uint32_t *dropped = nullptr;
    size_t ndropped = vt_take_dropped_pictures(core->a, &dropped);
    if (core->registry->dialect != nullptr) {
        for (size_t i = 0; i < ndropped; i++) {
            sessions_draw_dialect_drop(core, dropped[i]);
        }
    }
    if (dropped != nullptr) {
        ALLOC_DROP(core->a, dropped, ndropped);
    }
    // What was drawn goes out to each client's terminal.
    sessions_tty_write_all(core);
    struct sessions_event done = {.kind = SESSIONS_EVENT_LOOP_DONE};
    sessions_core_raise(core, &done);
    sessions_log_raise_errors(core);
    // A time format strftime couldn't expand, said once in the messages (win32-strftime.sh).
    sessions_format_take_reports(server_take_report, core);
    server_reap_peers(core);
    sessions_client_free_unreferenced(core);

    struct sessions_place server = {SESSIONS_PLACE_SERVER, 0};
    int64_t exit_empty = sessions_options_get_number(core, server, STR("exit-empty"));
    int64_t exit_unattached = sessions_options_get_number(core, server, STR("exit-unattached"));
    if ((exit_empty == 0 || core->server->awaits_starter) && !core->server->exit) {
        return false;
    }
    if (exit_unattached == 0 && vt_map_count(&core->sessions) != 0) {
        return false;
    }
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_session) {
            return false;
        }
    }
    // No attached clients, so the server ends once the waiting ones have gone.
    sessions_channel_flush(core);
    if (vt_map_count(&core->clients) != 0) {
        return false;
    }
    if (sessions_job_still_running(core)) {
        return false;
    }
    sessions_log_debug("server_loop: exiting (exit-empty=%lld exit-unatt=%lld sessions=%d server_exit=%d)",
                       (long long)exit_empty, (long long)exit_unattached,
                       vt_map_count(&core->sessions) != 0 ? 1 : 0, core->server->exit ? 1 : 0);
    return true;
}

void sessions_server_send_exit(struct sessions_core *core) {
    // No new client from here: the listener goes now, so a client starting the next server finds
    // none and launches its own, rather than connecting to this one while it ends.
    if (core->server->listener != nullptr) {
        platform_listener_free(core->server->listener);
        core->server->listener = nullptr;
    }
    sessions_restore_set_stop(core);
    sessions_channel_flush(core);
    size_t n = vt_map_count(&core->clients);
    uint32_t *ids = n > 0 ? ALLOC(core->a, uint32_t, n) : nullptr;
    for (size_t i = 0; i < n; i++) {
        ids[i] = ((const struct sessions_core_client_entry *)vt_map_at(&core->clients, i))->id;
    }
    for (size_t i = 0; i < n; i++) {
        struct sessions_client *c = sessions_core_client(core, ids[i]);
        if (c == nullptr) {
            continue;
        }
        // A tool's connection speaks no MSG_EXIT and may be waiting for this very request's
        // answer: it is closed now.
        if (sessions_client_has(c, SESSIONS_CLIENT_SUSPENDED | SESSIONS_CLIENT_TOOL)) {
            sessions_client_lost(core, ids[i]);
        } else {
            c->flags |= SESSIONS_CLIENT_EXIT;
            c->exit_type = SESSIONS_CLIENT_EXIT_SHUTDOWN;
        }
        c = sessions_core_client(core, ids[i]);
        if (c != nullptr) {
            c->has_session = false;
        }
    }
    if (ids != nullptr) {
        ALLOC_DROP(core->a, ids, n);
    }
    size_t ns = vt_map_count(&core->sessions);
    uint32_t *sessions = ns > 0 ? ALLOC(core->a, uint32_t, ns) : nullptr;
    for (size_t i = 0; i < ns; i++) {
        sessions[i] = ((const struct sessions_core_session_entry *)vt_map_at(&core->sessions, i))->id;
    }
    for (size_t i = 0; i < ns; i++) {
        sessions_session_destroy(core, sessions[i], true, "server_send_exit");
    }
    if (sessions != nullptr) {
        ALLOC_DROP(core->a, sessions, ns);
    }
}

void sessions_server_accept(struct sessions_core *core, struct platform_connection *conn) {
    if (core->server->exit) {
        platform_connection_close(conn);
        platform_connection_free(conn);
        return;
    }
    bool low = platform_connection_low_trust(conn);
    core->server->awaits_starter = false;
    // The connection is read into the loop under its client's number (proc_add_peer's event): the
    // client is made first, then its connection started as that source.
    uint32_t id = sessions_client_create(core, conn);
    platform_source_id source = sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_CLIENT, 0, id});
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct error err;
    enum status st = platform_connection_start(conn, source, q, &err);
    platform_queue_unref(q);
    if (st != status_ok) {
        sessions_log_debug("client %u can't be read (%s)", id, err.text);
        platform_connection_close(conn);
        sessions_client_lost(core, id);
        return;
    }
    struct sessions_client *c = sessions_core_client(core, id);
    if (low) {
        c->flags |= SESSIONS_CLIENT_LOWTRUST;
        c->low_trust = true;
        sessions_log_debug("client %u is below the server's integrity level", id);
    }
    if (!sessions_acl_join(core, id)) {
        c = sessions_core_client(core, id);
        if (c != nullptr) {
            c->has_exit_message = true;
            buf_clear(&c->exit_message);
            buf_put(&c->exit_message, STR("access not allowed"));
            c->flags |= SESSIONS_CLIENT_EXIT;
        }
    }
}

// The program a pane's words run, as a log line names it: the first word of several, else the
// shell.
static str server_pane_program(const struct sessions_pane *p) {
    if (p->nwords > 1) {
        return buf_str(&p->words[0]);
    }
    return p->has_shell ? buf_str(&p->shell) : STR("");
}

// What a pane's exit says in the message log and tmux's log, if anything (server_child_exited).
static void server_pane_exited(struct sessions_core *core, uint32_t wp, struct platform_exit_status status) {
    struct sessions_event ev = {.kind = SESSIONS_EVENT_PANE_EXITED};
    ev.pane = wp;
    sessions_core_raise(core, &ev);
    struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p == nullptr) {
        return;
    }
    p->status = status;
    p->flags |= SESSIONS_PANE_STATUSREADY;
    bool asks = sessions_pane_asks_relaunch(core, wp);
    str program = server_pane_program(p);
    str cwd = p->has_cwd ? buf_str(&p->cwd) : STR("");
    bool closing = (p->flags & SESSIONS_PANE_CLOSING) != 0;
    bool drew = (p->flags & SESSIONS_PANE_DREW) != 0;
    // A pane asked to close, or relaunched onto a new release, is expected to end.
    bool expected = closing || (asks && drew);
    bool failed = status.kind == platform_exit_signal || status.code != 0;
    if (!expected && failed) {
        bool by_signal = status.kind == platform_exit_signal;
        struct buf message;
        buf_init(&message, core->a);
        buf_format(&message, "pane %%%u (%.*s in %.*s) %s %d", wp, (int)program.len, program.ptr, (int)cwd.len,
                   cwd.ptr, by_signal ? "ended by signal" : "exited with status", status.code);
        struct buf pane;
        buf_init(&pane, core->a);
        buf_format(&pane, "%%%u", wp);
        struct buf n;
        buf_init(&n, core->a);
        buf_format(&n, "%d", status.code);
        struct sessions_log_field fields[] = {
            {STR("pane"), buf_str(&pane), false},
            {STR("program"), program, false},
            {STR("dir"), cwd, false},
            {by_signal ? STR("signal") : STR("status"), buf_str(&n), false},
        };
        sessions_log_message(by_signal ? STR("pane ended by signal") : STR("pane exited"), fields, 4);
        sessions_server_add_message(core, buf_str(&message));
        buf_drop(&n);
        buf_drop(&pane);
        buf_drop(&message);
    }
    sessions_log_debug("%%%u exited", wp);
    p = sessions_core_pane(core, wp);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_EXITED;
    }
    if (sessions_pane_destroy_ready(core, wp)) {
        sessions_server_destroy_pane(core, wp, true);
    }
}

void sessions_server_pane_ended(struct sessions_core *core, uint32_t pane, struct platform_exit_status status) {
    server_pane_exited(core, pane, status);
}

void sessions_server_child_exited(struct sessions_core *core, uint32_t pid, struct platform_exit_status status) {
    // A piece may take the exit first (EVENT_CHILD_EXITING's answer): roles keeps a successor's
    // asker running when the successor died before it was up, and the pane isn't dead.
    for (size_t i = 0; i < core->registry->child_exiting.len; i++) {
        if (core->registry->child_exiting.items[i](core, pid, status)) {
            return;
        }
    }
    bool found = false;
    uint32_t wp = 0;
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->has_pid && e->pane->pid == pid) {
            found = true;
            wp = e->id;
            break;
        }
    }
    if (found) {
        server_pane_exited(core, wp, status);
    }
    // Its program has ended: so has everything left in its job.
#ifdef _WIN32
    platform_jobs_end(pid);
#endif
    struct sessions_event ev = {.kind = SESSIONS_EVENT_CHILD_EXITED};
    ev.child_exited.pid = pid;
    ev.child_exited.status = status;
    sessions_core_raise(core, &ev);
    (void)sessions_job_died(core, pid, status);
}

// ---- a client's stdin into a pane

// What a read of a client's stdin into a pane holds (window_pane_input_callback's data).
struct server_stdin_read {
    struct sessions_file_key key;
    uint64_t item;
    uint32_t pane;
    uint32_t client;
    bool reading;
};

static void server_stdin_drop(struct allocator *a, void *data) {
    ALLOC_DROP(a, (struct server_stdin_read *)data, 1);
}

// What arrives goes through the pane's parser; the item goes on once it is closed, and the pane
// or the client gone cancels the read (window_pane_input_callback).
static void server_stdin_done(struct sessions_core *core, const struct sessions_file_done *done, void *data) {
    struct server_stdin_read *r = data;
    bool gone = sessions_core_pane(core, r->pane) == nullptr;
    struct sessions_client *c = sessions_core_client(core, r->client);
    bool dead = c == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0;
    if (r->reading && (gone || dead)) {
        if (gone && c != nullptr) {
            c->retval = 1;
            c->flags |= SESSIONS_CLIENT_EXIT;
        }
        r->reading = false;
        sessions_file_cancel(core, r->key);
    } else if (!r->reading) {
        sessions_queue_continue(core, r->item);
        sessions_client_unref(core, r->client);
    } else if (done->closed || done->error != 0) {
        r->reading = false;
        sessions_queue_continue(core, r->item);
        sessions_client_unref(core, r->client);
    } else {
        sessions_input_parse(core, r->pane, buf_str(done->buffer));
    }
    buf_clear(done->buffer);
}

STATUS enum status sessions_needs_pane_read_client_stdin(struct sessions_core *core, uint32_t pane,
                                                         struct sessions_item *item, bool *reading,
                                                         struct error *err) {
    (void)err;
    *reading = false;
    if (!item->has_client) {
        return status_ok;
    }
    struct sessions_client *c = sessions_core_client(core, item->client);
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXITED)) != 0 || c->has_session) {
        return status_ok;
    }
    struct server_stdin_read *r = ALLOC_ZEROED(core->a, struct server_stdin_read, 1);
    r->item = item->id;
    r->pane = pane;
    r->client = item->client;
    c->references++;
    uint32_t client = item->client;
    r->reading = sessions_file_read(core, &client, STR("-"), server_stdin_done, r, server_stdin_drop, &r->key);
    *reading = true;
    return status_ok;
}
