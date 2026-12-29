//! Times in formats: strftime over a broken-down local time, ctime's form, and
//! format_pretty_time. The C called the C library's strftime and localtime_r; here strftime is
//! this file, written to print what each platform's did (glibc on Linux; on Windows the C
//! runtime, with a conversion it doesn't know printed as written and reported once, as
//! format_strftime made it), and only the zone's offset comes from the OS
//! ([`super::seams::local_offset`]).

use std::sync::Mutex;

/// A broken-down time (struct tm), with the zone it is in.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Tm {
    pub sec: i32,
    pub min: i32,
    pub hour: i32,
    pub mday: i32,
    /// 0 to 11.
    pub mon: i32,
    /// Years since 1900.
    pub year: i32,
    /// 0 is Sunday.
    pub wday: i32,
    /// 0 to 365.
    pub yday: i32,
    pub isdst: bool,
    /// Seconds east of UTC.
    pub gmtoff: i64,
    pub zone: String,
    /// Seconds since the epoch this is (for %s).
    pub epoch: i64,
}

/// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm): (year, month 1-12,
/// day 1-31).
fn civil_from_days(z: i64) -> (i64, i32, i32) {
    let z = z + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as i32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as i32;
    (if m <= 2 { y + 1 } else { y }, m, d)
}

fn is_leap(year: i64) -> bool {
    (year % 4 == 0 && year % 100 != 0) || year % 400 == 0
}

/// A time broken down at an offset from UTC (localtime_r once the zone is known).
pub fn broken_down(t: i64, gmtoff: i64, isdst: bool, zone: &str) -> Tm {
    let local = t + gmtoff;
    let days = local.div_euclid(86_400);
    let secs = local.rem_euclid(86_400);
    let (y, m, d) = civil_from_days(days);
    const CUM: [i32; 12] = [0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334];
    let mut yday = CUM[(m - 1) as usize] + d - 1;
    if m > 2 && is_leap(y) {
        yday += 1;
    }
    Tm {
        sec: (secs % 60) as i32,
        min: ((secs / 60) % 60) as i32,
        hour: (secs / 3600) as i32,
        mday: d,
        mon: m - 1,
        year: (y - 1900) as i32,
        // 1970-01-01 was a Thursday.
        wday: (days + 4).rem_euclid(7) as i32,
        yday,
        isdst,
        gmtoff,
        zone: zone.to_string(),
        epoch: t,
    }
}

/// The local time of t (localtime_r).
pub fn localtime(t: i64) -> Tm {
    let (gmtoff, isdst, zone) = super::seams::local_offset(t);
    broken_down(t, gmtoff, isdst, &zone)
}

const DAYS: [&str; 7] = [
    "Sunday",
    "Monday",
    "Tuesday",
    "Wednesday",
    "Thursday",
    "Friday",
    "Saturday",
];
const MONTHS: [&str; 12] = [
    "January",
    "February",
    "March",
    "April",
    "May",
    "June",
    "July",
    "August",
    "September",
    "October",
    "November",
    "December",
];

/// ctime_r's form, less its newline: "Sun Dec  6 03:14:18 2026".
pub fn ctime(tm: &Tm) -> String {
    format!(
        "{} {} {:2} {:02}:{:02}:{:02} {}",
        &DAYS[tm.wday as usize][..3],
        &MONTHS[tm.mon as usize][..3],
        tm.mday,
        tm.hour,
        tm.min,
        tm.sec,
        tm.year as i64 + 1900
    )
}

/// The ISO 8601 week-based year and week (%G, %V).
fn iso_week(tm: &Tm) -> (i64, i32) {
    let year = tm.year as i64 + 1900;
    // Monday is 0.
    let wday = (tm.wday + 6) % 7;
    let week = (tm.yday - wday + 10) / 7;
    if week < 1 {
        let prev = year - 1;
        let days = if is_leap(prev) { 366 } else { 365 };
        let yday = tm.yday + days;
        return (prev, (yday - wday + 10) / 7);
    }
    let days = if is_leap(year) { 366 } else { 365 };
    if week == 53 && (tm.yday - wday) >= days - 3 {
        return (year + 1, 1);
    }
    (year, week)
}

/// The conversions the Windows C runtime's strftime accepts, each after %, an optional # and
/// an optional E or O (FORMAT_STRFTIME_CONVERSIONS). Any other the fork printed as written.
#[cfg(windows)]
const CONVERSIONS: &str = "%ABCDFGHIMRSTUVWXYZabcdeghjmnprtuwxyz";

/// Formats already reported as holding a sequence strftime can't expand, and the reports not
/// yet given to the server's messages (format_strftime_report: 64 at most, each once).
static REPORTED: Mutex<Vec<String>> = Mutex::new(Vec::new());
static PENDING: Mutex<Vec<String>> = Mutex::new(Vec::new());

#[cfg(windows)]
fn report(fmt: &str) {
    let mut reported = REPORTED.lock().unwrap_or_else(|e| e.into_inner());
    if reported.iter().any(|r| r == fmt) || reported.len() == 64 {
        return;
    }
    reported.push(fmt.to_string());
    PENDING
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .push(format!(
            "time format has a % sequence strftime can't expand, left as text: {fmt}"
        ));
}

/// The reports of time formats strftime couldn't expand since the last call, for the
/// server's messages (server_add_message; S6's loop takes them).
pub fn take_reports() -> Vec<String> {
    std::mem::take(&mut *PENDING.lock().unwrap_or_else(|e| e.into_inner()))
}

/// A number with a pad character to a width (the conversions' %02d, %2d, %3d).
fn num(out: &mut String, n: i64, width: usize, pad: char) {
    let s = n.abs().to_string();
    if n < 0 {
        out.push('-');
    }
    for _ in s.len()..width {
        out.push(pad);
    }
    out.push_str(&s);
}

/// strftime: fmt with each conversion replaced. A conversion this platform's C library
/// doesn't know is printed as written.
pub fn strftime(fmt: &str, tm: &Tm) -> String {
    let mut out = String::new();
    let chars: Vec<char> = fmt.chars().collect();
    let mut i = 0;
    #[cfg(windows)]
    let mut escaped = false;
    while i < chars.len() {
        let c = chars[i];
        if c != '%' {
            out.push(c);
            i += 1;
            continue;
        }
        let start = i;
        i += 1;
        // Flags and width: glibc's -, _, 0, ^, # and a width; the C runtime's # alone.
        let mut flag: Option<char> = None;
        #[allow(unused_mut)]
        let mut upper = false;
        #[allow(unused_mut)]
        let mut width: Option<usize> = None;
        #[cfg(not(windows))]
        {
            while i < chars.len() && matches!(chars[i], '-' | '_' | '0' | '^' | '#') {
                if chars[i] == '^' {
                    upper = true;
                } else {
                    flag = Some(chars[i]);
                }
                i += 1;
            }
            let mut w = 0usize;
            let mut have = false;
            while i < chars.len() && chars[i].is_ascii_digit() {
                w = w * 10 + chars[i].to_digit(10).unwrap_or(0) as usize;
                have = true;
                i += 1;
            }
            if have {
                width = Some(w);
            }
        }
        #[cfg(windows)]
        {
            if i < chars.len() && chars[i] == '#' {
                flag = Some('#');
                i += 1;
            }
        }
        if i < chars.len() && (chars[i] == 'E' || chars[i] == 'O') {
            i += 1;
        }
        let Some(&conv) = chars.get(i) else {
            // A trailing %: as written.
            #[cfg(windows)]
            {
                escaped = true;
            }
            out.extend(&chars[start..]);
            break;
        };
        #[cfg(windows)]
        if !CONVERSIONS.contains(conv) {
            escaped = true;
            out.extend(&chars[start..=i]);
            i += 1;
            continue;
        }
        i += 1;
        let year = tm.year as i64 + 1900;
        let hour12 = if tm.hour % 12 == 0 { 12 } else { tm.hour % 12 } as i64;
        // A number conversion: its value, natural width and pad; text: its words.
        let mut text: Option<String> = None;
        let mut number: Option<(i64, usize, char)> = None;
        match conv {
            '%' => text = Some("%".to_string()),
            'a' => text = Some(DAYS[tm.wday as usize][..3].to_string()),
            'A' => text = Some(DAYS[tm.wday as usize].to_string()),
            'b' | 'h' => text = Some(MONTHS[tm.mon as usize][..3].to_string()),
            'B' => text = Some(MONTHS[tm.mon as usize].to_string()),
            'c' => {
                #[cfg(windows)]
                let c = strftime("%m/%d/%y %H:%M:%S", tm);
                #[cfg(not(windows))]
                let c = strftime("%a %b %e %H:%M:%S %Y", tm);
                text = Some(c);
            }
            'C' => number = Some((year / 100, 2, '0')),
            'd' => number = Some((tm.mday as i64, 2, '0')),
            'D' | 'x' => text = Some(strftime("%m/%d/%y", tm)),
            'e' => number = Some((tm.mday as i64, 2, ' ')),
            'F' => text = Some(strftime("%Y-%m-%d", tm)),
            'G' => number = Some((iso_week(tm).0, 1, '0')),
            'g' => number = Some((iso_week(tm).0.rem_euclid(100), 2, '0')),
            'H' => number = Some((tm.hour as i64, 2, '0')),
            'I' => number = Some((hour12, 2, '0')),
            'j' => number = Some((tm.yday as i64 + 1, 3, '0')),
            'k' => number = Some((tm.hour as i64, 2, ' ')),
            'l' => number = Some((hour12, 2, ' ')),
            'm' => number = Some((tm.mon as i64 + 1, 2, '0')),
            'M' => number = Some((tm.min as i64, 2, '0')),
            'n' => text = Some("\n".to_string()),
            'p' => text = Some(if tm.hour < 12 { "AM" } else { "PM" }.to_string()),
            'P' => text = Some(if tm.hour < 12 { "am" } else { "pm" }.to_string()),
            'r' => text = Some(strftime("%I:%M:%S %p", tm)),
            'R' => text = Some(strftime("%H:%M", tm)),
            's' => number = Some((tm.epoch, 1, '0')),
            'S' => number = Some((tm.sec as i64, 2, '0')),
            't' => text = Some("\t".to_string()),
            'T' | 'X' => text = Some(strftime("%H:%M:%S", tm)),
            'u' => number = Some((if tm.wday == 0 { 7 } else { tm.wday } as i64, 1, '0')),
            'U' => number = Some((((tm.yday + 7 - tm.wday) / 7) as i64, 2, '0')),
            'V' => number = Some((iso_week(tm).1 as i64, 2, '0')),
            'w' => number = Some((tm.wday as i64, 1, '0')),
            'W' => number = Some((((tm.yday + 7 - (tm.wday + 6) % 7) / 7) as i64, 2, '0')),
            'y' => number = Some((year.rem_euclid(100), 2, '0')),
            'Y' => number = Some((year, 1, '0')),
            'z' => {
                let off = tm.gmtoff;
                let sign = if off < 0 { '-' } else { '+' };
                let off = off.abs();
                text = Some(format!("{sign}{:02}{:02}", off / 3600, (off / 60) % 60));
            }
            'Z' => text = Some(tm.zone.clone()),
            '+' => text = Some(strftime("%a %b %e %H:%M:%S %Z %Y", tm)),
            _ => {
                // glibc prints an unknown conversion as written.
                out.extend(&chars[start..i]);
                continue;
            }
        }
        let mut piece = String::new();
        if let Some((n, natural, pad)) = number {
            let (w, p) = match flag {
                Some('-') => (0, pad),
                Some('_') => (width.unwrap_or(natural), ' '),
                Some('0') => (width.unwrap_or(natural), '0'),
                // The C runtime's # takes away leading zeros.
                Some('#') if cfg!(windows) => (0, pad),
                _ => (width.unwrap_or(natural), pad),
            };
            num(&mut piece, n, w, p);
        } else if let Some(t) = text {
            if let Some(w) = width {
                let len = t.chars().count();
                let pad = if flag == Some('0') { '0' } else { ' ' };
                for _ in len..w {
                    piece.push(pad);
                }
            }
            if upper
                || (flag == Some('#')
                    && !cfg!(windows)
                    && matches!(conv, 'a' | 'A' | 'b' | 'B' | 'h' | 'Z'))
            {
                piece.push_str(&t.to_uppercase());
            } else if flag == Some('#') && !cfg!(windows) && matches!(conv, 'p') {
                piece.push_str(&t.to_lowercase());
            } else {
                piece.push_str(&t);
            }
        }
        out.push_str(&piece);
    }
    #[cfg(windows)]
    if escaped {
        report(fmt);
    }
    out
}

/// A time as the window and session lists show it (format_pretty_time): the time of day in
/// the last day, the weekday and day this month or in the last 28 days, the day and month in
/// the last year, else the month and year.
pub fn pretty_time(t: i64, seconds: bool, now: i64) -> String {
    let now = now.max(t);
    let age = now - t;
    let now_tm = localtime(now);
    let tm = localtime(t);
    pretty_time_at(&tm, &now_tm, age, seconds)
}

pub(crate) fn pretty_time_at(tm: &Tm, now_tm: &Tm, age: i64, seconds: bool) -> String {
    if age < 24 * 3600 {
        return strftime(if seconds { "%H:%M:%S" } else { "%H:%M" }, tm);
    }
    if (tm.year == now_tm.year && tm.mon == now_tm.mon) || age < 28 * 24 * 3600 {
        return strftime("%a%d", tm);
    }
    if (tm.year == now_tm.year && tm.mon < now_tm.mon)
        || (tm.year == now_tm.year - 1 && tm.mon > now_tm.mon)
    {
        return strftime("%d%b", tm);
    }
    strftime("%h%y", tm)
}

/// Seconds since the epoch now.
pub fn now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs() as i64)
}

/// Seconds since the epoch of a SystemTime.
pub fn seconds(t: std::time::SystemTime) -> i64 {
    match t.duration_since(std::time::UNIX_EPOCH) {
        Ok(d) => d.as_secs() as i64,
        Err(e) => -(e.duration().as_secs() as i64),
    }
}
