//! The keyboard of the desktop the server runs on (osdep-windows.c, osdep-linux-keys.c; alt-tab.h,
//! win-tap.h): held modifiers for switch-client -H, and the global key table's keys, which
//! arrive in the loop as [`Input::GlobalKey`].
//!
//! Windows: a low-level keyboard hook sees keys before Windows hands out hotkeys and passes Win
//! keys on, so a key another program registered (Windows Terminal's summon) still reaches it.
//! Bound Alt+Tab keys are taken from Windows, and with Win bound a lone Win tap is that key.
//! Every other key goes to the loop as KEYC_NONE, for the key trace: some key went down then.
//!
//! Linux: the keyboards' evdev devices (/dev/input/event*), which needs the user in the input
//! group and works the same under X11 and Wayland; without access no modifier is ever held and
//! the global table sees nothing. Reading doesn't take the key from the desktop.
//!
//! macOS (osdep-darwin-keys.c) is not ported: no build compiles it until ATT-24.

use crate::keys::{KEYC_BTAB, KEYC_CTRL, KEYC_META, KEYC_SHIFT, KEYC_SUPER, KEYC_WIN, KeyCode};
#[cfg(windows)]
use crate::keys::KEYC_NONE;
use crate::reactor::Input;
use std::sync::Mutex;
use std::sync::mpsc::Sender;

static TO_LOOP: Mutex<Option<Sender<Input>>> = Mutex::new(None);

/// Sends a global key to the loop; false if none is listening or it's gone. Never blocks (a
/// hook that does holds up the keyboard of the whole desktop).
fn send(key: u64, foreground: Option<u32>, at: u64) -> bool {
    let tx = TO_LOOP.lock().unwrap_or_else(|e| e.into_inner()).clone();
    match tx {
        Some(tx) => tx.send(Input::GlobalKey { key: KeyCode(key), foreground, at }).is_ok(),
        None => false,
    }
}

/// Where global keys go; the hook itself starts with the global table's first key
/// ([`global_key_add`]).
pub fn set_loop(to_loop: Sender<Input>) {
    *TO_LOOP.lock().unwrap_or_else(|e| e.into_inner()) = Some(to_loop);
}

/// Are all the modifiers (Ctrl, Meta, Shift) in `modifiers` still physically held? Terminals
/// report presses, not releases, so this asks the desktop (desktop_modifiers_held).
pub fn modifiers_held(modifiers: u64) -> bool {
    os::modifiers_held(modifiers)
}

/// The global table gets `key`: the hook starts, once, and on Windows a bound Alt+Tab or Win tap
/// is taken from then on (desktop_global_key_add).
pub fn global_key_add(key: u64) {
    os::global_key_add(key);
}

/// The global table loses `key`: Alt+Tab or the Win tap stops being taken at once
/// (desktop_global_key_remove).
pub fn global_key_remove(key: u64) {
    os::global_key_remove(key);
}

/// A taken Tab keeps its release, even when focus or modifiers change (alt-tab.h): 0 pass it
/// on, 1 take it silently, 2 take it as the global key. `enabled`: bit 1 M-Tab, bit 2 M-BTab.
pub fn alt_tab_take(taken: &mut bool, down: bool, alt: bool, ctrl: bool, win: bool, shifted: bool, enabled: u32) -> u8 {
    if !down {
        let release = *taken;
        *taken = false;
        return release as u8;
    }
    if *taken {
        return 1;
    }
    if alt && !ctrl && !win && enabled & (if shifted { 2 } else { 1 }) != 0 {
        *taken = true;
        return 2;
    }
    0
}

/// What a Win tap is, and the modifiers fed in; the kinds are bits (win-tap.h).
pub const WIN_TAP_PLAIN: u32 = 0x1;
pub const WIN_TAP_CTRL: u32 = 0x2;
pub const WIN_TAP_OTHER: u32 = 0x4;
const VK_LWIN: u32 = 0x5b;
const VK_RWIN: u32 = 0x5c;

/// The Win key pressed and released on its own is the global key Win (TMUX-248, ATT-32): at's
/// summon. With Ctrl held at any point while Win is down, and no other key, it is C-Win
/// (TMUX-261). Fed every key the hook sees but the tap's own; for the release that ends a tap,
/// [`WIN_TAP_PLAIN`] or [`WIN_TAP_CTRL`], else 0.
#[derive(Default, Debug)]
pub struct WinTap {
    held: u32,
    armed: bool,
    ctrl: bool,
}

impl WinTap {
    /// `was_down`: the key was already held (a held key's repeat). `modifiers`:
    /// [`WIN_TAP_CTRL`] if Ctrl is down, [`WIN_TAP_OTHER`] if Alt or Shift is.
    pub fn feed(&mut self, vk: u32, down: bool, was_down: bool, modifiers: u32) -> u32 {
        if vk != VK_LWIN && vk != VK_RWIN {
            if down && self.held != 0 && matches!(vk, 0x11 | 0xa2 | 0xa3) {
                self.ctrl = true; // Ctrl after Win: still a tap.
            } else if down {
                self.armed = false;
            }
            return 0;
        }
        if down {
            if vk == self.held && was_down {
                return 0;
            }
            if self.held != 0 && self.held != vk {
                // The other Win key while one is held: a chord.
                self.armed = false;
                return 0;
            }
            // A fresh press, or one after a release the hook never saw.
            self.held = vk;
            self.armed = modifiers & WIN_TAP_OTHER == 0;
            self.ctrl = modifiers & WIN_TAP_CTRL != 0;
            return 0;
        }
        let tap = if self.armed && vk == self.held {
            if self.ctrl { WIN_TAP_CTRL } else { WIN_TAP_PLAIN }
        } else {
            0
        };
        *self = WinTap::default();
        tap
    }
}

/// A Super key pressed and released on its own, with no Ctrl, Alt or Shift held when it went
/// down (osdep-linux-keys.c's desktop_super_tap): the Linux Win tap.
#[derive(Default, Debug)]
pub struct SuperTap {
    held: u16,
    armed: bool,
}

pub const KEY_LEFTMETA: u16 = 125;
pub const KEY_RIGHTMETA: u16 = 126;

impl SuperTap {
    /// `value`: 1 down, 0 up, 2 repeat. `others_held`: Ctrl, Alt or Shift held now.
    pub fn feed(&mut self, code: u16, value: i32, others_held: bool) -> bool {
        if value == 2 {
            return false;
        }
        if code != KEY_LEFTMETA && code != KEY_RIGHTMETA {
            if value == 1 {
                self.armed = false;
            }
            return false;
        }
        if value == 1 {
            if self.held != 0 && self.held != code {
                self.armed = false;
                return false;
            }
            self.held = code;
            self.armed = !others_held;
            return false;
        }
        let tap = self.armed && code == self.held;
        self.armed = false;
        self.held = 0;
        tap
    }
}

#[cfg(windows)]
mod os {
    use super::*;
    use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
    use windows_sys::Win32::Foundation::{LPARAM, LRESULT, WPARAM};
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
        GetAsyncKeyState, INPUT, INPUT_KEYBOARD, KEYEVENTF_EXTENDEDKEY, KEYEVENTF_KEYUP,
        MAPVK_VK_TO_CHAR, MapVirtualKeyW, SendInput, VK_CAPITAL, VK_CONTROL, VK_LCONTROL, VK_LMENU,
        VK_LSHIFT, VK_LWIN, VK_MENU, VK_NUMLOCK, VK_RCONTROL, VK_RMENU, VK_RSHIFT, VK_RWIN,
        VK_SCROLL, VK_SHIFT, VK_TAB,
    };
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        CallNextHookEx, GetForegroundWindow, GetMessageW, GetWindowThreadProcessId, HC_ACTION,
        KBDLLHOOKSTRUCT, LLKHF_ALTDOWN, MSG, SetWindowsHookExW, WH_KEYBOARD_LL, WM_KEYDOWN,
        WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP,
    };

    /// The tap's own keys are marked with this ("ATWT"), so the hook skips them.
    const TAP_TAG: usize = 0x41545754;
    /// Unassigned: keeps Start shut, read by none.
    const TAP_MASK: u16 = 0xe8;

    static STARTED: AtomicBool = AtomicBool::new(false);
    /// Held key, to skip auto-repeat.
    static DOWN: AtomicU32 = AtomicU32::new(0);
    /// Bit 1 M-Tab bound, bit 2 M-BTab.
    static ALT_TAB: AtomicU32 = AtomicU32::new(0);
    static ALT_TAB_DOWN: AtomicBool = AtomicBool::new(false);
    /// WIN_TAP_PLAIN: Win bound, WIN_TAP_CTRL: C-Win.
    static WIN_TAP: AtomicU32 = AtomicU32::new(0);
    static GATE: Mutex<WinTap> = Mutex::new(WinTap { held: 0, armed: false, ctrl: false });
    static _UNUSED: AtomicI32 = AtomicI32::new(0);

    fn held(vk: u16) -> bool {
        // SAFETY: reads the key's physical state.
        unsafe { GetAsyncKeyState(vk as i32) as u16 & 0x8000 != 0 }
    }

    pub fn modifiers_held(modifiers: u64) -> bool {
        if modifiers & KEYC_CTRL != 0 && !held(VK_CONTROL) {
            return false;
        }
        if modifiers & KEYC_META != 0 && !held(VK_MENU) {
            return false;
        }
        if modifiers & KEYC_SHIFT != 0 && !held(VK_SHIFT) {
            return false;
        }
        true
    }

    /// The key a virtual key types, unshifted, with the modifiers held.
    fn global_key(vk: u32) -> u64 {
        // SAFETY: a pure lookup.
        let ch = unsafe { MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) } & 0x7fffffff;
        if ch <= b' ' as u32 || ch > b'~' as u32 {
            return KEYC_NONE;
        }
        let mut key = (ch as u8).to_ascii_lowercase() as u64 | KEYC_SUPER;
        if held(VK_CONTROL) {
            key |= KEYC_CTRL;
        }
        if held(VK_MENU) {
            key |= KEYC_META;
        }
        if held(VK_SHIFT) {
            key |= KEYC_SHIFT;
        }
        key
    }

    /// Does this virtual key only change what other keys mean, typing nothing?
    fn is_modifier(vk: u16) -> bool {
        matches!(
            vk,
            VK_SHIFT | VK_LSHIFT | VK_RSHIFT | VK_CONTROL | VK_LCONTROL | VK_RCONTROL | VK_MENU
                | VK_LMENU | VK_RMENU | VK_LWIN | VK_RWIN | VK_CAPITAL | VK_NUMLOCK | VK_SCROLL
        )
    }

    /// The hook only asks for the foreground window's process (one that takes long is skipped
    /// by Windows); key_bindings_global works out whether it is the client's terminal.
    fn send_key(key: u64) -> bool {
        let mut fg = 0u32;
        // SAFETY: plain queries.
        unsafe {
            let w = GetForegroundWindow();
            if !w.is_null() {
                GetWindowThreadProcessId(w, &mut fg);
            }
        }
        send(key, (fg != 0).then_some(fg), crate::timer_ms())
    }

    fn tap_key(vk: u16, scan: u16, flags: u32) -> INPUT {
        // SAFETY: zeroed is a valid INPUT; the keyboard member is set.
        let mut i: INPUT = unsafe { std::mem::zeroed() };
        i.r#type = INPUT_KEYBOARD;
        i.Anonymous.ki.wVk = vk;
        i.Anonymous.ki.wScan = scan;
        i.Anonymous.ki.dwFlags = flags;
        i.Anonymous.ki.dwExtraInfo = TAP_TAG;
        i
    }

    /// The tap's release is held back and sent again behind a press and release of 0xE8, which
    /// nothing reads, so Windows, seeing a key between Win's press and release, keeps Start shut.
    /// Only a bound tap is taken: whether the release was.
    fn win_tap(k: &KBDLLHOOKSTRUCT, down: bool) -> bool {
        let mut modifiers = 0;
        if held(VK_CONTROL) {
            modifiers |= WIN_TAP_CTRL;
        }
        if held(VK_MENU) || held(VK_SHIFT) {
            modifiers |= WIN_TAP_OTHER;
        }
        let tap = GATE.lock().unwrap_or_else(|e| e.into_inner()).feed(k.vkCode, down, held(k.vkCode as u16), modifiers);
        if tap & WIN_TAP.load(Ordering::SeqCst) == 0 {
            return false;
        }
        send_key(if tap == WIN_TAP_CTRL { KEYC_WIN | KEYC_CTRL } else { KEYC_WIN });
        let inputs = [
            tap_key(TAP_MASK, 0, 0),
            tap_key(TAP_MASK, 0, KEYEVENTF_KEYUP),
            tap_key(k.vkCode as u16, k.scanCode as u16, KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY),
        ];
        // SAFETY: three keyboard inputs.
        // Refused: the release goes on, and Start opens too.
        unsafe { SendInput(3, inputs.as_ptr(), std::mem::size_of::<INPUT>() as i32) == 3 }
    }

    unsafe extern "system" fn hook(code: i32, wp: WPARAM, lp: LPARAM) -> LRESULT {
        // SAFETY: Windows passes the hook's structure in lp for HC_ACTION.
        unsafe {
            if code != HC_ACTION as i32 {
                return CallNextHookEx(std::ptr::null_mut(), code, wp, lp);
            }
            let k = &*(lp as *const KBDLLHOOKSTRUCT);
            let msg = wp as u32;
            let down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            if WIN_TAP.load(Ordering::SeqCst) != 0 && k.dwExtraInfo != TAP_TAG && win_tap(k, down) {
                return 1;
            }
            if k.vkCode == VK_TAB as u32 {
                let shifted = held(VK_SHIFT);
                let mut taken = ALT_TAB_DOWN.load(Ordering::SeqCst);
                let take = alt_tab_take(
                    &mut taken,
                    down,
                    k.flags & LLKHF_ALTDOWN != 0,
                    held(VK_CONTROL),
                    held(VK_LWIN) || held(VK_RWIN),
                    shifted,
                    ALT_TAB.load(Ordering::SeqCst),
                );
                ALT_TAB_DOWN.store(taken, Ordering::SeqCst);
                if take == 1 {
                    return 1;
                }
                if take == 2 {
                    let key = (if shifted { KEYC_BTAB } else { '\t' as u64 }) | KEYC_META;
                    if send_key(key) {
                        return 1;
                    }
                    ALT_TAB_DOWN.store(false, Ordering::SeqCst);
                }
            }
            if msg == WM_KEYUP || msg == WM_SYSKEYUP {
                if k.vkCode == DOWN.load(Ordering::SeqCst) {
                    DOWN.store(0, Ordering::SeqCst);
                }
            } else if held(VK_LWIN) || held(VK_RWIN) {
                if k.vkCode != DOWN.load(Ordering::SeqCst) {
                    let key = global_key(k.vkCode);
                    if key != KEYC_NONE {
                        DOWN.store(k.vkCode, Ordering::SeqCst);
                        send_key(key);
                    }
                }
            } else if !is_modifier(k.vkCode as u16) {
                // Only the key trace hears it.
                send_key(KEYC_NONE);
            }
            CallNextHookEx(std::ptr::null_mut(), code, wp, lp)
        }
    }

    fn start() {
        if STARTED.swap(true, Ordering::SeqCst) {
            return;
        }
        let _ = std::thread::Builder::new()
            .name("ordos-global-keys".into())
            .stack_size(128 * 1024)
            .spawn(|| {
                // SAFETY: installs the hook on this thread, then pumps its messages.
                unsafe {
                    use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
                    if SetWindowsHookExW(WH_KEYBOARD_LL, Some(hook), GetModuleHandleW(std::ptr::null()), 0).is_null() {
                        return;
                    }
                    let mut msg: MSG = std::mem::zeroed();
                    while GetMessageW(&mut msg, std::ptr::null_mut(), 0, 0) > 0 {}
                }
            });
    }

    pub fn global_key_add(key: u64) {
        if key == '\t' as u64 | KEYC_META {
            ALT_TAB.fetch_or(1, Ordering::SeqCst);
        } else if key == KEYC_BTAB | KEYC_META {
            ALT_TAB.fetch_or(2, Ordering::SeqCst);
        } else if key == KEYC_WIN {
            WIN_TAP.fetch_or(WIN_TAP_PLAIN, Ordering::SeqCst);
        } else if key == KEYC_WIN | KEYC_CTRL {
            WIN_TAP.fetch_or(WIN_TAP_CTRL, Ordering::SeqCst);
        }
        start();
    }

    pub fn global_key_remove(key: u64) {
        if key == '\t' as u64 | KEYC_META {
            ALT_TAB.fetch_and(!1, Ordering::SeqCst);
        } else if key == KEYC_BTAB | KEYC_META {
            ALT_TAB.fetch_and(!2, Ordering::SeqCst);
        } else if key == KEYC_WIN {
            WIN_TAP.fetch_and(!WIN_TAP_PLAIN, Ordering::SeqCst);
        } else if key == KEYC_WIN | KEYC_CTRL {
            WIN_TAP.fetch_and(!WIN_TAP_CTRL, Ordering::SeqCst);
        }
    }
}

#[cfg(target_os = "linux")]
mod os {
    use super::*;
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::{Condvar, OnceLock};

    const KEYBOARDS_MAX: usize = 32;
    const KEY_MAX: usize = 0x2ff;
    const WORDS: usize = KEY_MAX / 64 + 1;
    const EV_KEY: u16 = 1;
    const KEY_TAB: u16 = 15;
    const KEY_A: u16 = 30;
    const KEY_LEFTCTRL: u16 = 29;
    const KEY_RIGHTCTRL: u16 = 97;
    const KEY_LEFTALT: u16 = 56;
    const KEY_RIGHTALT: u16 = 100;
    const KEY_LEFTSHIFT: u16 = 42;
    const KEY_RIGHTSHIFT: u16 = 54;
    const MODIFIER_CODES: [u16; 8] = [
        KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTSHIFT, KEY_RIGHTSHIFT, KEY_LEFTMETA, KEY_RIGHTMETA,
    ];
    /// The character each key types on a US layout.
    const KEY_CHARS: [(u16, u8); 47] = [
        (30, b'a'), (48, b'b'), (46, b'c'), (32, b'd'), (18, b'e'), (33, b'f'), (34, b'g'), (35, b'h'),
        (23, b'i'), (36, b'j'), (37, b'k'), (38, b'l'), (50, b'm'), (49, b'n'), (24, b'o'), (25, b'p'),
        (16, b'q'), (19, b'r'), (31, b's'), (20, b't'), (22, b'u'), (47, b'v'), (17, b'w'), (45, b'x'),
        (21, b'y'), (44, b'z'), (11, b'0'), (2, b'1'), (3, b'2'), (4, b'3'), (5, b'4'), (6, b'5'),
        (7, b'6'), (8, b'7'), (9, b'8'), (10, b'9'), (41, b'`'), (12, b'-'), (13, b'='), (26, b'['),
        (27, b']'), (43, b'\\'), (39, b';'), (40, b'\''), (51, b','), (52, b'.'), (53, b'/'),
    ];

    struct Keyboard {
        path: String,
        fd: OwnedFd,
    }

    struct State {
        keyboards: Vec<Keyboard>,
        /// The modifiers held, as the global table's keyboards reported them in order.
        held: [u64; WORDS],
        tap: SuperTap,
    }

    static STATE: Mutex<State> = Mutex::new(State { keyboards: Vec::new(), held: [0; WORDS], tap: SuperTap { held: 0, armed: false } });
    static GLOBAL: AtomicBool = AtomicBool::new(false);
    static STARTED: OnceLock<(RawFd, RawFd)> = OnceLock::new();
    static READY: (Mutex<bool>, Condvar) = (Mutex::new(false), Condvar::new());

    fn bit(bits: &[u64], n: u16) -> bool {
        bits[n as usize / 64] & (1 << (n % 64)) != 0
    }

    /// Is this device a keyboard: does it have Ctrl and letters? Asked of sysfs, not the device
    /// (closing an evdev device waits tens of milliseconds); the last hex word holds keys 0-63.
    fn is_keyboard(name: &str) -> bool {
        let Ok(line) = std::fs::read_to_string(format!("/sys/class/input/{name}/device/capabilities/key")) else {
            return false;
        };
        let line = line.lines().next().unwrap_or("");
        let last = line.rsplit(' ').next().unwrap_or(line);
        let bits = u64::from_str_radix(last, 16).unwrap_or(0);
        bit(&[bits], KEY_LEFTCTRL) && bit(&[bits], KEY_A)
    }

    /// Opens /dev/input/<name> if it is a keyboard not already open. A new device may not be
    /// readable until udev sets its group, so this is tried again when its attributes change.
    fn open(state: &mut State, name: &str) {
        if !name.starts_with("event") {
            return;
        }
        let path = format!("/dev/input/{name}");
        if state.keyboards.iter().any(|k| k.path == path) || state.keyboards.len() == KEYBOARDS_MAX || !is_keyboard(name) {
            return;
        }
        let Ok(c) = std::ffi::CString::new(path.clone()) else { return };
        // SAFETY: opens the device read-only.
        let fd = unsafe { libc::open(c.as_ptr(), libc::O_RDONLY | libc::O_NONBLOCK | libc::O_CLOEXEC) };
        if fd < 0 {
            return;
        }
        crate::debug(&format!("desktop_keyboard_open: keyboard {path}"));
        // SAFETY: ours from here.
        state.keyboards.push(Keyboard { path, fd: unsafe { OwnedFd::from_raw_fd(fd) } });
    }

    /// EVIOCGKEY(len): the keys held on one keyboard.
    fn keys_of(fd: RawFd, out: &mut [u64; WORDS]) -> std::io::Result<()> {
        let len = std::mem::size_of_val(out);
        let req = (2u64 << 30) | ((len as u64) << 16) | ((b'E' as u64) << 8) | 0x18;
        // SAFETY: the buffer is len bytes.
        if unsafe { libc::ioctl(fd, req as _, out.as_mut_ptr()) } < 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(())
    }

    /// The keys held on every keyboard together.
    fn keys_held(state: &State) -> [u64; WORDS] {
        let mut bits = [0u64; WORDS];
        for k in &state.keyboards {
            let mut one = [0u64; WORDS];
            if keys_of(k.fd.as_raw_fd(), &mut one).is_ok() {
                for (b, o) in bits.iter_mut().zip(one) {
                    *b |= o;
                }
            }
        }
        bits
    }

    /// The tmux modifiers among held keys.
    fn modifiers(bits: &[u64]) -> u64 {
        let mut m = 0;
        if bit(bits, KEY_LEFTCTRL) || bit(bits, KEY_RIGHTCTRL) {
            m |= KEYC_CTRL;
        }
        if bit(bits, KEY_LEFTALT) || bit(bits, KEY_RIGHTALT) {
            m |= KEYC_META;
        }
        if bit(bits, KEY_LEFTSHIFT) || bit(bits, KEY_RIGHTSHIFT) {
            m |= KEYC_SHIFT;
        }
        if bit(bits, KEY_LEFTMETA) || bit(bits, KEY_RIGHTMETA) {
            m |= KEYC_SUPER;
        }
        m
    }

    /// Opens the keyboards once and has the kernel say when devices come and go; a thread
    /// reads them (and the changes) from then on.
    fn start() {
        STARTED.get_or_init(|| {
            let mut wake = [0i32; 2];
            // SAFETY: a pipe to wake the thread; an inotify watch on /dev/input.
            let (inotify, wake_r, wake_w) = unsafe {
                libc::pipe2(wake.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK);
                let fd = libc::inotify_init1(libc::IN_NONBLOCK | libc::IN_CLOEXEC);
                if fd >= 0 && libc::inotify_add_watch(fd, c"/dev/input".as_ptr(), libc::IN_CREATE | libc::IN_ATTRIB | libc::IN_DELETE) < 0 {
                    crate::debug(&format!("desktop_keyboards_start: no inotify: {}", std::io::Error::last_os_error()));
                }
                (fd, wake[0], wake[1])
            };
            {
                let mut state = STATE.lock().unwrap_or_else(|e| e.into_inner());
                if let Ok(dir) = std::fs::read_dir("/dev/input") {
                    for e in dir.flatten() {
                        open(&mut state, &e.file_name().to_string_lossy());
                    }
                }
            }
            let _ = std::thread::Builder::new()
                .name("ordos-keyboards".into())
                .stack_size(128 * 1024)
                .spawn(move || thread(inotify, wake_r));
            (inotify, wake_w)
        });
    }

    fn wake() {
        if let Some((_, w)) = STARTED.get() {
            let b = 1u8;
            // SAFETY: one byte to our wake pipe.
            unsafe { libc::write(*w, &b as *const u8 as *const libc::c_void, 1) };
        }
    }

    fn thread(inotify: RawFd, wake_r: RawFd) {
        {
            let (lock, cv) = &READY;
            *lock.lock().unwrap_or_else(|e| e.into_inner()) = true;
            cv.notify_all();
        }
        loop {
            let mut fds = vec![
                libc::pollfd { fd: inotify, events: libc::POLLIN, revents: 0 },
                libc::pollfd { fd: wake_r, events: libc::POLLIN, revents: 0 },
            ];
            if GLOBAL.load(Ordering::SeqCst) {
                let state = STATE.lock().unwrap_or_else(|e| e.into_inner());
                for k in &state.keyboards {
                    fds.push(libc::pollfd { fd: k.fd.as_raw_fd(), events: libc::POLLIN, revents: 0 });
                }
            }
            // SAFETY: waits on the descriptors listed.
            let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, -1) };
            if n < 0 {
                continue;
            }
            if fds[1].revents != 0 {
                let mut b = [0u8; 64];
                // SAFETY: drains the wake pipe.
                unsafe { libc::read(wake_r, b.as_mut_ptr() as *mut libc::c_void, b.len()) };
            }
            if fds[0].revents != 0 {
                inotify_read(inotify);
            }
            for p in &fds[2..] {
                if p.revents != 0 {
                    keyboard_read(p.fd);
                }
            }
        }
    }

    /// Devices have come or gone in /dev/input.
    fn inotify_read(fd: RawFd) {
        let mut buf = [0u8; 4096];
        loop {
            // SAFETY: reads events into buf.
            let n = unsafe { libc::read(fd, buf.as_mut_ptr() as *mut libc::c_void, buf.len()) };
            if n <= 0 {
                return;
            }
            let mut off = 0usize;
            let header = std::mem::size_of::<libc::inotify_event>();
            while off + header <= n as usize {
                // SAFETY: an inotify_event header at off, unaligned read.
                let ie: libc::inotify_event = unsafe { std::ptr::read_unaligned(buf.as_ptr().add(off) as *const libc::inotify_event) };
                let name_bytes = &buf[off + header..off + header + ie.len as usize];
                let end = name_bytes.iter().position(|b| *b == 0).unwrap_or(name_bytes.len());
                let name = String::from_utf8_lossy(&name_bytes[..end]).into_owned();
                off += header + ie.len as usize;
                if ie.len == 0 {
                    continue;
                }
                let mut state = STATE.lock().unwrap_or_else(|e| e.into_inner());
                if ie.mask & libc::IN_DELETE != 0 {
                    let path = format!("/dev/input/{name}");
                    state.keyboards.retain(|k| k.path != path);
                } else {
                    open(&mut state, &name);
                }
            }
        }
    }

    /// A key pressed with Super held goes to the global table, a Super tap as Win (ATT-32),
    /// Alt+Tab and Alt+Shift+Tab as M-Tab and M-BTab. Repeats are skipped.
    fn keyboard_read(fd: RawFd) {
        let mut ev = [libc::input_event { time: libc::timeval { tv_sec: 0, tv_usec: 0 }, type_: 0, code: 0, value: 0 }; 64];
        // SAFETY: reads whole events into ev.
        let n = unsafe { libc::read(fd, ev.as_mut_ptr() as *mut libc::c_void, std::mem::size_of_val(&ev)) };
        let mut state = STATE.lock().unwrap_or_else(|e| e.into_inner());
        if n <= 0 {
            if n < 0 && std::io::Error::last_os_error().raw_os_error() == Some(libc::ENODEV) {
                state.keyboards.retain(|k| k.fd.as_raw_fd() != fd);
            }
            return;
        }
        let count = n as usize / std::mem::size_of::<libc::input_event>();
        for e in &ev[..count] {
            if e.type_ != EV_KEY || e.code as usize > KEY_MAX {
                continue;
            }
            let code = e.code;
            let others = modifiers(&state.held) & (KEYC_CTRL | KEYC_META | KEYC_SHIFT) != 0;
            if state.tap.feed(code, e.value, others) {
                send(KEYC_WIN, None, 0);
            }
            if MODIFIER_CODES.contains(&code) {
                let (w, b) = (code as usize / 64, code % 64);
                if e.value == 0 {
                    state.held[w] &= !(1 << b);
                } else {
                    state.held[w] |= 1 << b;
                }
                continue;
            }
            if e.value != 1 {
                continue;
            }
            let m = modifiers(&state.held);
            if code == KEY_TAB {
                if m & (KEYC_CTRL | KEYC_META | KEYC_SUPER) != KEYC_META {
                    continue;
                }
                let key = if m & KEYC_SHIFT != 0 { KEYC_BTAB } else { '\t' as u64 };
                send(key | KEYC_META, None, 0);
                continue;
            }
            let Some(&(_, ch)) = KEY_CHARS.iter().find(|(c, _)| *c == code) else { continue };
            if m & KEYC_SUPER == 0 {
                continue;
            }
            send(ch as u64 | m, None, 0);
        }
    }

    pub fn modifiers_held(want: u64) -> bool {
        start();
        let want = want & (KEYC_CTRL | KEYC_META | KEYC_SHIFT);
        let state = STATE.lock().unwrap_or_else(|e| e.into_inner());
        modifiers(&keys_held(&state)) & want == want
    }

    pub fn global_key_add(_key: u64) {
        start();
        if GLOBAL.swap(true, Ordering::SeqCst) {
            return;
        }
        let mut state = STATE.lock().unwrap_or_else(|e| e.into_inner());
        state.held = keys_held(&state);
        drop(state);
        wake();
    }

    /// Every key is seen, so a key leaving the global table changes nothing.
    pub fn global_key_remove(_key: u64) {}
}

#[cfg(all(unix, not(target_os = "linux")))]
mod os {
    pub fn modifiers_held(_modifiers: u64) -> bool {
        true
    }
    pub fn global_key_add(_key: u64) {}
    pub fn global_key_remove(_key: u64) {}
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn alt_tab_keeps_its_release() {
        let mut taken = false;
        assert_eq!(alt_tab_take(&mut taken, true, true, false, false, false, 1), 2);
        assert_eq!(alt_tab_take(&mut taken, true, false, true, false, false, 0), 1, "repeat stays taken");
        assert_eq!(alt_tab_take(&mut taken, false, false, false, false, false, 0), 1, "its release is taken");
        assert_eq!(alt_tab_take(&mut taken, false, false, false, false, false, 1), 0);
        assert_eq!(alt_tab_take(&mut taken, true, true, false, false, true, 1), 0, "M-BTab not bound");
        assert_eq!(alt_tab_take(&mut taken, true, true, false, false, true, 2), 2);
        let mut t = false;
        assert_eq!(alt_tab_take(&mut t, true, true, true, false, false, 3), 0, "Ctrl+Alt+Tab passes");
        assert_eq!(alt_tab_take(&mut t, true, true, false, true, false, 3), 0, "Win+Alt+Tab passes");
    }

    #[test]
    fn a_lone_win_tap_and_its_ctrl_form() {
        let mut g = WinTap::default();
        assert_eq!(g.feed(0x5b, true, false, 0), 0);
        assert_eq!(g.feed(0x5b, true, true, 0), 0, "repeat");
        assert_eq!(g.feed(0x5b, false, false, 0), WIN_TAP_PLAIN);
        // Ctrl after Win: still a tap, the Ctrl kind.
        g.feed(0x5b, true, false, 0);
        g.feed(0xa2, true, false, WIN_TAP_CTRL);
        assert_eq!(g.feed(0x5b, false, false, WIN_TAP_CTRL), WIN_TAP_CTRL);
        // Another key while Win is held: a chord, no tap.
        g.feed(0x5b, true, false, 0);
        g.feed(0x41, true, false, 0);
        assert_eq!(g.feed(0x5b, false, false, 0), 0);
        // Shift or Alt held at the press: no tap.
        g.feed(0x5c, true, false, WIN_TAP_OTHER);
        assert_eq!(g.feed(0x5c, false, false, 0), 0);
        // Both Win keys: a chord.
        g.feed(0x5b, true, false, 0);
        g.feed(0x5c, true, false, 0);
        assert_eq!(g.feed(0x5b, false, false, 0), 0);
    }

    #[test]
    fn a_super_tap() {
        let mut t = SuperTap::default();
        assert!(!t.feed(KEY_LEFTMETA, 1, false));
        assert!(!t.feed(KEY_LEFTMETA, 2, false));
        assert!(t.feed(KEY_LEFTMETA, 0, false));
        t.feed(KEY_LEFTMETA, 1, false);
        t.feed(30, 1, false);
        assert!(!t.feed(KEY_LEFTMETA, 0, false), "a key since: no tap");
        t.feed(KEY_RIGHTMETA, 1, true);
        assert!(!t.feed(KEY_RIGHTMETA, 0, false), "a modifier held: no tap");
        t.feed(KEY_LEFTMETA, 1, false);
        t.feed(KEY_RIGHTMETA, 1, false);
        assert!(!t.feed(KEY_LEFTMETA, 0, false), "both: a chord");
    }

    #[test]
    fn global_keys_reach_the_loop() {
        let mut r = crate::reactor::Reactor::new();
        set_loop(r.sender());
        assert!(send(KEYC_WIN, Some(4), 9));
        match r.next() {
            Input::GlobalKey { key, foreground, at } => {
                assert_eq!(key, KeyCode(KEYC_WIN));
                assert_eq!(foreground, Some(4));
                assert_eq!(at, 9);
            }
            _ => panic!("not a global key"),
        }
    }
}
