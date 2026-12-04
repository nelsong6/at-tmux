/*
 * The configuration ./configure --enable-utf8proc writes for the Linux machine
 * (Kubuntu, glibc; captured on Ubuntu 24.04 x86_64), which the cargo build
 * includes in every tmux source file (build.rs). Captured once, as the Windows
 * defines are fixed in build.rs: the crate targets one Linux machine, so
 * nothing is probed at build time. To refresh it, run sh autogen.sh &&
 * ./configure --enable-utf8proc there and take the -D flags of DEFS in the
 * Makefile it writes.
 *
 * Left out of the capture: HAVE_NCURSES_H, HAVE_TIPARM and HAVE_TIPARM_S (the
 * crate compiles in the built-in terminfo instead, TMUX_BUILTIN_TERMINFO) and
 * AT_PROTOCOL_VERSION (build.rs passes the pinned commit). Added after it:
 * Makefile.am's own TMUX_* defines, with configure's values on Linux.
 */

#ifndef TMUX_CONFIG_LINUX_H
#define TMUX_CONFIG_LINUX_H

#define PACKAGE_NAME "tmux"
#define PACKAGE_TARNAME "tmux"
#define PACKAGE_VERSION "next-3.7"
#define PACKAGE_STRING "tmux next-3.7"
#define PACKAGE_BUGREPORT ""
#define PACKAGE_URL ""
#define PACKAGE "tmux"
#define VERSION "next-3.7"
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_WCHAR_H 1
#define STDC_HEADERS 1
#define _ALL_SOURCE 1
#define _DARWIN_C_SOURCE 1
#define _GNU_SOURCE 1
#define _HPUX_ALT_XOPEN_SOCKET_API 1
#define _NETBSD_SOURCE 1
#define _OPENBSD_SOURCE 1
#define _POSIX_PTHREAD_SEMANTICS 1
#define __STDC_WANT_IEC_60559_ATTRIBS_EXT__ 1
#define __STDC_WANT_IEC_60559_BFP_EXT__ 1
#define __STDC_WANT_IEC_60559_DFP_EXT__ 1
#define __STDC_WANT_IEC_60559_FUNCS_EXT__ 1
#define __STDC_WANT_IEC_60559_TYPES_EXT__ 1
#define __STDC_WANT_LIB_EXT2__ 1
#define __STDC_WANT_MATH_SPEC_FUNCS__ 1
#define _TANDEM_SOURCE 1
#define __EXTENSIONS__ 1
#define HAVE_DIRENT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_PATHS_H 1
#define HAVE_PTY_H 1
#define HAVE_SYS_DIR_H 1
#define HAVE_LIBM 1
#define HAVE_DIRFD 1
#define HAVE_FLOCK 1
#define HAVE_PRCTL 1
#define HAVE_SYSCONF 1
#define HAVE_ASPRINTF 1
#define HAVE_CFMAKERAW 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_CLOSEFROM 1
#define HAVE_EXPLICIT_BZERO 1
#define HAVE_GETDTABLESIZE 1
#define HAVE_GETLINE 1
#define HAVE_MEMMEM 1
#define HAVE_SETENV 1
#define HAVE_STRCASESTR 1
#define HAVE_STRLCAT 1
#define HAVE_STRLCPY 1
#define HAVE_STRNDUP 1
#define HAVE_STRSEP 1
#define HAVE_EVENT2_EVENT_H 1
#define HAVE_UTF8PROC 1
#define ENABLE_SIXEL 1
#define HAVE_AT_PROTOCOL 1
#define HAVE_B64_NTOP 1
#define HAVE_MALLOC_TRIM 1
#define HAVE_DAEMON 1
#define HAVE_FORKPTY 1
#define HAVE___PROGNAME 1
#define HAVE_PROGRAM_INVOCATION_SHORT_NAME 1
#define HAVE_PR_SET_NAME 1
#define HAVE_SO_PEERCRED 1
#define HAVE_PROC_PID 1

/* Makefile.am's AM_CPPFLAGS, as configure fills them in on Linux. */
#define TMUX_VERSION PACKAGE_VERSION
#define TMUX_CONF "/etc/tmux.conf:~/.tmux.conf:$XDG_CONFIG_HOME/tmux/tmux.conf:~/.config/tmux/tmux.conf"
#define TMUX_LOCK_CMD "lock -np"
#define TMUX_TERM "ordos-256color"

#endif /* TMUX_CONFIG_LINUX_H */
