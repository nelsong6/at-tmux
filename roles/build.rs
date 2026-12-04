//! The roles piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists them
//! compiled with the core's configuration (ordos-build) against the public headers of
//! the pieces it depends on and the language's.
//!
//! (at-defaults.c, the built-in defaults, is the entry's from the defaults step on.)

fn main() {
    let root = ordos_build::root();
    let here = root.join("roles");
    ordos_build::watch(&here);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    let language = ordos_build::include_language(&mut b);
    b.include(here.join("include"));
    b.include(&here);

    let mut files = ordos_build::piece_files(&root, "roles");
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_roles");

    ordos_build::publish_include(&[here.join("include")]);
    ordos_build::publish_commands(&here);
    let _ = language;
}
