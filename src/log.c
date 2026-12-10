// The logs (log.h): -v's debug log, the sessions log through logline, and fatal.
//
// From tmux's log.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/log.h"

#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/server.h"

#include "platform/core.h"
#include "platform/file.h"
#include "platform/thread.h"

#include <stdarg.h>
#include <stdlib.h>

// Flight reports (flight.c) are kept this long.
#define LOG_MESSAGE_DAYS 30
// The most fields a line takes, the socket included.
#define LOG_FIELDS 16
// The longest value a line keeps whole.
#define LOG_VALUE_BYTES 65536

// An error line written since the loop last told it: the message and its fields as written
// (masked, the socket last), as the C's log_record handed them to EVENT_ERROR_LOGGED.
struct log_error {
    struct buf message;
    size_t count;
    struct buf keys[LOG_FIELDS];
    struct buf values[LOG_FIELDS];
};

// Everything below is the process's, behind log_lock: the platform's threads log too.
static struct platform_mutex log_lock = PLATFORM_MUTEX_INIT;
static int32_t log_level_now;
static bool log_file_open;
static struct platform_file log_file;
static struct buf log_socket_path;
static bool log_record_open;
static struct logline_logger log_record;
static struct log_error *log_errors;
static size_t log_errors_len;
static size_t log_errors_cap;
static void (*log_crashed)(str why);

void sessions_log_open_record(str path) {
    platform_mutex_lock(&log_lock);
    if (log_record_open) {
        logline_close(&log_record);
    }
    logline_logger_open(&log_record, path);
    log_record_open = true;
    platform_mutex_unlock(&log_lock);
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

void sessions_log_socket(struct buf *out) {
    platform_mutex_lock(&log_lock);
    buf_put(out, buf_str(&log_socket_path));
    platform_mutex_unlock(&log_lock);
}

void sessions_log_set_crash_hook(void (*hook)(str why)) {
    platform_mutex_lock(&log_lock);
    if (log_crashed == nullptr) {
        log_crashed = hook;
    }
    platform_mutex_unlock(&log_lock);
}

bool sessions_log_is_flight_log(str name) {
    if (!str_starts_with(name, STR("tmux-"))) {
        return false;
    }
    str rest = str_slice(name, 5, name.len - 5);
    size_t digits = 0;
    while (digits < rest.len && rest.ptr[digits] >= '0' && rest.ptr[digits] <= '9') {
        digits++;
    }
    str tail = str_slice(rest, digits, rest.len - digits);
    return digits != 0 && (str_eq(tail, STR(".log")) || str_eq(tail, STR(".log.1")));
}

void sessions_log_prune_messages(str dir) {
    int64_t cutoff = platform_unix_ms() / 1000 - (int64_t)LOG_MESSAGE_DAYS * 86400;
    struct platform_buf_list names;
    platform_buf_list_init(&names, alloc_heap());
    struct error err;
    if (platform_dir_list(dir, &names, &err) == status_ok) {
        struct buf path;
        buf_init(&path, alloc_heap());
        for (size_t i = 0; i < names.len; i++) {
            str name = buf_str(&names.items[i]);
            if (!sessions_log_is_flight_log(name)) {
                continue;
            }
            buf_clear(&path);
            buf_put(&path, dir);
            buf_put_byte(&path, '/');
            buf_put(&path, name);
            int64_t modified = 0;
            if (platform_file_modified(buf_str(&path), &modified, &err) == status_ok && modified < cutoff) {
                (void)platform_file_remove(buf_str(&path), &err);
            }
        }
        buf_drop(&path);
    }
    platform_buf_list_drop(&names);
}

void sessions_log_record_value(str value, struct buf *out) {
    size_t start = out->len;
    logline_redact(value, out);
    if (out->len - start > LOG_VALUE_BYTES) {
        size_t end = start + LOG_VALUE_BYTES - 12;
        // Back to a character's first byte.
        while (end > start && ((uint8_t)out->ptr[end] & 0xc0) == 0x80) {
            end--;
        }
        out->len = end;
        buf_put(out, STR(" [truncated]"));
    }
}

// Writes one line of the sessions log (log_record): the message, then key and value pairs (an
// absent value leaves its field out), then the socket. Called with log_lock held.
static void log_record_line(enum logline_level level, str message, const struct sessions_log_field *fields,
                            size_t count) {
    if (!log_record_open) {
        return;
    }
    struct buf values[LOG_FIELDS];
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
    shown[n] = (struct logline_field){STR("socket"), buf_str(&log_socket_path)};
    logline_log(&log_record, level, message, shown, n + 1);
    if (level == logline_level_error) {
        if (log_errors_len == log_errors_cap) {
            size_t cap = log_errors_cap == 0 ? 4 : log_errors_cap * 2;
            log_errors = log_errors == nullptr ? ALLOC(alloc_heap(), struct log_error, cap)
                                               : ALLOC_RESIZE(alloc_heap(), log_errors, log_errors_cap, cap);
            log_errors_cap = cap;
        }
        struct log_error *e = &log_errors[log_errors_len++];
        buf_init(&e->message, alloc_heap());
        buf_put(&e->message, message);
        e->count = n + 1;
        for (size_t i = 0; i <= n; i++) {
            buf_init(&e->keys[i], alloc_heap());
            buf_put(&e->keys[i], shown[i].key);
            buf_init(&e->values[i], alloc_heap());
            buf_put(&e->values[i], shown[i].value);
        }
    }
    for (size_t i = 0; i < n; i++) {
        buf_drop(&values[i]);
    }
}

void sessions_log_message(str message, const struct sessions_log_field *fields, size_t count) {
    platform_mutex_lock(&log_lock);
    log_record_line(logline_level_error, message, fields, count);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_event(str message, const struct sessions_log_field *fields, size_t count) {
    platform_mutex_lock(&log_lock);
    log_record_line(logline_level_info, message, fields, count);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_platform_line(enum logline_level level, str text) {
    platform_mutex_lock(&log_lock);
    log_record_line(level, text, nullptr, 0);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_platform_fields(enum logline_level level, str message, const struct logline_field *fields,
                                  size_t count) {
    struct sessions_log_field own[LOG_FIELDS];
    size_t n = count < LOG_FIELDS ? count : LOG_FIELDS;
    for (size_t i = 0; i < n; i++) {
        own[i] = (struct sessions_log_field){fields[i].key, fields[i].value, false};
    }
    platform_mutex_lock(&log_lock);
    log_record_line(level, message, own, n);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_raise_errors(struct sessions_core *core) {
    platform_mutex_lock(&log_lock);
    struct log_error *taken = log_errors;
    size_t len = log_errors_len, cap = log_errors_cap;
    log_errors = nullptr;
    log_errors_len = log_errors_cap = 0;
    platform_mutex_unlock(&log_lock);
    for (size_t i = 0; i < len; i++) {
        struct log_error *e = &taken[i];
        struct sessions_event_field fields[LOG_FIELDS];
        for (size_t f = 0; f < e->count; f++) {
            fields[f] = (struct sessions_event_field){buf_str(&e->keys[f]), buf_str(&e->values[f])};
        }
        struct sessions_event ev = {.kind = SESSIONS_EVENT_ERROR_LOGGED};
        ev.error_logged.text = buf_str(&e->message);
        ev.error_logged.fields = fields;
        ev.error_logged.field_count = e->count;
        sessions_core_raise(core, &ev);
        buf_drop(&e->message);
        for (size_t f = 0; f < e->count; f++) {
            buf_drop(&e->keys[f]);
            buf_drop(&e->values[f]);
        }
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
    platform_mutex_lock(&log_lock);
    int32_t level = log_level_now;
    platform_mutex_unlock(&log_lock);
    return level;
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
    buf_drop(&path);
}

void sessions_log_open(str name) {
    platform_mutex_lock(&log_lock);
    log_open_file(name);
    platform_mutex_unlock(&log_lock);
}

void sessions_log_close(void) {
    platform_mutex_lock(&log_lock);
    log_close_file();
    platform_mutex_unlock(&log_lock);
}

// The errors logged and not yet raised, freed.
static void log_errors_drop(void) {
    for (size_t i = 0; i < log_errors_len; i++) {
        struct log_error *e = &log_errors[i];
        buf_drop(&e->message);
        for (size_t f = 0; f < e->count; f++) {
            buf_drop(&e->keys[f]);
            buf_drop(&e->values[f]);
        }
    }
    if (log_errors != nullptr) {
        ALLOC_DROP(alloc_heap(), log_errors, log_errors_cap);
    }
    log_errors = nullptr;
    log_errors_len = log_errors_cap = 0;
}

void sessions_log_end(void) {
    platform_mutex_lock(&log_lock);
    log_close_file();
    if (log_record_open) {
        logline_close(&log_record);
        log_record_open = false;
    }
    if (log_socket_path.a != nullptr) {
        buf_drop(&log_socket_path);
        log_socket_path = (struct buf){0};
    }
    log_errors_drop();
    log_level_now = 0;
    platform_mutex_unlock(&log_lock);
}

bool sessions_log_enabled(void) {
    platform_mutex_lock(&log_lock);
    bool open = log_file_open;
    platform_mutex_unlock(&log_lock);
    return open;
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
    sessions_log_vis(text, &line);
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
        cut++;
        while (cut < text.len && ((uint8_t)text.ptr[cut] & 0xc0) == 0x80) {
            cut++;
        }
    }
    if (hook != nullptr) {
        hook(str_slice(text, 0, cut));
    }
    exit(1);
}
