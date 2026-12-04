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
 * The sessions core's public interface (ORD-23, docs/split/interfaces.md
 * section 2): what every piece may use and nothing else. tmux.h is the core's
 * private header; a piece includes only these.
 *
 * base.h: allocation, the log, fatal, and the world's folder.
 */

#ifndef ORDOS_BASE_H
#define ORDOS_BASE_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define ORDOS_PRINTF(f, a) __attribute__((__format__(__printf__, f, a)))
#define ORDOS_NORETURN __attribute__((__noreturn__))
#elif defined(_MSC_VER)
#define ORDOS_PRINTF(f, a)
#define ORDOS_NORETURN __declspec(noreturn)
#else
#define ORDOS_PRINTF(f, a)
#define ORDOS_NORETURN
#endif

/* "No object": a session, tab, pane or client number that names none. */
#define ORDOS_NONE ((unsigned int)-1)

/* Allocation: each ends the process when memory runs out (xmalloc.c). */
void	*xmalloc(size_t);
void	*xcalloc(size_t, size_t);
void	*xrealloc(void *, size_t);
void	*xreallocarray(void *, size_t, size_t);
void	*xrecallocarray(void *, size_t, size_t, size_t);
char	*xstrdup(const char *);
char	*xstrndup(const char *, size_t);
int	 xasprintf(char **, const char *, ...) ORDOS_PRINTF(2, 3);
int	 xvasprintf(char **, const char *, va_list) ORDOS_PRINTF(2, 0);
int	 xsnprintf(char *, size_t, const char *, ...) ORDOS_PRINTF(3, 4);
int	 xvsnprintf(char *, size_t, const char *, va_list) ORDOS_PRINTF(3, 0);

/* The log (log.c): debug lines with -v, and the world's log lines. */
void	log_debug(const char *, ...) ORDOS_PRINTF(1, 2);
void	log_event(const char *, ...);
/* A world log line: a message, then name and value pairs, ended by NULL. */
void	log_message(const char *, ...);
/* Delete the world's log lines older than this folder's (log.c). */
void	log_prune_messages(const char *);
int	log_get_level(void);
ORDOS_NORETURN void fatal(const char *, ...) ORDOS_PRINTF(1, 2);
ORDOS_NORETURN void fatalx(const char *, ...) ORDOS_PRINTF(1, 2);

/*
 * The world's folder for a kind of file (logs, flight records), made if
 * missing; the caller frees it. NULL if it can't be made.
 */
char		*ordos_dir(const char *);
/* The version this build reports: the entry's (at_tmux_set_version), else tmux's. */
const char	*getversion(void);
/* The entry's version, set before it runs (src/lib.rs set_version). */
void		 at_tmux_set_version(const char *);
/* The world's name from its socket path or name (the -L label). */
const char	*socket_label(const char *);
/* The user's home folder, or NULL. */
const char	*home_folder(void);
/* A signal's name. */
const char	*signal_name(int);
/* The path of this world's socket or pipe. */
const char	*world_socket_path(void);
/* When this world's server process started, in seconds since the epoch. */
long long	 world_start_seconds(void);
/* Add a line to the server's messages (show-messages). */
void		 message_add(const char *, ...) ORDOS_PRINTF(1, 2);

/*
 * A program's words (argc, argv): a copy ended by NULL, freed by words_free; and
 * the words as one line, each quoted where a shell would need it.
 */
char		**words_copy(int, char **);
void		 words_free(int, char **);
char		*words_join(int, char **);

/* In a child the world has forked, before exec: its signals back as default. */
void		 world_child_signals(void);

#endif /* ORDOS_BASE_H */
