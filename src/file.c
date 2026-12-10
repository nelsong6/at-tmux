// Files through a client (file.h): the server's half of file.c.
//
// From tmux's file.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/file.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "vt/map.h"
#include "sessions/proto.h"
#include "sessions/server.h"
#include "sessions/start.h"

#include "platform/core.h"
#include "platform/file.h"
#include "platform/reactor.h"
#include "platform/thread.h"

#include <string.h>

// A file (struct client_file), kept by its client and stream.
struct file_entry {
    struct sessions_file_key key;
    struct buf path;
    struct buf buffer;
    int32_t error;
    bool closed;
    uint32_t references;
    sessions_file_cb *cb;
    void *data;
    sessions_file_data_drop *drop;
};

// The map's entry: the file by its key (the client plus one, 0 for none, then the stream).
struct file_slot {
    uint64_t order;
    struct file_entry *file;
};

struct file_keys {
    struct sessions_file_key *items;
    size_t len;
    size_t cap;
};

struct sessions_files {
    struct allocator *a;
    struct vt_map map;
    // Fired this pass (file_fire_done), and waiting to be pushed again.
    struct file_keys done;
    struct file_keys push;
};

static uint64_t file_order(struct sessions_file_key key) {
    uint64_t client = key.has_client ? (uint64_t)key.client + 1 : 0;
    return (client << 32) | (uint32_t)key.stream;
}

static int file_compare(const void *key, const void *entry) {
    uint64_t a = *(const uint64_t *)key;
    uint64_t b = ((const struct file_slot *)entry)->order;
    return a < b ? -1 : a > b ? 1 : 0;
}

static void file_keys_push(struct allocator *a, struct file_keys *l, struct sessions_file_key key) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->items = l->items == nullptr ? ALLOC(a, struct sessions_file_key, cap) : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len++] = key;
}

static void file_keys_drop(struct allocator *a, struct file_keys *l) {
    if (l->items != nullptr) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    *l = (struct file_keys){0};
}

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
    vt_map_init(&files->map, a, sizeof(struct file_slot), alignof(struct file_slot), file_compare);
    return files;
}

void sessions_files_free(struct sessions_files *files) {
    struct allocator *a = files->a;
    for (size_t i = 0; i < vt_map_count(&files->map); i++) {
        file_entry_free(a, ((struct file_slot *)vt_map_at(&files->map, i))->file);
    }
    vt_map_drop(&files->map);
    file_keys_drop(a, &files->done);
    file_keys_drop(a, &files->push);
    ALLOC_DROP(a, files, 1);
}

size_t sessions_files_count(const struct sessions_files *files) {
    return vt_map_count(&files->map);
}

bool sessions_file_open_for(const struct sessions_core *core, uint32_t client) {
    const struct vt_map *m = &core->server->files->map;
    for (size_t i = 0; i < vt_map_count(m); i++) {
        const struct file_slot *slot = vt_map_at(m, i);
        if (slot->file->key.has_client && slot->file->key.client == client) {
            return true;
        }
    }
    return false;
}

static struct file_entry *file_find(struct sessions_core *core, struct sessions_file_key key) {
    uint64_t order = file_order(key);
    struct file_slot *slot = vt_map_find(&core->server->files->map, &order);
    return slot == nullptr ? nullptr : slot->file;
}

static struct sessions_client *file_client(struct sessions_core *core, struct sessions_file_key key) {
    return key.has_client ? sessions_core_client(core, key.client) : nullptr;
}

static bool file_send(struct sessions_core *core, struct sessions_file_key key, enum sessions_msg kind, str msg) {
    struct sessions_client *c = file_client(core, key);
    return c != nullptr && sessions_client_send(c, kind, msg);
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

// A file through a client, or the server's own when the client is attached or none
// (file_create_with_client), or is an app's World in process (ORD-748): it has no connection to
// read or write a file through, so the server does it for it, as for none.
static struct sessions_file_key file_create(struct sessions_core *core, const uint32_t *client, int32_t stream,
                                            sessions_file_cb *cb, void *data, sessions_file_data_drop *drop) {
    struct sessions_files *files = core->server->files;
    struct sessions_client *c = client == nullptr ? nullptr : sessions_core_client(core, *client);
    if (c != nullptr && (sessions_client_has(c, SESSIONS_CLIENT_ATTACHED) || !c->has_peer)) {
        c = nullptr;
    }
    if (c != nullptr) {
        c->references++;
    }
    struct sessions_file_key key = {.has_client = c != nullptr, .client = c != nullptr ? *client : 0, .stream = stream};
    struct file_entry *f = ALLOC_ZEROED(files->a, struct file_entry, 1);
    f->key = key;
    buf_init(&f->path, files->a);
    buf_init(&f->buffer, files->a);
    f->references = 1;
    f->cb = cb;
    f->data = data;
    f->drop = drop;
    uint64_t order = file_order(key);
    bool added;
    struct file_slot *slot = vt_map_put(&files->map, &order, &added);
    if (!added) {
        file_entry_free(files->a, slot->file);
    }
    *slot = (struct file_slot){order, f};
    return key;
}

// Drops a reference; the last frees it and its client's reference (file_free).
static void file_free(struct sessions_core *core, struct sessions_file_key key) {
    struct sessions_files *files = core->server->files;
    struct file_entry *f = file_find(core, key);
    if (f == nullptr) {
        return;
    }
    f->references--;
    if (f->references != 0) {
        return;
    }
    uint64_t order = file_order(key);
    vt_map_remove(&files->map, &order, nullptr);
    file_entry_free(files->a, f);
    if (key.has_client) {
        sessions_client_unref(core, key.client);
    }
}

// Has the loop go round again, as libevent's event_once with no wait did: work deferred to the
// next pass runs then, not whenever some other input happens to come. A read fired while the
// queue ran (a config load of a file the server reads itself) otherwise left its command waiting,
// and a startup config's nested load held the first client for good.
static void file_wake(struct sessions_core *core) {
    struct platform_queue *to_loop = platform_reactor_sender(core->reactor);
    (void)platform_send(to_loop, platform_input_of_wake());
    platform_queue_unref(to_loop);
}

// The done callback, on the loop's next pass (file_fire_done's event_once).
static void file_fire_done(struct sessions_core *core, struct sessions_file_key key) {
    file_keys_push(core->server->files->a, &core->server->files->done, key);
    file_wake(core);
}

// Calls a file's callback, the file's buffer lent to it; the file is held while it runs.
static void file_call(struct sessions_core *core, struct sessions_file_key key, bool closed) {
    struct file_entry *f = file_find(core, key);
    if (f == nullptr || f->cb == nullptr) {
        return;
    }
    f->references++;
    struct sessions_file_done done = {
        .key = key, .path = buf_str(&f->path), .error = f->error, .closed = closed, .buffer = &f->buffer};
    f->cb(core, &done, f->data);
    file_free(core, key);
}

static bool file_client_dead(struct sessions_core *core, struct sessions_file_key key) {
    if (!key.has_client) {
        return false;
    }
    const struct sessions_client *c = sessions_core_client(core, key.client);
    return c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_DEAD);
}

void sessions_file_run_done(struct sessions_core *core) {
    struct sessions_files *files = core->server->files;
    struct file_keys done = files->done;
    files->done = (struct file_keys){0};
    for (size_t i = 0; i < done.len; i++) {
        struct sessions_file_key key = done.items[i];
        struct file_entry *f = file_find(core, key);
        if (f == nullptr) {
            continue;
        }
        if (f->cb != nullptr && (f->closed || !key.has_client || !file_client_dead(core, key))) {
            file_call(core, key, true);
        }
        file_free(core, key);
    }
    file_keys_drop(files->a, &done);
    struct file_keys push = files->push;
    files->push = (struct file_keys){0};
    for (size_t i = 0; i < push.len; i++) {
        struct sessions_file_key key = push.items[i];
        if (!file_client_dead(core, key)) {
            sessions_file_push(core, key);
        }
        file_free(core, key);
    }
    file_keys_drop(files->a, &push);
}

void sessions_file_fail(struct sessions_core *core, uint32_t client, int32_t stream, int32_t error) {
    struct sessions_file_key key = {true, client, stream};
    struct file_entry *f = file_find(core, key);
    if (f != nullptr) {
        f->error = error;
        file_fire_done(core, key);
    }
}

void sessions_file_fail_client(struct sessions_core *core, uint32_t client, int32_t error) {
    const struct vt_map *map = &core->server->files->map;
    size_t n = 0;
    for (size_t i = 0; i < vt_map_count(map); i++) {
        const struct file_entry *f = ((const struct file_slot *)vt_map_at(map, i))->file;
        n += f->key.has_client && f->key.client == client ? 1 : 0;
    }
    if (n == 0) {
        return;
    }
    int32_t *streams = ALLOC(core->a, int32_t, n);
    size_t at = 0;
    for (size_t i = 0; i < vt_map_count(map); i++) {
        const struct file_entry *f = ((const struct file_slot *)vt_map_at(map, i))->file;
        if (f->key.has_client && f->key.client == client) {
            streams[at++] = f->key.stream;
        }
    }
    for (size_t i = 0; i < n; i++) {
        sessions_file_fail(core, client, streams[i], error);
    }
    ALLOC_DROP(core->a, streams, n);
}

bool sessions_file_unsent(const struct sessions_core *core, uint32_t client) {
    const struct vt_map *map = &core->server->files->map;
    for (size_t i = 0; i < vt_map_count(map); i++) {
        const struct file_entry *f = ((const struct file_slot *)vt_map_at(map, i))->file;
        if (f->key.has_client && f->key.client == client && f->buffer.len != 0) {
            return true;
        }
    }
    return false;
}

bool sessions_file_can_print(const struct sessions_core *core, const uint32_t *client) {
    const struct sessions_client *c = client == nullptr ? nullptr : sessions_core_client(core, *client);
    return c != nullptr &&
           !sessions_client_has(c, SESSIONS_CLIENT_ATTACHED | SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_CELLS);
}

// Stdout (1) or stderr (2): opened on the client the first time, written after.
static void file_to_stream(struct sessions_core *core, const uint32_t *client, int32_t stream, str data) {
    if (!sessions_file_can_print(core, client)) {
        return;
    }
    struct sessions_file_key key = {true, *client, stream};
    struct file_entry *f = file_find(core, key);
    if (f != nullptr) {
        buf_put(&f->buffer, data);
        sessions_file_push(core, key);
        return;
    }
    key = file_create(core, client, stream, nullptr, nullptr, nullptr);
    f = file_find(core, key);
    buf_put(&f->path, STR("-"));
    buf_put(&f->buffer, data);
    struct sessions_proto_file_open open = {.stream = stream, .fd = stream, .has_flags = true, .flags = 0};
    buf_init(&open.path, alloc_heap());
    struct buf msg;
    buf_init(&msg, alloc_heap());
    sessions_proto_file_open_encode(&open, &msg);
    // No path: the C sends the bare struct.
    msg.len--;
    (void)file_send(core, key, SESSIONS_MSG_WRITE_OPEN, buf_str(&msg));
    buf_drop(&msg);
    buf_drop(&open.path);
}

void sessions_file_print(struct sessions_core *core, const uint32_t *client, str text) {
    file_to_stream(core, client, 1, text);
}

void sessions_file_error(struct sessions_core *core, const uint32_t *client, str text) {
    struct sessions_client *c = client == nullptr ? nullptr : sessions_core_client(core, *client);
    if (c != nullptr && sessions_client_has(c, SESSIONS_CLIENT_CELLS) &&
        !sessions_client_has(c, SESSIONS_CLIENT_ATTACHED)) {
        c->has_exit_message = true;
        buf_clear(&c->exit_message);
        buf_put(&c->exit_message, text);
        return;
    }
    file_to_stream(core, client, 2, text);
}

// Sends a file's open to its client: E2BIG when it won't fit a message, EINVAL when the client
// can't take it. False when the file is done.
static bool file_open_on_client(struct sessions_core *core, struct sessions_file_key key, int32_t fd, bool write,
                                bool append) {
    struct file_entry *f = file_find(core, key);
    struct sessions_proto_file_open open = {
        .stream = key.stream, .fd = fd, .has_flags = write, .flags = append ? SESSIONS_PROTO_O_APPEND : 0};
    buf_init(&open.path, alloc_heap());
    buf_put(&open.path, buf_str(&f->path));
    struct buf msg;
    buf_init(&msg, alloc_heap());
    sessions_proto_file_open_encode(&open, &msg);
    buf_drop(&open.path);
    bool ok = true;
    if (msg.len > SESSIONS_PROTO_MAX_IMSGSIZE - SESSIONS_PROTO_HEADER) {
        f->error = SESSIONS_E2BIG;
        ok = false;
    } else if (!file_send(core, key, write ? SESSIONS_MSG_WRITE_OPEN : SESSIONS_MSG_READ_OPEN, buf_str(&msg))) {
        f->error = SESSIONS_EINVAL;
        ok = false;
    }
    buf_drop(&msg);
    if (!ok) {
        file_fire_done(core, key);
    }
    return ok;
}

// Whether `-` (stdin or stdout) can be the client's: a command client, not attached or control,
// with a connection to carry it (an app's World in process has no stdin or stdout of its own).
static bool file_dash_ok(struct sessions_core *core, const uint32_t *client) {
    const struct sessions_client *c = client == nullptr ? nullptr : sessions_core_client(core, *client);
    return c != nullptr && c->has_peer && !sessions_client_has(c, SESSIONS_CLIENT_ATTACHED | SESSIONS_CLIENT_CONTROL);
}

void sessions_file_write(struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                         sessions_file_cb *cb, void *data_for_cb, sessions_file_data_drop *drop) {
    int32_t stream = sessions_server_next_stream(core->server);
    struct sessions_file_key key = file_create(core, client, stream, cb, data_for_cb, drop);
    struct file_entry *f = file_find(core, key);
    int32_t fd = -1;
    if (str_eq(path, STR("-"))) {
        buf_put(&f->path, STR("-"));
        fd = 1;
        if (!file_dash_ok(core, client)) {
            f->error = SESSIONS_EBADF;
            file_fire_done(core, key);
            return;
        }
    } else {
        sessions_file_get_path(core, client, path, &f->path);
        if (!key.has_client) {
            // Written here.
            struct platform_file file;
            struct error err;
            if (platform_file_open(buf_str(&f->path), append ? platform_open_append : platform_open_create, &file,
                                   &err) != status_ok) {
                f->error = platform_file_exists(buf_str(&f->path)) ? SESSIONS_EACCES : SESSIONS_ENOENT;
            } else {
                if (platform_file_write_all(file, data, &err) != status_ok) {
                    f->error = SESSIONS_EIO;
                }
                platform_file_close(&file);
            }
            file_fire_done(core, key);
            return;
        }
    }
    buf_put(&f->buffer, data);
    (void)file_open_on_client(core, key, fd, true, append);
}

bool sessions_file_read(struct sessions_core *core, const uint32_t *client, str path, sessions_file_cb *cb,
                        void *data_for_cb, sessions_file_data_drop *drop, struct sessions_file_key *out) {
    int32_t stream = sessions_server_next_stream(core->server);
    struct sessions_file_key key = file_create(core, client, stream, cb, data_for_cb, drop);
    struct file_entry *f = file_find(core, key);
    int32_t fd = -1;
    if (str_eq(path, STR("-"))) {
        buf_put(&f->path, STR("-"));
        fd = 0;
        if (!file_dash_ok(core, client)) {
            f->error = SESSIONS_EBADF;
            file_fire_done(core, key);
            return false;
        }
    } else {
        sessions_file_get_path(core, client, path, &f->path);
        if (!key.has_client) {
            struct error err;
            if (!platform_file_exists(buf_str(&f->path))) {
                f->error = SESSIONS_ENOENT;
            } else if (platform_file_read(buf_str(&f->path), &f->buffer, &err) != status_ok) {
                f->error = SESSIONS_EACCES;
            }
            file_fire_done(core, key);
            return false;
        }
    }
    if (!file_open_on_client(core, key, fd, false, false)) {
        return false;
    }
    *out = key;
    return true;
}

void sessions_file_cancel(struct sessions_core *core, struct sessions_file_key key) {
    sessions_log_debug("read cancel file %d", key.stream);
    struct file_entry *f = file_find(core, key);
    if (f == nullptr || f->closed) {
        return;
    }
    f->closed = true;
    struct buf msg;
    buf_init(&msg, alloc_heap());
    sessions_proto_put_i32(&msg, key.stream);
    (void)file_send(core, key, SESSIONS_MSG_READ_CANCEL, buf_str(&msg));
    buf_drop(&msg);
}

void sessions_file_push(struct sessions_core *core, struct sessions_file_key key) {
    size_t piece = SESSIONS_PROTO_MAX_IMSGSIZE - SESSIONS_PROTO_HEADER - 4;
    struct buf msg;
    buf_init(&msg, alloc_heap());
    for (;;) {
        struct file_entry *f = file_find(core, key);
        if (f == nullptr) {
            buf_drop(&msg);
            return;
        }
        if (f->buffer.len == 0) {
            break;
        }
        size_t sent = f->buffer.len < piece ? f->buffer.len : piece;
        buf_clear(&msg);
        sessions_proto_stream_data(key.stream, str_slice(buf_str(&f->buffer), 0, sent), &msg);
        if (!file_send(core, key, SESSIONS_MSG_WRITE, buf_str(&msg))) {
            break;
        }
        f = file_find(core, key);
        memmove(f->buffer.ptr, &f->buffer.ptr[sent], f->buffer.len - sent);
        f->buffer.len -= sent;
        sessions_log_debug("file %d sent %zu, left %zu", key.stream, sent, f->buffer.len);
    }
    struct file_entry *f = file_find(core, key);
    if (f == nullptr) {
        buf_drop(&msg);
        return;
    }
    if (f->buffer.len != 0) {
        f->references++;
        file_keys_push(core->server->files->a, &core->server->files->push, key);
        file_wake(core);
    } else if (key.stream > 2) {
        buf_clear(&msg);
        sessions_proto_put_i32(&msg, key.stream);
        (void)file_send(core, key, SESSIONS_MSG_WRITE_CLOSE, buf_str(&msg));
        file_fire_done(core, key);
    }
    buf_drop(&msg);
}

void sessions_file_write_ready(struct sessions_core *core, uint32_t client, str data) {
    int32_t stream;
    int32_t error;
    if (!sessions_proto_get_stream_error(data, &stream, &error)) {
        sessions_log_fatalx(STR("bad MSG_WRITE_READY size"));
    }
    struct sessions_file_key key = {true, client, stream};
    struct file_entry *f = file_find(core, key);
    if (f == nullptr) {
        return;
    }
    if (error != 0) {
        f->error = error;
        file_fire_done(core, key);
    } else {
        sessions_file_push(core, key);
    }
}

void sessions_file_read_data(struct sessions_core *core, uint32_t client, str data) {
    int32_t stream;
    if (data.len < 4 || !sessions_proto_get_i32(data, &stream)) {
        sessions_log_fatalx(STR("bad MSG_READ_DATA size"));
    }
    struct sessions_file_key key = {true, client, stream};
    struct file_entry *f = file_find(core, key);
    if (f == nullptr) {
        return;
    }
    sessions_log_debug("file %d read %zu bytes", stream, data.len - 4);
    if (f->error == 0 && !f->closed) {
        buf_put(&f->buffer, str_slice(data, 4, data.len - 4));
        file_call(core, key, false);
    }
}

void sessions_file_read_done(struct sessions_core *core, uint32_t client, str data) {
    int32_t stream;
    int32_t error;
    if (!sessions_proto_get_stream_error(data, &stream, &error)) {
        sessions_log_fatalx(STR("bad MSG_READ_DONE size"));
    }
    struct sessions_file_key key = {true, client, stream};
    struct file_entry *f = file_find(core, key);
    if (f == nullptr) {
        return;
    }
    sessions_log_debug("file %d read done", stream);
    f->error = error;
    file_fire_done(core, key);
}
