// The server's own file reads and writes (file.h).
//
// From tmux's file.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/file.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/server.h"
#include "sessions/start.h"

#include "platform/core.h"
#include "platform/file.h"

void sessions_file_strerror(int32_t error, struct buf *out) {
#ifdef _WIN32
    bool unix = false;
#else
    bool unix = true;
#endif
    switch (error) {
    case 0:
        buf_put(out, STR("Success"));
        return;
    case SESSIONS_ENOENT:
        buf_put(out, STR("No such file or directory"));
        return;
    case SESSIONS_EINTR:
        buf_put(out, unix ? STR("Interrupted system call") : STR("Interrupted function call"));
        return;
    case SESSIONS_EIO:
        buf_put(out, STR("Input/output error"));
        return;
    case SESSIONS_E2BIG:
        buf_put(out, unix ? STR("Argument list too long") : STR("Arg list too long"));
        return;
    case SESSIONS_EBADF:
        buf_put(out, STR("Bad file descriptor"));
        return;
    case SESSIONS_ENOMEM:
        buf_put(out, unix ? STR("Cannot allocate memory") : STR("Not enough space"));
        return;
    case SESSIONS_EACCES:
        buf_put(out, STR("Permission denied"));
        return;
    case SESSIONS_EINVAL:
        buf_put(out, STR("Invalid argument"));
        return;
    default:
        buf_format(out, "Unknown error %d", error);
        return;
    }
}

void sessions_file_get_path(const struct sessions_core *core, const uint32_t *client, str file, struct buf *out) {
    struct buf path;
    buf_init(&path, alloc_heap());
    if (str_starts_with(file, STR("~/"))) {
        (void)sessions_find_home(&path);
        buf_put_byte(&path, '/');
        buf_put(&path, str_slice(file, 2, file.len - 2));
    } else {
        buf_put(&path, file);
    }
    str p = buf_str(&path);
    if (str_starts_with(p, STR("/"))) {
        buf_put(out, p);
        buf_drop(&path);
        return;
    }
#ifdef _WIN32
    if (p.len >= 2 && p.ptr[1] == ':') {
        buf_put(out, p);
        buf_drop(&path);
        return;
    }
    if (p.len >= 3 && p.ptr[1] == '\\' && p.ptr[2] == ':') {
        // MSYS2's C\:/foo is C:/foo.
        buf_put(out, str_slice(p, 0, 1));
        buf_put(out, str_slice(p, 2, p.len - 2));
        buf_drop(&path);
        return;
    }
#endif
    sessions_client_cwd(core, client, nullptr, out);
    buf_put_byte(out, '/');
    buf_put(out, p);
    buf_drop(&path);
}

int32_t sessions_file_write(const struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                            struct buf *found) {
    if (str_eq(path, STR("-"))) {
        // A command client's stdout, which no client has now.
        buf_put(found, path);
        return SESSIONS_EBADF;
    }
    sessions_file_get_path(core, client, path, found);
    struct platform_file file;
    struct error err;
    if (platform_file_open(buf_str(found), append ? platform_open_append : platform_open_create, &file, &err) !=
        status_ok) {
        return platform_file_exists(buf_str(found)) ? SESSIONS_EACCES : SESSIONS_ENOENT;
    }
    int32_t error = platform_file_write_all(file, data, &err) != status_ok ? SESSIONS_EIO : 0;
    platform_file_close(&file);
    return error;
}

int32_t sessions_file_read(const struct sessions_core *core, const uint32_t *client, str path, struct buf *out,
                           struct buf *found) {
    if (str_eq(path, STR("-"))) {
        // A command client's stdin, which no client has now.
        buf_put(found, path);
        return SESSIONS_EBADF;
    }
    sessions_file_get_path(core, client, path, found);
    struct error err;
    if (!platform_file_exists(buf_str(found))) {
        return SESSIONS_ENOENT;
    }
    return platform_file_read(buf_str(found), out, &err) != status_ok ? SESSIONS_EACCES : 0;
}
