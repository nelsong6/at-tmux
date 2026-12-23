// Times in formats: strftime over a broken-down local time, ctime's form, and format_pretty_time.
// strftime prints what each platform's C library printed; only the zone's offset comes from the OS.
//
// From tmux's format.c:
// Copyright (c) 2011 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/format_time.h"

#include "base/dates.h"
#include "platform/core.h"
#include "platform/system.h"
#include "platform/thread.h"

#include <inttypes.h>

// a divided by b's remainder, never negative (rem_euclid for b > 0).
static int64_t format_time_rem(int64_t a, int64_t b) {
    int64_t r = a % b;
    return r < 0 ? r + b : r;
}

// The calendar is ix/base's (base/dates.h): the date, weekday and day of the year of t's wall clock.
struct sessions_tm sessions_tm_broken_down(int64_t t, int64_t gmtoff, str zone) {
    struct date_wall w = date_wall_of((struct date_moment){.unix = t, .offset = (int32_t)gmtoff});
    return (struct sessions_tm){
        .sec = w.second,
        .min = w.minute,
        .hour = w.hour,
        .mday = w.day,
        .mon = w.month - 1,
        .year = (int32_t)(w.year - 1900),
        .wday = w.weekday,
        .yday = w.year_day - 1,
        .gmtoff = gmtoff,
        .zone = zone,
        .epoch = t,
    };
}

struct sessions_tm sessions_localtime(int64_t t) {
    return sessions_tm_broken_down(t, platform_utc_offset(t), STR(""));
}

void sessions_ctime(const struct sessions_tm *tm, struct buf *out) {
    buf_format(out, "%.3s %.3s %2d %02d:%02d:%02d %" PRId64, date_weekday_name(tm->wday).ptr,
               date_month_name(tm->mon + 1).ptr, tm->mday, tm->hour, tm->min, tm->sec, (int64_t)tm->year + 1900);
}

// The ISO 8601 week-based year and week (%G, %V), by ix/base's calendar.
static void format_time_iso_week(const struct sessions_tm *tm, int64_t *year_out, int32_t *week_out) {
    int week;
    date_iso_week(date_days((int64_t)tm->year + 1900, tm->mon + 1, tm->mday), year_out, &week);
    *week_out = week;
}

// Formats already reported as holding a sequence strftime can't expand, and the reports not yet
// given to the server's messages (format_strftime_report: 64 at most, each once). Their bufs are
// the process allocator's.
#define FORMAT_TIME_REPORTS 64
static struct platform_mutex format_time_lock = PLATFORM_MUTEX_INIT;
static struct buf format_time_pending[FORMAT_TIME_REPORTS];
static size_t format_time_npending;

#ifdef _WIN32
static struct buf format_time_reported[FORMAT_TIME_REPORTS];
static size_t format_time_nreported;

// The conversions the Windows C runtime's strftime accepts, each after %, an optional # and an
// optional E or O (FORMAT_STRFTIME_CONVERSIONS). Any other the fork printed as written.
static bool format_time_known(char c) {
    static const char conversions[] = "%ABCDFGHIMRSTUVWXYZabcdeghjmnprtuwxyz";
    for (size_t i = 0; i + 1 < sizeof conversions; i++) {
        if (conversions[i] == c) {
            return true;
        }
    }
    return false;
}

static void format_time_report(str fmt) {
    platform_mutex_lock(&format_time_lock);
    bool seen = format_time_nreported == FORMAT_TIME_REPORTS;
    for (size_t i = 0; !seen && i < format_time_nreported; i++) {
        seen = str_eq(buf_str(&format_time_reported[i]), fmt);
    }
    if (!seen) {
        struct buf *r = &format_time_reported[format_time_nreported++];
        buf_init(r, alloc_process());
        buf_put(r, fmt);
        struct buf *p = &format_time_pending[format_time_npending++];
        buf_init(p, alloc_process());
        buf_put(p, STR("time format has a % sequence strftime can't expand, left as text: "));
        buf_put(p, fmt);
    }
    platform_mutex_unlock(&format_time_lock);
}
#endif

void sessions_format_take_reports(void (*each)(void *arg, str text), void *arg) {
    struct buf taken[FORMAT_TIME_REPORTS];
    platform_mutex_lock(&format_time_lock);
    size_t n = format_time_npending;
    for (size_t i = 0; i < n; i++) {
        taken[i] = format_time_pending[i];
    }
    format_time_npending = 0;
    platform_mutex_unlock(&format_time_lock);
    for (size_t i = 0; i < n; i++) {
        each(arg, buf_str(&taken[i]));
        buf_drop(&taken[i]);
    }
}

// A number with a pad character to a width (the conversions' %02d, %2d, %3d).
static void format_time_num(struct buf *out, int64_t n, size_t width, char pad) {
    uint64_t abs = n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n;
    char digits[24];
    size_t len = 0;
    do {
        digits[len++] = (char)('0' + abs % 10);
        abs /= 10;
    } while (abs != 0);
    if (n < 0) {
        buf_put_byte(out, '-');
    }
    for (size_t i = len; i < width; i++) {
        buf_put_byte(out, pad);
    }
    while (len > 0) {
        buf_put_byte(out, digits[--len]);
    }
}

#ifndef _WIN32
static bool format_time_digit(char c) {
    return c >= '0' && c <= '9';
}
#endif

static char format_time_upper(char c) {
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static char format_time_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static void format_time_strftime(str fmt, const struct sessions_tm *tm, struct buf *out, bool *escaped);

// A conversion's words: text, or a format of others.
static void format_time_sub(const char *fmt, const struct sessions_tm *tm, struct buf *text) {
    bool escaped = false;
    format_time_strftime(str_from(fmt), tm, text, &escaped);
}

static void format_time_strftime(str fmt, const struct sessions_tm *tm, struct buf *out, bool *escaped) {
    size_t i = 0;
    struct buf text;
    buf_init(&text, out->a);
    while (i < fmt.len) {
        char c = fmt.ptr[i];
        if (c != '%') {
            buf_put_byte(out, c);
            i++;
            continue;
        }
        size_t start = i;
        i++;
        // Flags and width: glibc's -, _, 0, ^, # and a width; the C runtime's # alone.
        char flag = 0;
        bool upper = false;
        bool has_width = false;
        size_t width = 0;
#ifdef _WIN32
        if (i < fmt.len && fmt.ptr[i] == '#') {
            flag = '#';
            i++;
        }
#else
        while (i < fmt.len && (fmt.ptr[i] == '-' || fmt.ptr[i] == '_' || fmt.ptr[i] == '0' || fmt.ptr[i] == '^' ||
                               fmt.ptr[i] == '#')) {
            if (fmt.ptr[i] == '^') {
                upper = true;
            } else {
                flag = fmt.ptr[i];
            }
            i++;
        }
        while (i < fmt.len && format_time_digit(fmt.ptr[i])) {
            width = width * 10 + (size_t)(fmt.ptr[i] - '0');
            has_width = true;
            i++;
        }
#endif
        if (i < fmt.len && (fmt.ptr[i] == 'E' || fmt.ptr[i] == 'O')) {
            i++;
        }
        if (i == fmt.len) {
            // A trailing %: as written.
            *escaped = true;
            buf_put(out, str_slice(fmt, start, fmt.len - start));
            break;
        }
        char conv = fmt.ptr[i];
#ifdef _WIN32
        if (!format_time_known(conv)) {
            *escaped = true;
            buf_put(out, str_slice(fmt, start, i + 1 - start));
            i++;
            continue;
        }
#endif
        i++;
        int64_t year = (int64_t)tm->year + 1900;
        int64_t hour12 = tm->hour % 12 == 0 ? 12 : tm->hour % 12;
        int64_t iso_year;
        int32_t iso_week;
        // A number conversion: its value, natural width and pad; text: its words.
        bool is_number = true;
        int64_t number = 0;
        size_t natural = 2;
        char pad = '0';
        buf_clear(&text);
        switch (conv) {
        case '%':
            is_number = false;
            buf_put_byte(&text, '%');
            break;
        case 'a':
            is_number = false;
            buf_put(&text, str_slice(date_weekday_name(tm->wday), 0, 3));
            break;
        case 'A':
            is_number = false;
            buf_put(&text, date_weekday_name(tm->wday));
            break;
        case 'b':
        case 'h':
            is_number = false;
            buf_put(&text, str_slice(date_month_name(tm->mon + 1), 0, 3));
            break;
        case 'B':
            is_number = false;
            buf_put(&text, date_month_name(tm->mon + 1));
            break;
        case 'c':
            is_number = false;
#ifdef _WIN32
            format_time_sub("%m/%d/%y %H:%M:%S", tm, &text);
#else
            format_time_sub("%a %b %e %H:%M:%S %Y", tm, &text);
#endif
            break;
        case 'C':
            number = year / 100;
            break;
        case 'd':
            number = tm->mday;
            break;
        case 'D':
        case 'x':
            is_number = false;
            format_time_sub("%m/%d/%y", tm, &text);
            break;
        case 'e':
            number = tm->mday;
            pad = ' ';
            break;
        case 'F':
            is_number = false;
            format_time_sub("%Y-%m-%d", tm, &text);
            break;
        case 'G':
            format_time_iso_week(tm, &iso_year, &iso_week);
            number = iso_year;
            natural = 1;
            break;
        case 'g':
            format_time_iso_week(tm, &iso_year, &iso_week);
            number = format_time_rem(iso_year, 100);
            break;
        case 'H':
            number = tm->hour;
            break;
        case 'I':
            number = hour12;
            break;
        case 'j':
            number = (int64_t)tm->yday + 1;
            natural = 3;
            break;
        case 'k':
            number = tm->hour;
            pad = ' ';
            break;
        case 'l':
            number = hour12;
            pad = ' ';
            break;
        case 'm':
            number = (int64_t)tm->mon + 1;
            break;
        case 'M':
            number = tm->min;
            break;
        case 'n':
            is_number = false;
            buf_put_byte(&text, '\n');
            break;
        case 'p':
            is_number = false;
            buf_put(&text, tm->hour < 12 ? STR("AM") : STR("PM"));
            break;
        case 'P':
            is_number = false;
            buf_put(&text, tm->hour < 12 ? STR("am") : STR("pm"));
            break;
        case 'r':
            is_number = false;
            format_time_sub("%I:%M:%S %p", tm, &text);
            break;
        case 'R':
            is_number = false;
            format_time_sub("%H:%M", tm, &text);
            break;
        case 's':
            number = tm->epoch;
            natural = 1;
            break;
        case 'S':
            number = tm->sec;
            break;
        case 't':
            is_number = false;
            buf_put_byte(&text, '\t');
            break;
        case 'T':
        case 'X':
            is_number = false;
            format_time_sub("%H:%M:%S", tm, &text);
            break;
        case 'u':
            number = tm->wday == 0 ? 7 : tm->wday;
            natural = 1;
            break;
        case 'U':
            number = (tm->yday + 7 - tm->wday) / 7;
            break;
        case 'V':
            format_time_iso_week(tm, &iso_year, &iso_week);
            number = iso_week;
            break;
        case 'w':
            number = tm->wday;
            natural = 1;
            break;
        case 'W':
            number = (tm->yday + 7 - (tm->wday + 6) % 7) / 7;
            break;
        case 'y':
            number = format_time_rem(year, 100);
            break;
        case 'Y':
            number = year;
            natural = 1;
            break;
        case 'z': {
            is_number = false;
            int64_t off = tm->gmtoff;
            char sign = off < 0 ? '-' : '+';
            off = off < 0 ? -off : off;
            buf_format(&text, "%c%02" PRId64 "%02" PRId64, sign, off / 3600, (off / 60) % 60);
            break;
        }
        case 'Z':
            is_number = false;
            buf_put(&text, tm->zone);
            break;
        case '+':
            is_number = false;
            format_time_sub("%a %b %e %H:%M:%S %Z %Y", tm, &text);
            break;
        default:
            // glibc prints an unknown conversion as written.
            buf_put(out, str_slice(fmt, start, i - start));
            continue;
        }
        if (is_number) {
            size_t w = has_width ? width : natural;
            char p = pad;
            switch (flag) {
            case '-':
                w = 0;
                break;
            case '_':
                p = ' ';
                break;
            case '0':
                p = '0';
                break;
#ifdef _WIN32
            case '#':
                // The C runtime's # takes away leading zeros.
                w = 0;
                break;
#endif
            default:
                break;
            }
            format_time_num(out, number, w, p);
            continue;
        }
        str t = buf_str(&text);
        if (has_width) {
            size_t len = 0;
            for (size_t k = 0; k < t.len; k++) {
                len += ((unsigned char)t.ptr[k] & 0xC0) != 0x80;
            }
            for (size_t k = len; k < width; k++) {
                buf_put_byte(out, flag == '0' ? '0' : ' ');
            }
        }
        bool hash = false;
#ifndef _WIN32
        hash = flag == '#';
#endif
        bool to_upper = upper || (hash && (conv == 'a' || conv == 'A' || conv == 'b' || conv == 'B' ||
                                           conv == 'h' || conv == 'Z'));
        bool to_lower = !to_upper && hash && conv == 'p';
        for (size_t k = 0; k < t.len; k++) {
            buf_put_byte(out, (char)(to_upper   ? format_time_upper(t.ptr[k])
                                     : to_lower ? format_time_lower(t.ptr[k])
                                                : t.ptr[k]));
        }
    }
    buf_drop(&text);
}

void sessions_strftime(str fmt, const struct sessions_tm *tm, struct buf *out) {
    bool escaped = false;
    format_time_strftime(fmt, tm, out, &escaped);
#ifdef _WIN32
    if (escaped) {
        format_time_report(fmt);
    }
#endif
}

void sessions_pretty_time(int64_t t, bool seconds, int64_t now, struct buf *out) {
    if (now < t) {
        now = t;
    }
    int64_t age = now - t;
    struct sessions_tm now_tm = sessions_localtime(now);
    struct sessions_tm tm = sessions_localtime(t);
    sessions_pretty_time_at(&tm, &now_tm, age, seconds, out);
}

void sessions_pretty_time_at(const struct sessions_tm *tm, const struct sessions_tm *now_tm, int64_t age,
                             bool seconds, struct buf *out) {
    if (age < INT64_C(24) * 3600) {
        sessions_strftime(seconds ? STR("%H:%M:%S") : STR("%H:%M"), tm, out);
        return;
    }
    if ((tm->year == now_tm->year && tm->mon == now_tm->mon) || age < INT64_C(28) * 24 * 3600) {
        sessions_strftime(STR("%a%d"), tm, out);
        return;
    }
    if ((tm->year == now_tm->year && tm->mon < now_tm->mon) ||
        (tm->year == now_tm->year - 1 && tm->mon > now_tm->mon)) {
        sessions_strftime(STR("%d%b"), tm, out);
        return;
    }
    sessions_strftime(STR("%h%y"), tm, out);
}

int64_t sessions_time_now(void) {
    int64_t ns = platform_unix_ns();
    return ns < 0 ? 0 : ns / 1000000000;
}

int64_t sessions_time_seconds(int64_t ns) {
    return ns / 1000000000;
}
