// The server's own file reads and writes (file.c): `config load` and `buffer load`/`save`. A
// path is the client's: from its folder, ~/ from home. Each is done at once, its end its caller's then: nothing waits
// for a file. Files through a client (a command client's stdin, stdout and folder) went with the command line's
// wire: `-` names no file now.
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

// A path as given, or from the client's folder (file_get_path): `~/` from home, and on Windows a
// drive path, MSYS2's escaped `C\:` included, kept as it is. Appended to out.
void sessions_file_get_path(const struct sessions_core *core, const uint32_t *client, str file, struct buf *out);
// Writes a file (file_write): 0, or its error number; the path it is at, appended to found.
int32_t sessions_file_write(const struct sessions_core *core, const uint32_t *client, str path, bool append, str data,
                            struct buf *found);
// Reads a file whole (file_read), appended to out: 0, or its error number; the path it is at, appended to found.
int32_t sessions_file_read(const struct sessions_core *core, const uint32_t *client, str path, struct buf *out,
                           struct buf *found);

#endif
