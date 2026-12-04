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
 * objects.h: sessions, tabs, panes and clients by number (docs/split/
 * interfaces.md 2.1 and 2.2). A piece holds numbers, never the core's
 * structs, and asks the core what it needs; its own state about an object it
 * keys by the number and drops when the core says the object is gone
 * (events.h). Numbers: session $N, tab @N, pane %N, and a client's, which the
 * core gives it when it connects.
 */

#ifndef ORDOS_OBJECTS_H
#define ORDOS_OBJECTS_H

#include "ordos/base.h"

/* Whether the object exists. */
int		 session_exists(unsigned int);
int		 tab_exists(unsigned int);
int		 pane_exists(unsigned int);
int		 client_exists(unsigned int);

/* A client's name (client-<pid>), or NULL. */
const char	*client_name(unsigned int);
/* A client by its name, or ORDOS_NONE. */
unsigned int	 client_find(const char *);
/* The client a command with no target would use, or ORDOS_NONE. */
unsigned int	 client_best(void);
/* A client's process, or -1. */
long		 client_pid(unsigned int);
/* A client's terminal size; -1 if it has none. */
int		 client_size(unsigned int, unsigned int *, unsigned int *);
/* Show a message on a client's status line until a key. */
void		 client_show_message(unsigned int, const char *, ...)
		     ORDOS_PRINTF(2, 3);

/* A session's name, or NULL. */
const char	*session_name(unsigned int);

/* A client's kind and state. */
int		 client_is_dead(unsigned int);
int		 client_is_tool(unsigned int);
/* A tmux client that identified itself, or a window: not a tool. */
int		 client_is_identified(unsigned int);
/* The session a client is on, or ORDOS_NONE. */
unsigned int	 client_session(unsigned int);
/* A connection that sent a request is a tool's: no terminal, tool-<pid>. */
void		 client_become_tool(unsigned int, long);
/* A tool's carried across a move: named again, with no terminal. */
void		 client_rename_tool(unsigned int);
/* The folder programs a client starts start in. */
int		 client_has_cwd(unsigned int);
void		 client_set_cwd(unsigned int, const char *);
/* Keep a client's state while a piece holds its number past its end. */
void		 client_hold(unsigned int);
void		 client_release(unsigned int);

/*
 * The live pane holding a process: its program is the process or one of its
 * parents (in that order, pane by pane), or its terminal is tty (Unix);
 * ORDOS_NONE if none.
 */
unsigned int	 pane_of_process(long, const long *, size_t, const char *);
/*
 * Whether one of these processes is a job of the world's or one another piece
 * owns (process_owner_register): 1 with *over the pane it shows over plus 1
 * (0 for none).
 */
int		 process_owner(const unsigned int *, size_t, unsigned int *);
void		 process_owner_register(int (*)(const unsigned int *, size_t,
		     unsigned int *));
/* A pane's program's end: 1 with its exit status or signal name if known. */
int		 pane_exit(unsigned int, int *, const char **);

/* Whether the world is handing itself to another build right now. */
int		 world_handing_over(void);

/* The tab a pane is in, or ORDOS_NONE. */
unsigned int	 pane_tab(unsigned int);
/* A tab's name, or NULL. */
const char	*tab_name(unsigned int);
/*
 * The input on its way into a pane's program: bytes queued, and for how long
 * (ms) writing to its console has been blocked. -1 if the pane has none.
 */
int		 pane_input_state(unsigned int, size_t *, uint64_t *);

#endif /* ORDOS_OBJECTS_H */
