//! A pane's terminal: a ConPTY on Windows (win32-pty.c, Microsoft's conpty.dll and
//! OpenConsole.exe beside the world), a pty on Linux and macOS. Its output is read on a
//! thread and delivered as [`crate::reactor::Input::PaneOutput`].

use crate::process::{Spawn, Started};
use crate::reactor::{Input, SourceId};
use std::sync::mpsc::Sender;

pub struct Pty {
    pub id: SourceId,
}

impl Pty {
    /// Starts `spawn` on a new terminal of `cols` x `rows`, its output read into the loop as `id`.
    pub fn open(
        id: SourceId,
        spawn: &Spawn,
        cols: u16,
        rows: u16,
        to_loop: Sender<Input>,
    ) -> std::io::Result<(Pty, Started)> {
        todo!("P1: win32-pty.c, spawn.c's fdforkpty")
    }

    /// Writes input to the program (keys, paste).
    pub fn write(&mut self, bytes: &[u8]) -> std::io::Result<()> {
        todo!("P1")
    }

    pub fn resize(&mut self, cols: u16, rows: u16, xpixel: u16, ypixel: u16) -> std::io::Result<()> {
        todo!("P1")
    }

    /// Stops and resumes reading (the move's quiesce and start).
    pub fn pause(&mut self, paused: bool) {
        todo!("P1")
    }

    /// Closes the terminal: its program gets the console's close event or SIGHUP.
    pub fn close(&mut self) {
        todo!("P1")
    }

    /// The program's process.
    pub fn pid(&self) -> u32 {
        todo!("P1")
    }

    /// Bytes written and not yet taken by the program, and for how long writing has been
    /// blocked (the key trace's stuck pane).
    pub fn backlog(&self) -> (usize, std::time::Duration) {
        todo!("P1")
    }

    /// The handles the move hands the new build (win32-pty.c's export).
    pub fn export(&self) -> Vec<u8> {
        todo!("P1")
    }

    /// Takes them back in the new build (import).
    pub fn import(id: SourceId, bytes: &[u8], to_loop: Sender<Input>) -> std::io::Result<Pty> {
        todo!("P1")
    }
}
