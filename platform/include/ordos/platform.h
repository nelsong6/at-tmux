/*
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * The platform's public interface (ORD-23, docs/split/interfaces.md 2.3):
 * the bottom of the graph. It names nothing of ours above it; what it needs
 * from above (the log, fatal, a global key pressed, a crash, the state it
 * keeps across a move) it calls through a table sessions hands it at start.
 */

#ifndef ORDOS_PLATFORM_H
#define ORDOS_PLATFORM_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "compat.h"
#include "ordos/keys.h"

struct event_base;

struct platform_calls {
	/* A debug line for the log (log_debug), and its level (-v count). */
	void		 (*debug)(const char *, va_list);
	int		 (*log_level)(void);
	/* The process can't go on; with errno's text if set. Never returns. */
	void		 (*fatal)(const char *, int);
	/*
	 * A key the desktop's keyboard hook took, with the process whose
	 * window had the focus (-1 if unknown) and when it went down (0 if
	 * untimed).
	 */
	void		 (*global_key)(key_code, long, uint64_t);
	/* A key's name, for the keyboard's log lines. */
	const char	*(*key_name)(key_code);
	/* The process is crashing: why. */
	void		 (*crashed)(const char *);
	/*
	 * The platform's state carried across a move, by name (until the
	 * move's parts carry it): read (NULL if unset), set, remove.
	 */
	const char	*(*state_get)(const char *);
	void		 (*state_set)(const char *, const char *);
	void		 (*state_remove)(const char *);
};

/* Set once, before anything else runs. */
void		 platform_set_calls(const struct platform_calls *);

/* The table's calls, as the platform's own files make them. */
void		 platform_debug(const char *, ...);
int		 platform_log_level(void);
#if defined(__GNUC__) || defined(__clang__)
__attribute__((__noreturn__))
#elif defined(_MSC_VER)
__declspec(noreturn)
#endif
void		 platform_fatal(int, const char *, ...);
void		 platform_global_key(key_code, long, uint64_t);
const char	*platform_key_name(key_code);
void		 platform_crashed(const char *);
const char	*platform_state_get(const char *);
void		 platform_state_set(const char *, const char *, ...);
void		 platform_state_remove(const char *);

/* What the platform gives everyone above it. */
uint64_t	 get_timer(void);
void		 setblocking(int, int);
char		*osdep_get_name(int, char *);
char		*osdep_get_cwd(int);
struct event_base *osdep_event_init(void);

/*
 * The world's own file (not the link a typed command came in by): its path,
 * 0 on success. platform_set_world_file names it in the running file's folder.
 */
int		 platform_self_path(char *, size_t);
void		 platform_set_world_file(const char *);
/* The world's file name in its folder, or NULL when none was set. */
const char	*platform_world_file(void);
/* The Rust entry's name for platform_set_world_file (src/lib.rs). */
void		 at_tmux_set_world_file(const char *);
/* Whether a process runs; the file it runs (0, or -1). */
int		 platform_process_alive(long);
int		 platform_process_file(long, char *, size_t);

/* osdep-*.c: the processes the world started, and the desktop's keyboard. */
/* A process the world recorded under a role or pane (list-processes). */
struct world_process {
	pid_t			 pid;
	pid_t			 parent;
	pid_t			 owner;		/* its job's program */
	unsigned long long	 key;		/* its job's */
	long long		 started;	/* unix ms */
	long long		 ended_at;	/* unix ms, 0 while it runs */
	int			 ended;
	long long		 exit;
	char			*image;
	char			*line;
};
/* What one job of the world's uses (role-usage). */
struct world_usage {
	pid_t			 owner;		/* its program */
	long long		 cpu_ms;
	unsigned long long	 memory;
	unsigned long long	 peak;
	u_int			 running;
	u_int			 started;
};
#ifdef _WIN32
char		*win32_pane_command(pid_t);
char		*win32_pane_command_kept(pid_t);
void		 win32_pane_commands(pid_t *, u_int, char **);
pid_t		 win32_job_holder(pid_t);
pid_t		 win32_pid_parent(pid_t);
int		 win32_pid_same_job(pid_t, pid_t);
u_int		 win32_processes(struct world_process **);
u_int		 win32_usages(struct world_usage **);
#endif

/*
 * The keyboard of the desktop the server runs on (osdep-windows.c,
 * osdep-darwin-keys.c, osdep-linux-keys.c): held modifiers for
 * switch-client -H, and the global key table.
 */
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
#define HAVE_DESKTOP_KEYBOARD
int		 desktop_modifiers_held(key_code);
void		 desktop_global_key_add(key_code);
void		 desktop_global_key_remove(key_code);
#endif

#endif /* ORDOS_PLATFORM_H */
