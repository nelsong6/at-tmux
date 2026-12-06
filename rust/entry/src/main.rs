//! The binary the regress scripts and the window tests run while the conversion is built
//! (`ordos-dev <role or command> ...`), standing in for ordos.exe.

fn main() {
    let args: Vec<std::ffi::OsString> = std::env::args_os().skip(1).collect();
    ordos_sessions::server::set_register(ordos_entry::register_all);
    ordos_sessions::server::client_hooks::set_lost_server(ordos_flight::lost_server);
    ordos_sessions::server::client_hooks::set_crashed(ordos_flight::crashed);
    std::process::exit(ordos_sessions::server::command(args));
}
