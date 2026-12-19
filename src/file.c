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
#include "platform/reactor.h"
#include "platform/thread.h"

// A file done, its owner not told yet (struct client_file).
struct file_entry {
    struct buf path;
    struct buf buffer;
    int32_t error;
    sessions_file_cb *cb;
    void *data;
    sessions_file_data_drop *drop;
};

struct sessions_files {
    struct allocator *a;
    // Done since the last pass (file_fire_done), oldest first.
    struct file_entry **done;
    size_t len;
    size_t cap;
};

static void file_entry_free(struct allocator *a, struct file_entry *f) {
    if (f->drop != nullptr) {
        f->drop(a, f->data);
    }
    buf_drop(&f->path);
    buf_drop(&f->buffer);
    ALLOC_DROP(a, f, 1);
}

struct sessions_files *sessions_files_new(struct allocator *a) {
    struct sessions_files *files = ALLOC_ZEROED(a, struct sessions_files, 1);
    files->a = a;
    return files;
}

void sessions_files_free(struct sessions_files *files) {
    struct allocator *a = files->a;
    for (size_t i = 0; i < files->len; i++) {
        file_entry_free(a, files->done[i]);
    }
    if (files->done != nullptr) {
        ALLOC_DROP(a, files->done, files->cap);
    }
    ALLOC_DROP(a, files, 1);
}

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

// A file of the server's own, for cb with its data.
static struct file_entry *file_new(struct sessions_core *core, sessions_file_cb *cb, void *data,
                                   sessions_file_data_drop *drop) {
    struct allocator *a = core->server->files->a;
    struct file_entry *f = ALLOC_ZEROED(a, struct file_entry, 1);
    buf_init(&f->path, a);
    buf_init(&f->buffer, a);
    f->cb = cb;
    f->data = data;
    f->drop = drop;
    return f;
}

// Its owner is told on the loop's next pass, as libevent's event_once with no wait did: work
// deferred to the next pass runs then, not whenever some other input happens to come. A read
// fired while the queue ran (a config load) otherwise left its command waiting, and a startup
// config's nested load held the first client for good (file_fire_done).
static void file_fire_done(struct sessions_core *core, struct file_entry *f) {
    struct sessions_files *files = core->server->files;
    if (files->len == files->cap) {
        size_t cap = files->cap == 0 ? 8 : files->cap * 2;
        files->done = files->done == nullptr ? ALLOC(files->a, struct file_entry *, cap)
                                             : ALLOC_RESIZE(files->a, files->done, files->cap, cap);
        files->cap = cap;
    }
    files->done[files->len++] = f;
    struct platform_queue *to_loop = platform_reactor_sender(core->reactor);
    (void)platform_send(to_loop, platform_input_of_wake());
    platform_queue_unref(to_loop);
}

void sessions_file_run_done(struct sessions_core *core) {
    struct sessions_files *files = core->server->files;
    struct file_entry **done = files->done;
    size_t len = files->len;
    size_t cap = files->cap;
    files->done = nullptr;
    files->len = 0;
    files->cap = 0;
    for (size_t i = 0; i < len; i++) {
        struct file_entry *f = done[i];
        if (f->cb != nullptr) {
            struct sessions_file_done told = {
                .path = buf_str(&f->path), .error = f->error, .closed = true, .buffer = &f->buffer};
            f->cb(core, &told, f->data);
        }
        file_entry_free(files->a, f);
    }
    if (done != nullptr) {
        ALLOC_DROP(files->a, done, cap);
    }
}

void sessions_file_write(struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                         sessions_file_cb *cb, void *data_for_cb, sessions_file_data_drop *drop) {
    struct file_entry *f = file_new(core, cb, data_for_cb, drop);
    if (str_eq(path, STR("-"))) {
        // A command client's stdout, which no client has now.
        buf_put(&f->path, path);
        f->error = SESSIONS_EBADF;
        file_fire_done(core, f);
        return;
    }
    sessions_file_get_path(core, client, path, &f->path);
    struct platform_file file;
    struct error err;
    if (platform_file_open(buf_str(&f->path), append ? platform_open_append : platform_open_create, &file, &err) !=
        status_ok) {
        f->error = platform_file_exists(buf_str(&f->path)) ? SESSIONS_EACCES : SESSIONS_ENOENT;
    } else {
        if (platform_file_write_all(file, data, &err) != status_ok) {
            f->error = SESSIONS_EIO;
        }
        platform_file_close(&file);
    }
    file_fire_done(core, f);
}

void sessions_file_read(struct sessions_core *core, const uint32_t *client, str path, sessions_file_cb *cb,
                        void *data_for_cb, sessions_file_data_drop *drop) {
    struct file_entry *f = file_new(core, cb, data_for_cb, drop);
    if (str_eq(path, STR("-"))) {
        // A command client's stdin, which no client has now.
        buf_put(&f->path, path);
        f->error = SESSIONS_EBADF;
        file_fire_done(core, f);
        return;
    }
    sessions_file_get_path(core, client, path, &f->path);
    struct error err;
    if (!platform_file_exists(buf_str(&f->path))) {
        f->error = SESSIONS_ENOENT;
    } else if (platform_file_read(buf_str(&f->path), &f->buffer, &err) != status_ok) {
        f->error = SESSIONS_EACCES;
    }
    file_fire_done(core, f);
}
