//! The binary the regress scripts and the window tests run while the conversion is built
//! (`ordos-dev <role or command> ...`), standing in for ordos.exe.

fn main() {
    let args: Vec<std::ffi::OsString> = std::env::args_os().skip(1).collect();
    std::process::exit(ordos_sessions::server::command(args));
}
