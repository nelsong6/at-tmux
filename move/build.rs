//! The move piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists them
//! and those that speak the world's language (which the CMake build has no language for),
//! compiled with the core's configuration (ordos-build) against the public headers of
//! the pieces it depends on and the language's.

fn main() {
    let root = ordos_build::root();
    let here = root.join("move");
    ordos_build::watch(&here);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    ordos_build::include_piece(&mut b, "roles");
    ordos_build::include_piece(&mut b, "requests");
    ordos_build::include_piece(&mut b, "window");
    let language = ordos_build::include_language(&mut b);
    b.include(&here);

    let mut files = ordos_build::piece_files(&root, "move");
    files.extend(["move/server-move.c"].iter().map(|f| f.to_string()));
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_move");

    ordos_build::publish_include(&[]);
    ordos_build::publish_commands(&here);
    let _ = language;
}
