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
 * outside any pane, which started.c records in @ordos-started so
 * upgrade-server carries the list. The command role (ordos move) reads each running role's
 * record from its folder, compares it with the new build's and names the roles
 * whose record changed; move-world then moves exactly those:
 *
 * - a pane role with move = message gets a typed Moving on its own
 *   connections and respawns itself at its own moment; one not listening is
 *   respawned;
 * - any other pane role is respawned with the same arguments on the new
 *   build's file;
 * - a menu resident (resident.c) is retired, ended once its open menus end,
 *   and its replacement starts from the new build's file at once;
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
#ifdef __APPLE__
#include <libproc.h>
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
	int			 resident;	/* a menu resident (resident.c) */
};

struct move_roles {
	struct move_role	*list;
	u_int			 n;
};

/*
 * Whether pid still runs. On Windows a process has ended once its process object
 * is signalled: its exit code is there as soon as it starts exiting, while its
 * handles (a window's one-window lock and its pipe) are still open, and a window
 * started in that gap handed itself to the dying one and ended (treadmill's
 * desktop proof, ATT-55).
 */
static int
move_alive(pid_t pid)
{
#ifdef _WIN32
	HANDLE	h;
	int	alive;

	h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
	if (h == NULL)
		return (0);
	alive = (WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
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

static int	move_role_of(int, char **, char **, char **);

/*
 * What a pane's shell reads in a command line beyond spaces and double quotes
 * (cmd.exe's on Windows, sh's elsewhere): redirection, &&, pipes, variables,
 * escapes, globs, groups, comments.
 */
#ifdef _WIN32
#define MOVE_SHELL_SYNTAX "&|<>^%()!\r\n"
#else
#define MOVE_SHELL_SYNTAX "&|<>;()$`\\'*?[]{}~#!\r\n"
#endif

/*
 * Whether a pane's one command line is a role of the world's, started as its
 * own process from its words rather than handed to the pane's shell
 * (TMUX-292): split as the move splits it (spaces separate, double quotes
 * group, balanced), it names a role (move_role_of), and it holds nothing the
 * shell reads beyond that (MOVE_SHELL_SYNTAX; on Unix, no assignment in its
 * first word either). Then 0 with its words. Anything else is a shell line:
 * the shell runs it and the pane's program is the shell, never the role in
 * it; nothing is half of each. spawn.c starts the pane by this rule and the
 * move reads it by the same rule (server_move_pane_words), so the pane's
 * process is the one the move tells Moving, watches and counts as a mover.
 * Before, every one-string pane went through the shell while the move read
 * the role in it: Moving went to the shell's pid, which nothing had
 * subscribed with, and the pane was respawned instead (at-claude's window
 * closed, ending its host).
 */
int
server_move_role_line(const char *line, int *argc, char ***argv)
{
	const char	*p;
	char		*role, *folder;
	u_int		 quotes = 0;

	for (p = line; *p != '\0'; p++) {
		if (*p == '"')
			quotes++;
	}
	if (quotes % 2 != 0 || strpbrk(line, MOVE_SHELL_SYNTAX) != NULL)
		return (-1);
	move_split(line, argc, argv);
	if (*argc == 0 ||
#ifndef _WIN32
	    strchr((*argv)[0], '=') != NULL ||
#endif
	    move_role_of(*argc, *argv, &role, &folder) != 0) {
		cmd_free_argv(*argc, *argv);
		*argv = NULL;
		*argc = 0;
		return (-1);
	}
	free(role);
	free(folder);
	return (0);
}

/*
 * The words a pane runs, as a program's: a pane's one word is a command line,
 * split; so is a command line followed only by empty words, the form the
 * program table's system windows are made with ('<line>' '', so tmux joins it
 * as it is instead of handing it to a shell, at-programs.c). Otherwise its
 * words as they are. A one-word line that would read as a role but is a shell
 * line (server_move_role_line) runs the shell, so its words are the shell's.
 */
void
server_move_pane_words(struct window_pane *wp, int *argc, char ***argv)
{
	char	*role, *folder;
	int	 i, last = 0;

	for (i = 1; i < wp->argc; i++) {
		if (*wp->argv[i] != '\0')
			last = i;
	}
	if (wp->argc == 1 && server_move_role_line(wp->argv[0], argc,
	    argv) == 0)
		return;
	if (wp->argc >= 1 && last == 0) {
		move_split(wp->argv[0], argc, argv);
		if (wp->argc == 1 && wp->shell != NULL &&
		    move_role_of(*argc, *argv, &role, &folder) == 0) {
			free(role);
			free(folder);
			cmd_free_argv(*argc, *argv);
			*argc = 3;
			*argv = xcalloc(4, sizeof **argv);
			(*argv)[0] = xstrdup(wp->shell);
#ifdef _WIN32
			(*argv)[1] = xstrdup(win32_shell_command_flag(wp->shell));
#else
			(*argv)[1] = xstrdup("-c");
#endif
			(*argv)[2] = xstrdup(wp->argv[0]);
		}
		return;
	}
	*argv = cmd_copy_argv(wp->argc, wp->argv);
	*argc = wp->argc;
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

/*
 * Whether pid is a live pane's program: a pane's successor (started.c) is in
 * the record and is moved as its pane's.
 */
static int
move_pane_pid(pid_t pid)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid == pid && (~wp->flags & PANE_EXITED))
			return (1);
	}
	return (0);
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
		if (!move_alive(pid) || move_pane_pid(pid))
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

static int	move_process_file(pid_t, char *, size_t);

/* A menu resident as a role (resident_roles). */
static void
move_resident(void *arg, char *role, pid_t pid, char *folder, int argc,
    char **argv)
{
	struct move_roles	*mr = arg;

	move_add(mr, role, pid, folder, argc, argv, NULL);
	mr->list[mr->n - 1].resident = 1;
}

/*
 * Every role the world runs now: this one, its panes', the ones it started, and
 * its menu residents.
 */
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
			server_move_pane_words(wp, &argc, &argv);
			if (move_role_of(argc, argv, &role, &folder) != 0) {
				cmd_free_argv(argc, argv);
				continue;
			}
			move_add(mr, role, wp->pid, folder, argc, argv, wp);
		}
	}
	move_started(mr);
	resident_roles(move_resident, mr);
	/*
	 * A window is the connection its process holds: a role found above by
	 * its process, or else a window by its connection alone, its folder the
	 * one its process's file is in.
	 */
	TAILQ_FOREACH(c, &clients, entry) {
		if ((~c->flags & CLIENT_CELLS) || (c->flags & CLIENT_DEAD) ||
		    c->pid <= 0)
			continue;
		for (i = 0; i < mr->n; i++) {
			if (mr->list[i].pid == c->pid)
				break;
		}
		if (i == mr->n) {
			if (move_process_file(c->pid, self, sizeof self) != 0 ||
			    (folder = move_folder(self)) == NULL)
				continue;
			argv = xcalloc(5, sizeof *argv);
			argv[0] = xstrdup(self);
			argv[1] = xstrdup("window");
			argv[2] = xstrdup("--world");
			argv[3] = xstrdup(socket_label(socket_path));
			move_add(mr, xstrdup("window"), c->pid, folder, 4, argv,
			    NULL);
			i = mr->n - 1;
		}
		mr->list[i].c = c;
	}
}

/* The role wp's program is, if it is one of the world's (list-processes), or NULL. */
char *
server_move_pane_role(struct window_pane *wp)
{
	char	**argv, *role, *folder;
	int	  argc;

	if (wp->argc == 0)
		return (NULL);
	server_move_pane_words(wp, &argc, &argv);
	if (move_role_of(argc, argv, &role, &folder) != 0)
		role = NULL;
	else
		free(folder);
	cmd_free_argv(argc, argv);
	return (role);
}

/* The file a process runs, by its id. */
static int
move_process_file(pid_t pid, char *path, size_t size)
{
#if defined(_WIN32)
	HANDLE	h;
	DWORD	n = (DWORD)size;
	int	ok;

	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
	if (h == NULL)
		return (-1);
	ok = QueryFullProcessImageNameA(h, 0, path, &n);
	CloseHandle(h);
	return (ok ? 0 : -1);
#elif defined(__linux__)
	char	link[64];
	ssize_t	n;

	snprintf(link, sizeof link, "/proc/%ld/exe", (long)pid);
	if ((n = readlink(link, path, size - 1)) <= 0)
		return (-1);
	path[n] = '\0';
	return (0);
#elif defined(__APPLE__)
	return (proc_pidpath(pid, path, (uint32_t)size) <= 0 ? -1 : 0);
#else
	(void)pid;
	(void)path;
	(void)size;
	return (-1);
#endif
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

	.args = { "C:c:k:m:n:t:w:", 1, 1, NULL },
	.usage = "[-c changed-role] [-k kept-role] [-m message-role] [-t told-role] "
	    "[-C connected-role] [-n notice-seconds] "
	    "[-w front|behind] folder",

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

/*
 * The same words on the new build: its world's file (ordos.exe) when the old
 * program was the world's, else the world's file with the role first (ordos.md
 * 2.1): a role found by its own file's name (a hard link kb.exe, or an app's
 * own release at the cutover, at-claude.exe) starts from the new build's
 * ordos.exe, which is there whatever names its folder holds. With no world
 * file set (this repo's own tmux), the new build's file of the same name.
 */
static char **
move_new_argv(struct move_role *r, const char *folder, int *argc)
{
	const char	 *world = start_program_world_name();
	char		**argv, *stem, *wstem;
	int		  i;

	if (world != NULL) {
		stem = move_stem(r->file);
		wstem = move_stem(world);
		if (strcmp(stem, wstem) != 0) {
			free(stem);
			free(wstem);
			*argc = r->argc + 1;
			argv = xcalloc(*argc + 1, sizeof *argv);
			xasprintf(&argv[0], "%s%c%s", folder, MOVE_SEP, world);
			argv[1] = xstrdup(r->role);
			for (i = 1; i < r->argc; i++)
				argv[i + 1] = xstrdup(r->argv[i]);
			return (argv);
		}
		free(stem);
		free(wstem);
	}
	argv = cmd_copy_argv(r->argc, r->argv);
	free(argv[0]);
	xasprintf(&argv[0], "%s%c%s", folder, MOVE_SEP,
	    world != NULL ? world : r->file);
	*argc = r->argc;
	return (argv);
}

/* Respawn wp with words, killing what runs there: 0, or -1 with why. */
static int
move_respawn_words(struct cmdq_item *item, struct window_pane *wp, int argc,
    char **argv, char **cause)
{
	struct spawn_context	 sc = { 0 };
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
	sc.argv = cmd_copy_argv(argc, argv);
	sc.argc = argc;
	/* Its program's start environment: the next copy is started alike. */
	sc.environ = environ_create();
	if (wp->start_environ != NULL)
		environ_copy(wp->start_environ, sc.environ);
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

static int
move_respawn(struct cmdq_item *item, struct move_role *r, const char *folder,
    char **cause)
{
	char	**argv;
	int	  argc, rc;

	argv = move_new_argv(r, folder, &argc);
	rc = move_respawn_words(item, r->wp, argc, argv, cause);
	cmd_free_argv(argc, argv);
	return (rc);
}

/* The readiness the move told for role (ordos.toml's, by the command role). */
static enum started_readiness
move_readiness(struct args *args, const char *role)
{
	if (move_named(args, 't', role))
		return (STARTED_READY_TOLD);
	if (move_named(args, 'C', role))
		return (STARTED_READY_CONNECTED);
	return (STARTED_READY_STARTED);
}

/*
 * When one running copy counts as up once moved: as its own start declared,
 * since a role may have several starts that differ (feed's listener is up once
 * it connects, its views once started). A copy the world started outside panes
 * by its start's record; a system window's pane by the readiness its start
 * marked it with (@ordos-readiness, at-programs.c); else as the move is told
 * for the role.
 */
static enum started_readiness
move_readiness_of(struct args *args, struct move_role *r)
{
	struct options_entry	*o;
	const char		*s;
	uint64_t		 id;
	enum started_readiness	 was;

	if (r->wp != NULL &&
	    (o = options_get_only(r->wp->options, "@ordos-readiness")) != NULL) {
		s = options_get_string(r->wp->options, "@ordos-readiness");
		if (strcmp(s, "told") == 0)
			return (STARTED_READY_TOLD);
		if (strcmp(s, "connected") == 0)
			return (STARTED_READY_CONNECTED);
		if (strcmp(s, "started") == 0)
			return (STARTED_READY_STARTED);
	}
	if (r->wp == NULL && started_instance(r->pid, &id, &was))
		return (was);
	return (move_readiness(args, (r)->role));
}

/*
 * A role outcome for the answer and, for a person, a line: for a new copy that
 * ended, its exit and the last of its output; the new copy's pid once known.
 */
/* A role's answer in the world's log. */
static void
move_log_outcome(const char *role, pid_t pid, const char *outcome,
    const char *reason, pid_t new_pid)
{
	char	old[32], new[32];

	xsnprintf(old, sizeof old, "%ld", (long)pid);
	xsnprintf(new, sizeof new, "%ld", (long)new_pid);
	log_event("move answered", "role", role, "pid", old, "outcome", outcome,
	    "new_pid", new_pid > 0 ? new : NULL, "reason", reason,
	    (char *)NULL);
}

static void
move_outcome_of(struct cmdq_item *item, At__MoveAnswer *m, const char *role,
    pid_t pid, At__MoveOutcome outcome, const char *reason, long long exit,
    const char *output, pid_t new_pid, At__RoleRestored restored)
{
	At__RoleMove	*rm;
	static const char *names[] = { "unchanged", "moved", "kept", "failed",
	    "pending" };
	size_t		 i;

	/*
	 * A role the old build answered pending (the sessions role moved
	 * first) is completed in place by the build that started it.
	 */
	rm = NULL;
	for (i = 0; i < m->n_roles; i++) {
		if (m->roles[i]->outcome == AT__MOVE_OUTCOME__MOVE_PENDING &&
		    m->roles[i]->pid == (uint32_t)pid &&
		    strcmp(m->roles[i]->role, role) == 0) {
			rm = m->roles[i];
			/* An unpacked empty string is protobuf-c's own. */
			if (rm->reason != protobuf_c_empty_string)
				free(rm->reason);
			if (rm->output != protobuf_c_empty_string)
				free(rm->output);
			break;
		}
	}
	if (rm == NULL) {
		rm = xcalloc(1, sizeof *rm);
		at__role_move__init(rm);
		rm->role = xstrdup(role);
		rm->version = xstrdup("");
		m->roles = xreallocarray(m->roles, m->n_roles + 1,
		    sizeof *m->roles);
		m->roles[m->n_roles++] = rm;
	}
	rm->outcome = outcome;
	rm->reason = xstrdup(reason != NULL ? reason : "");
	rm->pid = (uint32_t)pid;
	rm->exit = exit;
	rm->output = xstrdup(output != NULL ? output : "");
	rm->new_pid = new_pid > 0 ? (uint32_t)new_pid : 0;
	rm->restored = restored;
	/*
	 * In the world's log too, beside its "move pending": without it the log
	 * showed what each role waited for and never that it came, so a move
	 * held in the sessions role's hand-over read as one held on its roles.
	 */
	move_log_outcome(role, pid, names[outcome], reason, new_pid);
	/* Completed after the sessions role's own move: no command waits here. */
	if (item == NULL)
		return;
	cmdq_print(item, "%s %ld %s%s%s", role, (long)pid, names[outcome],
	    reason != NULL ? ": " : "", reason != NULL ? reason : "");
	if (output != NULL && *output != '\0')
		cmdq_print(item, "%s", output);
	if (restored == AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING)
		cmdq_print(item, "%s: its old build's copy runs again", role);
	else if (restored == AT__ROLE_RESTORED__ROLE_RESTORED_FAILED)
		cmdq_print(item, "%s: its old build's copy failed too", role);
}

static void
move_outcome(struct cmdq_item *item, At__MoveAnswer *m, struct move_role *r,
    At__MoveOutcome outcome, const char *reason)
{
	move_outcome_of(item, m, r->role, r->pid, outcome, reason, 0, NULL, 0,
	    AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
}

/* Start a window from file with the words it ran with. */
static int
move_start_window(const char *file, int argc, char **argv)
{
	char	**words = cmd_copy_argv(argc, argv);
	int	  ok;
	pid_t	  pid;
	char	 *cause = NULL;

	free(words[0]);
	words[0] = xstrdup(file);
	ok = start_program_role(argc, words, &pid, &cause);
	if (!ok)
		log_message("move: can't start a window", "why", cause, (char *)NULL);
	free(cause);
	cmd_free_argv(argc, words);
	return (ok);
}

/* How long a changed window's notice waits before it moves, in seconds. */
#define MOVE_NOTICE_SECONDS 30

/* A move in progress: waiting for its windows' notices, then finished. */
struct move_run {
	struct cmdq_item	*item;
	At__MoveAnswer		*m;
	char			*folder;
	char			*exe;
	int			 sessions;	/* the sessions role moves too */
	pid_t			 sessions_pid;
	u_int			 waiting;	/* notices not answered yet */
	struct evbuffer		*start;		/* windows to start, a line each */
	TAILQ_HEAD(, move_pending) pendings;	/* new copies not yet up */
	u_int			 pending;
	int			 in_exec;	/* move-world has not returned yet */
	int			 scheduled;	/* a check is due */
	int			 continued;	/* after the sessions role's move */
	TAILQ_ENTRY(move_run)	 entry;
};
/* The moves in progress, for what a role told Moving starts (server_move_start_asked). */
static TAILQ_HEAD(, move_run) move_runs = TAILQ_HEAD_INITIALIZER(move_runs);

/*
 * A move whose answer had pending roles, completed by the sessions role that
 * runs after it (server_move_continue): its whole answer once no role is
 * pending, and the wait-moves waiting for that: a command's (item), or a
 * tool's WaitMove (cb), which upgrade-server carries with its connection.
 */
struct move_waiter {
	uint64_t			 id;
	struct cmdq_item		*item;
	server_move_wait_cb		 cb;
	void				*data;
	TAILQ_ENTRY(move_waiter)	 entry;
};
static uint64_t		 move_last_id;
static At__MoveAnswer	*move_last;	/* its answer */
static int		 move_last_done;
/* This build has handed its move to upgrade-server, which hasn't failed. */
static int		 move_handing_over;
static TAILQ_HEAD(, move_waiter) move_waiters =
    TAILQ_HEAD_INITIALIZER(move_waiters);

/* The option the old build hands its partial answer over in: "<move> <hex>". */
#define MOVE_ANSWER_OPTION "@ordos-move-answer"
/* The world's last move number, carried by upgrade-server with the options. */
#define MOVE_ID_OPTION "@ordos-move-id"

/*
 * A changed role whose new copy the move waits on (kb
 * ordos-move-moved-means-running): moved once it is up as its ordos.toml
 * declares (told, connected, or started), failed with its exit and output if
 * it ends first, and then its old copy starts again from the old build, which
 * is still the world's (move_fail).
 */
enum move_pending_kind {
	MOVE_PENDING_PANE,		/* respawned in its pane */
	MOVE_PENDING_BACKGROUND,	/* restarted outside panes */
	MOVE_PENDING_ITSELF,		/* moves itself on Moving */
	MOVE_PENDING_WINDOW,		/* a window, once its notice says so */
	MOVE_PENDING_RESIDENT		/* a menu resident, once it says it serves */
};
struct move_pending {
	struct move_run		*run;
	char			*role;
	pid_t			 pid;		/* the copy the move found */
	enum move_pending_kind	 kind;
	enum started_readiness	 readiness;	/* as its ordos.toml declares */
	u_int			 pane;		/* its pane, + 1 */
	int			 remain;	/* the pane's remain-on-exit, + 1 */
	int			 argc;		/* a restart's new words */
	char			**argv;
	int			 old_argc;	/* the words it ran with */
	char			**old_argv;
	pid_t			 new_pid;
	uint64_t		 new_id;
	int			 restoring;	/* its old copy is starting again */
	int			 coming;	/* a window not started yet */
	int			 lost;		/* and that failed too */
	char			*reason;	/* why the new copy failed */
	char			*waiting;	/* what it waits for, since when */
	time_t			 since;		/* the move has waited on it since */
	/*
	 * A role told Moving: the instances it has started since, to move it
	 * (its movers: at-claude's update), still running.
	 */
	uint64_t		*movers;
	u_int			 nmovers;
	long long		 exit;
	char			*output;
	int			 done;
	TAILQ_ENTRY(move_pending) entry;
};

static void	move_fail(struct move_pending *, const char *, long long,
		    const char *, pid_t);

/*
 * Windows the move has decided to start and not started yet (each waits for the
 * one it replaces to end): raise-window waits for them rather than starting one
 * of its own.
 */
static u_int	move_windows_coming;

int
server_move_window_coming(void)
{
	return (move_windows_coming != 0);
}

/* A coming window has started, or come to nothing. */
static void
move_window_came(struct move_pending *mp)
{
	if (mp->kind != MOVE_PENDING_WINDOW || !mp->coming)
		return;
	mp->coming = 0;
	if (--move_windows_coming == 0)
		raise_window_settled();
}

/* A changed window's notice: the sessions role's own menu on that window. */
struct move_notice {
	struct move_run		*run;
	struct client		*c;
	char			*role;
	pid_t			 pid;
	char			*words;		/* the new window's, tab-separated */
	int			 argc;		/* the same, as words */
	char			**argv;
	int			 old_argc;	/* the old build's window again */
	char			**old_argv;
	struct event		 timer;
	int			 open;		/* its menu is shown */
	int			 timed_out;
};

/* What a notice's answer does: an item's key, or none (UINT_MAX). */
enum move_notice_answer {
	MOVE_NOTICE_MOVE,
	MOVE_NOTICE_KEEP,
};

/*
 * The decision (unit-tested through the world): Enter moves now; Esc, or the
 * menu closed with q or C-c while its window stays, keeps the old window until
 * it closes; running out of time moves; a window that has gone moves (its next
 * start is the new build).
 */
static enum move_notice_answer
move_notice_decide(key_code key, int chosen, int timed_out, int window_gone)
{
	if (timed_out || window_gone)
		return (MOVE_NOTICE_MOVE);
	if (chosen && key == '\r')
		return (MOVE_NOTICE_MOVE);
	return (MOVE_NOTICE_KEEP);
}

/* The words a window is started again with: behind when the old one was. */
static char *
move_window_words(int argc, char **argv, int behind)
{
	struct evbuffer	*evb = evbuffer_new();
	char		*words;
	int		 i, has = 0;

	for (i = 0; i < argc; i++) {
		if (strcmp(argv[i], "--behind") == 0) {
			has = 1;
			if (!behind)
				continue;
		}
		evbuffer_add_printf(evb, "%s%s", i == 0 ? "" : "\t", argv[i]);
	}
	if (behind && !has)
		evbuffer_add_printf(evb, "\t--behind");
	words = xstrndup((const char *)EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
	evbuffer_free(evb);
	return (words);
}

/* Tab-separated words as an argument vector. */
static char **
move_tab_argv(const char *words, int *argc)
{
	char	*copy = xstrdup(words), *word = copy, *end, **argv = NULL;

	*argc = 0;
	while (word != NULL) {
		if ((end = strchr(word, '\t')) != NULL)
			*end++ = '\0';
		argv = xreallocarray(argv, *argc + 2, sizeof *argv);
		argv[(*argc)++] = xstrdup(word);
		argv[*argc] = NULL;
		word = end;
	}
	free(copy);
	return (argv);
}

static void	move_finish(struct move_run *);
static void	move_check(struct move_run *);
static void	move_window_pending(struct move_run *, struct move_notice *);

/* A notice is answered: the window moves or stays, and the move goes on. */
static void
move_notice_done(struct move_notice *mn, enum move_notice_answer answer)
{
	struct move_run		*run = mn->run;
	struct cmdq_item	*item = run->item;
	struct move_role	 r;

	memset(&r, 0, sizeof r);
	r.role = mn->role;
	r.pid = mn->pid;
	if (event_initialized(&mn->timer))
		evtimer_del(&mn->timer);
	server_add_message("move: %s's notice answered: %s", mn->c->name,
	    answer == MOVE_NOTICE_MOVE ? "it moves" : "it is kept");
	if (answer == MOVE_NOTICE_MOVE) {
		if (~mn->c->flags & CLIENT_DEAD) {
			mn->c->exit_type = CLIENT_EXIT_REPLACED;
			mn->c->flags |= CLIENT_EXIT;
		}
		if (run->sessions) {
			/*
			 * The new build starts it once the sessions role has
			 * moved (server_move_restored); this one has answered
			 * the move by then.
			 */
			evbuffer_add_printf(run->start, "%ld\t%s\n",
			    (long)mn->pid, mn->words);
			move_outcome(run->item, run->m, &r,
			    AT__MOVE_OUTCOME__MOVE_PENDING,
			    "the new build starts it after the sessions role's "
			    "move; wait-move answers it");
		} else
			move_window_pending(run, mn);
	} else {
		move_outcome(run->item, run->m, &r,
		    AT__MOVE_OUTCOME__MOVE_KEPT,
		    "kept: it stays on its build until it is closed");
	}
	server_client_unref(mn->c);
	free(mn->role);
	free(mn->words);
	cmd_free_argv(mn->argc, mn->argv);
	cmd_free_argv(mn->old_argc, mn->old_argv);
	free(mn);
	(void)item;
	run->waiting--;
	move_check(run);
}

/*
 * The move ends once every notice is answered and every new copy is up or has
 * failed: move_finish frees the run, so its item is read first.
 */
static void
move_check(struct move_run *run)
{
	struct cmdq_item	*item = run->item;

	if (run->in_exec || run->waiting != 0 || run->pending != 0)
		return;
	move_finish(run);
	if (item != NULL)
		cmdq_continue(item);
}

static void
move_check_due(__unused int fd, __unused short events, void *data)
{
	struct move_run	*run = data;

	run->scheduled = 0;
	move_check(run);
}

/* Check the move once the caller (a watch being told) is done with it. */
static void
move_check_later(struct move_run *run)
{
	if (run->in_exec || run->scheduled)
		return;
	run->scheduled = 1;
	event_once(-1, EV_TIMEOUT, move_check_due, run, NULL);
}

static struct move_pending *
move_pending_add(struct move_run *run, struct move_role *r,
    enum move_pending_kind kind, enum started_readiness readiness)
{
	struct move_pending	*mp;

	mp = xcalloc(1, sizeof *mp);
	mp->run = run;
	mp->role = xstrdup(r->role);
	mp->pid = r->pid;
	mp->kind = kind;
	mp->readiness = readiness;
	mp->since = time(NULL);
	mp->old_argc = r->argc;
	mp->old_argv = cmd_copy_argv(r->argc, r->argv);
	if (r->wp != NULL) {
		mp->pane = r->wp->id + 1;
		/* A new copy that dies leaves the pane, for its old copy. */
		mp->remain = (int)options_get_number(r->wp->options,
		    "remain-on-exit") + 1;
		options_set_number(r->wp->options, "remain-on-exit", 1);
	}
	TAILQ_INSERT_TAIL(&run->pendings, mp, entry);
	run->pending++;
	return (mp);
}

/*
 * mp's outcome is known: it is answered and the move goes on. A failed role
 * says what became of its old copy.
 */
static void
move_pending_done(struct move_pending *mp, At__MoveOutcome outcome,
    const char *reason, long long exit, const char *output, pid_t new_pid,
    At__RoleRestored restored)
{
	struct move_run	*run = mp->run;

	if (mp->done)
		return;
	mp->done = 1;
	started_unwatch(mp);
	move_window_came(mp);
	move_outcome_of(run->item, run->m, mp->role, mp->pid, outcome, reason,
	    exit, output, new_pid, restored);
	run->pending--;
	move_check_later(run);
}

/* The old copy's outcome: the move answers failed, with the new copy's why. */
static void
move_pending_restored(struct move_pending *mp, At__RoleRestored restored)
{
	mp->lost = (restored == AT__ROLE_RESTORED__ROLE_RESTORED_FAILED);
	move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED, mp->reason,
	    mp->exit, mp->output, mp->new_pid, restored);
}

static void	move_up(void *, const struct started_state *);

/*
 * A menu resident's replacement is up, or ended before it was: moved, or failed
 * with its exit, its old copy having served throughout.
 */
static void
move_resident_up(void *arg, int up, int exit)
{
	struct move_pending	*mp = arg;

	if (up) {
		move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_MOVED, NULL, 0,
		    NULL, mp->new_pid, AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
		return;
	}
	move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED,
	    "its new copy ended before it said it serves; the old copy serves on",
	    exit, "", mp->new_pid, AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
}
static void	move_restart(void *, const struct started_state *);

/*
 * A respawned or restarted role's copy, or a window waiting for its old one
 * to end, is pending until the world tells the move: up as its readiness
 * declares (told, connected, started), or its job's end. No clock fails it
 * (kb timer-where-event-exists); one that neither comes up nor ends leaves
 * the move pending, said here with since when, and the move's notice is what
 * tells a person (ordos.md 5.2).
 */
static int	move_itself_has_successor(struct move_pending *);

static void
move_pending_arm(struct move_pending *mp)
{
	const char	*up;
	char		*what, since[32];
	struct tm	*tm;

	if (mp->readiness == STARTED_READY_TOLD)
		up = "tell it is up";
	else if (mp->readiness == STARTED_READY_CONNECTED)
		up = "connect";
	else
		up = "start";
	if (mp->kind == MOVE_PENDING_WINDOW && mp->new_pid == 0)
		what = xstrdup("its old window to end");
	else if (mp->kind == MOVE_PENDING_ITSELF && !mp->restoring &&
	    !move_itself_has_successor(mp)) {
		if (mp->nmovers == 0) {
			xasprintf(&what, "its successor to %s; told Moving, it has "
			    "started nothing yet to move it", up);
		} else {
			xasprintf(&what, "its successor to %s, or the %u "
			    "program%s it started to move it to end without one",
			    up, mp->nmovers, mp->nmovers == 1 ? "" : "s");
		}
	} else
		xasprintf(&what, "its new copy to %s", up);
	if ((tm = localtime(&mp->since)) == NULL ||
	    strftime(since, sizeof since, "%H:%M:%S", tm) == 0)
		strlcpy(since, "?", sizeof since);
	free(mp->waiting);
	xasprintf(&mp->waiting, "pending since %s, waiting for %s", since, what);
	free(what);
	log_event("move pending", "role", mp->role, "waiting", mp->waiting,
	    (char *)NULL);
}

/*
 * Whether a role told Moving has a successor yet: its pane's next program, or
 * outside panes a successor in its instance (its process is no longer the
 * copy the move found).
 */
static int
move_itself_has_successor(struct move_pending *mp)
{
	uint64_t		id;
	enum started_readiness	readiness;

	if (mp->pane != 0)
		return (!started_expecting(mp));
	return (!started_instance(mp->pid, &id, &readiness));
}

/* Whether the copy of a role told Moving still runs. */
static int
move_itself_running(struct move_pending *mp)
{
	struct window_pane	*wp;

	if (mp->pane != 0) {
		wp = window_pane_find_by_id(mp->pane - 1);
		return (wp != NULL && wp->pid == mp->pid &&
		    (~wp->flags & PANE_EXITED));
	}
	return (move_alive(mp->pid));
}

/*
 * A role told Moving has nothing left moving it (every program it started for
 * that has ended, or one it asked for couldn't start) and no successor: its
 * move failed, with that program's exit and output, and its old copy carries
 * on, never having stopped (ordos.md 5.2). One whose old copy has ended too is
 * answered by that end instead (move_up).
 */
static void
move_itself_unmoved(struct move_pending *mp, const char *reason,
    long long exit, const char *output)
{
	if (mp->done || mp->restoring || mp->nmovers != 0)
		return;
	if (move_itself_has_successor(mp)) {
		/* What it started started its successor: the move waits on that. */
		move_pending_arm(mp);
		return;
	}
	if (!move_itself_running(mp))
		return;
	move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED, reason, exit,
	    output, 0, AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
}

/* What words a start ran, one line. */
static char *
move_words(int argc, char **argv)
{
	struct evbuffer	*evb = evbuffer_new();
	char		*words;
	int		 i;

	for (i = 0; i < argc; i++)
		evbuffer_add_printf(evb, "%s%s", i == 0 ? "" : " ", argv[i]);
	words = xstrndup((const char *)EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
	evbuffer_free(evb);
	return (words);
}

/* A program a role told Moving started to move it has ended. */
static void
move_mover_ended(void *arg, const struct started_state *ss)
{
	struct move_pending	*mp = arg;
	char			*words, *reason;
	u_int			 i;

	for (i = 0; i < mp->nmovers; i++) {
		if (mp->movers[i] == ss->id)
			break;
	}
	if (i == mp->nmovers)
		return;
	memmove(&mp->movers[i], &mp->movers[i + 1],
	    (mp->nmovers - i - 1) * sizeof *mp->movers);
	mp->nmovers--;
	if (mp->done || mp->restoring)
		return;
	words = move_words(ss->argc, ss->argv);
	xasprintf(&reason, "told Moving, it started %s (pid %ld) to move it, "
	    "which %s without starting its successor; its old copy carries on",
	    words, (long)ss->pid, ss->how);
	log_event("move mover ended", "role", mp->role, "words", words,
	    "how", ss->how, (char *)NULL);
	if (mp->nmovers != 0)
		move_pending_arm(mp);
	else
		move_itself_unmoved(mp, reason, ss->exit, ss->output);
	free(reason);
	free(words);
}

/*
 * Process caller, a tool's, asked the world to start a program (instance id),
 * or the start failed (id 0, why in cause). If caller is a role told Moving
 * whose move waits on it, or a program it started to move it, the start is
 * part of its move (at-claude's update, and what that starts): the move waits
 * for each such program to end, and a role left with none running and no
 * successor has failed to move (move_itself_unmoved). Anything such a role
 * starts while told Moving counts, as nothing else marks a start as its move.
 */
void
server_move_start_asked(pid_t caller, uint64_t id, const char *cause)
{
	struct move_run		*run;
	struct move_pending	*mp;
	uint64_t		 mover;
	enum started_readiness	 readiness;
	char			*reason;
	u_int			 i;
	int			 ours;

	TAILQ_FOREACH(run, &move_runs, entry) {
		TAILQ_FOREACH(mp, &run->pendings, entry) {
			if (mp->kind != MOVE_PENDING_ITSELF || mp->done ||
			    mp->restoring)
				continue;
			ours = (caller == mp->pid);
			for (i = 0; !ours && i < mp->nmovers; i++) {
				if (started_instance(caller, &mover,
				    &readiness) && mover == mp->movers[i])
					ours = 1;
			}
			if (!ours)
				continue;
			if (id == 0) {
				xasprintf(&reason, "told Moving, it asked the world "
				    "to start a program to move it, which couldn't "
				    "start: %s; its old copy carries on", cause);
				move_itself_unmoved(mp, reason, 0, "");
				free(reason);
				return;
			}
			mp->movers = xreallocarray(mp->movers, mp->nmovers + 1,
			    sizeof *mp->movers);
			mp->movers[mp->nmovers++] = id;
			move_pending_arm(mp);
			/* One that has ended already is told now. */
			started_watch(id, STARTED_WATCH_END, 0, move_mover_ended,
			    mp);
			return;
		}
	}
}

/* Start words for mp outside panes, watched up: 0, or -1 with why. */
static int
move_pending_start(struct move_pending *mp, int argc, char **argv,
    char **cause)
{
	struct environ	*env;
	uint64_t	 id;
	pid_t		 pid;
	int		 rc;

	/* A role draws even before the config ends: TERM, COLORTERM. */
	env = environ_for_session(NULL, 0);
	rc = started_start(argc, argv, 1, NULL, env, 0, mp->readiness, 0, 0, &pid,
	    &id, cause);
	environ_free(env);
	if (rc != 0)
		return (-1);
	if (!mp->restoring) {
		mp->new_pid = pid;
		mp->new_id = id;
	}
	move_window_came(mp);
	move_pending_arm(mp);
	started_watch(id, STARTED_WATCH_UP, 0, move_up, mp);
	return (0);
}

/*
 * mp's new copy failed: the world's build is still the old one (a move with a
 * failed role records none), so the role's old copy starts again from it with
 * the words it ran with (hub, from ordos.md 5.2 and 5.3): in its pane, or
 * outside panes once the new copy has ended. A role that moves itself and whose
 * successor failed carries on by itself (reverted).
 */
static void	move_restore(int, short, void *);

static void
move_fail(struct move_pending *mp, const char *reason, long long exit,
    const char *output, pid_t new_pid)
{
	if (mp->done || mp->restoring)
		return;
	/*
	 * Nothing older to start again: a window the new build started after
	 * the sessions role's own move has no older build left to come from.
	 */
	if (mp->old_argc == 0 && mp->pane == 0) {
		move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED, reason, exit,
		    output, new_pid, AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
		return;
	}
	mp->restoring = 1;
	mp->reason = xstrdup(reason);
	mp->exit = exit;
	mp->output = xstrdup(output != NULL ? output : "");
	mp->new_pid = new_pid;
	started_unwatch(mp);
	/*
	 * Once what told of the failure (the dead copy's exit, its pane's end)
	 * is done with: the pane is held (remain-on-exit) until then.
	 */
	event_once(-1, EV_TIMEOUT, move_restore, mp, NULL);
}

/* Start mp's old copy again from the old build (move_fail). */
static void
move_restore(__unused int fd, __unused short events, void *data)
{
	struct move_pending	*mp = data;
	struct window_pane	*wp;
	char			*cause = NULL;

	if (mp->done)
		return;
	if (mp->pane != 0) {
		wp = window_pane_find_by_id(mp->pane - 1);
		if (wp == NULL) {
			move_pending_restored(mp,
			    AT__ROLE_RESTORED__ROLE_RESTORED_FAILED);
			return;
		}
		started_expect_pane(wp, mp->readiness, move_up, mp);
		if (move_respawn_words(mp->run->item, wp, mp->old_argc,
		    mp->old_argv, &cause) != 0) {
			free(cause);
			move_pending_restored(mp,
			    AT__ROLE_RESTORED__ROLE_RESTORED_FAILED);
			return;
		}
		move_pending_arm(mp);
		return;
	}
	/* Outside panes: once the new copy has ended (it holds what its role holds). */
	if (mp->new_id != 0) {
		switch (started_watch(mp->new_id, STARTED_WATCH_END, 0, move_restart,
		    mp)) {
		case 0:
			started_stop(mp->new_pid);
			return;
		case 1:
			/* It had ended: move_restart has started the old copy. */
			return;
		}
	}
	if (move_pending_start(mp, mp->old_argc, mp->old_argv, &cause) != 0) {
		free(cause);
		move_pending_restored(mp, AT__ROLE_RESTORED__ROLE_RESTORED_FAILED);
	}
}

/* A watch on mp's copy is told: it is up, or it ended first. */
static void
move_up(void *arg, const struct started_state *ss)
{
	struct move_pending	*mp = arg;
	char			*reason;

	if (mp->done)
		return;
	if (mp->restoring) {
		move_pending_restored(mp, ss->ended ?
		    AT__ROLE_RESTORED__ROLE_RESTORED_FAILED :
		    AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
		return;
	}
	if (!ss->ended) {
		move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_MOVED, NULL, 0, NULL,
		    ss->pid, AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
		return;
	}
	if (ss->reverted) {
		xasprintf(&reason, "its new copy %s before it was up; its old copy "
		    "carries on", ss->how);
		move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED, reason,
		    ss->exit, ss->output, ss->pid,
		    AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
		free(reason);
		return;
	}
	if (ss->pid == mp->pid)
		xasprintf(&reason, "it %s before a new copy started", ss->how);
	else
		xasprintf(&reason, "its new copy %s before it was up", ss->how);
	move_fail(mp, reason, ss->exit, ss->output,
	    ss->pid == mp->pid ? 0 : ss->pid);
	free(reason);
}

/*
 * A restarted role's copy has ended: the new build's starts (or, restoring,
 * the old build's again).
 */
static void
move_restart(void *arg, __unused const struct started_state *ss)
{
	struct move_pending	*mp = arg;
	char			*cause = NULL;

	if (mp->done)
		return;
	if (mp->restoring) {
		if (move_pending_start(mp, mp->old_argc, mp->old_argv,
		    &cause) != 0) {
			free(cause);
			move_pending_restored(mp,
			    AT__ROLE_RESTORED__ROLE_RESTORED_FAILED);
		}
		return;
	}
	if (move_pending_start(mp, mp->argc, mp->argv, &cause) != 0) {
		move_fail(mp, cause, 0, "", 0);
		free(cause);
	}
}

/*
 * A window whose notice says it moves: its new build's window starts once the
 * old one has ended (it holds the world's one-window claim until then, and a
 * window started before would hand itself to it and end), and it has moved
 * once it connects (kb ordos-move-moved-means-running). One that ends first
 * is failed, and the old build's window starts again (move_fail).
 */
static void
move_window_pending_words(struct move_run *run, const char *role, pid_t pid,
    int argc, char **argv, int old_argc, char **old_argv)
{
	struct move_role	 r;
	struct move_pending	*mp;

	memset(&r, 0, sizeof r);
	r.role = (char *)role;
	r.pid = pid;
	r.argc = old_argc;
	r.argv = old_argv;
	mp = move_pending_add(run, &r, MOVE_PENDING_WINDOW,
	    STARTED_READY_CONNECTED);
	mp->coming = 1;
	move_windows_coming++;
	mp->argv = cmd_copy_argv(argc, argv);
	mp->argc = argc;
	move_pending_arm(mp);
	switch (pid > 0 ? started_watch_end_pid(pid, move_restart, mp) : 1) {
	case 0:
		break;
	case -1:
		log_debug("move: can't watch window %ld end; starting its "
		    "new one now", (long)pid);
		/* FALLTHROUGH */
	default:
		move_restart(mp, NULL);
		break;
	}
}

static void
move_window_pending(struct move_run *run, struct move_notice *mn)
{
	move_window_pending_words(run, mn->role, mn->pid, mn->argc, mn->argv,
	    mn->old_argc, mn->old_argv);
}

/* Forget every pending role of run, each pane's remain-on-exit as it was. */
static void
move_pendings_free(struct move_run *run)
{
	struct move_pending	*mp;
	struct window_pane	*wp;

	while ((mp = TAILQ_FIRST(&run->pendings)) != NULL) {
		TAILQ_REMOVE(&run->pendings, mp, entry);
		started_unwatch(mp);
		move_window_came(mp);
		if (mp->pane != 0 &&
		    (wp = window_pane_find_by_id(mp->pane - 1)) != NULL) {
			options_set_number(wp->options, "remain-on-exit",
			    mp->remain - 1);
			/* Dead with nothing running again, it goes as it would have. */
			if (mp->lost && (wp->flags & PANE_EXITED) &&
			    mp->remain == 1)
				server_destroy_pane(wp, 1);
		}
		cmd_free_argv(mp->argc, mp->argv);
		cmd_free_argv(mp->old_argc, mp->old_argv);
		free(mp->movers);
		free(mp->reason);
		free(mp->waiting);
		free(mp->output);
		free(mp->role);
		free(mp);
	}
}

/*
 * Restart a role outside panes that is not moving itself: its old copy is
 * ended (its job) and, once it has, the new build's starts: the role may hold
 * something only one copy can (strip-owner's pipe), and nothing says which
 * roles hold nothing, so the old copy ends first. 0, or -1 when the world has
 * no record of it.
 */
static int
move_restart_role(struct move_run *run, struct move_role *r,
    enum started_readiness readiness)
{
	struct move_pending	*mp;
	uint64_t		 id;
	enum started_readiness	 was;

	if (!started_instance(r->pid, &id, &was))
		return (-1);
	mp = move_pending_add(run, r, MOVE_PENDING_BACKGROUND, readiness);
	mp->argv = move_new_argv(r, run->folder, &mp->argc);
	if (started_watch(id, STARTED_WATCH_END, 0, move_restart, mp) == 0)
		started_stop(r->pid);
	return (0);
}

static void
move_notice_choice(__unused struct menu *menu, u_int idx, key_code key,
    void *data)
{
	struct move_notice	*mn = data;
	int			 gone;

	mn->open = 0;
	gone = (mn->c->flags & (CLIENT_DEAD|CLIENT_EXIT)) != 0;
	move_notice_done(mn, move_notice_decide(key, idx != UINT_MAX,
	    mn->timed_out, gone));
}

static void
move_notice_timer(__unused int fd, __unused short events, void *data)
{
	struct move_notice	*mn = data;

	mn->timed_out = 1;
	if (mn->open)
		server_client_clear_overlay(mn->c);	/* answers it */
	else
		move_notice_done(mn, MOVE_NOTICE_MOVE);
}

/* Show a changed window its notice; its answer comes back to the run. */
static void
move_notice_show(struct move_run *run, struct move_role *r, u_int seconds,
    int behind)
{
	struct move_notice	*mn;
	struct menu		*menu;
	struct menu_item	 mi;
	struct client		*c = r->c;
	struct timeval		 tv = { .tv_sec = seconds };
	u_int			 w, h, px, py;
	char			*title, *line, *words;
	int			 argc;
	char			**argv;

	mn = xcalloc(1, sizeof *mn);
	mn->run = run;
	mn->c = c;
	c->references++;
	mn->role = xstrdup(r->role);
	mn->pid = r->pid;
	argv = move_new_argv(r, run->folder, &argc);
	/* A window is always the new build's ordos, whatever its process was. */
	free(argv[0]);
	argv[0] = xstrdup(run->exe);
	mn->words = move_window_words(argc, argv, behind);
	cmd_free_argv(argc, argv);
	mn->argv = move_tab_argv(mn->words, &mn->argc);
	/* And the old build's, should the new one fail (move_fail). */
	argv = move_new_argv(r, r->folder, &argc);
	words = move_window_words(argc, argv, behind);
	cmd_free_argv(argc, argv);
	mn->old_argv = move_tab_argv(words, &mn->old_argc);
	free(words);
	run->waiting++;

	xasprintf(&title, " This window moves to a new build in %u seconds ",
	    seconds);
	menu = menu_create(title);
	free(title);
	memset(&mi, 0, sizeof mi);
	mi.key = KEYC_NONE;
	xasprintf(&line, "-Your sessions and windows keep running.");
	mi.name = line;
	menu_add_item(menu, &mi, NULL, c, NULL);
	free(line);
	menu_add_item(menu, NULL, NULL, c, NULL);
	mi.name = "Move now";
	mi.key = '\r';
	menu_add_item(menu, &mi, NULL, c, NULL);
	mi.name = "Keep this window until it closes";
	mi.key = '\033';
	menu_add_item(menu, &mi, NULL, c, NULL);
	w = menu->width + 4;
	h = menu->count + 2;
	px = (c->tty.sx > w ? (c->tty.sx - w) / 2 : 0);
	py = (c->tty.sy > h ? (c->tty.sy - h) / 2 : 0);
	evtimer_set(&mn->timer, move_notice_timer, mn);
	if (menu_display(menu, 0, 0, NULL, px, py, c, BOX_LINES_DEFAULT, NULL,
	    NULL, NULL, NULL, move_notice_choice, mn) != 0) {
		/* Too small to show it: the time still runs out and it moves. */
		menu_free(menu);
	} else
		mn->open = 1;
	server_add_message("move: %s's notice shows for %u seconds; it comes "
	    "back %s", c->name, seconds, behind ? "behind" : "in front");
	evtimer_add(&mn->timer, &tv);
}

/*
 * The move's end: windows start (now, or by the new build once the sessions
 * role has moved), the sessions role moves last, and the move is answered.
 */
/* The pending roles of m failed: the sessions role didn't move. */
static void
move_unpend(At__MoveAnswer *m, const char *why)
{
	struct options_entry	*o;
	char			 self[4096];
	size_t			 i;

	for (i = 0; i < m->n_roles; i++) {
		if (m->roles[i]->outcome != AT__MOVE_OUTCOME__MOVE_PENDING)
			continue;
		m->roles[i]->outcome = AT__MOVE_OUTCOME__MOVE_FAILED;
		if (m->roles[i]->reason != protobuf_c_empty_string)
			free(m->roles[i]->reason);
		xasprintf(&m->roles[i]->reason, "the sessions role did not move "
		    "(%s); this build's copy starts again", why);
	}
	/* The windows told to go come back from this build. */
	o = options_get_only(global_options, MOVE_WINDOW_OPTION);
	if (o != NULL && start_program_self(self, sizeof self) == 0) {
		server_move_start_windows(options_get_string(global_options,
		    MOVE_WINDOW_OPTION), strlen(options_get_string(global_options,
		    MOVE_WINDOW_OPTION)), self);
	}
	if (o != NULL)
		options_remove_or_default(o, -1, NULL);
}

/* Hand m to the build the sessions role moves to (upgrade-server's options). */
static void
move_save_answer(At__MoveAnswer *m)
{
	size_t		 size, i;
	uint8_t		*packed;
	char		*hex;

	size = at__move_answer__get_packed_size(m);
	packed = xmalloc(size + 1);
	at__move_answer__pack(m, packed);
	hex = xmalloc(size * 2 + 1);
	for (i = 0; i < size; i++)
		snprintf(hex + i * 2, 3, "%02x", packed[i]);
	hex[size * 2] = '\0';
	options_set_string(global_options, MOVE_ANSWER_OPTION, 0, "%llu %s",
	    (unsigned long long)m->move, hex);
	free(hex);
	free(packed);
}

/* The answer an older build of this world handed over, or NULL; its move in *id. */
static At__MoveAnswer *
move_take_answer(uint64_t *id)
{
	struct options_entry	*o;
	const char		*text, *hex;
	At__MoveAnswer		*m;
	uint8_t			*packed;
	size_t			 size, i;
	u_int			 byte;

	o = options_get_only(global_options, MOVE_ANSWER_OPTION);
	if (o == NULL)
		return (NULL);
	text = options_get_string(global_options, MOVE_ANSWER_OPTION);
	*id = strtoull(text, NULL, 10);
	hex = strchr(text, ' ');
	m = NULL;
	if (hex != NULL && (strlen(hex + 1) % 2) == 0) {
		hex++;
		size = strlen(hex) / 2;
		packed = xmalloc(size + 1);
		for (i = 0; i < size; i++) {
			sscanf(hex + i * 2, "%2x", &byte);
			packed[i] = (uint8_t)byte;
		}
		m = at__move_answer__unpack(NULL, size, packed);
		free(packed);
	}
	options_remove_or_default(o, -1, NULL);
	return (m);
}

/* A copy of m: an answer is the connection's once given (at_glue_answer_move). */
static At__MoveAnswer *
move_copy_answer(At__MoveAnswer *m)
{
	At__MoveAnswer	*copy;
	uint8_t		*packed;
	size_t		 size;

	size = at__move_answer__get_packed_size(m);
	packed = xmalloc(size + 1);
	at__move_answer__pack(m, packed);
	copy = at__move_answer__unpack(NULL, size, packed);
	free(packed);
	return (copy);
}

/*
 * Answer the wait-moves waiting for the last move's whole answer; one for
 * another move (carried for a move whose answer didn't reach this build) is
 * answered why.
 */
static void
move_answer_waiters(void)
{
	struct move_waiter	*mw;
	char			*why = NULL;

	while ((mw = TAILQ_FIRST(&move_waiters)) != NULL) {
		TAILQ_REMOVE(&move_waiters, mw, entry);
		if (move_last == NULL || mw->id != move_last_id) {
			xasprintf(&why, "move %llu's answer did not reach this "
			    "sessions role", (unsigned long long)mw->id);
		}
		if (mw->item != NULL) {
			if (why != NULL)
				cmdq_error(mw->item, "%s", why);
			else {
				at_glue_answer_move(mw->item,
				    move_copy_answer(move_last));
			}
			cmdq_continue(mw->item);
		} else if (why != NULL)
			mw->cb(mw->data, NULL, why);
		else
			mw->cb(mw->data, move_copy_answer(move_last), NULL);
		free(why);
		why = NULL;
		free(mw);
	}
}

/*
 * A tool's WaitMove for move id: -1 if this build knows no such move (cause
 * set), 1 if its whole answer is known (*m set, the caller's), else 0 and
 * held: cb gets the answer, or why there is none, once the move is done. The
 * wait holds no command queue, so upgrade-server carries it with its tool's
 * connection (server_tool_upgrade_save) and the new build answers it.
 */
int
server_move_wait(uint64_t id, server_move_wait_cb cb, void *data,
    At__MoveAnswer **m, char **cause)
{
	if (move_last == NULL || move_last_id != id) {
		xasprintf(cause, "no move %llu is known to this sessions role",
		    (unsigned long long)id);
		return (-1);
	}
	if (move_last_done) {
		*m = move_copy_answer(move_last);
		return (1);
	}
	server_move_wait_carried(id, cb, data);
	return (0);
}

/*
 * A WaitMove the old build held, carried here with its connection: held for
 * its move, which this build learns once it has taken over
 * (server_move_restored).
 */
void
server_move_wait_carried(uint64_t id, server_move_wait_cb cb, void *data)
{
	struct move_waiter	*mw;

	mw = xcalloc(1, sizeof *mw);
	mw->id = id;
	mw->cb = cb;
	mw->data = data;
	TAILQ_INSERT_TAIL(&move_waiters, mw, entry);
}

/* A tool's held WaitMove whose connection has gone. */
void
server_move_wait_cancel(void *data)
{
	struct move_waiter	*mw, *mw1;

	TAILQ_FOREACH_SAFE(mw, &move_waiters, entry, mw1) {
		if (mw->item == NULL && mw->data == data) {
			TAILQ_REMOVE(&move_waiters, mw, entry);
			free(mw);
		}
	}
}

/* The last move's answer is the one this build has, done. */
static void
move_set_last(uint64_t id, At__MoveAnswer *m, int done)
{
	if (move_last != NULL)
		at__move_answer__free_unpacked(move_last, NULL);
	move_last_id = id;
	move_last = m;
	move_last_done = done;
}

static void
move_finish(struct move_run *run)
{
	struct move_role	 r;
	char			*cause = NULL;

	TAILQ_REMOVE(&move_runs, run, entry);

	/*
	 * Windows to start: by the new build once the sessions role has moved,
	 * else now (a window opened where the move was told, with none running).
	 */
	if (EVBUFFER_LENGTH(run->start) != 0) {
		if (run->sessions) {
			options_set_string(global_options, MOVE_WINDOW_OPTION, 0,
			    "%.*s", (int)EVBUFFER_LENGTH(run->start),
			    (const char *)EVBUFFER_DATA(run->start));
		} else
			server_move_start_windows(
			    (const char *)EVBUFFER_DATA(run->start),
			    EVBUFFER_LENGTH(run->start), run->exe);
	}
	if (run->continued) {
		/* Every role is answered: the move's whole answer is known. */
		move_last_done = 1;
		move_answer_waiters();
		move_pendings_free(run);
		evbuffer_free(run->start);
		free(run->folder);
		free(run->exe);
		free(run);
		return;
	}
	if (run->sessions) {
		memset(&r, 0, sizeof r);
		r.role = (char *)"sessions";
		r.pid = run->sessions_pid;
		if (server_upgrade_request(run->exe, &cause) != 0) {
			move_outcome(run->item, run->m, &r,
			    AT__MOVE_OUTCOME__MOVE_FAILED, cause);
			move_unpend(run->m, cause);
			free(cause);
		} else {
			/*
			 * Moved once the new build runs (kb
			 * ordos-move-moved-means-running): it answers this and
			 * the windows it starts. A WaitMove that reaches this
			 * build first is held here and carried there with its
			 * connection; if upgrade-server fails, this build
			 * answers it (server_move_upgrade_failed).
			 */
			move_outcome(run->item, run->m, &r,
			    AT__MOVE_OUTCOME__MOVE_PENDING,
			    "answered once the new build has taken over; "
			    "wait-move answers it");
			move_save_answer(run->m);
			move_set_last(run->m->move, move_copy_answer(run->m),
			    0);
			move_handing_over = 1;
		}
	}
	at_glue_answer_move(run->item, run->m);
	move_pendings_free(run);
	evbuffer_free(run->start);
	free(run->folder);
	free(run->exe);
	free(run);
}

static enum cmd_retval
cmd_move_world_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	const char		*folder = args_string(args, 0);
	const char		*place = args_get(args, 'w');
	struct move_roles	 mr;
	struct move_role	*r;
	struct move_run		*run;
	At__Moving		 moving = AT__MOVING__INIT;
	char			*cause, *words, *argv[5];
	u_int			 n, seconds = MOVE_NOTICE_SECONDS, windows = 0;
	int			 behind;
	struct move_pending	*mp;
	uint64_t		 id;
	enum started_readiness	 readiness;
	pid_t			 new_pid;

	if (place != NULL && strcmp(place, "front") != 0 &&
	    strcmp(place, "behind") != 0) {
		cmdq_error(item, "-w is front or behind, not %s", place);
		return (CMD_RETURN_ERROR);
	}
	if (args_has(args, 'n')) {
		seconds = args_strtonum(args, 'n', 1, 3600, &cause);
		if (cause != NULL) {
			cmdq_error(item, "notice %s", cause);
			free(cause);
			return (CMD_RETURN_ERROR);
		}
	}

	run = xcalloc(1, sizeof *run);
	run->item = item;
	run->m = xcalloc(1, sizeof *run->m);
	at__move_answer__init(run->m);
	run->m->build = xstrdup(folder);
	/* The move's number, for wait-move (carried with the options). */
	run->m->move = 1;
	if (options_get_only(global_options, MOVE_ID_OPTION) != NULL) {
		run->m->move += strtoull(options_get_string(global_options,
		    MOVE_ID_OPTION), NULL, 10);
	}
	options_set_string(global_options, MOVE_ID_OPTION, 0, "%llu",
	    (unsigned long long)run->m->move);
	run->folder = xstrdup(folder);
	run->start = evbuffer_new();
	TAILQ_INIT(&run->pendings);
	TAILQ_INSERT_TAIL(&move_runs, run, entry);
	run->in_exec = 1;
	xasprintf(&run->exe, "%s%c%s", folder, MOVE_SEP,
#ifdef _WIN32
	    "ordos.exe"
#else
	    "ordos"
#endif
	    );

	move_roles(&mr);
	for (n = 0; n < mr.n; n++) {
		r = &mr.list[n];
		if (r->c != NULL)
			windows++;
		if (!move_named(args, 'c', r->role))
			continue;
		if (strcmp(r->folder, folder) == 0) {
			move_outcome(item, run->m, r,
			    AT__MOVE_OUTCOME__MOVE_UNCHANGED, NULL);
			continue;
		}
		if (strcmp(r->role, "sessions") == 0) {
			run->sessions = 1;
			run->sessions_pid = r->pid;
			continue;
		}
		/*
		 * Holding something a person started (its ordos.toml's move =
		 * "keep", or started held): left on its build until it ends.
		 */
		if (move_named(args, 'k', r->role) || started_held(r->pid)) {
			move_outcome(item, run->m, r, AT__MOVE_OUTCOME__MOVE_KEPT,
			    "kept: it holds something a person started and stays "
			    "on its build until it ends");
			continue;
		}
		if (r->c != NULL) {
			/*
			 * A window: its notice first. It comes back where it
			 * was, behind if it didn't have the focus, unless the
			 * move is told (-w).
			 */
			if (place != NULL)
				behind = (strcmp(place, "behind") == 0);
			else
				behind = (~r->c->flags & CLIENT_FOCUSED) != 0;
			move_notice_show(run, r, seconds, behind);
			continue;
		}
		if (r->resident) {
			/*
			 * A menu resident: its replacement starts from the new
			 * build and is up once it says it serves; the old copy
			 * takes the menus until then (resident_move). Failing
			 * to start, or ending first, the old copy never
			 * stopped.
			 */
			mp = move_pending_add(run, r, MOVE_PENDING_RESIDENT,
			    STARTED_READY_TOLD);
			cause = NULL;
			new_pid = 0;
			if (resident_move(r->pid, folder, move_resident_up, mp,
			    &new_pid, &cause) != 0) {
				move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED,
				    cause, 0, NULL, 0,
				    AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
			} else {
				mp->new_pid = new_pid;
				move_pending_arm(mp);
			}
			free(cause);
			continue;
		}
		/*
		 * Moved only once its new copy is up (kb
		 * ordos-move-moved-means-running): the move waits on it.
		 */
		if (move_named(args, 'm', r->role)) {
			/*
			 * It moves itself at its own moment: a pane's by its
			 * pane's next program, one outside panes by its
			 * successor in the same instance.
			 */
			mp = move_pending_add(run, r, MOVE_PENDING_ITSELF,
			    move_readiness_of(args, r));
			if (r->wp != NULL) {
				started_expect_pane(r->wp, mp->readiness,
				    move_up, mp);
			}
			else if (!started_instance(r->pid, &id, &readiness)) {
				move_pending_done(mp, AT__MOVE_OUTCOME__MOVE_FAILED,
				    "the world has no record of starting it", 0, NULL,
				    0, AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
				continue;
			} else
				started_watch(id, STARTED_WATCH_UP, r->pid, move_up, mp);
			moving.folder = (char *)folder;
			moving.role = r->role;
			moving.exe = run->exe;
			if (server_tool_send_moving(r->pid, &moving) > 0) {
				move_pending_arm(mp);
				continue;
			}
			/* Not listening: a pane's is respawned, another restarted. */
			started_unwatch(mp);
			if (mp->pane != 0) {
				options_set_number(r->wp->options,
				    "remain-on-exit", mp->remain - 1);
			}
			run->pending--;
			TAILQ_REMOVE(&run->pendings, mp, entry);
			cmd_free_argv(mp->old_argc, mp->old_argv);
			free(mp->role);
			free(mp);
		}
		if (r->wp == NULL) {
			if (move_restart_role(run, r,
			    move_readiness_of(args, r)) != 0) {
				move_outcome(item, run->m, r,
				    AT__MOVE_OUTCOME__MOVE_FAILED,
				    "it runs outside a pane, is not listening for "
				    "Moving, and the world has no record of starting it");
			}
			continue;
		}
		mp = move_pending_add(run, r, MOVE_PENDING_PANE,
		    move_readiness_of(args, r));
		started_expect_pane(r->wp, mp->readiness, move_up, mp);
		cause = NULL;
		if (move_respawn(item, r, folder, &cause) != 0) {
			move_fail(mp, cause, 0, NULL, 0);
			free(cause);
		} else
			move_pending_arm(mp);
	}

	/*
	 * Told where the world's window goes (at-update, once its bridge has
	 * ended the old build's windows), and none is running: one starts there.
	 */
	if (place != NULL && windows == 0) {
		argv[0] = run->exe;
		argv[1] = (char *)"window";
		argv[2] = (char *)"--world";
		argv[3] = (char *)socket_label(socket_path);
		words = move_window_words(4, argv,
		    strcmp(place, "behind") == 0);
		evbuffer_add_printf(run->start, "0\t%s\n", words);
		free(words);
	}
	move_free(&mr);
	run->in_exec = 0;
	if (run->waiting != 0 || run->pending != 0)
		return (CMD_RETURN_WAIT);
	move_finish(run);
	return (CMD_RETURN_NORMAL);
}

/*
 * Windows waiting to start: each line the pid of the window it replaces (0 for
 * none), then its words, tab-separated. A window starts only once the one it
 * replaces has ended: the old one holds the world's one-window claim until it
 * exits, and a new one started before then would hand itself to it and end.
 */
struct move_starting {
	char		*lines;
	char		*exe;
	u_int		 waiting;	/* old windows not ended yet */
};

static void	move_start_now(struct move_starting *);

/* An old window has ended: once every one has, the new ones start. */
static void
move_start_ended(void *arg, __unused const struct started_state *ss)
{
	struct move_starting	*ms = arg;

	if (--ms->waiting == 0)
		move_start_now(ms);
}

static void
move_start_now(struct move_starting *ms)
{
	char			*copy, *line, *next, *tab, **argv;
	int			 argc;

	copy = xstrdup(ms->lines);
	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		if ((tab = strchr(line, '\t')) == NULL)
			continue;
		tab++;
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
		if (argc > 0 && !move_start_window(ms->exe, argc, argv))
			server_add_message("the move could not start the window");
		else if (argc > 0)
			server_add_message("move: the window started from %s",
			    ms->exe);
		cmd_free_argv(argc, argv);
	}
	free(copy);
	free(ms->lines);
	free(ms->exe);
	free(ms);
}

/* Start the windows in lines from exe, each once the window it replaces has ended. */
void
server_move_start_windows(const char *lines, size_t len, const char *exe)
{
	struct move_starting	*ms;

	char			*copy, *line, *next;
	long			 old;

	ms = xcalloc(1, sizeof *ms);
	ms->lines = xstrndup(lines, len);
	ms->exe = xstrdup(exe);
	/*
	 * Told as each old window ends (started_watch_end_pid), never asked on
	 * a timer (kb ordos-no-polling-between-our-pieces).
	 */
	ms->waiting = 1;
	copy = xstrdup(ms->lines);
	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		old = strtol(line, NULL, 10);
		if (old <= 0)
			continue;
		switch (started_watch_end_pid((pid_t)old, move_start_ended, ms)) {
		case 0:
			ms->waiting++;
			break;
		case -1:
			log_debug("move: can't watch window %ld end", old);
			break;
		}
	}
	free(copy);
	move_start_ended(ms, NULL);
}

/*
 * This build took over from another in a move: it completes the move's answer
 * the old build handed over (its sessions role moved, now that this build
 * runs) and starts the windows that waited for it, each moved once it
 * connects; wait-move reads the whole answer once none is pending. An older
 * build that handed over only the windows has them started as before.
 */
void
server_move_restored(void)
{
	struct options_entry	*o;
	struct move_run		*run;
	At__MoveAnswer		*m;
	uint64_t		 id = 0;
	char			 self[4096], *copy, *line, *next, *tab, **argv;
	const char		*lines;
	int			 argc;
	pid_t			 pid;
	size_t			 i;

	if (start_program_self(self, sizeof self) != 0)
		return;
	m = move_take_answer(&id);
	o = options_get_only(global_options, MOVE_WINDOW_OPTION);
	lines = (o != NULL) ? options_get_string(global_options,
	    MOVE_WINDOW_OPTION) : "";
	if (m == NULL) {
		if (o != NULL) {
			server_move_start_windows(lines, strlen(lines), self);
			options_remove_or_default(o, -1, NULL);
		}
		/* A wait carried for a move whose answer didn't come. */
		move_answer_waiters();
		return;
	}
	for (i = 0; i < m->n_roles; i++) {
		if (strcmp(m->roles[i]->role, "sessions") != 0 ||
		    m->roles[i]->outcome != AT__MOVE_OUTCOME__MOVE_PENDING)
			continue;
		move_outcome_of(NULL, m, "sessions", (pid_t)m->roles[i]->pid,
		    AT__MOVE_OUTCOME__MOVE_MOVED, NULL, 0, NULL, getpid(),
		    AT__ROLE_RESTORED__ROLE_RESTORED_NONE);
	}
	move_set_last(id, m, 0);

	run = xcalloc(1, sizeof *run);
	run->m = m;
	run->continued = 1;
	run->folder = xstrdup("");
	run->exe = xstrdup(self);
	run->start = evbuffer_new();
	TAILQ_INIT(&run->pendings);
	TAILQ_INSERT_TAIL(&move_runs, run, entry);
	run->in_exec = 1;
	copy = xstrdup(lines);
	for (line = copy; *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		else
			next = line + strlen(line);
		if ((tab = strchr(line, '\t')) == NULL)
			continue;
		*tab++ = '\0';
		pid = (pid_t)strtol(line, NULL, 10);
		argv = move_tab_argv(tab, &argc);
		/* Started from this build's file; nothing older to start again. */
		free(argv[0]);
		argv[0] = xstrdup(self);
		move_window_pending_words(run, argc > 1 ? argv[1] : "window",
		    pid, argc, argv, 0, NULL);
		cmd_free_argv(argc, argv);
	}
	free(copy);
	if (o != NULL)
		options_remove_or_default(o, -1, NULL);
	run->in_exec = 0;
	move_check(run);
}

/*
 * The sessions role did not move after all (upgrade-server failed once it
 * tried): this build answers the move's pending roles failed and starts its own
 * windows again.
 */
void
server_move_upgrade_failed(const char *why)
{
	At__MoveAnswer	*m;
	uint64_t	 id = 0;
	size_t		 i;

	if ((m = move_take_answer(&id)) == NULL)
		return;
	for (i = 0; i < m->n_roles; i++) {
		if (strcmp(m->roles[i]->role, "sessions") != 0 ||
		    m->roles[i]->outcome != AT__MOVE_OUTCOME__MOVE_PENDING)
			continue;
		move_outcome_of(NULL, m, "sessions", (pid_t)m->roles[i]->pid,
		    AT__MOVE_OUTCOME__MOVE_FAILED, why, 0, NULL, 0,
		    AT__ROLE_RESTORED__ROLE_RESTORED_RUNNING);
	}
	move_handing_over = 0;
	move_unpend(m, why);
	move_set_last(id, m, 1);
	move_answer_waiters();
}

/* Client c has gone: its wait-moves end unanswered, so its queue can empty. */
void
server_move_client_lost(struct client *c)
{
	struct move_waiter	*mw, *mw1;

	TAILQ_FOREACH_SAFE(mw, &move_waiters, entry, mw1) {
		if (mw->item == NULL || cmdq_get_client(mw->item) != c)
			continue;
		TAILQ_REMOVE(&move_waiters, mw, entry);
		cmdq_continue(mw->item);
		free(mw);
	}
}

/* ----------------------------------------------------------- wait-move */

static enum cmd_retval	cmd_wait_move_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_wait_move_entry = {
	.name = "wait-move",
	.alias = NULL,

	.args = { "", 1, 1, NULL },
	.usage = "move",

	.flags = 0,
	.exec = cmd_wait_move_exec
};

/*
 * The whole answer of a move whose first answer had pending roles: once none
 * is (told by the move's own end, never asked again), at once if none is.
 */
static enum cmd_retval
cmd_wait_move_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	struct move_waiter	*mw;
	uint64_t		 id;

	id = strtoull(args_string(args, 0), NULL, 10);
	if (move_last == NULL || move_last_id != id) {
		cmdq_error(item, "no move %llu is known to this sessions role",
		    (unsigned long long)id);
		return (CMD_RETURN_ERROR);
	}
	if (move_last_done) {
		at_glue_answer_move(item, move_copy_answer(move_last));
		return (CMD_RETURN_NORMAL);
	}
	/*
	 * A command waiting holds its client's queue, which upgrade-server
	 * waits to be empty: it would wait for itself. A tool's WaitMove sent
	 * on its own holds no queue and is carried (server_move_wait).
	 */
	if (move_handing_over) {
		cmdq_error(item, "the sessions role is handing move %llu to its "
		    "new build; send WaitMove on its own, not in a Batch or as "
		    "a command", (unsigned long long)id);
		return (CMD_RETURN_ERROR);
	}
	mw = xcalloc(1, sizeof *mw);
	mw->id = id;
	mw->item = item;
	TAILQ_INSERT_TAIL(&move_waiters, mw, entry);
	return (CMD_RETURN_WAIT);
}

/*
 * A process the sessions role started outside any pane has ended (started.c),
 * with how it ended and the log its output went to.
 */
void
server_move_started_died(pid_t pid, const char *role, const char *how,
    const char *log)
{
	log_debug("%s: %s (pid %ld) %s, output in %s", __func__, role, (long)pid,
	    how, log == NULL ? "nothing" : log);
}
