//! The window piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists them
//! and those that speak the world's language (which the CMake build has no language for),
//! compiled with the core's configuration (ordos-build) against the public headers of
//! the pieces it depends on and the language's.
//!
//! The at-protocol library (dep/at-protocol, the in-band dialect the link speaks) is
//! compiled after the window's C, which calls it.

use ordos_build::cc;
use std::fs;
use std::path::Path;

fn main() {
    let root = ordos_build::root();
    let here = root.join("window");
    ordos_build::watch(&here);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    ordos_build::include_piece(&mut b, "roles");
    let language = ordos_build::include_language(&mut b);
    let at_protocol = root.join("dep").join("at-protocol");
    b.include(at_protocol.join("include"));
    b.include(here.join("include"));
    b.include(&here);

    let mut files = ordos_build::piece_files(&root, "window");
    files.extend(
        ["window/tty-cells.c", "window/server-window.c"]
            .iter()
            .map(|f| f.to_string()),
    );
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_window");

    let at_protocol_ref = pinned(&root.join("dep"), "at-protocol");
    println!("cargo:rerun-if-changed={}", at_protocol.display());
    cc::Build::new()
        .file(at_protocol.join("src").join("at_protocol.c"))
        .include(at_protocol.join("include"))
        .define(
            "AT_PROTOCOL_VERSION",
            format!("\"{at_protocol_ref}\"").as_str(),
        )
        .warnings(false)
        .compile("at_protocol");

    ordos_build::publish_include(&[here.join("include")]);
    ordos_build::publish_commands(&here);
    let _ = language;
}

/// The commit `dep/<name>/.ref` says the vendored copy is, which must be the one the
/// port pins: the port's REF is the one place the version is chosen.
fn pinned(dep: &Path, name: &str) -> String {
    let port = dep
        .join("vcpkg-overlay-ports")
        .join(name)
        .join("portfile.cmake");
    let port = fs::read_to_string(&port).unwrap_or_else(|_| panic!("{}", port.display()));
    let reference = port
        .lines()
        .find_map(|line| {
            line.strip_prefix("set(REF ")
                .and_then(|rest| rest.strip_suffix(')'))
        })
        .map(str::trim)
        .filter(|reference| !reference.is_empty())
        .unwrap_or_else(|| panic!("no set(REF <commit>) in dep/vcpkg-overlay-ports/{name}"));
    let vendored = fs::read_to_string(dep.join(name).join(".ref")).unwrap_or_default();
    assert!(
        vendored.trim() == reference,
        "dep/{name} is at {:?}, the port pins {reference}: run dep/vendor.sh {name}",
        vendored.trim()
    );
    reference.to_string()
}
