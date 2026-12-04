//! ordos-wer.dll (ordos.md N4): a file Windows loads, so it sits beside
//! ordos.exe rather than inside it. Everything it does is C, in
//! `platform/win32/tmux-wer.c` and `platform/win32/win32-crash.c`, which `build.rs` compiles; the
//! three callbacks Windows' error reporting calls are exported from there
//! (`__declspec(dllexport)`), and `build.rs` has the linker take them in. This
//! crate holds no Rust of its own.
#![cfg_attr(not(windows), allow(unused))]
