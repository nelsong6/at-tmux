// tmux.c's command line, the world's socket and the person's folders (start.h).
//
// From tmux's tmux.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/start.h"

#include "sessions/server.h"

#include "platform/core.h"
#include "platform/system.h"
#include "platform/tty.h"

#include <language.h>

void sessions_start_options_init(struct sessions_start_options *o, struct allocator *a) {
    *o = (struct sessions_start_options){0};
    platform_buf_list_init(&o->feature_names, a);
    buf_init(&o->shell_command, a);
    platform_buf_list_init(&o->config_files, a);
    buf_init(&o->label, a);
    buf_init(&o->path, a);
    platform_buf_list_init(&o->words, a);
    buf_init(&o->exit_text, a);
    buf_init(&o->upgrade, a);
}

void sessions_start_options_drop(struct sessions_start_options *o) {
    platform_buf_list_drop(&o->feature_names);
    buf_drop(&o->shell_command);
    platform_buf_list_drop(&o->config_files);
    buf_drop(&o->label);
    buf_drop(&o->path);
    platform_buf_list_drop(&o->words);
    buf_drop(&o->exit_text);
    buf_drop(&o->upgrade);
}

// The name this program was started by (getprogname): its file's name without its extension.
static void start_progname(struct buf *out) {
    struct buf exe;
    buf_init(&exe, alloc_heap());
    struct error err;
    if (platform_current_exe(&exe, &err) != status_ok || exe.len == 0) {
        buf_put(out, STR("ix"));
        buf_drop(&exe);
        return;
    }
    str path = buf_str(&exe);
    size_t from = 0;
    for (size_t i = 0; i < path.len; i++) {
        if (path.ptr[i] == '/' || path.ptr[i] == '\\') {
            from = i + 1;
        }
    }
    str name = str_slice(path, from, path.len - from);
    size_t dot = name.len;
    for (size_t i = 1; i < name.len; i++) {
        if (name.ptr[i] == '.') {
            dot = i;
        }
    }
    buf_put(out, str_slice(name, 0, dot));
    buf_drop(&exe);
}

void sessions_start_usage(struct buf *out) {
    buf_put(out, STR("usage: "));
    start_progname(out);
    buf_put(out, STR(" [-2CDhlNuVv] [-c shell-command] [-f file] [-L socket-name]\n"
                     "            [-S socket-path] [-T features] [command [flags]]\n"));
}

STATUS static enum status start_usage_error(struct error *err) {
    struct buf u;
    buf_init(&u, alloc_heap());
    sessions_start_usage(&u);
    error_set(err, "%.*s", (int)u.len, u.ptr);
    buf_drop(&u);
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

// The world's long options, each with its value as the next word (or after '='): what its
// pieces tell a server they start (ORD-166). Returns false for a word that isn't one.
static bool start_long_option(const str *args, size_t count, size_t *i, struct sessions_start_options *o,
                              bool *bad) {
    str a = args[*i];
    if (str_eq(a, STR("--launched"))) {
        o->launched = true;
        return true;
    }
    static const char *const valued[] = {"--listening", "--upgrade"};
    for (size_t k = 0; k < 2; k++) {
        str name = str_from(valued[k]);
        str value;
        if (str_eq(a, name)) {
            if (*i + 1 >= count) {
                *bad = true;
                return true;
            }
            *i += 1;
            value = args[*i];
        } else if (str_starts_with(a, name) && a.len > name.len && a.ptr[name.len] == '=') {
            value = str_slice(a, name.len + 1, a.len - name.len - 1);
        } else {
            continue;
        }
        if (k == 0) {
            uint64_t n = 0;
            if (value.len == 0 || value.len > 19) {
                *bad = true;
                return true;
            }
            for (size_t j = 0; j < value.len; j++) {
                if (value.ptr[j] < '0' || value.ptr[j] > '9') {
                    *bad = true;
                    return true;
                }
                n = n * 10 + (uint64_t)(value.ptr[j] - '0');
            }
            o->has_listening = true;
            o->listening = n;
        } else {
            o->has_upgrade = true;
            buf_clear(&o->upgrade);
            buf_put(&o->upgrade, value);
        }
        return true;
    }
    return false;
}

enum status sessions_start_parse(const str *args, size_t count, struct sessions_start_options *o,
                                 struct error *err) {
    size_t i = 0;
    while (i < count) {
        str a = args[i];
        if (str_eq(a, STR("--"))) {
            i++;
            break;
        }
        bool bad = false;
        if (str_starts_with(a, STR("--")) && start_long_option(args, count, &i, o, &bad)) {
            if (bad) {
                return start_usage_error(err);
            }
            i++;
            continue;
        }
        if (a.len < 2 || a.ptr[0] != '-') {
            break;
        }
        for (size_t at = 1; at < a.len; at++) {
            char ch = a.ptr[at];
            bool takes = ch == 'c' || ch == 'f' || ch == 'L' || ch == 'S' || ch == 'T';
            str value = {0};
            if (takes) {
                if (at + 1 < a.len) {
                    value = str_slice(a, at + 1, a.len - at - 1);
                } else {
                    i++;
                    if (i >= count) {
                        return start_usage_error(err);
                    }
                    value = args[i];
                }
            }
            switch (ch) {
            case '2':
                platform_buf_list_push(&o->feature_names, STR("256"));
                break;
            case 'c':
                o->has_shell_command = true;
                buf_clear(&o->shell_command);
                buf_put(&o->shell_command, value);
                break;
            case 'D':
                o->flags |= SESSIONS_CLIENT_NOFORK;
                break;
            case 'C':
                if ((o->flags & SESSIONS_CLIENT_CONTROL) != 0) {
                    o->flags |= SESSIONS_CLIENT_CONTROLCONTROL;
                } else {
                    o->flags |= SESSIONS_CLIENT_CONTROL;
                }
                break;
            case 'd':
            case 'q':
            case 'U':
                break;
            case 'f':
                if (!o->config_named) {
                    o->config_named = true;
                    platform_buf_list_drop(&o->config_files);
                    platform_buf_list_init(&o->config_files, o->label.a);
                }
#ifdef _WIN32
                if (str_eq(value, STR("/dev/null"))) {
                    value = STR("NUL");
                }
#endif
                platform_buf_list_push(&o->config_files, value);
                break;
            case 'h':
                o->has_exit = true;
                sessions_start_usage(&o->exit_text);
                o->exit_status = 0;
                return status_ok;
            case 'V':
                o->has_exit = true;
                buf_put(&o->exit_text, STR("tmux " SESSIONS_VERSION "\n"));
                o->exit_status = 0;
                return status_ok;
            case 'l':
                o->flags |= SESSIONS_CLIENT_LOGIN;
                break;
            case 'L':
                o->has_label = true;
                buf_clear(&o->label);
                buf_put(&o->label, value);
                break;
            case 'N':
                o->flags |= SESSIONS_CLIENT_NOSTARTSERVER;
                break;
            case 'S':
                o->has_path = true;
                buf_clear(&o->path);
                start_socket_option(value, &o->path);
                break;
            case 'T':
                platform_buf_list_push(&o->feature_names, value);
                break;
            case 'u':
                o->flags |= SESSIONS_CLIENT_UTF8;
                break;
            case 'v':
                o->verbose++;
                break;
            default:
                return start_usage_error(err);
            }
            if (takes) {
                break;
            }
        }
        i++;
    }
    for (; i < count; i++) {
        platform_buf_list_push(&o->words, args[i]);
    }
    if (o->has_shell_command && o->words.len != 0) {
        return start_usage_error(err);
    }
    if ((o->flags & SESSIONS_CLIENT_NOFORK) != 0 && o->words.len != 0) {
        return start_usage_error(err);
    }
    if ((o->flags & SESSIONS_CLIENT_NOFORK) != 0 && o->has_label && !o->has_path) {
        o->keep_empty = true;
    }
    return status_ok;
}

#ifndef _WIN32
// Whether a locale names UTF-8, in either case, with its hyphen or without.
static bool start_utf8_text(str s) {
    struct buf upper;
    buf_init(&upper, alloc_heap());
    for (size_t i = 0; i < s.len; i++) {
        char x = s.ptr[i];
        buf_put_byte(&upper, x >= 'a' && x <= 'z' ? (char)(x - 'a' + 'A') : x);
    }
    str u = buf_str(&upper);
    bool utf8 = str_find(u, STR("UTF-8")) != u.len || str_find(u, STR("UTF8")) != u.len;
    buf_drop(&upper);
    return utf8;
}
#endif

bool sessions_utf8_environment(void) {
#ifdef _WIN32
    return true;
#else
    struct buf v;
    buf_init(&v, alloc_heap());
    bool set = platform_env(platform_env_ix, &v);
    if (set) {
        buf_drop(&v);
        return true;
    }
    static const enum platform_env_name names[] = {platform_env_lc_all, platform_env_lc_ctype, platform_env_lang};
    bool utf8 = false;
    for (size_t i = 0; i < 3; i++) {
        buf_clear(&v);
        if (platform_env(names[i], &v) && v.len != 0) {
            utf8 = start_utf8_text(buf_str(&v));
            break;
        }
    }
    buf_drop(&v);
    return utf8;
#endif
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

bool sessions_expand_path(str path, const str *home, bool (*lookup)(void *data, str name, struct buf *out),
                          void *data, struct buf *out) {
    if (str_starts_with(path, STR("~/"))) {
        if (home == nullptr) {
            return false;
        }
        buf_put(out, *home);
        buf_put(out, str_slice(path, 1, path.len - 1));
        return true;
    }
    if (str_starts_with(path, STR("$"))) {
        str rest = str_slice(path, 1, path.len - 1);
        size_t slash = 0;
        while (slash < rest.len && rest.ptr[slash] != '/') {
            slash++;
        }
        size_t start = out->len;
        if (!lookup(data, str_slice(rest, 0, slash), out)) {
            out->len = start;
            return false;
        }
        buf_put(out, str_slice(rest, slash, rest.len - slash));
        return true;
    }
    buf_put(out, path);
    return true;
}

void sessions_expand_paths(str s, bool no_realpath, bool (*lookup)(void *data, str name, struct buf *out),
                           void *data, struct platform_buf_list *out) {
    struct buf home;
    buf_init(&home, alloc_heap());
    bool has_home = sessions_find_home(&home);
    str home_s = buf_str(&home);
    struct buf expanded, real;
    buf_init(&expanded, alloc_heap());
    buf_init(&real, alloc_heap());
    size_t from = 0;
    for (size_t i = 0; i <= s.len; i++) {
        if (i < s.len && s.ptr[i] != ':') {
            continue;
        }
        str next = str_slice(s, from, i - from);
        from = i + 1;
        buf_clear(&expanded);
        if (!sessions_expand_path(next, has_home ? &home_s : nullptr, lookup, data, &expanded)) {
            sessions_log_debug("expand_paths: invalid path: %.*s", (int)next.len, next.ptr);
            continue;
        }
        str path = buf_str(&expanded);
        if (!no_realpath) {
            buf_clear(&real);
            struct error err;
            if (platform_canonicalize(path, &real, &err) != status_ok) {
                sessions_log_debug("expand_paths: realpath(\"%.*s\") failed: %s", (int)path.len, path.ptr,
                                   err.text);
                continue;
            }
            path = buf_str(&real);
        }
        bool seen = false;
        for (size_t k = 0; k < out->len && !seen; k++) {
            seen = str_eq(buf_str(&out->items[k]), path);
        }
        if (seen) {
            sessions_log_debug("expand_paths: duplicate path: %.*s", (int)path.len, path.ptr);
            continue;
        }
        platform_buf_list_push(out, path);
    }
    buf_drop(&real);
    buf_drop(&expanded);
    buf_drop(&home);
}
