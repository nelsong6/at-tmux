//! The screen's interface (S8): modes over a pane (copy mode window-copy.c, clock
//! window-clock.c), the status bars (status.c), redraw (screen-redraw.c), menus (menu.c),
//! popups (popup.c).

pub mod copy;
pub mod menu;
pub mod popup;
pub mod prompt;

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
    /// The selection on its screen, which the drawers paint over the cells
    /// (screen->sel, screen_select_cell).
    fn selection(&self) -> Option<&copy::Selection> {
        None
    }
    // Freeing is Drop.
}

/// The screen interface's own state (S8b defines its fields).
#[derive(Default)]
pub struct State {}
