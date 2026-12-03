/* $OpenBSD$ */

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
 * The world's move onto another build (ordos.md 5.2), carried out by the
 * sessions role, and the roles it runs (list-roles).
 *
 * A role is a process of the world's one executable: the sessions role
 * itself, a pane whose program is <folder>/ordos[.exe] <role> ... (or a name
 * linked to it, <folder>/<role>[.exe]), and a role start-program -R started
 * outside any pane, which it records in @ordos-started so upgrade-server
 * carries the list. The command role (ordos move) reads each running role's
 * record from its folder, compares it with the new build's and names the roles
 * whose record changed; move-world then moves exactly those:
 *
 * - a pane role with move = message gets a typed Moving on its own
 *   connections and respawns itself at its own moment; one not listening is
 *   respawned;
 * - any other pane role is respawned with the same arguments on the new
 *   build's file;
 * - a window is replaced (EXIT_REPLACED) by one from the new build, after the
 *   sessions role's own move when that changed too;
 * - the sessions role moves in place with upgrade-server, last, once this
 *   request has been answered; the new build says Moved (or the old one says
 *   it failed) to every subscriber.
 *
 * Only the roles named are touched; short-lived roles (commands) never are.
 */

#include <sys/types.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#include "tmux.h"
#include "at-glue.h"

#ifdef _WIN32
#define MOVE_SEP '\\'
#else
#define MOVE_SEP '/'
#endif

/* The window waiting for the sessions role's own move to start again. */
#define MOVE_WINDOW_OPTION "@ordos-move-window"

/* One running role. */
struct move_role {
	char			*role;
	pid_t			 pid;
	char			*folder;
	char			*file;	/* the file it runs, its folder's */
	int			 argc;
	char			**argv;
	struct window_pane	*wp;	/* NULL outside a pane */
	struct client		*c;	/* a window's connection */
};

struct move_roles {
	struct move_role	*list;
	u_int			 n;
};

/* Whether pid still runs. */
static int
move_alive(pid_t pid)
{
#ifdef _WIN32
	HANDLE	h;
	DWORD	code = 0;
	int	alive;

	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
	if (h == NULL)
		return (0);
	alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
	CloseHandle(h);
	return (alive);
#else
	return (pid > 0 && kill(pid, 0) == 0);
#endif
}

/* Where the file name starts in path, after its last separator. */
static const char *
move_base(const char *path)
{
	const char	*slash = strrchr(path, '/'), *back = strrchr(path, '\\');

	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
	return (slash == NULL ? path : slash + 1);
}

/* The folder of path, or NULL for a bare name. */
static char *
move_folder(const char *path)
{
	const char	*base = move_base(path);

	if (base == path)
		return (NULL);
	return (xstrndup(path, base - path - 1));
}

/* A file's name without .exe, lower-cased on Windows. */
static char *
move_stem(const char *path)
{
	char	*stem = xstrdup(move_base(path)), *dot;
	size_t	 len = strlen(stem);

	if (len > 4 && strcasecmp(stem + len - 4, ".exe") == 0)
		stem[len - 4] = '\0';
#ifdef _WIN32
	for (dot = stem; *dot != '\0'; dot++)
		*dot = tolower((u_char)*dot);
#else
	(void)dot;
#endif
	return (stem);
}

/* One command line as words: spaces separate, double quotes group. */
static void
move_split(const char *line, int *argc, char ***argv)
{
	char		*word = xmalloc(strlen(line) + 1);
	size_t		 n;
	int		 quoted;
	const char	*p = line;

	*argc = 0;
	*argv = NULL;
	for (;;) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\0')
			break;
		n = 0;
		quoted = 0;
		while (*p != '\0' && (quoted || (*p != ' ' && *p != '\t'))) {
			if (*p == '"')
				quoted = !quoted;
			else
				word[n++] = *p;
			p++;
		}
		word[n] = '\0';
		*argv = xreallocarray(*argv, *argc + 2, sizeof **argv);
		(*argv)[(*argc)++] = xstrdup(word);
		(*argv)[*argc] = NULL;
	}
	free(word);
}

/*
 * The role a program runs, if it is one of the world's: its file is
 * ordos[.exe] by its full path and its first argument the role, or a name
 * linked to ordos in a build folder (kb.exe). A command (an argument starting
 * with -, or tmux's command line) is no role here.
 */
static int
move_role_of(int argc, char **argv, char **role, char **folder)
{
	char	*stem;

	if (argc < 1 || (*folder = move_folder(argv[0])) == NULL)
		return (-1);
	stem = move_stem(argv[0]);
	if (strcmp(stem, "ordos") != 0) {
		*role = stem;
		return (0);
	}
	free(stem);
	if (argc < 2 || *argv[1] == '-' || *argv[1] == '\0') {
		free(*folder);
		return (-1);
	}
	*role = xstrdup(argv[1]);
	return (0);
}

static void
move_add(struct move_roles *mr, char *role, pid_t pid, char *folder,
    int argc, char **argv, struct window_pane *wp)
{
	struct move_role	*r;

	mr->list = xreallocarray(mr->list, mr->n + 1, sizeof *mr->list);
	r = &mr->list[mr->n++];
	memset(r, 0, sizeof *r);
	r->role = role;
	r->pid = pid;
	r->folder = folder;
	r->argc = argc;
	r->argv = argv;
	r->wp = wp;
	if (argc > 0)
		r->file = xstrdup(move_base(argv[0]));
}

static void
move_free(struct move_roles *mr)
{
	u_int	i;

	for (i = 0; i < mr->n; i++) {
		free(mr->list[i].role);
		free(mr->list[i].folder);
		free(mr->list[i].file);
		cmd_free_argv(mr->list[i].argc, mr->list[i].argv);
	}
	free(mr->list);
}

/* The roles start-program -R started that still run, as @ordos-started has them. */
static void
move_started(struct move_roles *mr)
{
	struct options_entry	*o;
	char			*copy, *line, *next, *tab, *role, *folder;
	char			**argv;
	int			 argc;
	pid_t			 pid;

	o = options_get_only(global_options, "@ordos-started");
	if (o == NULL)
		return;
	copy = xstrdup(options_get_string(global_options, "@ordos-started"));
	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		if ((tab = strchr(line, '\t')) == NULL)
			continue;
		*tab++ = '\0';
		pid = (pid_t)strtol(line, NULL, 10);
		if (!move_alive(pid))
			continue;
		/* The words are tab-separated: arguments may hold spaces. */
		argc = 0;
		argv = NULL;
		while (tab != NULL) {
			char *end = strchr(tab, '\t');

			if (end != NULL)
				*end++ = '\0';
			argv = xreallocarray(argv, argc + 2, sizeof *argv);
			argv[argc++] = xstrdup(tab);
			argv[argc] = NULL;
			tab = end;
		}
		if (move_role_of(argc, argv, &role, &folder) != 0) {
			cmd_free_argv(argc, argv);
			continue;
		}
		move_add(mr, role, pid, folder, argc, argv, NULL);
	}
	free(copy);
}

/* Record a role start-program -R started, dropping the ones that have ended. */
void
server_move_started(pid_t pid, int argc, char **argv)
{
	struct options_entry	*o;
	struct evbuffer		*evb = evbuffer_new();
	char			*copy, *line, *next;
	int			 i;

	o = options_get_only(global_options, "@ordos-started");
	if (o != NULL) {
		copy = xstrdup(options_get_string(global_options,
		    "@ordos-started"));
		for (line = copy; line != NULL && *line != '\0'; line = next) {
			if ((next = strchr(line, '\n')) != NULL)
				*next++ = '\0';
			if (move_alive((pid_t)strtol(line, NULL, 10)))
				evbuffer_add_printf(evb, "%s\n", line);
		}
		free(copy);
	}
	evbuffer_add_printf(evb, "%ld", (long)pid);
	for (i = 0; i < argc; i++)
		evbuffer_add_printf(evb, "\t%s", argv[i]);
	evbuffer_add(evb, "\n", 1);
	options_set_string(global_options, "@ordos-started", 0, "%.*s",
	    (int)EVBUFFER_LENGTH(evb), (const char *)EVBUFFER_DATA(evb));
	evbuffer_free(evb);
}

/* Every role the world runs now: this one, its panes', and the ones it started. */
static void
move_roles(struct move_roles *mr)
{
	struct window		*w;
	struct window_pane	*wp;
	struct client		*c;
	char			 self[4096], *role, *folder;
	char			**argv;
	int			 argc;
	u_int			 i;

	memset(mr, 0, sizeof *mr);
	if (start_program_self(self, sizeof self) == 0 &&
	    (folder = move_folder(self)) != NULL) {
		argv = xcalloc(2, sizeof *argv);
		argv[0] = xstrdup(self);
		move_add(mr, xstrdup("sessions"), getpid(), folder, 1, argv,
		    NULL);
	}
	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->fd == -1 || (wp->flags & PANE_EXITED) ||
			    wp->pid <= 0 || wp->argc == 0)
				continue;
			if (wp->argc == 1)
				move_split(wp->argv[0], &argc, &argv);
			else
				argv = cmd_copy_argv(wp->argc, wp->argv),
				argc = wp->argc;
			if (move_role_of(argc, argv, &role, &folder) != 0) {
				cmd_free_argv(argc, argv);
				continue;
			}
			move_add(mr, role, wp->pid, folder, argc, argv, wp);
		}
	}
	move_started(mr);
	/* A window role is the connection its process holds. */
	for (i = 0; i < mr->n; i++) {
		TAILQ_FOREACH(c, &clients, entry) {
			if ((c->flags & CLIENT_CELLS) && c->pid == mr->list[i].pid &&
			    (~c->flags & CLIENT_DEAD))
				mr->list[i].c = c;
		}
	}
}

/* ----------------------------------------------------------- list-roles */

static enum cmd_retval	cmd_list_roles_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_list_roles_entry = {
	.name = "list-roles",
	.alias = NULL,

	.args = { "", 0, 0, NULL },
	.usage = "",

	.flags = 0,
	.exec = cmd_list_roles_exec
};

static enum cmd_retval
cmd_list_roles_exec(__unused struct cmd *self, struct cmdq_item *item)
{
	struct move_roles	 mr;
	At__RunningRoles	*m;
	At__RunningRole		*r;
	u_int			 i;

	move_roles(&mr);
	m = xcalloc(1, sizeof *m);
	at__running_roles__init(m);
	m->roles = xcalloc(mr.n + 1, sizeof *m->roles);
	for (i = 0; i < mr.n; i++) {
		r = xcalloc(1, sizeof *r);
		at__running_role__init(r);
		r->role = xstrdup(mr.list[i].role);
		r->pid = (uint32_t)mr.list[i].pid;
		r->folder = xstrdup(mr.list[i].folder);
		if (mr.list[i].wp != NULL) {
			r->_pane_case = AT__RUNNING_ROLE___PANE_PANE;
			r->pane = mr.list[i].wp->id;
		}
		m->roles[m->n_roles++] = r;
		cmdq_print(item, "%s %ld %s%s", mr.list[i].role,
		    (long)mr.list[i].pid, mr.list[i].folder,
		    mr.list[i].wp != NULL ? " (pane)" : "");
	}
	move_free(&mr);
	at_glue_answer_roles(item, m);
	return (CMD_RETURN_NORMAL);
}

/* ----------------------------------------------------------- move-world */

static enum cmd_retval	cmd_move_world_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_move_world_entry = {
	.name = "move-world",
	.alias = NULL,

	.args = { "c:m:", 1, 1, NULL },
	.usage = "[-c changed-role] [-m message-role] folder",

	.flags = 0,
	.exec = cmd_move_world_exec
};

/* Whether role is one of flag's values. */
static int
move_named(struct args *args, u_char flag, const char *role)
{
	struct args_value	*av;

	for (av = args_first_value(args, flag); av != NULL;
	    av = args_next_value(av)) {
		if (strcmp(av->string, role) == 0)
			return (1);
	}
	return (0);
}

/* The same words, with the file the new build's of the same name. */
static char **
move_new_argv(struct move_role *r, const char *folder, int *argc)
{
	char	**argv = cmd_copy_argv(r->argc, r->argv);

	free(argv[0]);
	xasprintf(&argv[0], "%s%c%s", folder, MOVE_SEP, r->file);
	*argc = r->argc;
	return (argv);
}

static int
move_respawn(struct cmdq_item *item, struct move_role *r, const char *folder,
    char **cause)
{
	struct spawn_context	 sc = { 0 };
	struct window_pane	*wp = r->wp;
	struct winlink		*wl;

	wl = TAILQ_FIRST(&wp->window->winlinks);
	if (wl == NULL) {
		*cause = xstrdup("its pane is in no session");
		return (-1);
	}
	sc.item = item;
	sc.s = wl->session;
	sc.wl = wl;
	sc.wp0 = wp;
	sc.argv = move_new_argv(r, folder, &sc.argc);
	sc.environ = environ_create();
	sc.idx = -1;
	sc.flags = SPAWN_RESPAWN|SPAWN_KILL;
	if (spawn_pane(&sc, cause) == NULL) {
		cmd_free_argv(sc.argc, sc.argv);
		environ_free(sc.environ);
		return (-1);
	}
	wp->flags |= PANE_REDRAW;
	server_redraw_window_borders(wp->window);
	server_status_window(wp->window);
	cmd_free_argv(sc.argc, sc.argv);
	environ_free(sc.environ);
	return (0);
}

/* A role outcome for the answer and, for a person, a line. */
static void
move_outcome(struct cmdq_item *item, At__MoveAnswer *m, struct move_role *r,
    At__MoveOutcome outcome, const char *reason)
{
	At__RoleMove	*rm;
	static const char *names[] = { "unchanged", "moved", "kept", "failed" };

	rm = xcalloc(1, sizeof *rm);
	at__role_move__init(rm);
	rm->role = xstrdup(r->role);
	rm->outcome = outcome;
	rm->reason = xstrdup(reason != NULL ? reason : "");
	rm->version = xstrdup("");
	rm->pid = (uint32_t)r->pid;
	m->roles = xreallocarray(m->roles, m->n_roles + 1, sizeof *m->roles);
	m->roles[m->n_roles++] = rm;
	cmdq_print(item, "%s %ld %s%s%s", r->role, (long)r->pid,
	    names[outcome], reason != NULL ? ": " : "",
	    reason != NULL ? reason : "");
}

/* Start a window from file with the words it ran with. */
static int
move_start_window(const char *file, int argc, char **argv)
{
	char	**words = cmd_copy_argv(argc, argv);
	int	  ok;

	free(words[0]);
	words[0] = xstrdup(file);
	ok = start_program_role(argc, words);
	cmd_free_argv(argc, words);
	return (ok);
}

static enum cmd_retval
cmd_move_world_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	const char		*folder = args_string(args, 0);
	struct move_roles	 mr;
	struct move_role	*r, *sessions = NULL;
	At__MoveAnswer		*m;
	At__Moving		 moving = AT__MOVING__INIT;
	struct evbuffer		*waiting = evbuffer_new();
	char			*cause, *exe, **argv;
	int			 argc, i;
	u_int			 n;

	m = xcalloc(1, sizeof *m);
	at__move_answer__init(m);
	m->build = xstrdup(folder);
	xasprintf(&exe, "%s%c%s", folder, MOVE_SEP,
#ifdef _WIN32
	    "ordos.exe"
#else
	    "ordos"
#endif
	    );

	move_roles(&mr);
	for (n = 0; n < mr.n; n++) {
		r = &mr.list[n];
		if (!move_named(args, 'c', r->role))
			continue;
		if (strcmp(r->folder, folder) == 0) {
			move_outcome(item, m, r, AT__MOVE_OUTCOME__MOVE_UNCHANGED,
			    NULL);
			continue;
		}
		if (strcmp(r->role, "sessions") == 0) {
			sessions = r;
			continue;
		}
		if (r->c != NULL) {
			/* A window: the new one starts once this one has gone. */
			r->c->exit_type = CLIENT_EXIT_REPLACED;
			r->c->flags |= CLIENT_EXIT;
			argv = move_new_argv(r, folder, &argc);
			for (i = 0; i < argc; i++)
				evbuffer_add_printf(waiting, "%s%s",
				    i == 0 ? "" : "\t", argv[i]);
			evbuffer_add(waiting, "\n", 1);
			cmd_free_argv(argc, argv);
			move_outcome(item, m, r, AT__MOVE_OUTCOME__MOVE_MOVED,
			    NULL);
			continue;
		}
		if (move_named(args, 'm', r->role)) {
			moving.folder = (char *)folder;
			moving.role = r->role;
			moving.exe = exe;
			if (server_tool_send_moving(r->pid, &moving) > 0) {
				move_outcome(item, m, r,
				    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
				continue;
			}
			/* Not listening: a pane's is respawned. */
		}
		if (r->wp == NULL) {
			move_outcome(item, m, r, AT__MOVE_OUTCOME__MOVE_FAILED,
			    "it runs outside a pane and is not listening for "
			    "Moving");
			continue;
		}
		cause = NULL;
		if (move_respawn(item, r, folder, &cause) != 0) {
			move_outcome(item, m, r, AT__MOVE_OUTCOME__MOVE_FAILED,
			    cause);
			free(cause);
		} else {
			move_outcome(item, m, r, AT__MOVE_OUTCOME__MOVE_MOVED,
			    NULL);
		}
	}

	/*
	 * Windows wait for the sessions role's own move when it moves (the new
	 * build starts them), and start now when it doesn't.
	 */
	if (EVBUFFER_LENGTH(waiting) != 0) {
		if (sessions != NULL) {
			options_set_string(global_options, MOVE_WINDOW_OPTION,
			    0, "%.*s", (int)EVBUFFER_LENGTH(waiting),
			    (const char *)EVBUFFER_DATA(waiting));
		} else
			server_move_start_windows(
			    (const char *)EVBUFFER_DATA(waiting),
			    EVBUFFER_LENGTH(waiting), exe);
	}
	if (sessions != NULL) {
		cause = NULL;
		if (server_upgrade_request(exe, &cause) != 0) {
			move_outcome(item, m, sessions,
			    AT__MOVE_OUTCOME__MOVE_FAILED, cause);
			free(cause);
		} else {
			move_outcome(item, m, sessions,
			    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
		}
	}
	evbuffer_free(waiting);
	move_free(&mr);
	free(exe);
	at_glue_answer_move(item, m);
	return (CMD_RETURN_NORMAL);
}

/* Start the windows in lines (tab-separated words, a line each) from exe. */
void
server_move_start_windows(const char *lines, size_t len, const char *exe)
{
	char	*copy = xstrndup(lines, len), *line, *next, *tab, **argv;
	int	 argc;

	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		argc = 0;
		argv = NULL;
		for (tab = line; tab != NULL;) {
			char *end = strchr(tab, '\t');

			if (end != NULL)
				*end++ = '\0';
			argv = xreallocarray(argv, argc + 2, sizeof *argv);
			argv[argc++] = xstrdup(tab);
			argv[argc] = NULL;
			tab = end;
		}
		if (argc > 0 && !move_start_window(exe, argc, argv))
			server_add_message("the move could not start the window");
		cmd_free_argv(argc, argv);
	}
	free(copy);
}

/* This build took over from another: start the windows that waited for it. */
void
server_move_restored(void)
{
	struct options_entry	*o;
	char			 self[4096];
	const char		*lines;

	o = options_get_only(global_options, MOVE_WINDOW_OPTION);
	if (o == NULL)
		return;
	lines = options_get_string(global_options, MOVE_WINDOW_OPTION);
	if (start_program_self(self, sizeof self) == 0)
		server_move_start_windows(lines, strlen(lines), self);
	options_remove_or_default(o, -1, NULL);
}
