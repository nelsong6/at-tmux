//! The key trace (key-trace.c): each key followed from the keyboard to the pane, by time only;
//! which key it was is never kept. A press comes from the desktop keyboard hook, so a key the
//! terminal never handed over is seen as well as one the server lost.
//!
//! The timer runs only while a key is unaccounted for, and is one second from the news that
//! started it. Times are milliseconds on the platform's monotonic clock (get_timer). This
//! module holds the state and decides; the caller passes the clock and the facts it reads
//! from the core, arms the timer when told to, and says each report (message log, flight
//! record, the world's log).

/// How many keys are kept.
pub const ENTRIES: u32 = 128;
/// A key unaccounted for this long is reported; also the timer's period.
pub const WAIT: u64 = 1000;
/// How many keys must go missing before it is told.
pub const TOLD: u32 = 2;
/// A key its pane hasn't answered this long after it went down has left the typing budget
/// (at-home-tools docs/typing-latency.md): 0-3 ms from the keyboard hook to the server and up
/// to 18 ms through the pane and back, measured when nothing was in the way (TMUX-252).
pub const SLOW: u64 = 25;

#[derive(Clone, Debug, Default, PartialEq, Eq)]
struct Entry {
    pressed: u64,
    arrived: u64,
    read: u64,
    /// When its pane next wrote, or 0.
    answered: u64,
    /// Where it stopped short of a pane (a menu, a binding, ...).
    stopped: Option<String>,
    /// The pane it went to, or None.
    pane: Option<u32>,
}

/// What the trace asks of the core.
pub trait Facts {
    /// A pane's input: bytes queued for it and how long its console write has been blocked
    /// (ms), or None if the pane is gone or reads nothing (pane_input_state).
    fn pane_input(&self, pane: u32) -> Option<(usize, u64)>;
    /// The name of the tab a pane is in, "" if none (key_trace_tab).
    fn tab_name(&self, pane: u32) -> String;
}

/// The trace's state (key-trace.c's statics). Counters are unsigned and wrap, as the C's.
pub struct KeyTrace {
    entries: Vec<Entry>,
    next: u32,
    unread: u32,
    /// Keys sent to panes and not yet answered start here.
    unanswered: u32,
    /// The entry the key just read is, until something says where it went.
    current: Option<u32>,
    /// A slow key has been told since the last one that came back in time.
    slow: bool,

    missed: u32,
    missed_since: u64,
    late: bool,

    watching: bool,
    watch: u32,
    queued: usize,
    stuck: u64,

    /// Whether the one-second timer is armed (evtimer_pending).
    armed: bool,
}

impl Default for KeyTrace {
    fn default() -> Self {
        KeyTrace {
            entries: vec![Entry::default(); ENTRIES as usize],
            next: 0,
            unread: 0,
            unanswered: 0,
            current: None,
            slow: false,
            missed: 0,
            missed_since: 0,
            late: false,
            watching: false,
            watch: 0,
            queued: 0,
            stuck: 0,
            armed: false,
        }
    }
}

/// What a step asks the caller to do: reports to tell, and whether to arm the timer.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Said {
    pub reports: Vec<String>,
    pub arm: bool,
}

impl KeyTrace {
    fn entry(&mut self, n: u32) -> &mut Entry {
        &mut self.entries[(n % ENTRIES) as usize]
    }

    /// Arms the timer unless it is armed (key_trace_arm).
    fn arm(&mut self, said: &mut Said) {
        if !self.armed {
            self.armed = true;
            said.arm = true;
        }
    }

    /// A key went down at `at` (key_trace_pressed). `ours` is whether the client keys go to
    /// had its terminal in front then (key_trace_for_client); a press that wasn't is ignored.
    pub fn pressed(&mut self, now: u64, at: u64, ours: bool) -> Said {
        let mut said = Said::default();
        if !ours {
            return said;
        }
        if now.wrapping_sub(at) < WAIT {
            self.late = false;
        } else if !self.late {
            self.late = true;
            said.reports.push(format!(
                "the server took {} ms to see a key",
                now.wrapping_sub(at)
            ));
        }
        let n = self.next;
        self.next = self.next.wrapping_add(1);
        *self.entry(n) = Entry {
            pressed: at,
            arrived: now,
            ..Entry::default()
        };
        if self.next.wrapping_sub(self.unread) > ENTRIES {
            self.unread = self.next.wrapping_sub(ENTRIES);
        }
        self.arm(&mut said);
        said
    }

    /// A key arrived from a client: the oldest press still waiting is this one
    /// (key_trace_read). `counts` is false for what isn't a typed key (mouse, focus, paste
    /// brackets, theme reports; [`counts`]).
    pub fn read(&mut self, now: u64, counts: bool) -> Said {
        let mut said = Said::default();
        self.current = None;
        if !counts {
            return said;
        }
        if self.missed >= TOLD {
            said.reports.push(format!(
                "keys reach tmux again after {} ms, {} unanswered",
                now.wrapping_sub(self.missed_since),
                self.missed
            ));
        }
        self.missed = 0;
        if self.unread != self.next {
            let n = self.unread;
            self.unread = self.unread.wrapping_add(1);
            self.entry(n).read = now;
            self.current = Some(n);
        }
        said
    }

    /// The key just read stopped short of a pane, at `stopped` (key_trace_took).
    pub fn took(&mut self, stopped: &str) {
        if let Some(n) = self.current.take() {
            self.entry(n).stopped = Some(stopped.to_string());
        }
    }

    /// The key just read was queued for a pane (key_trace_sent).
    pub fn sent(&mut self, pane: u32) -> Said {
        let mut said = Said::default();
        if let Some(n) = self.current.take() {
            let e = self.entry(n);
            e.stopped = Some("pane".to_string());
            e.pane = Some(pane);
        }
        if self.stuck == 0 {
            self.watching = true;
            self.watch = pane;
            self.queued = 0;
        }
        self.arm(&mut said);
        said
    }

    /// `pane` wrote: every key sent to it and not yet answered is answered now. A key slower
    /// than [`SLOW`] from going down to this is told, with where its time went, once until a
    /// key comes back in time (key_trace_answered).
    pub fn answered(&mut self, now: u64, pane: u32, facts: &dyn Facts) -> Said {
        let mut said = Said::default();
        if self.unanswered == self.unread {
            return said;
        }
        if self.unread.wrapping_sub(self.unanswered) > ENTRIES {
            self.unanswered = self.unread.wrapping_sub(ENTRIES);
        }
        let mut n = self.unanswered;
        while n != self.unread {
            let e = self.entries[(n % ENTRIES) as usize].clone();
            n = n.wrapping_add(1);
            if e.pane != Some(pane) || e.answered != 0 {
                continue;
            }
            self.entry(n.wrapping_sub(1)).answered = now;
            let total = now.wrapping_sub(e.pressed);
            if total < SLOW {
                self.slow = false;
            } else if !self.slow {
                self.slow = true;
                said.reports.push(format!(
                    "a key took {total} ms to be answered by pane %{pane} ({}): seen +{} ms, \
                     read +{} ms, pane +{} ms",
                    facts.tab_name(pane),
                    e.arrived.wrapping_sub(e.pressed),
                    e.read.wrapping_sub(e.pressed),
                    now.wrapping_sub(e.read)
                ));
            }
        }
        // Move past the keys that need nothing more.
        while self.unanswered != self.unread {
            let e = &self.entries[(self.unanswered % ENTRIES) as usize];
            if e.pane.is_some() && e.answered == 0 {
                break;
            }
            self.unanswered = self.unanswered.wrapping_add(1);
        }
        said
    }

    /// The watched pane's input (key_trace_check_pane).
    fn check_pane(&mut self, now: u64, facts: &dyn Facts, said: &mut Said) {
        let Some((queued, blocked)) = facts.pane_input(self.watch) else {
            self.watching = false;
            self.stuck = 0;
            return;
        };
        if blocked >= WAIT || (queued != 0 && self.queued != 0) {
            if self.stuck == 0 {
                self.stuck = now.wrapping_sub(blocked);
                said.reports.push(format!(
                    "keys are stuck going into pane %{} ({}): {queued} bytes queued, console \
                     write blocked {blocked} ms",
                    self.watch,
                    facts.tab_name(self.watch)
                ));
            }
        } else {
            if self.stuck != 0 {
                said.reports.push(format!(
                    "keys reach pane %{} again after {} ms",
                    self.watch,
                    now.wrapping_sub(self.stuck)
                ));
                self.stuck = 0;
            }
            if queued == 0 {
                self.watching = false;
            }
        }
        self.queued = queued;
    }

    /// The timer fired (key_trace_callback): keys a second old and never read are missed,
    /// told once two are; the watched pane is checked; the timer runs again while anything is
    /// unaccounted for.
    pub fn timer(&mut self, now: u64, facts: &dyn Facts) -> Said {
        let mut said = Said::default();
        self.armed = false;
        while self.unread != self.next {
            let pressed = self.entries[(self.unread % ENTRIES) as usize].pressed;
            if now.wrapping_sub(pressed) < WAIT {
                break;
            }
            if self.missed == 0 {
                self.missed_since = pressed;
            }
            self.missed = self.missed.wrapping_add(1);
            self.unread = self.unread.wrapping_add(1);
            if self.missed == TOLD {
                said.reports.push(format!(
                    "keys pressed in the terminal are not reaching tmux: nothing for {} ms",
                    now.wrapping_sub(self.missed_since)
                ));
            }
        }
        if self.watching {
            self.check_pane(now, facts, &mut said);
        }
        if self.watching || self.unread != self.next {
            self.arm(&mut said);
        }
        said
    }

    /// The keys kept, oldest first, and anything still unaccounted for (key_trace_print).
    pub fn print(&self, now: u64) -> Vec<String> {
        let mut out = Vec::new();
        let first = self.next.saturating_sub(ENTRIES);
        let mut n = first;
        while n != self.next {
            let e = &self.entries[(n % ENTRIES) as usize];
            n = n.wrapping_add(1);
            let taken = match (&e.pane, &e.stopped) {
                (Some(p), _) => format!("pane %{p}"),
                (None, Some(s)) => s.clone(),
                (None, None) => "-".to_string(),
            };
            let ago = now.wrapping_sub(e.pressed);
            let head = format!(
                "{}.{}s ago: seen +{}ms",
                ago / 1000,
                ago % 1000 / 100,
                e.arrived.wrapping_sub(e.pressed)
            );
            let read = e.read.wrapping_sub(e.pressed);
            out.push(if e.read != 0 && e.answered != 0 {
                format!(
                    "{head}, read +{read}ms, went to {taken}, answered +{}ms",
                    e.answered.wrapping_sub(e.pressed)
                )
            } else if e.read != 0 {
                format!("{head}, read +{read}ms, went to {taken}")
            } else {
                format!("{head}, never read")
            });
        }
        if self.missed != 0 {
            out.push(format!("unanswered: {}", self.missed));
        }
        if self.stuck != 0 {
            out.push(format!("stuck: pane %{}", self.watch));
        }
        out
    }
}

/// Whether a key read from a client is a typed key the trace follows: not a mouse event, a
/// focus change, a paste's brackets or a theme report (key_trace_read's filter).
pub fn counts(key: ordos_platform::keys::KeyCode) -> bool {
    use ordos_platform::keys::*;
    let base = key.0 & KEYC_MASK_KEY;
    !(key.is_mouse()
        || base == KEYC_FOCUS_IN
        || base == KEYC_FOCUS_OUT
        || base == KEYC_PASTE_START
        || base == KEYC_PASTE_END
        || base == KEYC_REPORT_LIGHT_THEME
        || base == KEYC_REPORT_DARK_THEME)
}

/// Whether the client keys go to had its terminal in front when a key went down
/// (key_trace_for_client). A press with no foreground (`flight keys -p`) is always ours. On
/// Windows the answer for a foreground and client pair is kept, since asking walks jobs.
#[derive(Default)]
pub struct Foreground {
    last: Option<(u32, u32, bool)>,
}

impl Foreground {
    /// `client` is the best client's pid, if any; `same_job` asks the platform whether two
    /// processes are one or in one of the world's jobs.
    pub fn ours(
        &mut self,
        foreground: Option<u32>,
        client: Option<u32>,
        same_job: impl FnOnce(u32, u32) -> bool,
    ) -> bool {
        let Some(foreground) = foreground else {
            return true;
        };
        if !cfg!(windows) {
            return false;
        }
        let Some(pid) = client else { return false };
        match self.last {
            Some((f, c, answer)) if f == foreground && c == pid => answer,
            _ => {
                let answer = same_job(pid, foreground);
                self.last = Some((foreground, pid, answer));
                answer
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    #[derive(Default)]
    struct World {
        panes: HashMap<u32, (usize, u64)>,
    }
    impl Facts for World {
        fn pane_input(&self, pane: u32) -> Option<(usize, u64)> {
            self.panes.get(&pane).copied()
        }
        fn tab_name(&self, pane: u32) -> String {
            format!("tab{pane}")
        }
    }

    #[test]
    fn a_key_to_its_pane_and_back() {
        let w = World::default();
        let mut t = KeyTrace::default();
        assert!(t.pressed(1_002, 1_000, true).arm);
        t.read(1_005, true);
        assert!(!t.sent(3).arm, "the timer is already armed");
        assert!(
            t.answered(1_010, 3, &w).reports.is_empty(),
            "10 ms is in the budget"
        );
        assert_eq!(
            t.print(3_500),
            ["2.5s ago: seen +2ms, read +5ms, went to pane %3, answered +10ms"]
        );
    }

    #[test]
    fn a_slow_key_is_told_once_until_one_is_in_time() {
        let w = World::default();
        let mut t = KeyTrace::default();
        let key = |t: &mut KeyTrace, at: u64, answer: u64| {
            t.pressed(at, at, true);
            t.read(at + 1, true);
            t.sent(1);
            t.answered(answer, 1, &w).reports
        };
        assert_eq!(
            key(&mut t, 100, 140),
            ["a key took 40 ms to be answered by pane %1 (tab1): seen +0 ms, read +1 ms, pane +39 ms"]
        );
        assert!(key(&mut t, 200, 260).is_empty(), "told once");
        assert!(key(&mut t, 300, 305).is_empty());
        assert_eq!(
            key(&mut t, 400, 450).len(),
            1,
            "told again after one in time"
        );
    }

    #[test]
    fn keys_never_read_are_told_after_a_second() {
        let w = World::default();
        let mut t = KeyTrace::default();
        t.pressed(0, 0, true);
        t.pressed(10, 10, true);
        let said = t.timer(500, &w);
        assert!(said.reports.is_empty());
        assert!(said.arm, "still waiting on them");
        let said = t.timer(1_500, &w);
        assert_eq!(
            said.reports,
            ["keys pressed in the terminal are not reaching tmux: nothing for 1500 ms"]
        );
        assert!(!said.arm, "nothing left to wait for");
        assert_eq!(
            t.print(2_000),
            [
                "2.0s ago: seen +0ms, never read",
                "1.9s ago: seen +0ms, never read",
                "unanswered: 2"
            ]
        );
        t.pressed(3_000, 3_000, true);
        assert_eq!(
            t.read(3_001, true).reports,
            ["keys reach tmux again after 3001 ms, 2 unanswered"]
        );
    }

    #[test]
    fn a_key_taken_short_of_a_pane() {
        let mut t = KeyTrace::default();
        t.pressed(0, 0, true);
        t.read(2, true);
        t.took("menu");
        t.took("ignored: nothing is current");
        assert_eq!(
            t.print(100),
            ["0.1s ago: seen +0ms, read +2ms, went to menu"]
        );
    }

    #[test]
    fn what_isnt_a_typed_key_reads_nothing() {
        let mut t = KeyTrace::default();
        t.pressed(0, 0, true);
        t.read(1, false);
        t.sent(4);
        assert_eq!(t.print(10), ["0.0s ago: seen +0ms, never read"]);
        use ordos_platform::keys::*;
        assert!(counts(KeyCode('a' as u64)));
        assert!(!counts(KeyCode(KEYC_FOCUS_IN)));
        assert!(!counts(KeyCode(KEYC_MOUSE)));
        assert!(!counts(KeyCode(KEYC_PASTE_END)));
    }

    #[test]
    fn a_late_press_is_told_once() {
        let mut t = KeyTrace::default();
        assert_eq!(
            t.pressed(5_000, 1_000, true).reports,
            ["the server took 4000 ms to see a key"]
        );
        assert!(t.pressed(9_000, 1_000, true).reports.is_empty());
        assert!(t.pressed(9_000, 8_500, true).reports.is_empty());
        assert_eq!(t.pressed(20_000, 1_000, true).reports.len(), 1);
        assert!(t.pressed(0, 0, false).reports.is_empty());
    }

    #[test]
    fn a_stuck_pane_is_told_and_its_recovery() {
        let mut w = World::default();
        let mut t = KeyTrace::default();
        t.pressed(0, 0, true);
        t.read(1, true);
        t.sent(7);
        w.panes.insert(7, (12, 1_200));
        let said = t.timer(1_300, &w);
        assert_eq!(
            said.reports,
            ["keys are stuck going into pane %7 (tab7): 12 bytes queued, console write blocked 1200 ms"]
        );
        assert!(said.arm);
        assert_eq!(t.print(1_300).last().unwrap(), "stuck: pane %7");
        assert!(t.timer(2_300, &w).reports.is_empty(), "told once");
        w.panes.insert(7, (0, 0));
        let said = t.timer(3_300, &w);
        assert_eq!(said.reports, ["keys reach pane %7 again after 3200 ms"]);
        assert!(!said.arm, "nothing queued: no longer watched");
    }

    #[test]
    fn queued_bytes_twice_in_a_row_are_stuck() {
        let mut w = World::default();
        let mut t = KeyTrace::default();
        t.pressed(0, 0, true);
        t.read(1, true);
        t.sent(2);
        w.panes.insert(2, (5, 0));
        assert!(
            t.timer(1_000, &w).reports.is_empty(),
            "queued once is not stuck"
        );
        assert_eq!(t.timer(2_000, &w).reports.len(), 1);
        w.panes.clear();
        let said = t.timer(3_000, &w);
        assert!(
            said.reports.is_empty() && !said.arm,
            "a pane gone stops the watch"
        );
        assert!(!t.print(3_000).iter().any(|l| l.starts_with("stuck")));
    }

    #[test]
    fn the_trace_keeps_the_last_128() {
        let mut t = KeyTrace::default();
        for i in 0..200 {
            t.pressed(i, i, true);
        }
        let lines = t.print(1_000);
        assert_eq!(lines.len(), 128);
        assert_eq!(lines[0], "0.9s ago: seen +0ms, never read");
    }

    #[test]
    fn a_foreground_press_is_ours_only_on_windows_in_the_clients_job() {
        let mut f = Foreground::default();
        assert!(f.ours(None, None, |_, _| unreachable!()));
        let mut asked = 0;
        let a = f.ours(Some(10), Some(20), |c, fg| {
            asked += 1;
            (c, fg) == (20, 10)
        });
        assert_eq!(a, cfg!(windows));
        if cfg!(windows) {
            assert!(f.ours(Some(10), Some(20), |_, _| unreachable!("kept")));
            assert!(!f.ours(Some(10), None, |_, _| unreachable!()));
            assert_eq!(asked, 1);
        }
    }
}
