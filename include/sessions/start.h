// The words a world's server starts from, the world's socket, the folder a client runs in and the
// person's home. The shell is the world's (world_shell.h): the caller's SHELL is not read.
// sessions_command (server.h) starts here.
//
// What the world's pieces tell a server they start is on its command line, never in a variable
// (ORD-166): --listening <n> names the pipe its starter waits on, --upgrade "<state>,<ack>" the pipes
// a move hands the new build.
#ifndef SESSIONS_START_H
#define SESSIONS_START_H

#include "base.h"

#include "platform/file.h"

// The version the log names (TMUX_VERSION).
#define SESSIONS_VERSION "3.6a"

// What the start's words said.
struct sessions_start_options {
    // Its fields grouped by size, the widest first (clang-tidy's padding check).
    // --listening: the pipe's write end the starter waits on (a handle's value on Windows, a
    // descriptor elsewhere).
    uint64_t listening;
    // -f, each.
    struct platform_buf_list config_files;
    // -L and -S.
    struct buf label;
    struct buf path;
    // --upgrade: the move's two pipes, "<state>,<ack>".
    struct buf upgrade;
    // How often -v was given.
    int32_t verbose;
    // -D: a server's start, the only one there is.
    bool server;
    bool has_label;
    bool has_path;
    // A world started in the foreground by name keeps serving with no session.
    bool keep_empty;
    bool has_listening;
    bool has_upgrade;
};

void sessions_start_options_init(struct sessions_start_options *o, struct allocator *a);
void sessions_start_options_drop(struct sessions_start_options *o);

// Reads -D, -v, -f, -L, -S, --listening and --upgrade from args (without the program's name), each a
// word of its own with its value the next; status_failed with the usage in err.
STATUS enum status sessions_start_parse(const str *args, size_t count, struct sessions_start_options *o,
                                        struct error *err);

// The socket a label names (make_label): the address the language dials for it
// (lang_ix_address), on Unix in a folder only its owner may use. A Windows label is letters,
// digits, '.', '_' and '-' alone.
STATUS enum status sessions_make_label(str label, struct buf *out, struct error *err);
// The label a socket path was made for (socket_label): on Windows what follows -<user>-,
// elsewhere the file's name. A view of path.
str sessions_socket_label(str path);
// The folder the client runs in (find_cwd), appended to out: PWD when it names the same folder, so
// symbolic links are kept. False for none.
bool sessions_find_cwd(struct buf *out);
// The person's home (find_home), appended to out: USERPROFILE, then HOME, then C:\ on Windows;
// HOME elsewhere. False for none.
bool sessions_find_home(struct buf *out);

#endif
