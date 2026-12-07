//! `say!` and `say_raw!`: a command's answer, printed so a reader that has gone ends it
//! quietly. Exported for the move, install and the launcher.

/// Prints a line of a command's answer. A reader that has gone (`ordos version | head`)
/// ends the command quietly, as the command line does, never in a panic.
#[macro_export]
macro_rules! say {
    ($($arg:tt)*) => {{
        use std::io::Write as _;
        if let Err(e) = writeln!(std::io::stdout().lock(), $($arg)*) {
            $crate::world::reader_gone(e)
        }
    }};
}

/// `say!` without the line's end.
#[macro_export]
macro_rules! say_raw {
    ($($arg:tt)*) => {{
        use std::io::Write as _;
        if let Err(e) = write!(std::io::stdout().lock(), $($arg)*) {
            $crate::world::reader_gone(e)
        }
    }};
}
