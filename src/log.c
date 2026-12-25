// The logs (log.h): -v's debug log, the sessions log through logline, and fatal.
//
// From tmux's log.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/log.h"

#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/server.h"

#include "base/utf8.h"
#include "platform/core.h"
#include "platform/file.h"
#include "platform/thread.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>

// The most fields a line takes, the socket included.
#define LOG_FIELDS 16
// The longest value a line keeps whole.
#define LOG_VALUE_BYTES 65536

// A line kept, its message and its fields: an error's as written (masked, the socket last) until the loop has told it,
// as the C's log_record handed them to EVENT_ERROR_LOGGED; and one for the writer's thread until it has written it.
struct log_line {
    struct buf message;
    size_t count;
    struct buf keys[LOG_FIELDS];
    struct buf values[LOG_FIELDS];
};

// Everything below is the process's, behind log_lock: the platform's threads log too. The loop takes it on each pass, so nobody
// holds it while a line goes to the sessions log's file.
static struct platform_mutex log_lock = PLATFORM_MUTEX_INIT;
static _Atomic int32_t log_level_now; // these two are asked without it, for each line that isn't logged
static atomic_bool log_file_open;
static struct platform_file log_file;
static struct buf log_socket_path;
static struct log_line *log_errors;
static size_t log_errors_len;
static size_t log_errors_cap;
static void (*log_crashed)(str why);

// The sessions log has a lock of its own: a line may wait for a disk that something else keeps busy, and who writes another waits
// with it. Taken with no other lock held, and by nobody that a key waits for.
static struct platform_mutex log_record_lock = PLATFORM_MUTEX_INIT;
static atomic_bool log_record_open; // asked without it
static struct logline_logger log_record;

// What sessions_log_event_later was given (struct log_line), and the thread that writes it. The loop's own.
static struct platform_queue *log_later;
static struct platform_thread *log_later_writer;

static void log_line_keep(struct log_line *l, str message, const struct logline_field *fields, size_t count) {
    buf_init(&l->message, alloc_heap());
    buf_put(&l->message, message);
    l->count = count;
    for (size_t i = 0; i < count; i++) {
        buf_init(&l->keys[i], alloc_heap());
        buf_put(&l->keys[i], fields[i].key);
        buf_init(&l->values[i], alloc_heap());
        buf_put(&l->values[i], fields[i].value);
    }
}

static void log_line_drop(struct log_line *l) {
    buf_drop(&l->message);
    for (size_t i = 0; i < l->count; i++) {
        buf_drop(&l->keys[i]);
        buf_drop(&l->values[i]);
    }
}

void sessions_log_open_record(str path) {
    platform_mutex_lock(&log_record_lock);
    if (log_record_open) {
        logline_close(&log_record);
    }
    logline_logger_open(&log_record, path);
    log_record_open = true;
    platform_mutex_unlock(&log_record_lock);
}

void sessions_log_set_socket(str path) {
    platform_mutex_lock(&log_lock);
    if (log_socket_path.a == nullptr) {
        buf_init(&log_socket_path, alloc_heap());
    }
    buf_clear(&log_socket_path);
    buf_put(&log_socket_path, path);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_set_crash_hook(void (*hook)(str why)) {
    platform_mutex_lock(&log_lock);
    if (log_crashed == nullptr) {
        log_crashed = hook;
    }
    platform_mutex_unlock(&log_lock);
}

void sessions_log_record_value(str value, struct buf *out) {
    size_t start = out->len;
    logline_redact(value, out);
    if (out->len - start > LOG_VALUE_BYTES) {
        // Back to a character's first byte.
        out->len = start + utf8_floor_boundary(str_slice(buf_str(out), start, out->len - start), LOG_VALUE_BYTES - 12);
        buf_put(out, STR(" [truncated]"));
    }
}

// The socket every line names, appended to out.
static void log_socket(struct buf *out) {
    platform_mutex_lock(&log_lock);
    buf_put(out, buf_str(&log_socket_path));
    platform_mutex_unlock(&log_lock);
}

static void log_record_write(enum logline_level level, str message, const struct logline_field *shown, size_t n) {
    platform_mutex_lock(&log_record_lock);
    if (log_record_open) {
        logline_log(&log_record, level, message, shown, n);
    }
    platform_mutex_unlock(&log_record_lock);
}

// Writes one line of the sessions log (log_record): the message, then key and value pairs (an
// absent value leaves its field out), then the socket.
static void log_record_line(enum logline_level level, str message, const struct sessions_log_field *fields,
                            size_t count) {
    if (!log_record_open) {
        return;
    }
    struct buf values[LOG_FIELDS], socket;
    struct logline_field shown[LOG_FIELDS];
    size_t n = 0;
    for (size_t i = 0; i < count && n < LOG_FIELDS - 1; i++) {
        if (fields[i].absent) {
            continue;
        }
        buf_init(&values[n], alloc_heap());
        sessions_log_record_value(fields[i].value, &values[n]);
        shown[n] = (struct logline_field){fields[i].key, buf_str(&values[n])};
        n++;
    }
    buf_init(&socket, alloc_heap());
    log_socket(&socket);
    shown[n] = (struct logline_field){STR("socket"), buf_str(&socket)};
    log_record_write(level, message, shown, n + 1);
    if (level == logline_level_error) {
        platform_mutex_lock(&log_lock);
        if (log_errors_len == log_errors_cap) {
            size_t cap = log_errors_cap == 0 ? 4 : log_errors_cap * 2;
            log_errors = log_errors == nullptr ? ALLOC(alloc_heap(), struct log_line, cap)
                                               : ALLOC_RESIZE(alloc_heap(), log_errors, log_errors_cap, cap);
            log_errors_cap = cap;
        }
        log_line_keep(&log_errors[log_errors_len++], message, shown, n + 1);
        platform_mutex_unlock(&log_lock);
    }
    buf_drop(&socket);
    for (size_t i = 0; i < n; i++) {
        buf_drop(&values[i]);
    }
}

void sessions_log_message(str message, const struct sessions_log_field *fields, size_t count) {
    log_record_line(logline_level_error, message, fields, count);
}

void sessions_log_event(str message, const struct sessions_log_field *fields, size_t count) {
    log_record_line(logline_level_info, message, fields, count);
}

// The writer's thread: a slow disk holds up this one alone.
static void log_later_write(void *arg) {
    struct platform_queue *q = arg;
    struct log_line l;
    while (platform_queue_recv(q, &l)) {
        struct logline_field shown[LOG_FIELDS];
        for (size_t i = 0; i < l.count; i++) {
            struct buf masked;
            buf_init(&masked, alloc_heap());
            sessions_log_record_value(buf_str(&l.values[i]), &masked);
            buf_drop(&l.values[i]);
            l.values[i] = masked;
            shown[i] = (struct logline_field){buf_str(&l.keys[i]), buf_str(&l.values[i])};
        }
        log_record_write(logline_level_info, buf_str(&l.message), shown, l.count);
        log_line_drop(&l);
    }
}

void sessions_log_event_later(str message, const struct sessions_log_field *fields, size_t count) {
    const bool open = log_record_open;
    struct buf socket;
    buf_init(&socket, alloc_heap());
    log_socket(&socket);
    struct error err;
    if (open && log_later == nullptr) {
        log_later = platform_queue_new(alloc_heap(), sizeof(struct log_line));
        if (platform_thread_start(log_later_write, log_later, 0, "log", &log_later_writer, &err) != status_ok) {
            platform_queue_unref(log_later);
            log_later = nullptr;
        }
    }
    if (log_later != nullptr) {
        struct logline_field shown[LOG_FIELDS];
        size_t n = 0;
        for (size_t i = 0; i < count && n < LOG_FIELDS - 1; i++) {
            if (!fields[i].absent) {
                shown[n++] = (struct logline_field){fields[i].key, fields[i].value};
            }
        }
        shown[n++] = (struct logline_field){STR("socket"), buf_str(&socket)};
        struct log_line l;
        log_line_keep(&l, message, shown, n);
        if (!platform_queue_send(log_later, &l)) {
            log_line_drop(&l);
        }
    } else if (open) {
        sessions_log_event(message, fields, count);
    }
    buf_drop(&socket);
}

void sessions_log_settle(void) {
    if (log_later != nullptr) {
        platform_queue_close(log_later);
        platform_thread_join(log_later_writer);
        platform_queue_unref(log_later);
        log_later = nullptr;
    }
}

void sessions_log_platform_line(enum logline_level level, str text) {
    log_record_line(level, text, nullptr, 0);
}

void sessions_log_platform_fields(enum logline_level level, str message, const struct logline_field *fields,
                                  size_t count) {
    struct sessions_log_field own[LOG_FIELDS];
    size_t n = count < LOG_FIELDS ? count : LOG_FIELDS;
    for (size_t i = 0; i < n; i++) {
        own[i] = (struct sessions_log_field){fields[i].key, fields[i].value, false};
    }
    log_record_line(level, message, own, n);
}

void sessions_log_raise_errors(struct sessions_core *core) {
    platform_mutex_lock(&log_lock);
    struct log_line *taken = log_errors;
    size_t len = log_errors_len, cap = log_errors_cap;
    log_errors = nullptr;
    log_errors_len = log_errors_cap = 0;
    platform_mutex_unlock(&log_lock);
    for (size_t i = 0; i < len; i++) {
        struct log_line *e = &taken[i];
        struct sessions_event_field fields[LOG_FIELDS];
        for (size_t f = 0; f < e->count; f++) {
            fields[f] = (struct sessions_event_field){buf_str(&e->keys[f]), buf_str(&e->values[f])};
        }
        struct sessions_event ev = {.kind = SESSIONS_EVENT_ERROR_LOGGED};
        ev.error_logged.text = buf_str(&e->message);
        ev.error_logged.fields = fields;
        ev.error_logged.field_count = e->count;
        sessions_core_raise(core, &ev);
        log_line_drop(e);
    }
    if (taken != nullptr) {
        ALLOC_DROP(alloc_heap(), taken, cap);
    }
}

void sessions_log_add_level(void) {
    platform_mutex_lock(&log_lock);
    log_level_now++;
    platform_mutex_unlock(&log_lock);
}

int32_t sessions_log_level(void) {
    return log_level_now;
}

// Called with log_lock held.
static void log_close_file(void) {
    if (log_file_open) {
        platform_file_close(&log_file);
        log_file_open = false;
    }
}

// Called with log_lock held.
static void log_open_file(str name) {
    if (log_level_now == 0) {
        return;
    }
    log_close_file();
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "ix-%.*s-%u.log", (int)name.len, name.ptr, platform_process_id());
    struct error err;
    log_file_open = platform_file_open(buf_str(&path), platform_open_append, &log_file, &err) == status_ok;
    if (log_file_open && platform_file_chmod(buf_str(&path), 0600, &err) != status_ok) {
        log_close_file(); // it holds commands: for no one else to read
    }
    buf_drop(&path);
}

void sessions_log_open(str name) {
    platform_mutex_lock(&log_lock);
    log_open_file(name);
    platform_mutex_unlock(&log_lock);
}

// The errors logged and not yet raised, freed.
static void log_errors_drop(void) {
    for (size_t i = 0; i < log_errors_len; i++) {
        log_line_drop(&log_errors[i]);
    }
    if (log_errors != nullptr) {
        ALLOC_DROP(alloc_heap(), log_errors, log_errors_cap);
    }
    log_errors = nullptr;
    log_errors_len = log_errors_cap = 0;
}

void sessions_log_end(void) {
    sessions_log_settle();
    platform_mutex_lock(&log_record_lock);
    if (log_record_open) {
        logline_close(&log_record);
        log_record_open = false;
    }
    platform_mutex_unlock(&log_record_lock);
    platform_mutex_lock(&log_lock);
    log_close_file();
    if (log_socket_path.a != nullptr) {
        buf_drop(&log_socket_path);
        log_socket_path = (struct buf){0};
    }
    log_errors_drop();
    log_level_now = 0;
    platform_mutex_unlock(&log_lock);
}

bool sessions_log_enabled(void) {
    return log_file_open;
}

void sessions_log_vis(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        uint8_t b = (uint8_t)s.ptr[i];
        switch (b) {
        case '\\':
            buf_put(out, STR("\\\\"));
            break;
        case '\n':
            buf_put(out, STR("\\n"));
            break;
        case '\r':
            buf_put(out, STR("\\r"));
            break;
        case '\t':
            buf_put(out, STR("\\t"));
            break;
        case 0x07:
            buf_put(out, STR("\\a"));
            break;
        case 0x08:
            buf_put(out, STR("\\b"));
            break;
        case 0x0b:
            buf_put(out, STR("\\v"));
            break;
        case 0x0c:
            buf_put(out, STR("\\f"));
            break;
        case 0:
            // \0 is ambiguous before a digit, so vis writes \000 there.
            if (i + 1 < s.len && s.ptr[i + 1] >= '0' && s.ptr[i + 1] <= '7') {
                buf_put(out, STR("\\000"));
            } else {
                buf_put(out, STR("\\0"));
            }
            break;
        default:
            if (b >= 0x20 && b <= 0x7e) {
                buf_put_byte(out, (char)b);
            } else {
                buf_format(out, "\\%03o", b);
            }
            break;
        }
    }
}

// Called with log_lock held.
static void log_write(str prefix, str text) {
    if (!log_file_open) {
        return;
    }
    int64_t ns = platform_unix_ns();
    struct buf line;
    buf_init(&line, alloc_heap());
    buf_format(&line, "%lld.%06lld ", (long long)(ns / 1000000000), (long long)(ns % 1000000000 / 1000));
    buf_put(&line, prefix);
    struct buf masked; // a command in it may hold a key
    buf_init(&masked, alloc_heap());
    logline_redact(text, &masked);
    sessions_log_vis(buf_str(&masked), &line);
    buf_drop(&masked);
    buf_put_byte(&line, '\n');
    struct error err;
    (void)platform_file_write_all(log_file, buf_str(&line), &err);
    buf_drop(&line);
}

void sessions_log_debug_line(str text) {
    platform_mutex_lock(&log_lock);
    log_write(STR(""), text);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_debug(const char *format, ...) {
    if (!sessions_log_enabled()) {
        return;
    }
    struct buf line;
    buf_init(&line, alloc_heap());
    va_list args;
    va_start(args, format);
    buf_vformat(&line, format, args);
    va_end(args);
    sessions_log_debug_line(buf_str(&line));
    buf_drop(&line);
}

void sessions_log_toggle(str name) {
    platform_mutex_lock(&log_lock);
    if (log_level_now == 0) {
        log_level_now = 1;
        log_open_file(name);
        log_write(STR(""), STR("log opened"));
    } else {
        log_write(STR(""), STR("log closed"));
        log_level_now = 0;
        log_close_file();
    }
    platform_mutex_unlock(&log_lock);
}

void sessions_log_fatalx(str text) {
    platform_mutex_lock(&log_lock);
    log_write(STR("fatal: "), text);
    void (*hook)(str) = log_crashed;
    platform_mutex_unlock(&log_lock);
    // The first 255 characters say why.
    size_t cut = 0;
    for (size_t chars = 0; cut < text.len && chars < 255; chars++) {
        cut = utf8_ceil_boundary(text, cut + 1);
    }
    if (hook != nullptr) {
        hook(str_slice(text, 0, cut));
    }
    exit(1);
}
