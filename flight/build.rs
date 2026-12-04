//! The flight piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists them
//! compiled with the core's configuration (ordos-build) against the public headers of
//! the pieces it depends on.

fn main() {
    let root = ordos_build::root();
    let here = root.join("flight");
    ordos_build::watch(&here);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    b.include(&here);

    let mut files = ordos_build::piece_files(&root, "flight");
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_flight");

    ordos_build::publish_include(&[]);
    ordos_build::publish_commands(&here);
}
