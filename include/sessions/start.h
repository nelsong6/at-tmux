// tmux.c: the command line every role starts from, the world's socket, the folder a client runs
// in, the person's home, and a list of paths. The shell is the world's (world_shell.h): the
// caller's SHELL is not read. sessions_run and sessions_command (server.h) start here.
//
// What the world's pieces tell a server they start is on its command line, never in a variable
// (ORD-166): --listening <n> names the pipe a launching client waits on, --upgrade "<state>,<ack>"
// the pipes a move hands the new build, and --launched asks for "listening" on stdout.
#ifndef SESSIONS_START_H
#define SESSIONS_START_H

#include "base.h"

#include "platform/file.h"

// The version a role prints for -V (TMUX_VERSION).
#define SESSIONS_VERSION "3.6a"

// What tmux_main's options said.
struct sessions_start_options {
    // Its fields grouped by size, the widest first (clang-tidy's padding check).
    uint64_t flags;
    // --listening: the pipe's write end the launching client waits on (a handle's value on
    // Windows, a descriptor elsewhere).
    uint64_t listening;
    struct platform_buf_list feature_names;
    struct buf shell_command;
    struct platform_buf_list config_files;
    struct buf label;
    struct buf path;
    // The command's words, after the options.
    struct platform_buf_list words;
    // -h or -V: what to print and the exit status.
    struct buf exit_text;
    // --upgrade: the move's two pipes, "<state>,<ack>".
    struct buf upgrade;
    int32_t verbose;
    int32_t exit_status;
    bool has_shell_command;
    // -f was given: the config's errors are shown (cfg_quiet = 0).
    bool config_named;
    bool has_label;
    bool has_path;
    bool has_exit;
    // A world started in the foreground by name keeps serving with no session.
    bool keep_empty;
    bool has_listening;
    bool has_upgrade;
    // --launched: a starter reads "listening" from stdout.
    bool launched;
};

void sessions_start_options_init(struct sessions_start_options *o, struct allocator *a);
void sessions_start_options_drop(struct sessions_start_options *o);

// The usage line (usage), appended to out.
void sessions_start_usage(struct buf *out);
// Parses the options getopt("2c:CDdf:hlL:NqS:T:uUvV") takes, and the world's long ones, from
// args (without the program's name); status_failed with the usage in err.
STATUS enum status sessions_start_parse(const str *args, size_t count, struct sessions_start_options *o,
                                        struct error *err);

// Whether the locale says UTF-8, or IX is set (a pane is a UTF-8 terminal); always on Windows.
bool sessions_utf8_environment(void);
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
// One path of a ':'-separated list (expand_path), appended to out: ~/ from home (nullptr for
// none), $NAME from lookup (which appends a variable's value and says whether it is set). False
// when it can't be expanded.
bool sessions_expand_path(str path, const str *home, bool (*lookup)(void *data, str name, struct buf *out),
                          void *data, struct buf *out);
// A ':'-separated list of paths, each expanded once, without duplicates (expand_paths), pushed to
// out.
void sessions_expand_paths(str s, bool no_realpath, bool (*lookup)(void *data, str name, struct buf *out),
                           void *data, struct platform_buf_list *out);

#endif
