// The server's own file reads and writes (file.c): `config load` and `buffer load`/`save`. A
// path is the client's: from its folder, ~/ from home. Each is done at once and its owner told on
// the loop's next pass, as tmux's file_fire_done did. Files through a client (a command client's
// stdin, stdout and folder) went with the command line's wire: `-` names no file now.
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

// What a file's owner is told once it is done: its path, its error (0 for none), and for a read
// what was read, which it may drain. closed is always true (a read comes whole).
struct sessions_file_done {
    str path;
    int32_t error;
    bool closed;
    struct buf *buffer;
};
typedef void sessions_file_cb(struct sessions_core *core, const struct sessions_file_done *done, void *data);
// Frees a callback's data when its file goes.
typedef void sessions_file_data_drop(struct allocator *a, void *data);

// The server's files done and not yet told (core->server's): made with the server's state.
struct sessions_files;
struct sessions_files *sessions_files_new(struct allocator *a);
void sessions_files_free(struct sessions_files *files);

// A path as given, or from the client's folder (file_get_path): `~/` from home, and on Windows a
// drive path, MSYS2's escaped `C\:` included, kept as it is. Appended to out.
void sessions_file_get_path(const struct sessions_core *core, const uint32_t *client, str file, struct buf *out);
// Runs the done callbacks of the files done since the last pass (file_fire_done_cb).
void sessions_file_run_done(struct sessions_core *core);
// Writes a file (file_write); cb (or nullptr) hears when it is done, with data, freed by drop (or
// nullptr) when the file goes.
void sessions_file_write(struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                         sessions_file_cb *cb, void *data_for_cb, sessions_file_data_drop *drop);
// Reads a file (file_read): cb hears it, whole, on the next pass.
void sessions_file_read(struct sessions_core *core, const uint32_t *client, str path, sessions_file_cb *cb,
                        void *data_for_cb, sessions_file_data_drop *drop);

#endif
