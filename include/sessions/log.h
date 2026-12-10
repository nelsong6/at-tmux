// The logs (log.c): -v's debug log, ix-<role>-<pid>.log in the folder the role started in, and the
// sessions log every server and client writes through logline, at the path the world hands the
// role (kb world-owns-every-log).
//
// The debug log is process-wide, as in the C: sessions_log_debug is cheap when it's off. An error
// line is told to the core's listeners (ErrorLogged) at the end of the loop pass that wrote it
// (sessions_log_raise_errors), rather than from inside whatever was logging, which may hold the
// core. sessions_log_debug, sessions_log_enabled and sessions_log_fatalx are in server.h.
#ifndef SESSIONS_LOG_H
#define SESSIONS_LOG_H

#include "base.h"

#include <logline.h>

struct sessions_core;

// One field of a sessions-log line; an absent one is left out.
struct sessions_log_field {
    str key;
    str value;
    bool absent;
};

// The sessions log's file (an empty path logs nothing). The role's start opens it once.
void sessions_log_open_record(str path);
// The socket (pipe label) every sessions-log line names.
void sessions_log_set_socket(str path);
// The socket, appended to out.
void sessions_log_socket(struct buf *out);
// What runs before a fatal error ends the process (server_crashing: the flight record).
void sessions_log_set_crash_hook(void (*hook)(str why));

// Something failed: a command's error, a program's failed exit (log_message).
void sessions_log_message(str message, const struct sessions_log_field *fields, size_t count);
// Something the server did worth checking later, not a failure (log_event).
void sessions_log_event(str message, const struct sessions_log_field *fields, size_t count);
// The platform's lines, at their own level (its log and log_fields upcalls).
void sessions_log_platform_line(enum logline_level level, str text);
void sessions_log_platform_fields(enum logline_level level, str message, const struct logline_field *fields,
                                  size_t count);
// Each error line written since last asked, raised to the core's listeners (ErrorLogged).
void sessions_log_raise_errors(struct sessions_core *core);
// A value as a line keeps it, appended to out: masked (logline's redact), and cut at 64 KiB.
void sessions_log_record_value(str value, struct buf *out);

// Removes flight logs older than 30 days from dir (log_prune_messages): tmux-<n>.log and
// tmux-<n>.log.1 only.
void sessions_log_prune_messages(str dir);
bool sessions_log_is_flight_log(str name);

void sessions_log_add_level(void);
int32_t sessions_log_level(void);
// Opens ix-<name>-<pid>.log in the current folder, if -v asked (log_open).
void sessions_log_open(str name);
// Turns the debug log on or off (log_toggle: SIGUSR2).
void sessions_log_toggle(str name);
void sessions_log_close(void);
// A run of the role is over (sessions_run's and sessions_command's return): the debug log closes,
// and the record, the socket, the errors not yet raised and the -v level are let go, so a program
// that runs the role in process and goes on (ix/entry's test world) holds none of them after.
void sessions_log_end(void);
// stravis(VIS_OCTAL|VIS_CSTYLE|VIS_TAB|VIS_NL), appended to out: printable ASCII as it is, a
// backslash doubled, C's escapes where it has one, anything else as three octal digits.
void sessions_log_vis(str s, struct buf *out);
// A line of the debug log as it is (log_debug of a built line; the platform's debug upcall).
void sessions_log_debug_line(str text);

#endif
