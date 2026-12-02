/*
 * The built-in terminfo: xterm-256color's capabilities and tparm, compiled in
 * instead of linking ncurses. Windows has always used it; the cargo build uses
 * it on Linux too (TMUX_BUILTIN_TERMINFO, build.rs), so no machine needs a
 * terminfo database or ncurses to build or run tmux.
 */

#ifndef WIN32_TERMINFO_H
#define WIN32_TERMINFO_H

#include <sys/types.h>

struct win32_terminfo_entry {
	const char *name;
	const char *value;
	int         numeric;
	int         flag;
	int         type; /* 0=none, 1=string, 2=number, 3=flag */
};
const struct win32_terminfo_entry *win32_terminfo_table(u_int *count);
const struct win32_terminfo_entry *win32_terminfo_find(const char *name);
u_int win32_terminfo_count(void);

/* Expand a parameterized capability; arguments are read as intptr_t. */
char *tparm(const char *str, ...);

#endif /* WIN32_TERMINFO_H */
