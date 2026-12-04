//! The requests piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists them
//! and those that speak the world's language (which the CMake build has no language for),
//! compiled with the core's configuration (ordos-build) against the public headers of
//! the pieces it depends on and the language's.
//!
//! glue.c and the language's at-glue.c include tmux.h until the names phase regenerates
//! the glue for the public command interface: they alone are compiled with sessions'
//! private folder, ORDOS_EXCEPTION_REQUESTS_GLUE (interfaces.md 5.1a rule 4, named in
//! sessions' build.rs too), into the same library as the rest.

use std::env;

fn main() {
    let root = ordos_build::root();
    let here = root.join("requests");
    ordos_build::watch(&here);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    let language = ordos_build::include_language(&mut b);
    b.include(here.join("include"));
    b.include(&here);

    // ORDOS_EXCEPTION_REQUESTS_GLUE: glue.c and at-glue.c with sessions' private folder,
    // their objects archived with the rest (one library: the glue and the requests call
    // each other).
    let mut glue = b.clone();
    glue.include(env::var("DEP_ORDOS_SESSIONS_PRIVATE_INCLUDE").expect("sessions' private folder"));
    ordos_build::add_files(&mut glue, &root, &["requests/glue.c"]);
    glue.file(language.join("at-glue.c"));
    let glue = glue.compile_intermediates();
    b.objects(glue);

    let mut files = ordos_build::piece_files(&root, "requests");
    files.extend(
        ["requests/server-tool.c", "requests/fields.c"]
            .iter()
            .map(|f| f.to_string()),
    );
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_requests");

    ordos_build::publish_include(&[here.join("include")]);
    ordos_build::publish_commands(&here);
}
