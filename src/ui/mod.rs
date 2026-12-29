//! The screen's interface (S8): modes over a pane (copy mode window-copy.c, clock
//! window-clock.c), the status bars (status.c), redraw (screen-redraw.c), menus (menu.c),
//! popups (popup.c).

pub mod clock;
pub mod copy;
pub mod menu;
pub mod popup;
pub mod prompt;
pub mod redraw;
pub(crate) mod seams;
pub mod status;

use crate::ids::{ClientId, Source};
use crate::Core;
use std::collections::BTreeMap;

/// A command sent to a pane's mode (send-keys -X): the command's words (its name, then its
/// flags and arguments as a person types them), the repeat count (-N), and who sent it.
#[derive(Clone, Debug, Default)]
pub struct ModeCommand {
    pub words: Vec<String>,
    /// -N: how many times; None leaves the mode's own count (1 unless set before).
    pub count: Option<u32>,
    pub client: Option<crate::ids::ClientId>,
    pub session: Option<crate::ids::SessionId>,
    /// The mouse event that ran it, if one did and it is valid.
    pub mouse: Option<crate::keys::Mouse>,
}

/// What the caller does after a mode's command.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ModeAction {
    /// The mode stays.
    Stay,
    /// The mode is over: the caller resets it (window_pane_reset_mode).
    Leave,
    /// The mode takes no commands ("not in a mode").
    NotInMode,
}

/// A mode over a pane (struct window_mode): copy mode, view mode, the clock. A mode lives in
/// its pane's `modes`, the current one first; a caller takes it out to call it with the core.
pub trait Mode: std::any::Any {
    fn name(&self) -> &'static str;
    fn key(&mut self, core: &mut crate::Core, key: &crate::keys::KeyEvent);
    fn resize(&mut self, sx: u32, sy: u32);
    /// What the mode draws in place of the pane's screen (window.c draws it).
    fn screen(&self) -> &crate::screen::Screen;
    /// Its timer fired (the clock's second); the mode is out of its pane meanwhile.
    fn timer(&mut self, core: &mut crate::Core) {
        let _ = core;
    }
    /// The key table its keys are looked up in, or None to send them to `key`
    /// (window_mode's key_table).
    fn key_table(&self, core: &crate::Core) -> Option<&'static str> {
        let _ = core;
        None
    }
    /// A command sent to it (send-keys -X; window_mode's command).
    fn command(&mut self, core: &mut crate::Core, cmd: &ModeCommand) -> ModeAction {
        let _ = (core, cmd);
        ModeAction::NotInMode
    }
    /// The fields it adds to a format of its pane (window_mode's formats).
    fn formats(&self, core: &crate::Core) -> Vec<(&'static str, String)> {
        let _ = core;
        Vec::new()
    }
    /// Its pane's styles changed (window_mode's style_changed).
    fn style_changed(&mut self, core: &mut crate::Core) {
        let _ = core;
    }
    /// Draws what a change it couldn't draw at once left (a resize, which has no core): the
    /// caller of `resize` calls this after (window_copy_resize's redraw).
    fn draw(&mut self, core: &mut crate::Core) {
        let _ = core;
    }
    // Freeing is Drop.
}

/// The screen interface's own state: what status.c keeps in globals, and each client's
/// status line, message and prompt (struct client's status, message_* and prompt_* fields).
#[derive(Default)]
pub struct State {
    /// Every prompt's history (status_prompt_hlist), shared by all clients.
    pub history: prompt::History,
    /// Each client's status line, by client; made at status_init, gone at status_free.
    pub clients: BTreeMap<ClientId, status::ClientStatus>,
    /// A relayout for the sessions row waits for the loop (status_sessions_changed).
    pub sessions_relayout: bool,
    /// The number the next prompt is known by, so an answer can tell whether its prompt
    /// is still the client's.
    pub next_prompt: u64,
    /// Open popups by number; each is on its client's overlay.
    pub popups: BTreeMap<u64, popup::PopupData>,
    pub next_popup: u64,
}

/// The timers S8b owns (ids::Source::Timer's kind; S3 has 1 to 6).
pub mod timers {
    /// A client's status-interval (status_timer_callback): n is the client.
    pub const STATUS: u8 = 16;
    /// A client's message's display-time (status_message_callback): n is the client.
    pub const MESSAGE: u8 = 17;
    /// The sessions row's relayout at the next loop pass (status_sessions_relayout).
    pub const SESSIONS_RELAYOUT: u8 = 18;
    /// A pane's clock, each second (window_clock_timer_callback): n is the pane.
    pub const CLOCK: u8 = 19;
    /// Copy mode's drag past an edge scrolling (window_copy's dragtimer): n is the pane.
    pub const COPY_DRAG: u8 = 25;
    /// A tab's offset after its cursor moved, 10 ms on (w->offset_timer): n is the tab.
    pub const TAB_OFFSET: u8 = 26;
}

/// Arms one of S8b's timers.
pub fn arm(core: &mut Core, kind: u8, n: u32, after: std::time::Duration) {
    core.reactor
        .timer(Source::Timer { kind, n }.encode(), after);
}

/// Disarms one.
pub fn disarm(core: &mut Core, kind: u8, n: u32) {
    core.reactor
        .cancel_timer(Source::Timer { kind, n }.encode());
}

/// One of S8b's timers fired; S6's loop calls this for the kinds in [`timers`].
pub fn timer(core: &mut Core, kind: u8, n: u32) {
    match kind {
        timers::STATUS => status::timer_fired(core, ClientId(n)),
        timers::MESSAGE => status::message_clear(core, ClientId(n)),
        timers::SESSIONS_RELAYOUT => status::sessions_relayout(core),
        timers::CLOCK => {
            // The pane's first mode, if it is still the clock, out of the pane while it runs.
            let wp = crate::ids::PaneId(n);
            let Some(p) = core.panes.get_mut(&wp) else {
                return;
            };
            if p.modes.first().is_none_or(|m| m.name() != "clock-mode") {
                return;
            }
            let mut m = p.modes.remove(0);
            m.timer(core);
            if let Some(p) = core.panes.get_mut(&wp) {
                p.modes.insert(0, m);
            }
        }
        _ => {}
    }
}
