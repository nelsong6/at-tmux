// The command client (cli.h, server.h's sessions_cli_main): connects to the world's server,
// starting it if the command needs one, identifies itself, sends the person's command line as
// typed requests, and then either prints what comes back and exits with its status, or, once
// attached, relays its terminal both ways until it is detached.
//
// The C ran this on libevent; here a thread reads the server's frames into a reactor of the
// client's own, another reads stdin when it is relayed or read as a file, and the main thread
// handles what arrives in order.
//
// From tmux's client.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/cli.h"

#include "sessions/client.h"
#include "sessions/dispatch.h"
#include "sessions/file.h"
#include "sessions/log.h"
#include "sessions/parse.h"
#include "sessions/proto.h"
#include "sessions/server.h"
#include "sessions/start.h"
#include "sessions/term.h"
#include "sessions/tty.h"
#include "sessions/world_shell.h"

#include "platform/core.h"
#include "platform/file.h"
#include "platform/ipc.h"
#include "platform/process.h"
#include "platform/reactor.h"
#include "platform/signal.h"
#include "platform/thread.h"
#include "platform/tty.h"

#include "language.h"

// Seconds a client waits to hear from the server before saying so (CLIENT_ANSWER_WAIT).
#define CLI_ANSWER_WAIT 10u
// The client's own reactor's sources: the server's connection and the answer timer.
#define CLI_SOURCE_SERVER 1u
#define CLI_TIMER_ANSWER 2u
// The most a string is held for; past it, it goes as it is (CLIENT_RELAY_MAX).
#define CLI_RELAY_MAX ((size_t)64u << 20u)
// A write that blocks this long is slow (CLIENT_RELAY_SLOW), told at most every second.
#define CLI_RELAY_SLOW_MS 25u
#define CLI_RELAY_TOLD_EVERY_MS 1000u
// What a read of stdin or a file sends at a time: a message's most, less its stream.
#define CLI_READ_PIECE (SESSIONS_PROTO_MAX_IMSGSIZE - SESSIONS_PROTO_HEADER - 4u)

// ---- why a client ended

void sessions_cli_exit_message(enum sessions_cli_exit_reason reason, const str *session, str message,
                               struct buf *out) {
    switch (reason) {
    case SESSIONS_CLI_EXIT_NONE:
        buf_put(out, STR("unknown reason"));
        return;
    case SESSIONS_CLI_EXIT_DETACHED:
        if (session != nullptr) {
            buf_format(out, "detached (from session %.*s)", (int)session->len, session->ptr);
        } else {
            buf_put(out, STR("detached"));
        }
        return;
    case SESSIONS_CLI_EXIT_DETACHED_HUP:
        if (session != nullptr) {
            buf_format(out, "detached and SIGHUP (from session %.*s)", (int)session->len, session->ptr);
        } else {
            buf_put(out, STR("detached and SIGHUP"));
        }
        return;
    case SESSIONS_CLI_EXIT_LOST_TTY:
        buf_put(out, STR("lost tty"));
        return;
    case SESSIONS_CLI_EXIT_TERMINATED:
        buf_put(out, STR("terminated"));
        return;
    case SESSIONS_CLI_EXIT_LOST_SERVER:
        buf_put(out, STR("server exited unexpectedly"));
        return;
    case SESSIONS_CLI_EXIT_EXITED:
        buf_put(out, STR("exited"));
        return;
    case SESSIONS_CLI_EXIT_SERVER_EXITED:
        buf_put(out, STR("server exited"));
        return;
    case SESSIONS_CLI_EXIT_MESSAGE:
        buf_put(out, message);
        return;
    }
}

// ---- the relay's scanner (client_relay_scan)

// The scanner's states over what goes to the terminal (enum client_relay_state).
enum cli_relay_state : uint8_t {
    CLI_RELAY_GROUND,
    CLI_RELAY_ESCAPE,
    CLI_RELAY_ESCAPE_INTER,
    CLI_RELAY_CSI,
    CLI_RELAY_STRING,
    CLI_RELAY_STRING_ESCAPE,
};

void sessions_relay_scanner_init(struct sessions_relay_scanner *s, struct allocator *a) {
    *s = (struct sessions_relay_scanner){.state = CLI_RELAY_GROUND};
    buf_init(&s->held, a);
}

void sessions_relay_scanner_drop(struct sessions_relay_scanner *s) {
    buf_drop(&s->held);
}

// Moves over one byte; true when it leaves the scanner in ground.
static bool cli_relay_scan(struct sessions_relay_scanner *s, uint8_t ch) {
    for (;;) {
        enum cli_relay_state next = CLI_RELAY_GROUND;
        bool done = false;
        switch ((enum cli_relay_state)s->state) {
        case CLI_RELAY_GROUND:
            next = ch == 0x1b ? CLI_RELAY_ESCAPE : CLI_RELAY_GROUND;
            done = ch != 0x1b;
            break;
        case CLI_RELAY_ESCAPE:
            if (ch == '[') {
                next = CLI_RELAY_CSI;
            } else if (ch == 'P' || ch == ']' || ch == 'X' || ch == '^' || ch == '_') {
                s->osc = ch == ']';
                next = CLI_RELAY_STRING;
            } else if (ch == 0x1b) {
                next = CLI_RELAY_ESCAPE;
            } else if (ch >= 0x20 && ch <= 0x2f) {
                next = CLI_RELAY_ESCAPE_INTER;
            } else {
                done = true;
            }
            break;
        case CLI_RELAY_ESCAPE_INTER:
            if (ch >= 0x20 && ch <= 0x2f) {
                next = CLI_RELAY_ESCAPE_INTER;
            } else if (ch == 0x1b) {
                next = CLI_RELAY_ESCAPE;
            } else {
                done = true;
            }
            break;
        case CLI_RELAY_CSI:
            if ((ch >= 0x40 && ch <= 0x7e) || ch == 0x18 || ch == 0x1a) {
                done = true;
            } else if (ch == 0x1b) {
                next = CLI_RELAY_ESCAPE;
            } else {
                next = CLI_RELAY_CSI;
            }
            break;
        case CLI_RELAY_STRING:
            if (ch == 0x1b) {
                next = CLI_RELAY_STRING_ESCAPE;
            } else if ((ch == 0x07 && s->osc) || ch == 0x18 || ch == 0x1a) {
                done = true;
            } else {
                next = CLI_RELAY_STRING;
            }
            break;
        case CLI_RELAY_STRING_ESCAPE:
            if (ch == '\\') {
                done = true;
                break;
            }
            // An ESC that isn't ST ends the string and starts a sequence.
            s->state = CLI_RELAY_ESCAPE;
            continue;
        }
        s->state = next;
        return done;
    }
}

void sessions_relay_scanner_push(struct sessions_relay_scanner *s, str bytes, struct buf *out) {
    size_t before = s->held.len;
    size_t complete = 0;
    for (size_t i = 0; i < bytes.len; i++) {
        if (cli_relay_scan(s, (uint8_t)bytes.ptr[i])) {
            complete = before + i + 1;
        }
    }
    buf_put(&s->held, bytes);
    if (s->held.len - complete > CLI_RELAY_MAX) {
        if (!s->reported) {
            struct buf limit;
            buf_init(&limit, alloc_heap());
            buf_format(&limit, "%zu", CLI_RELAY_MAX);
            struct sessions_log_field fields[] = {{STR("limit"), buf_str(&limit), false}};
            sessions_log_message(STR("a sequence went to the console in pieces"), fields, 1);
            buf_drop(&limit);
            s->reported = true;
        }
        complete = s->held.len;
    }
    buf_put(out, str_slice(buf_str(&s->held), 0, complete));
    struct buf rest;
    buf_init(&rest, s->held.a);
    buf_put(&rest, str_slice(buf_str(&s->held), complete, s->held.len - complete));
    buf_drop(&s->held);
    s->held = rest;
}

void sessions_relay_scanner_flush(struct sessions_relay_scanner *s, struct buf *out) {
    s->state = CLI_RELAY_GROUND;
    buf_put(out, buf_str(&s->held));
    buf_clear(&s->held);
}

// ---- the connection's sending half, shared with the threads that relay stdin

static struct {
    struct platform_mutex lock;
    struct platform_stream stream;
    // The stdin relay runs while this is set (under lock).
    bool relaying;
} cli_out;

static bool cli_send(uint32_t kind, str payload) {
    sessions_log_debug("sending message %u to peer (%zu bytes)", kind, payload.len);
    struct buf frame;
    buf_init(&frame, alloc_heap());
    sessions_proto_encode(kind, platform_process_id(), payload, &frame);
    struct error err;
    platform_mutex_lock(&cli_out.lock);
    bool ok = platform_stream_write_all(cli_out.stream, buf_str(&frame), &err) == status_ok;
    platform_mutex_unlock(&cli_out.lock);
    buf_drop(&frame);
    return ok;
}

static bool cli_send_stream_error(uint32_t kind, int32_t stream, int32_t error) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_stream_error(stream, error, &b);
    bool ok = cli_send(kind, buf_str(&b));
    buf_drop(&b);
    return ok;
}

static bool cli_send_stream_data(int32_t stream, str bytes) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_stream_data(stream, bytes, &b);
    bool ok = cli_send(SESSIONS_MSG_READ, buf_str(&b));
    buf_drop(&b);
    return ok;
}

// ---- the client

// A read of stdin on a thread: whoever is last of the thread and the client frees it (under
// cli_out's lock).
struct cli_reader {
    int32_t stream;
    bool cancelled;
    bool main_gone;
    bool thread_done;
};

enum cli_file_kind : uint8_t {
    CLI_FILE_WRITE,
    CLI_FILE_STDOUT,
    CLI_FILE_STDERR,
    CLI_FILE_READING,
};

// A file the server opened through this client (the client's struct client_file).
struct cli_file {
    struct cli_reader *reader;
    struct platform_file file;
    int32_t stream;
    enum cli_file_kind kind;
};

// An attached client's terminal relayed both ways (client_start_tty_relay).
struct cli_relay {
    uint64_t told;
    uint64_t worst;
    size_t bytes;
    struct sessions_relay_scanner scanner;
    uint32_t slow;
    bool has_told;
    bool refused;
};

struct cli_client {
    uint64_t flags;
    struct cli_file *files;
    size_t nfiles;
    size_t files_cap;
    struct platform_reactor reactor;
    struct cli_relay relay;
    struct buf shell_command;
    struct buf exit_session;
    struct buf exit_message;
    struct buf exec_command;
    int32_t exit_val;
    uint32_t exit_type;
    enum sessions_cli_exit_reason exit_reason;
    bool has_shell_command;
    bool attached;
    bool exit_flag;
    bool has_exit_session;
    bool has_exec;
    bool has_relay;
    bool done;
};

// ---- the terminal

static struct {
    struct platform_tty_saved saved;
    bool raw;
} cli_terminal;

static void cli_terminal_raw(bool on) {
    if (on) {
        struct error err;
        if (!cli_terminal.raw && platform_tty_raw_mode(&cli_terminal.saved, &err) == status_ok) {
            cli_terminal.raw = true;
        }
    } else if (cli_terminal.raw) {
        platform_tty_restore(&cli_terminal.saved);
        cli_terminal.raw = false;
    }
}

// The terminal's size: the server has no terminal of its own to ask (client_send_resize).
static void cli_send_resize(void) {
    uint16_t cols = 80;
    uint16_t rows = 24;
    uint16_t xpixel = 0;
    uint16_t ypixel = 0;
    if (!platform_tty_size(&cols, &rows, &xpixel, &ypixel)) {
        cols = 80;
        rows = 24;
    }
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_resize_data(cols, rows, &b);
    (void)cli_send(SESSIONS_MSG_RESIZE, buf_str(&b));
    buf_drop(&b);
}

static void cli_relay_stdin(void *arg) {
    (void)arg;
    uint8_t buffer[8192];
    for (;;) {
        platform_mutex_lock(&cli_out.lock);
        bool running = cli_out.relaying;
        platform_mutex_unlock(&cli_out.lock);
        if (!running) {
            return;
        }
        size_t got = 0;
        struct error err;
        if (platform_tty_read_stdin(buffer, sizeof buffer, &got, &err) != status_ok || got == 0) {
            return;
        }
        if (!cli_send(SESSIONS_MSG_TTY_INPUT, (str){(const char *)buffer, got})) {
            return;
        }
    }
}

static void cli_relay_start(struct cli_client *c) {
    cli_terminal_raw(true);
    platform_mutex_lock(&cli_out.lock);
    cli_out.relaying = true;
    platform_mutex_unlock(&cli_out.lock);
    struct platform_thread *t = nullptr;
    struct error err;
    if (platform_thread_start(cli_relay_stdin, nullptr, 0, "client stdin", &t, &err) == status_ok) {
        platform_thread_detach(t);
    }
    c->relay = (struct cli_relay){0};
    sessions_relay_scanner_init(&c->relay.scanner, alloc_heap());
    c->has_relay = true;
}

// Writes to the console, timing it (client_relay_write, client_relay_timed).
static void cli_relay_write(struct cli_relay *r, str data) {
    uint64_t started = platform_timer_ms();
    struct error err;
    if (platform_stdout_write(data, &err) != status_ok && !r->refused) {
        struct buf of;
        buf_init(&of, alloc_heap());
        buf_format(&of, "%zu", data.len);
        struct sessions_log_field fields[] = {{STR("of"), buf_str(&of), false}, {STR("error"), error_text(&err), false}};
        sessions_log_message(STR("the console refused output"), fields, 2);
        buf_drop(&of);
        r->refused = true;
    }
    uint64_t now = platform_timer_ms();
    uint64_t took = now - started;
    if (took >= CLI_RELAY_SLOW_MS) {
        r->slow++;
        r->bytes += data.len;
        r->worst = took > r->worst ? took : r->worst;
    }
    if (r->slow == 0 || (r->has_told && now - r->told < CLI_RELAY_TOLD_EVERY_MS)) {
        return;
    }
    struct buf writes;
    struct buf worst;
    struct buf bytes;
    buf_init(&writes, alloc_heap());
    buf_init(&worst, alloc_heap());
    buf_init(&bytes, alloc_heap());
    buf_format(&writes, "%u", r->slow);
    buf_format(&worst, "%llu", (unsigned long long)r->worst);
    buf_format(&bytes, "%zu", r->bytes);
    struct sessions_log_field fields[] = {
        {STR("writes"), buf_str(&writes), false},
        {STR("worst_ms"), buf_str(&worst), false},
        {STR("bytes"), buf_str(&bytes), false},
    };
    sessions_log_message(STR("the terminal was slow to take the console's output"), fields, 3);
    buf_drop(&bytes);
    buf_drop(&worst);
    buf_drop(&writes);
    r->slow = 0;
    r->worst = 0;
    r->bytes = 0;
    r->told = now;
    r->has_told = true;
}

// The server's bytes, written up to the end of the last whole sequence.
static void cli_relay_output(struct cli_relay *r, str bytes) {
    struct buf now;
    buf_init(&now, alloc_heap());
    sessions_relay_scanner_push(&r->scanner, bytes, &now);
    if (now.len > 0) {
        cli_relay_write(r, buf_str(&now));
    }
    buf_drop(&now);
}

// Stops relaying: what is held goes as it came, the terminal is put back
// (client_stop_tty_relay).
static void cli_relay_stop(struct cli_client *c) {
    if (!c->has_relay) {
        return;
    }
    platform_mutex_lock(&cli_out.lock);
    cli_out.relaying = false;
    platform_mutex_unlock(&cli_out.lock);
    platform_tty_cancel_stdin_read();
    struct buf rest;
    buf_init(&rest, alloc_heap());
    sessions_relay_scanner_flush(&c->relay.scanner, &rest);
    if (rest.len > 0) {
        cli_relay_write(&c->relay, buf_str(&rest));
    }
    buf_drop(&rest);
    cli_terminal_raw(false);
    sessions_relay_scanner_drop(&c->relay.scanner);
    c->has_relay = false;
}

// ---- running the world's shell on this terminal

// A command line run by the world's shell on this terminal, waited for (system(3) for MSG_LOCK,
// client_exec for -c): <world file> shell -c <line>, its SHELL the role's link. Its exit status,
// 1 when it couldn't start.
static int32_t cli_run_shell(str line) {
    struct sessions_words words;
    sessions_shell_line_words(alloc_heap(), line, &words);
    size_t nargs = words.count > 2 ? words.count - 2 : 0;
    str *args = nargs == 0 ? nullptr : ALLOC(alloc_heap(), str, nargs);
    for (size_t i = 0; i < nargs; i++) {
        args[i] = buf_str(&words.words[i + 2]);
    }
    // This process's environment with SHELL the world's shell's link.
    struct platform_env_snapshot env;
    platform_env_snapshot(alloc_heap(), &env);
    struct buf link;
    buf_init(&link, alloc_heap());
    sessions_shell_link(&link);
    struct platform_env_var *vars = ALLOC(alloc_heap(), struct platform_env_var, env.len + 1);
    size_t nvars = 0;
    for (size_t i = 0; i < env.len; i++) {
        if (!str_eq(env.vars[i].name, STR("SHELL"))) {
            vars[nvars++] = env.vars[i];
        }
    }
    vars[nvars++] = (struct platform_env_var){STR("SHELL"), buf_str(&link)};
    struct platform_spawn spawn = {
        .run = platform_run_role,
        .role = words.count > 1 ? buf_str(&words.words[1]) : STR(""),
        .args = args,
        .arg_count = nargs,
        .env = vars,
        .env_count = nvars,
    };
    struct platform_exit_status status = {0};
    struct error err;
    int32_t code = 1;
    if (platform_run_role_attached(&spawn, &status, &err) == status_ok) {
        code = status.kind == platform_exit_code ? status.code : 1;
    } else {
        str why = error_text(&err);
        sessions_log_debug("the world's shell didn't start: %.*s", (int)why.len, why.ptr);
    }
    ALLOC_DROP(alloc_heap(), vars, env.len + 1);
    buf_drop(&link);
    platform_env_snapshot_drop(&env);
    if (args != nullptr) {
        ALLOC_DROP(alloc_heap(), args, nargs);
    }
    sessions_words_drop(&words);
    return code;
}

// Runs -c's command in the world's shell instead of exiting (client_exec): the world's shell runs
// it whatever shell the server named (ORD-109). Its exit status is the client's.
static void cli_exec(struct cli_client *c, str shell, str command) {
    sessions_log_debug("shell %.*s, command %.*s", (int)shell.len, shell.ptr, (int)command.len, command.ptr);
    cli_relay_stop(c);
    c->exit_val = cli_run_shell(command);
    c->exit_reason = SESSIONS_CLI_EXIT_NONE;
    c->attached = false;
    c->done = true;
}

// ---- files through the client

static struct cli_file *cli_file_find(struct cli_client *c, int32_t stream, size_t *at) {
    for (size_t i = 0; i < c->nfiles; i++) {
        if (c->files[i].stream == stream) {
            if (at != nullptr) {
                *at = i;
            }
            return &c->files[i];
        }
    }
    return nullptr;
}

static void cli_file_add(struct cli_client *c, struct cli_file f) {
    if (c->nfiles == c->files_cap) {
        size_t cap = c->files_cap == 0 ? 4 : c->files_cap * 2;
        c->files = c->files == nullptr ? ALLOC(alloc_heap(), struct cli_file, cap)
                                       : ALLOC_RESIZE(alloc_heap(), c->files, c->files_cap, cap);
        c->files_cap = cap;
    }
    c->files[c->nfiles++] = f;
}

static void cli_file_remove(struct cli_client *c, size_t at) {
    for (size_t i = at; i + 1 < c->nfiles; i++) {
        c->files[i] = c->files[i + 1];
    }
    c->nfiles--;
}

// The client lets go of a stdin read: it frees it when the thread has ended, else the thread
// does.
static void cli_reader_let_go(struct cli_reader *r) {
    platform_mutex_lock(&cli_out.lock);
    r->cancelled = true;
    r->main_gone = true;
    bool free_it = r->thread_done;
    platform_mutex_unlock(&cli_out.lock);
    if (free_it) {
        ALLOC_DROP(alloc_heap(), r, 1);
    }
}

// Closes or lets go of what a file holds.
static void cli_file_close(struct cli_file *f) {
    switch (f->kind) {
    case CLI_FILE_WRITE:
        platform_file_close(&f->file);
        return;
    case CLI_FILE_STDOUT:
    case CLI_FILE_STDERR:
        return;
    case CLI_FILE_READING:
        cli_reader_let_go(f->reader);
        return;
    }
}

// A failed open's error number: the file missing, or not to be had.
static int32_t cli_open_errno(str path) {
    return platform_file_exists(path) ? SESSIONS_EACCES : SESSIONS_ENOENT;
}

// The server writes a file through this client (file_write_open): stdout, stderr or a path,
// told back as ready or why not.
static void cli_write_open(struct cli_client *c, str data) {
    struct sessions_proto_file_open m = {0};
    buf_init(&m.path, alloc_heap());
    if (!sessions_proto_file_open_decode(data, true, &m)) {
        sessions_log_fatalx(STR("bad MSG_WRITE_OPEN size"));
    }
    sessions_log_debug("open write file %d %.*s", m.stream, (int)m.path.len, m.path.ptr);
    int32_t error = 0;
    // A stream already open, or a descriptor other than a path, stdout or stderr.
    if (cli_file_find(c, m.stream, nullptr) != nullptr || (m.fd != -1 && m.fd != 1 && m.fd != 2)) {
        error = SESSIONS_EBADF;
    } else if (m.fd == -1) {
        bool append = m.has_flags && (m.flags & SESSIONS_PROTO_O_APPEND) != 0;
        struct cli_file f = {.stream = m.stream, .kind = CLI_FILE_WRITE};
        struct error err;
        if (platform_file_open(buf_str(&m.path), append ? platform_open_append : platform_open_write, &f.file, &err) ==
            status_ok) {
            cli_file_add(c, f);
        } else {
            error = cli_open_errno(buf_str(&m.path));
        }
    } else {
        cli_file_add(c, (struct cli_file){.stream = m.stream, .kind = m.fd == 1 ? CLI_FILE_STDOUT : CLI_FILE_STDERR});
    }
    (void)cli_send_stream_error(SESSIONS_MSG_WRITE_READY, m.stream, error);
    buf_drop(&m.path);
}

// Data to write (file_write_data).
static void cli_write_data(struct cli_client *c, str data) {
    int32_t stream = 0;
    if (!sessions_proto_get_i32(data, &stream)) {
        sessions_log_fatalx(STR("bad MSG_WRITE size"));
    }
    struct cli_file *f = cli_file_find(c, stream, nullptr);
    if (f == nullptr || f->kind == CLI_FILE_READING) {
        sessions_log_fatalx(STR("unknown stream number"));
    }
    str bytes = str_slice(data, 4, data.len - 4);
    sessions_log_debug("write %zu to file %d", bytes.len, stream);
    struct error err;
    switch (f->kind) {
    case CLI_FILE_WRITE:
        (void)platform_file_write_all(f->file, bytes, &err);
        return;
    case CLI_FILE_STDOUT:
        (void)platform_stdout_write(bytes, &err);
        return;
    case CLI_FILE_STDERR:
        (void)platform_stderr_write(bytes, &err);
        return;
    case CLI_FILE_READING:
        return;
    }
}

// A written file is done (file_write_close).
static void cli_write_close(struct cli_client *c, str data) {
    int32_t stream = 0;
    if (data.len != 4 || !sessions_proto_get_i32(data, &stream)) {
        sessions_log_fatalx(STR("bad MSG_WRITE_CLOSE size"));
    }
    size_t at = 0;
    struct cli_file *f = cli_file_find(c, stream, &at);
    if (f == nullptr) {
        sessions_log_fatalx(STR("unknown stream number"));
    }
    cli_file_close(f);
    cli_file_remove(c, at);
    sessions_log_debug("close file %d", stream);
}

// Stdin read on a thread of its own, since it may never end.
static void cli_read_stdin(void *arg) {
    struct cli_reader *r = arg;
    char buffer[CLI_READ_PIECE];
    int32_t error = 0;
    bool cancelled = false;
    for (;;) {
        size_t got = 0;
        struct error err;
        if (platform_tty_read_stdin(buffer, sizeof buffer, &got, &err) != status_ok) {
            error = SESSIONS_EIO;
            break;
        }
        if (got == 0) {
            break;
        }
        platform_mutex_lock(&cli_out.lock);
        cancelled = r->cancelled;
        platform_mutex_unlock(&cli_out.lock);
        if (cancelled) {
            break;
        }
        sessions_log_debug("read %zu from file %d", got, r->stream);
        if (!cli_send_stream_data(r->stream, (str){buffer, got})) {
            cancelled = true;
            break;
        }
    }
    platform_mutex_lock(&cli_out.lock);
    cancelled = cancelled || r->cancelled;
    platform_mutex_unlock(&cli_out.lock);
    if (!cancelled) {
        (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, r->stream, error);
    }
    platform_mutex_lock(&cli_out.lock);
    r->thread_done = true;
    bool free_it = r->main_gone;
    platform_mutex_unlock(&cli_out.lock);
    if (free_it) {
        ALLOC_DROP(alloc_heap(), r, 1);
    }
}

// The server reads a file or stdin through this client (file_read_open): a file is sent whole,
// then done; stdin as it comes, on a thread, since it may never end.
static void cli_read_open(struct cli_client *c, str data) {
    struct sessions_proto_file_open m = {0};
    buf_init(&m.path, alloc_heap());
    if (!sessions_proto_file_open_decode(data, false, &m)) {
        sessions_log_fatalx(STR("bad MSG_READ_OPEN size"));
    }
    sessions_log_debug("open read file %d %.*s", m.stream, (int)m.path.len, m.path.ptr);
    // A stream already open, or a descriptor other than a path or stdin.
    if (cli_file_find(c, m.stream, nullptr) != nullptr || (m.fd != -1 && m.fd != 0)) {
        (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, m.stream, SESSIONS_EBADF);
    } else if (m.fd == -1) {
        struct buf bytes;
        buf_init(&bytes, alloc_heap());
        struct error err;
        if (platform_file_read(buf_str(&m.path), &bytes, &err) == status_ok) {
            for (size_t at = 0; at < bytes.len; at += CLI_READ_PIECE) {
                size_t n = bytes.len - at < CLI_READ_PIECE ? bytes.len - at : CLI_READ_PIECE;
                (void)cli_send_stream_data(m.stream, str_slice(buf_str(&bytes), at, n));
            }
            (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, m.stream, 0);
        } else {
            (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, m.stream, cli_open_errno(buf_str(&m.path)));
        }
        buf_drop(&bytes);
    } else {
        struct cli_reader *r = ALLOC_ZEROED(alloc_heap(), struct cli_reader, 1);
        r->stream = m.stream;
        cli_file_add(c, (struct cli_file){.reader = r, .stream = m.stream, .kind = CLI_FILE_READING});
        struct platform_thread *t = nullptr;
        struct error err;
        if (platform_thread_start(cli_read_stdin, r, 0, "client file read", &t, &err) == status_ok) {
            platform_thread_detach(t);
        } else {
            // No thread: the client alone holds it, and the read ends at once.
            r->thread_done = true;
            (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, m.stream, SESSIONS_EIO);
        }
    }
    buf_drop(&m.path);
}

// The server stops a read (file_read_cancel): it is told done, and stdin's thread sends nothing
// more.
static void cli_read_cancel(struct cli_client *c, str data) {
    int32_t stream = 0;
    if (data.len != 4 || !sessions_proto_get_i32(data, &stream)) {
        sessions_log_fatalx(STR("bad MSG_READ_CANCEL size"));
    }
    size_t at = 0;
    struct cli_file *f = cli_file_find(c, stream, &at);
    if (f == nullptr) {
        sessions_log_fatalx(STR("unknown stream number"));
    }
    sessions_log_debug("cancel file %d", stream);
    cli_file_close(f);
    cli_file_remove(c, at);
    (void)cli_send_stream_error(SESSIONS_MSG_READ_DONE, stream, 0);
}

// ---- what the server sends

// MSG_EXIT's value and message (client_dispatch_exit_message).
static void cli_exit_payload(struct cli_client *c, str data) {
    if (data.len > 0 && data.len < 4) {
        sessions_log_fatalx(STR("bad MSG_EXIT size"));
    }
    int32_t v = 0;
    if (sessions_proto_get_i32(data, &v)) {
        c->exit_val = v;
    }
    if (data.len > 4) {
        str m = str_slice(data, 4, data.len - 4);
        size_t end = m.len - 1;
        for (size_t i = 0; i < m.len; i++) {
            if (m.ptr[i] == '\0') {
                end = i;
                break;
            }
        }
        buf_clear(&c->exit_message);
        buf_put(&c->exit_message, str_slice(m, 0, end));
        c->exit_reason = SESSIONS_CLI_EXIT_MESSAGE;
    }
}

static void cli_set_flags(struct cli_client *c, str data) {
    uint64_t f = 0;
    if (data.len != 8 || !sessions_proto_get_u64(data, &f)) {
        sessions_log_fatalx(STR("bad MSG_FLAGS string"));
    }
    c->flags = f;
    sessions_log_debug("new flags are %#llx", (unsigned long long)f);
}

// Frames before the client is attached (client_dispatch_wait).
static void cli_dispatch_wait(struct cli_client *c, uint32_t kind, str data) {
    switch (kind) {
    case SESSIONS_MSG_EXIT:
    case SESSIONS_MSG_SHUTDOWN:
        cli_exit_payload(c, data);
        c->exit_flag = true;
        // Exits once every file is written (client_exit_flushed): writes are made as they come.
        c->done = true;
        return;
    case SESSIONS_MSG_READY:
        if (data.len != 0) {
            sessions_log_fatalx(STR("bad MSG_READY size"));
        }
        c->attached = true;
        cli_relay_start(c);
        // A resize seen before now was dropped: send the size it has now.
        cli_send_resize();
        return;
    case SESSIONS_MSG_FLAGS:
        cli_set_flags(c, data);
        return;
    case SESSIONS_MSG_SHELL: {
        str shell;
        if (!sessions_proto_c_string(data, &shell)) {
            sessions_log_fatalx(STR("bad MSG_SHELL string"));
        }
        cli_exec(c, shell, c->has_shell_command ? buf_str(&c->shell_command) : STR(""));
        return;
    }
    case SESSIONS_MSG_DETACH:
    case SESSIONS_MSG_DETACHKILL:
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
        return;
    case SESSIONS_MSG_EXITED:
        c->done = true;
        return;
    case SESSIONS_MSG_READ_OPEN:
        cli_read_open(c, data);
        return;
    case SESSIONS_MSG_READ_CANCEL:
        cli_read_cancel(c, data);
        return;
    case SESSIONS_MSG_WRITE_OPEN:
        cli_write_open(c, data);
        return;
    case SESSIONS_MSG_WRITE:
        cli_write_data(c, data);
        return;
    case SESSIONS_MSG_WRITE_CLOSE:
        cli_write_close(c, data);
        return;
    case SESSIONS_MSG_OLDSTDERR:
    case SESSIONS_MSG_OLDSTDIN:
    case SESSIONS_MSG_OLDSTDOUT: {
        struct error err;
        (void)platform_stderr_write(STR("server version is too old for client\n"), &err);
        c->done = true;
        return;
    }
    default:
        return;
    }
}

// Stops this process (client_suspend): SIGTSTP's default back (the client ignores it), then
// stopped by it. Nothing on Windows.
static void cli_suspend_self(void) {
#ifndef _WIN32
    platform_signal_reset(PLATFORM_SIGTSTP);
    struct error err;
    (void)platform_kill(platform_process_id(), PLATFORM_SIGTSTP, &err);
#endif
}

// Frames once attached (client_dispatch_attached).
static void cli_dispatch_attached(struct cli_client *c, uint32_t kind, str data) {
    switch (kind) {
    case SESSIONS_MSG_FLAGS:
        cli_set_flags(c, data);
        return;
    case SESSIONS_MSG_DETACH:
    case SESSIONS_MSG_DETACHKILL: {
        str s;
        if (!sessions_proto_c_string(data, &s)) {
            sessions_log_fatalx(STR("bad MSG_DETACH string"));
        }
        buf_clear(&c->exit_session);
        buf_put(&c->exit_session, s);
        c->has_exit_session = true;
        c->exit_type = kind;
        c->exit_reason = kind == SESSIONS_MSG_DETACHKILL ? SESSIONS_CLI_EXIT_DETACHED_HUP : SESSIONS_CLI_EXIT_DETACHED;
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
        return;
    }
    case SESSIONS_MSG_EXEC: {
        size_t first = data.len;
        for (size_t i = 0; i < data.len; i++) {
            if (data.ptr[i] == '\0') {
                first = i;
                break;
            }
        }
        bool ok = data.len > 0 && data.ptr[data.len - 1] == '\0' && first < data.len && first + 1 != data.len;
        if (!ok) {
            sessions_log_fatalx(STR("bad MSG_EXEC string"));
        }
        // The command, then the shell the server named, which the world's shell stands in for.
        buf_clear(&c->exec_command);
        buf_put(&c->exec_command, str_slice(data, 0, first));
        c->has_exec = true;
        c->exit_type = SESSIONS_MSG_EXEC;
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
        return;
    }
    case SESSIONS_MSG_EXIT:
        cli_exit_payload(c, data);
        if (c->exit_reason == SESSIONS_CLI_EXIT_NONE) {
            c->exit_reason = SESSIONS_CLI_EXIT_EXITED;
        }
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
        return;
    case SESSIONS_MSG_EXITED:
        if (data.len != 0) {
            sessions_log_fatalx(STR("bad MSG_EXITED size"));
        }
        c->done = true;
        return;
    case SESSIONS_MSG_SHUTDOWN:
        if (data.len != 0) {
            sessions_log_fatalx(STR("bad MSG_SHUTDOWN size"));
        }
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
        c->exit_reason = SESSIONS_CLI_EXIT_SERVER_EXITED;
        c->exit_val = 1;
        return;
    case SESSIONS_MSG_SUSPEND:
        if (data.len != 0) {
            sessions_log_fatalx(STR("bad MSG_SUSPEND size"));
        }
        cli_terminal_raw(false);
        cli_suspend_self();
        cli_terminal_raw(true);
        return;
    case SESSIONS_MSG_LOCK: {
        str command;
        if (!sessions_proto_c_string(data, &command)) {
            sessions_log_fatalx(STR("bad MSG_LOCK string"));
        }
        cli_terminal_raw(false);
        (void)cli_run_shell(command);
        cli_terminal_raw(true);
        (void)cli_send(SESSIONS_MSG_UNLOCK, STR(""));
        return;
    }
    case SESSIONS_MSG_TTY_OUTPUT:
        if (c->has_relay) {
            cli_relay_output(&c->relay, data);
        }
        return;
    default:
        return;
    }
}

// A signal to the client (client_signal).
static void cli_signal(struct cli_client *c, int32_t sig) {
    sessions_log_debug("client_signal: %d", sig);
    // Back from a suspend: SIGTSTP is ignored again.
    if (sig == PLATFORM_SIGCONT) {
        platform_signal_ignore(PLATFORM_SIGTSTP);
    }
    if (sig == PLATFORM_SIGWINCH) {
        if (c->attached) {
            cli_send_resize();
        }
        return;
    }
    if (!c->attached) {
        if (sig == PLATFORM_SIGTERM || sig == PLATFORM_SIGHUP) {
            c->done = true;
        }
        return;
    }
    if (sig == PLATFORM_SIGHUP) {
        c->exit_reason = SESSIONS_CLI_EXIT_LOST_TTY;
        c->exit_val = 1;
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
    } else if (sig == PLATFORM_SIGTERM) {
        c->exit_reason = SESSIONS_CLI_EXIT_TERMINATED;
        c->exit_val = 1;
        (void)cli_send(SESSIONS_MSG_EXITING, STR(""));
    } else if (sig == PLATFORM_SIGCONT) {
        (void)cli_send(SESSIONS_MSG_WAKEUP, STR(""));
    }
}

// ---- connecting

// Reads the server's frames into the client's loop until the connection ends.
static struct platform_queue *cli_reader_queue;

static void cli_read_server(void *arg) {
    (void)arg;
    uint8_t buffer[65536];
    for (;;) {
        size_t got = 0;
        struct error err;
        if (platform_stream_read(cli_out.stream, buffer, sizeof buffer, &got, &err) != status_ok || got == 0) {
            break;
        }
        if (!platform_send(cli_reader_queue,
                           platform_input_output(platform_input_client_frame, CLI_SOURCE_SERVER, buffer, got))) {
            platform_queue_unref(cli_reader_queue);
            return;
        }
    }
    (void)platform_send(cli_reader_queue, platform_input_output_end(platform_input_client_frame, CLI_SOURCE_SERVER));
    platform_queue_unref(cli_reader_queue);
}

// Connects to the server, starting it when the command needs one (client_connect): the server is
// started detached and says when it listens; one that loses a race to another client's server
// leaves that one to connect to.
STATUS static enum status cli_connect(str path, uint64_t flags, const struct sessions_start_options *o,
                                      enum platform_connect_failure *why, struct error *err) {
    sessions_log_debug("connecting to server label %.*s", (int)path.len, path.ptr);
    if (platform_ipc_connect(path, &cli_out.stream, why, err) == status_ok) {
        return status_ok;
    }
    if (*why != platform_connect_refused || (flags & SESSIONS_CLIENT_NOSTARTSERVER) != 0 ||
        (flags & SESSIONS_CLIENT_STARTSERVER) == 0) {
        return status_failed;
    }
    sessions_log_debug("connect failed, starting server");
    size_t n = o->config_files.len;
    str *files = n == 0 ? nullptr : ALLOC(alloc_heap(), str, n);
    for (size_t i = 0; i < n; i++) {
        files[i] = buf_str(&o->config_files.items[i]);
    }
    struct error launch;
    if (platform_launch_server(path, files, n, !o->config_named, &launch) != status_ok) {
        str text = error_text(&launch);
        sessions_log_debug("launching the server: %.*s", (int)text.len, text.ptr);
        sessions_log_debug("the server didn't say it listens");
    }
    if (files != nullptr) {
        ALLOC_DROP(alloc_heap(), files, n);
    }
    if (platform_ipc_connect(path, &cli_out.stream, why, err) != status_ok) {
        sessions_log_debug("no server to connect to");
        return status_failed;
    }
    return status_ok;
}

static void cli_send_c_string(uint32_t kind, str s) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_put_c_string(&b, s);
    (void)cli_send(kind, buf_str(&b));
    buf_drop(&b);
}

static void cli_send_u64(uint32_t kind, uint64_t v) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_put_u32(&b, (uint32_t)(v & 0xffffffffu));
    sessions_proto_put_u32(&b, (uint32_t)(v >> 32u));
    (void)cli_send(kind, buf_str(&b));
    buf_drop(&b);
}

static void cli_send_i32(uint32_t kind, int32_t v) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_proto_put_i32(&b, v);
    (void)cli_send(kind, buf_str(&b));
    buf_drop(&b);
}

// Identifies the client to the server (client_send_identify). No environment is sent: the
// server's global environment is its own.
static void cli_send_identify(const struct cli_client *c, const struct sessions_start_options *o) {
    struct buf cwd;
    buf_init(&cwd, alloc_heap());
    if (!sessions_find_cwd(&cwd) && !sessions_find_home(&cwd)) {
#ifdef _WIN32
        buf_put(&cwd, STR("C:\\"));
#else
        buf_put(&cwd, STR("/"));
#endif
    }
    struct buf term;
    buf_init(&term, alloc_heap());
    if (!platform_env(platform_env_term, &term)) {
#ifdef _WIN32
        buf_put(&term, STR("xterm-256color"));
#endif
    }
    bool terminal = platform_tty_is_terminal();
    int32_t features = o->feature_names.len > 0 ? sessions_tty_features_from_names(&o->feature_names) : 0;
    cli_send_u64(SESSIONS_MSG_IDENTIFY_LONGFLAGS, c->flags);
    cli_send_u64(SESSIONS_MSG_IDENTIFY_LONGFLAGS, c->flags);
    cli_send_c_string(SESSIONS_MSG_IDENTIFY_TERM, buf_str(&term));
    cli_send_i32(SESSIONS_MSG_IDENTIFY_FEATURES, features);
    struct buf tty;
    buf_init(&tty, alloc_heap());
    (void)platform_tty_name(&tty);
    cli_send_c_string(SESSIONS_MSG_IDENTIFY_TTYNAME, buf_str(&tty));
    buf_drop(&tty);
    cli_send_c_string(SESSIONS_MSG_IDENTIFY_CWD, buf_str(&cwd));
    if (terminal && term.len > 0) {
        struct platform_buf_list caps;
        platform_buf_list_init(&caps, alloc_heap());
        sessions_term_read_list(buf_str(&term), &caps);
        for (size_t i = 0; i < caps.len; i++) {
            cli_send_c_string(SESSIONS_MSG_IDENTIFY_TERMINFO, buf_str(&caps.items[i]));
        }
        platform_buf_list_drop(&caps);
    }
    if (terminal) {
        (void)cli_send(SESSIONS_MSG_IDENTIFY_STDIN, STR(""));
    }
    (void)cli_send(SESSIONS_MSG_IDENTIFY_STDOUT, STR(""));
    cli_send_i32(SESSIONS_MSG_IDENTIFY_CLIENTPID, (int32_t)platform_process_id());
    (void)cli_send(SESSIONS_MSG_IDENTIFY_DONE, STR(""));
    if (terminal) {
        cli_send_resize();
    }
    buf_drop(&term);
    buf_drop(&cwd);
}

static void cli_say(str text, bool to_stderr) {
    struct error err;
    if (to_stderr) {
        (void)platform_stderr_write(text, &err);
    } else {
        (void)platform_stdout_write(text, &err);
    }
}

// The first command as typed requests, parsed here so a mistake is told before any server is
// reached; whether it needs a server started. False with the error said.
static bool cli_command_payload(const struct sessions_start_options *o, uint64_t *flags, struct buf *payload) {
    size_t n = o->words.len;
    str *words = ALLOC(alloc_heap(), str, n);
    for (size_t i = 0; i < n; i++) {
        words[i] = buf_str(&o->words.items[i]);
    }
    struct sessions_parsed_requests parsed = {0};
    struct error err;
    bool ok = sessions_parse_words_to_requests(alloc_heap(), words, n, &parsed, &err) == status_ok;
    ALLOC_DROP(alloc_heap(), words, n);
    if (!ok) {
        struct buf line;
        buf_init(&line, alloc_heap());
        buf_format(&line, "%s\n", err.text);
        cli_say(buf_str(&line), true);
        buf_drop(&line);
        return false;
    }
    struct lang_request **requests = parsed.len == 0 ? nullptr : ALLOC(alloc_heap(), struct lang_request *, parsed.len);
    for (size_t i = 0; i < parsed.len; i++) {
        requests[i] = parsed.items[i].request;
        enum lang_request_request_case k = requests[i]->request_case;
        if (k == lang_request_is_session_new || k == lang_request_is_session_attach ||
            k == lang_request_is_start_server || k == lang_request_is_key_list) {
            *flags |= SESSIONS_CLIENT_STARTSERVER;
        }
    }
    sessions_dispatch_encode_command(requests, parsed.len, payload);
    if (requests != nullptr) {
        ALLOC_DROP(alloc_heap(), requests, parsed.len);
    }
    sessions_parsed_requests_drop(alloc_heap(), &parsed);
    return true;
}

static void cli_client_drop(struct cli_client *c) {
    for (size_t i = 0; i < c->nfiles; i++) {
        cli_file_close(&c->files[i]);
    }
    if (c->files != nullptr) {
        ALLOC_DROP(alloc_heap(), c->files, c->files_cap);
    }
    buf_drop(&c->exec_command);
    buf_drop(&c->exit_message);
    buf_drop(&c->exit_session);
    buf_drop(&c->shell_command);
}

// The frames waiting in the decoder, each to its dispatch; false when the stream is bad.
static bool cli_frames(struct cli_client *c, struct sessions_proto_decoder *d) {
    for (;;) {
        uint32_t kind = 0;
        str payload;
        struct error err;
        switch (sessions_proto_decoder_next(d, &kind, &payload, &err)) {
        case sessions_proto_frame:
            if (c->attached) {
                cli_dispatch_attached(c, kind, payload);
            } else {
                cli_dispatch_wait(c, kind, payload);
            }
            if (c->done) {
                return true;
            }
            break;
        case sessions_proto_partial:
            return true;
        case sessions_proto_bad:
            return false;
        }
    }
}

// The server's connection ended.
static void cli_lost(struct cli_client *c, str path) {
    if (!c->exit_flag) {
        c->exit_reason = SESSIONS_CLI_EXIT_LOST_SERVER;
        c->exit_val = 1;
        sessions_client_hooks_lost_server(path);
    }
    c->done = true;
}

int32_t sessions_cli_main(struct sessions_start_options *o, str path) {
    sessions_log_set_socket(path);
    uint64_t flags = o->flags;
    if ((flags & SESSIONS_CLIENT_CONTROL) != 0) {
        cli_say(STR("control mode (-C) is not part of this build\n"), true);
        return 1;
    }
    if (sessions_utf8_environment()) {
        flags |= SESSIONS_CLIENT_UTF8;
    }
    struct buf payload;
    buf_init(&payload, alloc_heap());
    bool has_payload = false;
    if (o->has_shell_command || o->words.len == 0) {
        flags |= SESSIONS_CLIENT_STARTSERVER;
        if (!o->has_shell_command) {
            // No command: the server runs default-client-command.
            sessions_dispatch_encode_command(nullptr, 0, &payload);
            has_payload = true;
        }
    } else {
        if (!cli_command_payload(o, &flags, &payload)) {
            buf_drop(&payload);
            return 1;
        }
        has_payload = true;
    }
    sessions_log_open(STR("client"));
    sessions_log_debug("flags are %#llx", (unsigned long long)flags);

    platform_mutex_init(&cli_out.lock);
    enum platform_connect_failure why = platform_connect_other;
    struct error err;
    if (cli_connect(path, flags, o, &why, &err) != status_ok) {
        struct buf line;
        buf_init(&line, alloc_heap());
        switch (why) {
        case platform_connect_refused:
            buf_format(&line, "no server running on %.*s\n", (int)path.len, path.ptr);
            break;
        case platform_connect_busy:
            buf_format(&line, "%.*s is running but not answering\n", (int)path.len, path.ptr);
            break;
        case platform_connect_other:
            buf_format(&line, "error connecting to %.*s (%s)\n", (int)path.len, path.ptr, err.text);
            break;
        }
        cli_say(buf_str(&line), true);
        buf_drop(&line);
        buf_drop(&payload);
        platform_mutex_finish(&cli_out.lock);
        return 1;
    }

    struct cli_client c = {.flags = flags, .exit_reason = SESSIONS_CLI_EXIT_NONE};
    buf_init(&c.shell_command, alloc_heap());
    buf_init(&c.exit_session, alloc_heap());
    buf_init(&c.exit_message, alloc_heap());
    buf_init(&c.exec_command, alloc_heap());
    if (o->has_shell_command) {
        buf_put(&c.shell_command, buf_str(&o->shell_command));
        c.has_shell_command = true;
    }
    platform_reactor_init(&c.reactor);
    cli_reader_queue = platform_reactor_sender(&c.reactor);
    struct platform_thread *reader = nullptr;
    if (platform_thread_start(cli_read_server, nullptr, 0, "client reader", &reader, &err) == status_ok) {
        platform_thread_detach(reader);
    } else {
        platform_queue_unref(cli_reader_queue);
        (void)platform_send(c.reactor.queue,
                            platform_input_output_end(platform_input_client_frame, CLI_SOURCE_SERVER));
    }
    // The client's signals (client_main's proc_set_signals): SIGTERM, SIGHUP, SIGCONT and
    // SIGWINCH to the loop; on Unix SIGINT, SIGQUIT, SIGPIPE, SIGTSTP, SIGTTIN and SIGTTOU are
    // ignored.
    static const int32_t ignored[] = {PLATFORM_SIGINT,  PLATFORM_SIGQUIT, PLATFORM_SIGPIPE,
                                      PLATFORM_SIGTSTP, PLATFORM_SIGTTIN, PLATFORM_SIGTTOU};
    for (size_t i = 0; i < sizeof ignored / sizeof ignored[0]; i++) {
        platform_signal_ignore(ignored[i]);
    }
    static const int32_t heard[] = {PLATFORM_SIGTERM, PLATFORM_SIGHUP, PLATFORM_SIGCONT, PLATFORM_SIGWINCH};
    platform_signal_start(platform_reactor_sender(&c.reactor), heard, sizeof heard / sizeof heard[0]);

    int32_t status = -1;
    cli_send_identify(&c, o);
    if (has_payload) {
        if (payload.len > SESSIONS_PROTO_MAX_PAYLOAD) {
            cli_say(STR("command too long\n"), true);
            status = 1;
        } else if (!cli_send(SESSIONS_MSG_COMMAND, buf_str(&payload))) {
            cli_say(STR("failed to send command\n"), true);
            status = 1;
        }
    } else {
        (void)cli_send(SESSIONS_MSG_SHELL, STR(""));
    }
    buf_drop(&payload);

    // A client that hears nothing says so, and goes on waiting.
    platform_reactor_timer(&c.reactor, CLI_TIMER_ANSWER, (uint64_t)CLI_ANSWER_WAIT * 1000u);
    bool heard_any = false;
    struct sessions_proto_decoder decoder;
    sessions_proto_decoder_init(&decoder, alloc_heap());
    while (status < 0 && !c.done) {
        struct platform_input in = platform_reactor_next(&c.reactor);
        switch (in.kind) {
        case platform_input_client_frame: {
            const struct platform_bytes *b = platform_input_bytes(&in);
            if (b->end) {
                cli_lost(&c, path);
                break;
            }
            if (!heard_any) {
                heard_any = true;
                platform_reactor_cancel_timer(&c.reactor, CLI_TIMER_ANSWER);
            }
            sessions_proto_decoder_push(&decoder, (str){(const char *)b->ptr, b->len});
            if (!cli_frames(&c, &decoder)) {
                cli_lost(&c, path);
            }
            break;
        }
        case platform_input_signal:
            cli_signal(&c, platform_input_signal_number(&in));
            break;
        case platform_input_timer: {
            struct buf line;
            buf_init(&line, alloc_heap());
            buf_format(&line, "%.*s has not answered for %u seconds, still waiting\n", (int)path.len, path.ptr,
                       CLI_ANSWER_WAIT);
            cli_say(buf_str(&line), true);
            buf_drop(&line);
            break;
        }
        case platform_input_pane_output:
        case platform_input_job_output:
        case platform_input_exited:
        case platform_input_connected:
        case platform_input_global_key:
        case platform_input_wake:
        // Only the world's shell's programs are stopped (platform_shell_start), and the client starts none.
        case platform_input_stopped:
            break;
        }
        platform_input_free(&in);
    }
    sessions_proto_decoder_drop(&decoder);
    platform_signal_stop();
    cli_relay_stop(&c);
    if (status < 0) {
        if (c.exit_type == SESSIONS_MSG_EXEC && c.has_exec) {
            c.has_exec = false;
            cli_exec(&c, STR(""), buf_str(&c.exec_command));
        }
        struct buf message;
        buf_init(&message, alloc_heap());
        if (c.exit_reason != SESSIONS_CLI_EXIT_NONE) {
            str session = buf_str(&c.exit_session);
            sessions_cli_exit_message(c.exit_reason, c.has_exit_session ? &session : nullptr,
                                      buf_str(&c.exit_message), &message);
        }
        if (c.attached) {
            if (c.exit_reason != SESSIONS_CLI_EXIT_NONE) {
                struct buf line;
                buf_init(&line, alloc_heap());
                buf_format(&line, "[%.*s]\n", (int)message.len, message.ptr);
                cli_say(buf_str(&line), false);
                buf_drop(&line);
            }
            if (c.exit_type == SESSIONS_MSG_DETACHKILL) {
                uint32_t parent = platform_pid_parent(platform_process_id());
                if (parent > 1) {
                    (void)platform_kill(parent, PLATFORM_SIGHUP, &err);
                }
            }
        } else if (c.exit_reason != SESSIONS_CLI_EXIT_NONE) {
            buf_put_byte(&message, '\n');
            cli_say(buf_str(&message), true);
        }
        buf_drop(&message);
        status = c.exit_val;
    }
    // The reader thread ends with the connection; what it still sends goes nowhere.
    platform_stream_shutdown(cli_out.stream);
    platform_reactor_finish(&c.reactor);
    cli_client_drop(&c);
    return status;
}
