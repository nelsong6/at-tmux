// The words a world's server starts from, its socket and the person's folders (start.h).
//
// From tmux's tmux.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/start.h"

#include "platform/core.h"
#include "platform/system.h"
#include "platform/tty.h"

#include <language.h>

void sessions_start_options_init(struct sessions_start_options *o, struct allocator *a) {
    *o = (struct sessions_start_options){0};
    platform_buf_list_init(&o->config_files, a);
    buf_init(&o->label, a);
    buf_init(&o->path, a);
    buf_init(&o->upgrade, a);
}

void sessions_start_options_drop(struct sessions_start_options *o) {
    platform_buf_list_drop(&o->config_files);
    buf_drop(&o->label);
    buf_drop(&o->path);
    buf_drop(&o->upgrade);
}

STATUS static enum status start_usage_error(struct error *err) {
    error_set(err, "usage: ix -D [-v] [-f file] [-L socket-name] [-S socket-path]\n");
    return status_failed;
}

// -S: on Windows a label, so a Unix path's folders are dropped with a warning.
static void start_socket_option(str v, struct buf *out) {
#ifdef _WIN32
    size_t slash = v.len;
    for (size_t i = 0; i < v.len; i++) {
        if (v.ptr[i] == '/') {
            slash = i;
        }
    }
    if (slash != v.len) {
        struct buf warning;
        buf_init(&warning, alloc_heap());
        buf_format(&warning,
                   "warning: -S \"%.*s\" is a Unix-style path; on Windows the basename is used as an IPC label\n",
                   (int)v.len, v.ptr);
        struct error err;
        (void)platform_stderr_write(buf_str(&warning), &err);
        buf_drop(&warning);
        str base = str_slice(v, slash + 1, v.len - slash - 1);
        buf_put(out, base.len == 0 ? STR("default") : base);
        return;
    }
#endif
    buf_put(out, v);
}

// --listening's value, a whole number of at most 19 digits. False for anything else.
static bool start_number(str v, uint64_t *out) {
    if (v.len == 0 || v.len > 19) {
        return false;
    }
    uint64_t n = 0;
    for (size_t i = 0; i < v.len; i++) {
        if (v.ptr[i] < '0' || v.ptr[i] > '9') {
            return false;
        }
        n = n * 10 + (uint64_t)(v.ptr[i] - '0');
    }
    *out = n;
    return true;
}

static void start_config_file(str v, struct platform_buf_list *files) {
#ifdef _WIN32
    if (str_eq(v, STR("/dev/null"))) {
        v = STR("NUL");
    }
#endif
    platform_buf_list_push(files, v);
}

enum status sessions_start_parse(const str *args, size_t count, struct sessions_start_options *o,
                                 struct error *err) {
    for (size_t i = 0; i < count; i++) {
        str a = args[i];
        if (str_eq(a, STR("-D"))) {
            o->server = true;
            continue;
        }
        if (str_eq(a, STR("-v"))) {
            o->verbose++;
            continue;
        }
        // Every other word has its value after it.
        if (i + 1 >= count) {
            return start_usage_error(err);
        }
        i++;
        str value = args[i];
        if (str_eq(a, STR("-f"))) {
            start_config_file(value, &o->config_files);
        } else if (str_eq(a, STR("-L"))) {
            o->has_label = true;
            buf_clear(&o->label);
            buf_put(&o->label, value);
        } else if (str_eq(a, STR("-S"))) {
            o->has_path = true;
            buf_clear(&o->path);
            start_socket_option(value, &o->path);
        } else if (str_eq(a, STR("--listening"))) {
            if (!start_number(value, &o->listening)) {
                return start_usage_error(err);
            }
            o->has_listening = true;
        } else if (str_eq(a, STR("--upgrade"))) {
            o->has_upgrade = true;
            buf_clear(&o->upgrade);
            buf_put(&o->upgrade, value);
        } else {
            return start_usage_error(err);
        }
    }
    o->keep_empty = o->server && o->has_label && !o->has_path;
    return status_ok;
}

enum status sessions_make_label(str label, struct buf *out, struct error *err) {
#ifdef _WIN32
    for (size_t i = 0; i < label.len; i++) {
        char c = label.ptr[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                  c == '_' || c == '-';
        if (!ok) {
            error_set(err, "bad label character '%c' (allowed: A-Z a-z 0-9 . _ -)", c);
            return status_failed;
        }
    }
    lang_ix_address(label, out);
    return status_ok;
#else
    struct buf address;
    buf_init(&address, out->a);
    lang_ix_address(label, &address);
    str dir = platform_path_parent(buf_str(&address));
    if (dir.len != 0 && platform_private_dir(dir, err) != status_ok) {
        buf_drop(&address);
        return status_failed;
    }
    buf_put(out, buf_str(&address));
    buf_drop(&address);
    return status_ok;
#endif
}

str sessions_socket_label(str path) {
#ifdef _WIN32
    struct buf user;
    buf_init(&user, alloc_heap());
    if (!platform_user_name(platform_uid(), &user) || user.len == 0) {
        buf_clear(&user);
        buf_put(&user, STR("user"));
    }
    struct buf find;
    buf_init(&find, alloc_heap());
    buf_format(&find, "-%.*s-", (int)user.len, user.ptr);
    size_t at = str_find(path, buf_str(&find));
    size_t after = at + find.len;
    buf_drop(&find);
    buf_drop(&user);
    if (at != path.len && after < path.len) {
        return str_slice(path, after, path.len - after);
    }
    for (size_t i = path.len; i > 0; i--) {
        if (path.ptr[i - 1] == '\\') {
            return str_slice(path, i, path.len - i);
        }
    }
#endif
    for (size_t i = path.len; i > 0; i--) {
        if (path.ptr[i - 1] == '/') {
            return str_slice(path, i, path.len - i);
        }
    }
    return path;
}

bool sessions_find_cwd(struct buf *out) {
    struct buf cwd;
    buf_init(&cwd, alloc_heap());
    struct error err;
    if (platform_current_dir(&cwd, &err) != status_ok) {
        buf_drop(&cwd);
        return false;
    }
    struct buf pwd;
    buf_init(&pwd, alloc_heap());
    bool kept = false;
    if (platform_env(platform_env_pwd, &pwd) && pwd.len != 0) {
        struct buf a, b;
        buf_init(&a, alloc_heap());
        buf_init(&b, alloc_heap());
        kept = platform_canonicalize(buf_str(&pwd), &a, &err) == status_ok &&
               platform_canonicalize(buf_str(&cwd), &b, &err) == status_ok && str_eq(buf_str(&a), buf_str(&b));
        buf_drop(&a);
        buf_drop(&b);
    }
    buf_put(out, kept ? buf_str(&pwd) : buf_str(&cwd));
    buf_drop(&pwd);
    buf_drop(&cwd);
    return true;
}

bool sessions_find_home(struct buf *out) {
    struct buf v;
    buf_init(&v, alloc_heap());
#ifdef _WIN32
    if (!(platform_env(platform_env_userprofile, &v) && v.len != 0)) {
        buf_clear(&v);
        if (!(platform_env(platform_env_home, &v) && v.len != 0)) {
            buf_clear(&v);
            buf_put(&v, STR("C:\\"));
        }
    }
    buf_put(out, buf_str(&v));
    buf_drop(&v);
    return true;
#else
    bool found = platform_env(platform_env_home, &v) && v.len != 0;
    if (found) {
        buf_put(out, buf_str(&v));
    }
    buf_drop(&v);
    return found;
#endif
}
