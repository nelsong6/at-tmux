//! A small world for S5's tests: sessions with tabs and panes made straight into the core's
//! maps, with no programs, screens or layouts behind them.

use crate::ids::*;
use crate::objects::session::Winlink;
use crate::objects::{Pane, Session, Tab};
use crate::screen::{Grid, Screen};
use crate::server::client::Client;
use crate::Core;
use std::time::{Duration, SystemTime};

pub fn core() -> Core {
    let core = Core::new(ordos_platform::reactor::Reactor::new());
    // The options tables are not filled: their command defaults need the parser (L1).
    core
}

fn screen() -> Screen {
    Screen {
        grid: Grid::default(),
        saved_grid: None,
        cx: 0,
        cy: 0,
        title: String::new(),
        path: String::new(),
        mode: 0,
        rupper: 0,
        rlower: 0,
    }
}

/// A session named `name` whose activity is `age` seconds before the epoch's first day.
pub fn session(core: &mut Core, id: u32, name: &str, activity: u64) -> SessionId {
    let sid = SessionId(id);
    core.sessions.insert(
        sid,
        Session {
            id: sid,
            order: id,
            name: name.to_string(),
            cwd: String::new(),
            created: SystemTime::UNIX_EPOCH,
            last_attached: SystemTime::UNIX_EPOCH,
            activity: SystemTime::UNIX_EPOCH + Duration::from_secs(activity),
            last_activity: SystemTime::UNIX_EPOCH,
            tabs: Default::default(),
            current: None,
            last: Vec::new(),
            statusat: 0,
            statuslines: 1,
            options: crate::options::Options::new(),
            flags: 0,
            attached: 0,
            tio: None,
            environment: Default::default(),
        },
    );
    sid
}

/// A tab named `name` at index `idx` of session `s`, with `panes` panes numbered from
/// `first_pane`, the first active; it becomes the session's current tab.
pub fn tab(core: &mut Core, s: SessionId, idx: u32, id: u32, name: &str, first_pane: u32, panes: u32) -> TabId {
    let tid = TabId(id);
    let ids: Vec<PaneId> = (0..panes).map(|n| PaneId(first_pane + n)).collect();
    core.tabs.insert(
        tid,
        Tab {
            id: tid,
            name: name.to_string(),
            name_time: None,
            created: SystemTime::UNIX_EPOCH,
            activity: SystemTime::UNIX_EPOCH,
            active: ids.first().copied(),
            last_panes: Vec::new(),
            panes: ids.clone(),
            last_layout: -1,
            layout: Default::default(),
            old_layout: None,
            sx: 80,
            sy: 24,
            manual_sx: 0,
            manual_sy: 0,
            xpixel: 0,
            ypixel: 0,
            new_sx: 0,
            new_sy: 0,
            new_xpixel: 0,
            new_ypixel: 0,
            session_set_line: None,
            fill_character: None,
            flags: 0,
            alerts_queued: false,
            options: crate::options::Options::new(),
            references: 1,
            winlinks: vec![(s, idx)],
            latest: None,
        },
    );
    for (n, p) in ids.iter().enumerate() {
        core.panes.insert(*p, pane(*p, tid, n as u32 * 40));
    }
    let session = core.sessions.get_mut(&s).unwrap();
    session.tabs.insert(idx, Winlink { tab: tid, flags: 0 });
    if let Some(cur) = session.current {
        session.last.insert(0, cur);
    }
    session.current = Some(idx);
    tid
}

/// Links an existing tab into another session too.
pub fn link(core: &mut Core, s: SessionId, idx: u32, t: TabId) {
    core.sessions.get_mut(&s).unwrap().tabs.insert(idx, Winlink { tab: t, flags: 0 });
    if core.sessions[&s].current.is_none() {
        core.sessions.get_mut(&s).unwrap().current = Some(idx);
    }
    core.tabs.get_mut(&t).unwrap().winlinks.push((s, idx));
}

fn pane(id: PaneId, tab: TabId, xoff: u32) -> Pane {
    Pane {
        id,
        tab,
        active_point: 0,
        options: crate::options::Options::new(),
        layout_cell: None,
        saved_layout_cell: None,
        sx: 40,
        sy: 24,
        xoff,
        yoff: 0,
        flags: 0,
        sb_slider_y: 0,
        sb_slider_h: 0,
        words: Vec::new(),
        shell: None,
        cwd: None,
        start_environment: None,
        session_set_command: None,
        pid: None,
        tty: String::new(),
        status: ordos_platform::process::ExitStatus::Exited(0),
        dead_time: None,
        pty: None,
        resize_queue: Vec::new(),
        input: None,
        at_spare_row: 0,
        base: screen(),
        held: None,
        status_screen: screen(),
        status_size: 0,
        modes: Vec::new(),
        cached_cell: Default::default(),
        cached_active_cell: Default::default(),
        last_theme: Default::default(),
        searchstr: None,
        searchregex: false,
        border_cell: None,
        control_bg: 0,
        control_fg: 0,
        scrollbar_width: 0,
        scrollbar_pad: 0,
        pipe: None,
    }
}

/// A client named `name`, attached to `session` if given.
pub fn client(core: &mut Core, id: u32, name: &str, session: Option<SessionId>) -> ClientId {
    let cid = ClientId(id);
    core.clients.insert(
        cid,
        Client {
            id: cid,
            name: name.to_string(),
            session,
            last_session: None,
            flags: 0,
            pid: None,
            cwd: None,
            sx: 80,
            sy: 24,
            key_table: "root".to_string(),
            tty: crate::tty::Tty::new(cid),
            low_trust: false,
        },
    );
    if let Some(s) = session {
        core.sessions.get_mut(&s).unwrap().attached += 1;
    }
    cid
}
