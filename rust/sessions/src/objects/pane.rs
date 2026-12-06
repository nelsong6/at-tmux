//! A pane (struct window_pane): its program, terminal, screen, modes and options.

use crate::ids::*;

pub struct Pane {
    pub id: PaneId,
    pub tab: TabId,
    pub pid: Option<u32>,
    pub words: Vec<String>,
    pub cwd: std::path::PathBuf,
    pub pty: Option<ordos_platform::pty::Pty>,
    pub screen: crate::screen::Screen,
    pub base: crate::screen::Screen,
    pub input: crate::input::InputParser,
    pub modes: Vec<Box<dyn crate::ui::Mode>>,
    pub options: crate::options::Options,
    pub xoff: u32,
    pub yoff: u32,
    pub sx: u32,
    pub sy: u32,
    pub dead: Option<ordos_platform::process::ExitStatus>,
}
