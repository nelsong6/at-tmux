//! The platform piece's C (ORD-23 step 5): its folder's files as CMakeLists.txt lists
//! them (on Linux its osdep files and the compat files configure picks there), then the
//! libraries below everything: libevent (core and this OS's backends, with the
//! configuration `dep/vendor.sh` generated) and logline (5.1a rule 1). It publishes its
//! headers, libevent's and logline's (`cargo:include=`) and on Linux configure's answers
//! (`cargo:config=`, `config/linux.h`), which every piece compiles with.

use ordos_build::cc;
use std::fs;
use std::path::{Path, PathBuf};

/// libevent's core (its CMakeLists.txt's SRC_CORE) on every OS.
const LIBEVENT_CORE: &[&str] = &[
    "buffer.c",
    "bufferevent.c",
    "bufferevent_filter.c",
    "bufferevent_pair.c",
    "bufferevent_ratelim.c",
    "bufferevent_sock.c",
    "event.c",
    "evmap.c",
    "evthread.c",
    "evutil.c",
    "evutil_rand.c",
    "evutil_time.c",
    "listener.c",
    "log.c",
    "signal.c",
    "strlcpy.c",
    "watch.c",
];

/// libevent's Windows backends: wepoll, IOCP, select, and Windows threads.
const LIBEVENT_WINDOWS: &[&str] = &[
    "epoll.c",
    "wepoll.c",
    "buffer_iocp.c",
    "bufferevent_async.c",
    "event_iocp.c",
    "win32select.c",
    "evthread_win32.c",
];

/// libevent's Linux backends, as its CMake picks them there, less signalfd
/// (`dep/vendor.sh`: tmux's signals are handlers).
const LIBEVENT_LINUX: &[&str] = &["epoll.c", "poll.c", "select.c"];

/// The platform's files Linux builds besides the common list's: its osdep files
/// (Makefile.am's `osdep-@PLATFORM@.c` and `osdep-linux-keys.c`), the compat files
/// configure puts in LIBOBJS there, and the built-in terminfo in place of ncurses.
/// (`compat/utf8proc.c`, utf8proc's adapter, is sessions', with utf8proc.)
const PLATFORM_LINUX: &[&str] = &[
    "platform/osdep-linux.c",
    "platform/osdep-linux-keys.c",
    "platform/compat/fdforkpty.c",
    "platform/compat/fgetln.c",
    "platform/compat/freezero.c",
    "platform/compat/getdtablecount.c",
    "platform/compat/getopt_long.c",
    "platform/compat/getpeereid.c",
    "platform/compat/getprogname.c",
    "platform/compat/htonll.c",
    "platform/compat/imsg-buffer.c",
    "platform/compat/imsg.c",
    "platform/compat/ntohll.c",
    "platform/compat/recallocarray.c",
    "platform/compat/setproctitle.c",
    "platform/compat/strtonum.c",
    "platform/compat/unvis.c",
    "platform/compat/vis.c",
    "platform/win32/win32-terminfo.c",
];

fn main() {
    let root = ordos_build::root();
    let here = root.join("platform");
    let dep = root.join("dep");
    let windows = ordos_build::windows();
    let config = root.join("config").join("linux.h");
    println!("cargo:rerun-if-changed={}", root.join("config").display());
    ordos_build::watch(&here);

    let libevent = dep.join("libevent");
    let event_config = if windows { "msvc" } else { "linux" };
    let logline = dep.join("logline").join("c");

    let mut published = vec![here.join("include"), here.clone(), here.join("compat")];
    if windows {
        published.push(here.join("win32"));
    }
    published.extend([
        libevent.join("include"),
        libevent.join(event_config),
        logline.clone(),
    ]);

    // The platform's own files first: the link reads each library once, in order, so
    // what the platform calls (libevent, logline) comes after it.
    let mut b = ordos_build::build(Some(&config));
    for folder in &published {
        b.include(folder);
    }
    let mut files = ordos_build::piece_files(&root, "platform");
    if !windows {
        files.extend(PLATFORM_LINUX.iter().map(|f| f.to_string()));
    }
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_platform");

    libraries(
        &dep,
        event_config,
        if windows {
            LIBEVENT_WINDOWS
        } else {
            LIBEVENT_LINUX
        },
    );

    ordos_build::publish_include(&published);
    if !windows {
        println!("cargo:config={}", config.display());
    }
    if windows {
        // CMakeLists.txt's Windows libraries, and libevent's own: iphlpapi for its
        // interface lookups, bcrypt for its random seed.
        for lib in [
            "ws2_32", "advapi32", "kernel32", "user32", "shell32", "ole32", "ntdll", "winmm",
            "wtsapi32", "iphlpapi", "bcrypt",
        ] {
            println!("cargo:rustc-link-lib={lib}");
        }
    } else {
        // What config/linux.h, configure's answers, says the system gives: b64_ntop and
        // b64_pton are glibc's libresolv (HAVE_B64_NTOP, so compat's copy isn't built),
        // libm as configure finds it. The single crate linked these; the platform owns the
        // answers, so every piece reaches them through it.
        for lib in ["resolv", "m"] {
            println!("cargo:rustc-link-lib={lib}");
        }
    }
}

/// libevent's core and these backends with the configuration in `dep/libevent/<config>/`,
/// and logline, each at the commit its port pins.
fn libraries(dep: &Path, config: &str, backends: &[&str]) {
    let windows = config == "msvc";
    println!("cargo:rerun-if-changed={}", dep.join("libevent").display());
    println!("cargo:rerun-if-changed={}", dep.join("logline").display());
    pinned(dep, "logline");

    // The configuration vendor.sh generated for this OS must be of the vendored commit.
    let libevent = dep.join("libevent");
    let configured = fs::read_to_string(libevent.join(config).join(".ref")).unwrap_or_default();
    let vendored = fs::read_to_string(libevent.join(".ref")).unwrap_or_default();
    assert!(
        configured.trim() == vendored.trim(),
        "dep/libevent/{config} was configured at {:?}, dep/libevent is at {:?}: run \
         sh dep/vendor.sh libevent on this OS",
        configured.trim(),
        vendored.trim()
    );
    let mut event = cc::Build::new();
    event
        .include(&libevent)
        .include(libevent.join("include"))
        .include(libevent.join(config))
        .include(libevent.join("compat"))
        .define("HAVE_CONFIG_H", None)
        .warnings(false);
    if windows {
        event
            .define("_CRT_SECURE_NO_WARNINGS", None)
            .define("_CRT_NONSTDC_NO_DEPRECATE", None)
            .flag("/wd4996");
    }
    for file in LIBEVENT_CORE.iter().chain(backends) {
        event.file(libevent.join(file));
    }
    event.compile("event");

    let logline = dep.join("logline").join("c");
    let mut build = cc::Build::new();
    build
        .file(logline.join("logline.c"))
        .include(&logline)
        .warnings(false);
    if windows {
        build.define("_CRT_SECURE_NO_WARNINGS", None);
    }
    build.compile("logline");
}

/// The commit `dep/<name>/.ref` says the vendored copy is, which must be the one the
/// port pins: the port's REF is the one place the version is chosen.
fn pinned(dep: &Path, name: &str) -> String {
    let port: PathBuf = dep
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
