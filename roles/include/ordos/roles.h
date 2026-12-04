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
 * roles.h: what the roles piece offers the pieces that depend on it (the move,
 * the window): starting a process outside a pane as a role the world owns,
 * watching an instance come up or end, the running roles and residents, and
 * what program a pane runs as a role (docs/split/interfaces.md 2.3).
 *
 * Instances are by their id; panes by their number (objects.h).
 */

#ifndef ORDOS_ROLES_H
#define ORDOS_ROLES_H

#include "ordos/base.h"

struct environment;

enum started_readiness {	/* as RoleReadiness numbers them */
	STARTED_READY_STARTED = 0,
	STARTED_READY_TOLD = 1,
	STARTED_READY_CONNECTED = 2
};
/* An instance's state as a watch is told it. */
struct started_state {
	uint64_t	 id;
	pid_t		 pid;
	int		 ready;
	int		 ended;
	int		 reverted;	/* a successor ended; its asker carries on */
	long long	 exit;
	const char	*how;
	const char	*output;
	int		 argc;
	char		**argv;
};
typedef void (*started_cb)(void *, const struct started_state *);
enum started_watch_for {
	STARTED_WATCH_UP,	/* a process other than the one given is up, or it ended */
	STARTED_WATCH_END	/* it ended */
};
int		 started_watch(uint64_t, enum started_watch_for, pid_t,
		     started_cb, void *);
void		 started_unwatch(void *);
int		 started_watch_end_pid(pid_t, started_cb, void *);
void		 started_hold(uint64_t);
int		 started_held(pid_t);
int		 started_instance(pid_t, uint64_t *, enum started_readiness *);
int		 started_role_coming(const char *);
void		 started_stop(pid_t);
/* A pane being respawned: its new program is an instance, watched with cb. */
void		 started_expect_pane(unsigned int, enum started_readiness,
		     started_cb, void *);
/* Whether the expectation made with arg still waits for its pane's program. */
int		 started_expecting(void *);
int		 started_start(int, char **, int, const char *,
		     struct environment *, unsigned int, enum started_readiness,
		     pid_t, int, pid_t *, uint64_t *, char **);
/* A window's process connected (a role ready once it connects is up). */
void		 started_connected(pid_t);
/* The move's role list: each process of the record still running, its words. */
void		 roles_started_each(void (*)(void *, pid_t, int, char **),
		     void *);

/*
 * Told when a tool's role start -M (its mover) has run: the tool's process,
 * the instance (0 if it couldn't start) and why not. One listener (the move
 * registers it).
 */
typedef void (*roles_tool_start_cb)(pid_t, uint64_t, const char *);
void		 roles_tool_start_listen(roles_tool_start_cb);

/* Start a role of the world from argv[0] (a build's file): 1 and its pid, or 0. */
int		 start_program_role(int, char **, pid_t *, char **);

/* The residents (menu programs), each as a role; and moving one. */
void		 resident_roles(void (*)(void *, char *, pid_t, char *, int,
		     char **), void *);
/* A move's resident replacement is up (1), or ended first (0) with its exit. */
typedef void (*resident_moved_cb)(void *, int, int);
int		 resident_move(pid_t, const char *, resident_moved_cb, void *,
		     pid_t *, char **);

/*
 * A program file's folder (NULL for a bare name) and its name without .exe
 * (lower-cased on Windows); the role a program's words run, if it is one of the
 * world's (0 with the role and folder, allocated, or -1); whether a pane's one
 * command line is a role started as its own process (0 with its words, the
 * core's pane_line_words); the words a pane runs as a program's (a lone command
 * line split, or the shell's for a shell line naming a role); and the role a
 * pane's program is, or NULL.
 */
char		*roles_file_folder(const char *);
char		*roles_file_stem(const char *);
int		 roles_role_of(int, char **, char **, char **);
int		 roles_role_line(const char *, int *, char ***);
void		 roles_pane_words(unsigned int, int *, char ***);

/*
 * One role the world runs now (running.c; the conductor's list, list-roles):
 * its words, the pane it runs in (ORDOS_NONE outside panes), and for a window
 * the connection its process holds (ORDOS_NONE for none).
 */
struct roles_running {
	char		 *role;
	long		  pid;
	char		 *folder;
	char		 *file;		/* the file it runs, its folder's */
	int		  argc;
	char		**argv;
	unsigned int	  pane;
	unsigned int	  client;
	int		  resident;	/* a menu resident (resident.c) */
};
struct roles_running_list {
	struct roles_running	*list;
	unsigned int		 n;
};
void		 roles_running(struct roles_running_list *);
void		 roles_running_free(struct roles_running_list *);
char		*roles_pane_role(unsigned int);

/* roles' registrations with the core, before it starts. */
void		 roles_register(void);

#endif /* ORDOS_ROLES_H */
