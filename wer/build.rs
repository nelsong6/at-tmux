//! Builds ordos-wer.dll's C: the WER callbacks (platform/win32/tmux-wer.c), the stack
//! reading they share with the server's own handler (platform/win32/win32-crash.c), and
//! logline for the log's lines. Off Windows there is nothing to build.

use std::path::Path;

const CALLBACKS: [&str; 3] = [
    "OutOfProcessExceptionEventCallback",
    "OutOfProcessExceptionEventSignatureCallback",
    "OutOfProcessExceptionEventDebuggerLaunchCallback",
];

fn main() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    for f in [
        "platform/win32/tmux-wer.c",
        "platform/win32/win32-crash.c",
        "platform/win32/win32-crash.h",
        "dep/logline/c/logline.c",
    ] {
        println!("cargo:rerun-if-changed={}", root.join(f).display());
    }
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }
    let logline = root.join("dep").join("logline").join("c");
    cc::Build::new()
        .file(root.join("platform").join("win32").join("tmux-wer.c"))
        .file(root.join("platform").join("win32").join("win32-crash.c"))
        .file(logline.join("logline.c"))
        .include(root.join("platform").join("win32"))
        .include(&logline)
        .define("_CRT_SECURE_NO_WARNINGS", None)
        .warnings(false)
        .compile("ordos_wer_c");
    // The callbacks are exported by their own dllexport; nothing in Rust calls
    // them, so the linker is told to take their object in.
    for name in CALLBACKS {
        println!("cargo:rustc-cdylib-link-arg=/INCLUDE:{name}");
    }
    println!("cargo:rustc-link-lib=dbghelp");
}
