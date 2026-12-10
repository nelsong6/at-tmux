// Files through a client (file.c, the server's half): what a command prints to a command client's
// stdout and stderr, and files read and written in the client's process and folder (`config
// load`, `buffer load`/`save` from a second client, `-` for its stdin or stdout). An attached
// client, or none, has its files read and written by the server itself. The client's half is the
// command client's (cli.c).
#ifndef SESSIONS_FILE_H
#define SESSIONS_FILE_H

#include "base.h"

struct sessions_core;

// The C library's error numbers a file's end carries (errno.h's, the same on every OS).
#define SESSIONS_ENOENT 2
#define SESSIONS_EINTR 4
#define SESSIONS_EIO 5
#define SESSIONS_E2BIG 7
#define SESSIONS_EBADF 9
#define SESSIONS_ENOMEM 12
#define SESSIONS_EACCES 13
#define SESSIONS_EINVAL 22

// The C library's text for an error number (strerror), as this OS's says it, appended to out.
void sessions_file_strerror(int32_t error, struct buf *out);

// A file: its client (has_client false for one the server handles alone) and stream.
struct sessions_file_key {
    bool has_client;
    uint32_t client;
    int32_t stream;
};

// What a file's owner is told: as data arrives (closed false) and once when it is done. buffer is
// the file's, which it may drain.
struct sessions_file_done {
    struct sessions_file_key key;
    str path;
    int32_t error;
    bool closed;
    struct buf *buffer;
};
typedef void sessions_file_cb(struct sessions_core *core, const struct sessions_file_done *done, void *data);
// Frees a callback's data when its file goes.
typedef void sessions_file_data_drop(struct allocator *a, void *data);

// The server's files (core->server's): made with the server's state.
struct sessions_files;
struct sessions_files *sessions_files_new(struct allocator *a);
void sessions_files_free(struct sessions_files *files);
// How many files are open.
size_t sessions_files_count(const struct sessions_files *files);
// Whether a client has a file open (a read or write the move would cut off).
bool sessions_file_open_for(const struct sessions_core *core, uint32_t client);

// A path as given, or from the client's folder (file_get_path): `~/` from home, and on Windows a
// drive path, MSYS2's escaped `C\:` included, kept as it is. Appended to out.
void sessions_file_get_path(const struct sessions_core *core, const uint32_t *client, str file, struct buf *out);
// Runs the done callbacks fired this pass, and pushes what waited (file_fire_done_cb).
void sessions_file_run_done(struct sessions_core *core);
// Fails a client's file with error (its client went: server_client_lost).
void sessions_file_fail(struct sessions_core *core, uint32_t client, int32_t stream, int32_t error);
// Fails every file of a client with error (server_client_lost's loop over its files).
void sessions_file_fail_client(struct sessions_core *core, uint32_t client, int32_t error);
// Whether a client's files have bytes still to send it.
bool sessions_file_unsent(const struct sessions_core *core, uint32_t client);
// Whether a client can be printed to: a command client, not attached, a control client or a
// window (file_can_print).
bool sessions_file_can_print(const struct sessions_core *core, const uint32_t *client);
// Text to a client's stdout (file_print, file_print_buffer).
void sessions_file_print(struct sessions_core *core, const uint32_t *client, str text);
// An error to a client's stderr; a window's error is why it ends (file_error).
void sessions_file_error(struct sessions_core *core, const uint32_t *client, str text);
// Writes a file, through the client unless it is attached or none (file_write); cb (or nullptr)
// hears when it is done, with data, freed by drop (or nullptr) when the file goes.
void sessions_file_write(struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                         sessions_file_cb *cb, void *data_for_cb, sessions_file_data_drop *drop);
// Reads a file, through the client unless it is attached or none (file_read): cb hears the data
// as it comes and once done. True with its key while it reads, false when it is already done.
bool sessions_file_read(struct sessions_core *core, const uint32_t *client, str path, sessions_file_cb *cb,
                        void *data_for_cb, sessions_file_data_drop *drop, struct sessions_file_key *key);
// Stops a read (file_cancel).
void sessions_file_cancel(struct sessions_core *core, struct sessions_file_key key);
// Sends what a file holds, in pieces the client takes, then closes it if it is one of ours
// (file_push). What the connection won't take waits for the next pass.
void sessions_file_push(struct sessions_core *core, struct sessions_file_key key);
// The client's messages about its files: it opened one to write, or couldn't
// (file_write_ready); data it read (file_read_data); its read is done or failed (file_read_done).
void sessions_file_write_ready(struct sessions_core *core, uint32_t client, str data);
void sessions_file_read_data(struct sessions_core *core, uint32_t client, str data);
void sessions_file_read_done(struct sessions_core *core, uint32_t client, str data);

#endif
