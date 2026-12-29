//! layout: select, next, previous (cmd-select-layout.c).

use super::pane::{entry, request, target};
use super::pane_seams as seam;
use crate::command::queue::Item;
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::core::Core;
use at_language::request::Request as R;

/// select-layout's arguments, and next-layout's and previous-layout's.
#[derive(Default)]
struct Select {
    name: Option<String>,
    spread: bool,
    next: bool,
    previous: bool,
    undo: bool,
}

fn exec_select(core: &mut Core, item: &mut Item) -> CmdResult {
    let (a, spec, kind) = match item.request() {
        Some(R::LayoutSelect(r)) => (
            Select {
                name: r.layout.clone(),
                spread: r.spread,
                next: r.next,
                previous: r.previous,
                undo: r.undo,
            },
            r.target.clone(),
            TargetKind::Pane,
        ),
        Some(R::LayoutNext(r)) => (
            Select {
                next: true,
                ..Default::default()
            },
            r.target.clone(),
            TargetKind::Tab,
        ),
        Some(R::LayoutPrevious(r)) => (
            Select {
                previous: true,
                ..Default::default()
            },
            r.target.clone(),
            TargetKind::Tab,
        ),
        _ => {
            item.error("not a LayoutSelect request");
            return CmdResult::Error;
        }
    };
    let Some(at) = target(core, item, spec.as_ref(), kind) else {
        return CmdResult::Error;
    };
    let (w, wp) = (at.t, at.p);

    seam::unzoom_tab(core, w);

    let dumped = seam::layout_dump(core, w);
    let oldlayout = std::mem::replace(&mut core.tabs.get_mut(&w).unwrap().old_layout, dumped);

    let changed = 'apply: {
        if a.next || a.previous {
            if a.next {
                seam::layout_set_next(core, w);
            } else {
                seam::layout_set_previous(core, w);
            }
            break 'apply true;
        }
        if a.spread {
            seam::layout_spread_out(core, wp);
            break 'apply true;
        }

        let layoutname = match (&a.name, a.undo) {
            (Some(name), _) => Some(name.clone()),
            (None, true) => oldlayout.clone(),
            (None, false) => None,
        };
        if !a.undo {
            let layout = match &layoutname {
                None => core.tabs[&w].last_layout,
                Some(name) => seam::layout_set_lookup(name).unwrap_or(-1),
            };
            if layout != -1 {
                seam::layout_set_select(core, w, layout);
                break 'apply true;
            }
        }
        match layoutname {
            Some(name) => match seam::layout_parse(core, w, &name) {
                Ok(()) => true,
                Err(cause) => {
                    item.error(&format!("{cause}: {name}"));
                    // The tab keeps the old layout it had.
                    core.tabs.get_mut(&w).unwrap().old_layout = oldlayout;
                    return CmdResult::Error;
                }
            },
            None => false,
        }
    };
    if changed {
        seam::recalculate_sizes(core);
        seam::redraw_tab(core, w);
        seam::notify_tab(core, "window-layout-changed", w);
    }
    CmdResult::Normal
}

use super::pane::cmd_flag::*;

entry!(
    SELECT,
    "layout",
    "select",
    Some("select-layout"),
    Some("selectl"),
    "[-Enop] [-t target-pane] [layout-name]",
    Pane,
    AFTERHOOK,
    exec_select
);
entry!(
    NEXT,
    "layout",
    "next",
    Some("next-layout"),
    Some("nextl"),
    "[-t target-window]",
    Tab,
    AFTERHOOK,
    exec_select
);
entry!(
    PREVIOUS,
    "layout",
    "previous",
    Some("previous-layout"),
    Some("prevl"),
    "[-t target-window]",
    Tab,
    AFTERHOOK,
    exec_select
);

pub static ENTRIES: &[&CommandEntry] = &[&SELECT, &NEXT, &PREVIOUS];

// ------------------------------------------------------------------------- bar

/// bar: toggle, toggle tab, toggle session (cmd-toggle-status-bars.c's toggle-status-bars,
/// toggle-window-bar and toggle-session-bar).
pub mod bar {
    use super::super::pane::{entry, target};
    use crate::command::queue::Item;
    use crate::command::{CmdResult, CommandEntry, TargetKind};
    use crate::core::Core;
    use crate::options::Place;
    use at_language::request::Request as R;

    /// Which bar a toggle is for.
    #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    pub(crate) enum Bar {
        /// Both: the status line on or off (toggle-status-bars).
        Both,
        Tab,
        Session,
    }

    /// What a toggle sets: (option, value) in the order the C set them, given whether the
    /// session shows a status line, `status` and each bar's option now.
    pub(crate) fn toggle(
        bar: Bar,
        statuslines: u32,
        status: i64,
        tab_bar: i64,
        session_bar: i64,
    ) -> Vec<(&'static str, i64)> {
        match bar {
            Bar::Both => {
                let enabled = statuslines == 0;
                let mut set = vec![("status", i64::from(enabled))];
                if enabled {
                    set.push(("status-tab-bar", 1));
                    set.push(("status-session-bar", 1));
                }
                set
            }
            Bar::Tab | Bar::Session => {
                let (name, other, own) = match bar {
                    Bar::Tab => ("status-tab-bar", "status-session-bar", tab_bar),
                    _ => ("status-session-bar", "status-tab-bar", session_bar),
                };
                let mut set = Vec::new();
                let mut enabled = status != 0;
                if !enabled {
                    set.push((other, 0));
                }
                enabled = enabled && own != 0;
                set.push((name, i64::from(!enabled)));
                set.push(("status", 1));
                set
            }
        }
    }

    fn exec(core: &mut Core, item: &mut Item) -> CmdResult {
        let (bar, spec) = match item.request() {
            Some(R::BarToggle(r)) => (Bar::Both, r.target.clone()),
            Some(R::BarToggleTab(r)) => (Bar::Tab, r.target.clone()),
            Some(R::BarToggleSession(r)) => (Bar::Session, r.target.clone()),
            _ => {
                item.error("not a BarToggle request");
                return CmdResult::Error;
            }
        };
        let Some(found) =
            super::super::pane::target_found(core, item, spec.as_ref(), TargetKind::Session)
        else {
            return CmdResult::Error;
        };
        let Some(s) = found.session else {
            return CmdResult::Error;
        };
        let place = Place::Session(s);
        let statuslines = core.session(s).map_or(0, |ss| ss.statuslines);
        let status = crate::options::get_number(core, place, "status");
        let tab_bar = crate::options::get_number(core, place, "status-tab-bar");
        let session_bar = crate::options::get_number(core, place, "status-session-bar");
        for (name, value) in toggle(bar, statuslines, status, tab_bar, session_bar) {
            crate::options::set_number(core, place, name, value);
        }
        crate::options::push_changes(core, "status");
        CmdResult::Normal
    }

    use super::super::pane::cmd_flag::*;

    entry!(
        TOGGLE,
        "bar",
        "toggle",
        Some("toggle-status-bars"),
        None,
        "[-t target-session]",
        Session,
        AFTERHOOK,
        exec
    );
    entry!(
        TOGGLE_TAB,
        "bar",
        "toggle tab",
        Some("toggle-window-bar"),
        None,
        "[-t target-session]",
        Session,
        AFTERHOOK,
        exec
    );
    entry!(
        TOGGLE_SESSION,
        "bar",
        "toggle session",
        Some("toggle-session-bar"),
        None,
        "[-t target-session]",
        Session,
        AFTERHOOK,
        exec
    );

    pub static ENTRIES: &[&CommandEntry] = &[&TOGGLE, &TOGGLE_TAB, &TOGGLE_SESSION];

    #[cfg(test)]
    mod tests {
        use super::*;

        #[test]
        fn toggles_set_what_the_c_sets() {
            // Both bars: off with a status line, on (with both bars) without.
            assert_eq!(toggle(Bar::Both, 1, 1, 1, 1), vec![("status", 0)]);
            assert_eq!(
                toggle(Bar::Both, 0, 0, 0, 1),
                vec![
                    ("status", 1),
                    ("status-tab-bar", 1),
                    ("status-session-bar", 1)
                ]
            );
            // The tab bar shown hides; hidden shows.
            assert_eq!(
                toggle(Bar::Tab, 2, 1, 1, 1),
                vec![("status-tab-bar", 0), ("status", 1)]
            );
            assert_eq!(
                toggle(Bar::Tab, 1, 1, 0, 1),
                vec![("status-tab-bar", 1), ("status", 1)]
            );
            // With the status line off, the bar alone comes on: the other goes off first.
            assert_eq!(
                toggle(Bar::Session, 0, 0, 1, 1),
                vec![
                    ("status-tab-bar", 0),
                    ("status-session-bar", 1),
                    ("status", 1)
                ]
            );
        }
    }
}
