//! The screen's interface (S8): modes over a pane (copy mode window-copy.c, clock
//! window-clock.c), the status bars (status.c), redraw (screen-redraw.c), menus (menu.c),
//! popups (popup.c).

pub mod menu;
pub mod popup;
pub mod prompt;

/// A mode over a pane (struct window_mode): copy mode, the clock.
pub trait Mode {
    fn name(&self) -> &'static str;
    fn key(&mut self, core: &mut crate::Core, key: &crate::keys::KeyEvent);
    fn resize(&mut self, sx: u32, sy: u32);
    /// What the mode draws in place of the pane's screen (window.c draws it).
    fn screen(&self) -> &crate::screen::Screen;
    // Freeing is Drop.
}

/// The screen interface's own state (S8b defines its fields).
#[derive(Default)]
pub struct State {}
