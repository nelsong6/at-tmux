//! The client's own terminal (win32-tty.c; tty.c's termios on Unix): raw mode for the attached
//! client, its restore, its size, and UTF-8 on the Windows console. A client relays its
//! terminal's bytes over its connection, so only the client process calls these.

/// The terminal's modes before [`raw_mode`], for [`restore`].
pub struct Saved {
    #[cfg(windows)]
    input: u32,
    #[cfg(windows)]
    output: u32,
    #[cfg(unix)]
    tio: libc::termios,
}

/// Puts the terminal on stdin and stdout in raw mode, returning what it was.
///
/// Windows (win32_tty_raw_mode): input VT and nothing else (no line input, no echo); output VT
/// processing with autowrap, which drawing a row a pane wrapped relies on, and no automatic
/// return after a newline. Unix (tty_start_tty): no flow control, no CR/NL translation, no
/// output processing, no canonical input, echo or signals; reads of one byte with no timer; and
/// the output queue flushed.
pub fn raw_mode() -> std::io::Result<Saved> {
    #[cfg(windows)]
    {
        use windows_sys::Win32::System::Console::{
            DISABLE_NEWLINE_AUTO_RETURN, ENABLE_PROCESSED_OUTPUT, ENABLE_VIRTUAL_TERMINAL_INPUT,
            ENABLE_VIRTUAL_TERMINAL_PROCESSING, ENABLE_WRAP_AT_EOL_OUTPUT, GetConsoleMode,
            SetConsoleMode,
        };
        let (i, o) = handles()?;
        let (mut input, mut output) = (0u32, 0u32);
        // SAFETY: reads and sets the console's modes on its own handles.
        unsafe {
            GetConsoleMode(i, &mut input);
            GetConsoleMode(o, &mut output);
            SetConsoleMode(i, ENABLE_VIRTUAL_TERMINAL_INPUT);
            SetConsoleMode(
                o,
                ENABLE_PROCESSED_OUTPUT
                    | ENABLE_WRAP_AT_EOL_OUTPUT
                    | ENABLE_VIRTUAL_TERMINAL_PROCESSING
                    | DISABLE_NEWLINE_AUTO_RETURN,
            );
        }
        Ok(Saved { input, output })
    }
    #[cfg(unix)]
    {
        // SAFETY: tcgetattr fills tio; tcsetattr takes a modified copy.
        unsafe {
            let mut saved: libc::termios = std::mem::zeroed();
            if libc::tcgetattr(libc::STDIN_FILENO, &mut saved) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let mut tio = saved;
            tio.c_iflag &= !(libc::IXON | libc::IXOFF | libc::ICRNL | libc::INLCR | libc::IGNCR | libc::IMAXBEL | libc::ISTRIP);
            tio.c_iflag |= libc::IGNBRK;
            tio.c_oflag &= !(libc::OPOST | libc::ONLCR | libc::OCRNL | libc::ONLRET);
            tio.c_lflag &= !(libc::IEXTEN
                | libc::ICANON
                | libc::ECHO
                | libc::ECHOE
                | libc::ECHONL
                | libc::ECHOCTL
                | libc::ECHOPRT
                | libc::ECHOKE
                | libc::ISIG);
            tio.c_cc[libc::VMIN] = 1;
            tio.c_cc[libc::VTIME] = 0;
            if libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &tio) == 0 {
                libc::tcflush(libc::STDIN_FILENO, libc::TCOFLUSH);
            }
            Ok(Saved { tio: saved })
        }
    }
}

/// Puts the terminal back as [`raw_mode`] found it (win32_tty_restore; tty_stop_tty).
pub fn restore(saved: &Saved) {
    #[cfg(windows)]
    {
        use windows_sys::Win32::System::Console::SetConsoleMode;
        if let Ok((i, o)) = handles() {
            // SAFETY: sets the console's modes back.
            unsafe {
                SetConsoleMode(i, saved.input);
                SetConsoleMode(o, saved.output);
            }
        }
    }
    #[cfg(unix)]
    // SAFETY: sets the saved modes back.
    unsafe {
        libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &saved.tio);
    }
}

/// The terminal's size: columns, rows and its size in pixels (0 where unknown; the Windows
/// console reports none) (win32_tty_get_size; TIOCGWINSZ).
pub fn size() -> Option<(u16, u16, u16, u16)> {
    #[cfg(windows)]
    {
        crate::signal::console_size().map(|(c, r)| (c, r, 0, 0))
    }
    #[cfg(unix)]
    {
        let mut ws = libc::winsize { ws_row: 0, ws_col: 0, ws_xpixel: 0, ws_ypixel: 0 };
        for fd in [libc::STDOUT_FILENO, libc::STDIN_FILENO] {
            // SAFETY: TIOCGWINSZ fills a winsize.
            if unsafe { libc::ioctl(fd, libc::TIOCGWINSZ, &mut ws) } == 0 {
                return Some((ws.ws_col, ws.ws_row, ws.ws_xpixel, ws.ws_ypixel));
            }
        }
        None
    }
}

/// The Windows console reads and writes UTF-8 (win32_tty_init_utf8); nothing elsewhere.
pub fn init_utf8() {
    #[cfg(windows)]
    {
        use windows_sys::Win32::Globalization::CP_UTF8;
        use windows_sys::Win32::System::Console::{SetConsoleCP, SetConsoleOutputCP};
        // SAFETY: sets this process's console code pages.
        unsafe {
            SetConsoleOutputCP(CP_UTF8);
            SetConsoleCP(CP_UTF8);
        }
    }
}

/// Whether stdin is a terminal (a console on Windows).
pub fn is_terminal() -> bool {
    use std::io::IsTerminal;
    std::io::stdin().is_terminal()
}

#[cfg(windows)]
fn handles() -> std::io::Result<(windows_sys::Win32::Foundation::HANDLE, windows_sys::Win32::Foundation::HANDLE)> {
    use windows_sys::Win32::System::Console::{GetStdHandle, STD_INPUT_HANDLE, STD_OUTPUT_HANDLE};
    // SAFETY: the process's own standard handles.
    let (i, o) = unsafe { (GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE)) };
    if i.is_null() || i as isize == -1 || o.is_null() || o as isize == -1 {
        return Err(std::io::Error::other("no console"));
    }
    Ok((i, o))
}

#[cfg(test)]
mod tests {
    #[test]
    fn off_a_terminal_there_is_no_raw_mode_to_lose() {
        // The test harness runs without a terminal on CI and the build PCs: raw mode either
        // fails or round-trips; the size is a terminal's or none.
        if let Ok(saved) = super::raw_mode() {
            super::restore(&saved);
        }
        if let Some((c, r, _, _)) = super::size() {
            assert!(c > 0 && r > 0);
        }
        super::init_utf8();
    }
}
