//! The sessions piece's C (ORD-23 step 5): the files CMakeLists.txt lists at the root
//! (tmux's core and the sessions files; every other piece's are in its folder), on Linux
//! with utf8proc's adapter, then utf8proc. `palette-descriptions.h` is generated the way
//! CMake does it, by building and running `tools/palette-descriptions.c` over `tmux.1`.
//!
//! It publishes the core's public headers (`include/`, `cargo:include=`) and its commands
//! (`cargo:commands=`). Its private folder (the root, tmux.h) is published as
//! `cargo:private_include=` for one file only: requests' glue.c, which includes tmux.h
//! until the names phase regenerates the glue for the public command interface. That
//! reach is named ORDOS_EXCEPTION_REQUESTS_GLUE here and in requests' build.rs
//! (interfaces.md 5.1a rule 4), so a grep finds both ends, and it ends with the names
//! phase.

use ordos_build::cc;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// utf8proc's adapter (`compat/utf8proc.c`, configure's `--enable-utf8proc`), which
/// Linux builds with utf8proc; Windows has its own widths.
const SESSIONS_LINUX: &[&str] = &["platform/compat/utf8proc.c"];

fn main() {
    let root = ordos_build::root();
    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    let utf8proc = root.join("dep").join("utf8proc");

    println!("cargo:rerun-if-changed={}", root.join("tmux.1").display());
    println!(
        "cargo:rerun-if-changed={}",
        root.join("tools").join("palette-descriptions.c").display()
    );
    println!("cargo:rerun-if-changed={}", utf8proc.display());
    ordos_build::watch(&root.join("include"));
    // The headers too, not only the .c files the lists name: a changed header left
    // objects built against the old one (a stale link failure on Linux).
    for header in ["tmux.h", "tmux-protocol.h"] {
        println!("cargo:rerun-if-changed={}", root.join(header).display());
    }

    palette_descriptions(&root, &out);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    b.include(&root)
        .include(root.join("include"))
        .include(&out)
        .include(&utf8proc);
    let mut files = ordos_build::cmake_files(&root, |file| !file.contains('/'));
    if !ordos_build::windows() {
        files.extend(SESSIONS_LINUX.iter().map(|f| f.to_string()));
    }
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_sessions");

    // After the core: the link reads each library once, in order.
    cc::Build::new()
        .file(utf8proc.join("utf8proc.c"))
        .include(&utf8proc)
        .define("UTF8PROC_STATIC", None)
        .warnings(false)
        .compile("utf8proc");

    ordos_build::publish_include(&[root.join("include")]);
    // ORDOS_EXCEPTION_REQUESTS_GLUE: for requests' glue.c only (see the top of this file).
    println!("cargo:private_include={}", root.display());
    ordos_build::publish_commands(&root);
}

/// display-palette's command descriptions from tmux.1, by the tool CMake runs.
fn palette_descriptions(root: &Path, out: &Path) {
    let compiler = cc::Build::new().get_compiler();
    let exe = out.join(if compiler.is_like_msvc() {
        "palette-descriptions.exe"
    } else {
        "palette-descriptions"
    });
    let mut build = compiler.to_command();
    build.arg(root.join("tools").join("palette-descriptions.c"));
    if compiler.is_like_msvc() {
        build
            .arg("/D_CRT_SECURE_NO_WARNINGS")
            .arg(format!("/Fo{}{}", out.display(), std::path::MAIN_SEPARATOR))
            .arg(format!("/Fe{}", exe.display()));
    } else {
        build.arg("-o").arg(&exe);
    }
    let status = build.status().expect("the C compiler");
    assert!(
        status.success(),
        "building tools/palette-descriptions.c failed"
    );
    let header = out.join("palette-descriptions.h");
    let status = Command::new(&exe)
        .arg(root.join("tmux.1"))
        .arg(&header)
        .status()
        .expect("palette-descriptions");
    assert!(status.success(), "palette-descriptions failed over tmux.1");
    assert!(fs::metadata(&header).is_ok(), "no {}", header.display());
}
