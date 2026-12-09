// Times in formats (format_time.c): strftime over a broken-down local time, ctime's form, and
// format_pretty_time. tmux called the C library's strftime and localtime_r; here strftime is this
// component's, written to print what each platform's did (glibc on Linux; on Windows the C runtime,
// with a conversion it doesn't know printed as written and reported once, as format_strftime made
// it), and only the zone's offset comes from the OS (platform_utc_offset).
#ifndef SESSIONS_FORMAT_TIME_H
#define SESSIONS_FORMAT_TIME_H

#include "base.h"

// A broken-down time (struct tm), with the zone it is in.
struct sessions_tm {
    int32_t sec;
    int32_t min;
    int32_t hour;
    int32_t mday;
    // 0 to 11.
    int32_t mon;
    // Years since 1900.
    int32_t year;
    // 0 is Sunday.
    int32_t wday;
    // 0 to 365.
    int32_t yday;
    bool isdst;
    // Seconds east of UTC.
    int64_t gmtoff;
    // The zone's name; a view of static text.
    str zone;
    // Seconds since the epoch this is (for %s).
    int64_t epoch;
};

// A time broken down at an offset from UTC (localtime_r once the zone is known).
struct sessions_tm sessions_tm_broken_down(int64_t t, int64_t gmtoff, bool isdst, str zone);
// The local time of t (localtime_r).
struct sessions_tm sessions_localtime(int64_t t);
// ctime_r's form, less its newline, appended to out: "Sun Dec  6 03:14:18 2026".
void sessions_ctime(const struct sessions_tm *tm, struct buf *out);
// strftime: fmt with each conversion replaced, appended to out. A conversion this platform's C
// library doesn't know is printed as written.
void sessions_strftime(str fmt, const struct sessions_tm *tm, struct buf *out);
// The reports of time formats strftime couldn't expand since the last call, each given to
// each(arg, text), for the server's messages (server_add_message). Windows only has any.
void sessions_format_take_reports(void (*each)(void *arg, str text), void *arg);
// A time as the window and session lists show it (format_pretty_time), appended to out: the time
// of day in the last day, the weekday and day this month or in the last 28 days, the day and month
// in the last year, else the month and year.
void sessions_pretty_time(int64_t t, bool seconds, int64_t now, struct buf *out);
void sessions_pretty_time_at(const struct sessions_tm *tm, const struct sessions_tm *now_tm, int64_t age,
                             bool seconds, struct buf *out);
// Seconds since the epoch now.
int64_t sessions_time_now(void);
// Seconds since the epoch of a time in nanoseconds since it, toward zero.
int64_t sessions_time_seconds(int64_t ns);

#endif
