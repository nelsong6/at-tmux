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

static int	move_process_file(pid_t, char *, size_t);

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

	.args = { "c:m:n:w:", 1, 1, NULL },
	.usage = "[-c changed-role] [-m message-role] [-n notice-seconds] "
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
};

/* A changed window's notice: the sessions role's own menu on that window. */
struct move_notice {
	struct move_run		*run;
	struct client		*c;
	char			*role;
	pid_t			 pid;
	char			*words;		/* the new window's, tab-separated */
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

static void	move_finish(struct move_run *);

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
		evbuffer_add_printf(run->start, "%ld\t%s\n", (long)mn->pid,
		    mn->words);
		move_outcome(run->item, run->m, &r,
		    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
	} else {
		move_outcome(run->item, run->m, &r,
		    AT__MOVE_OUTCOME__MOVE_KEPT,
		    "kept: it stays on its build until it is closed");
	}
	server_client_unref(mn->c);
	free(mn->role);
	free(mn->words);
	free(mn);
	if (--run->waiting == 0) {
		/* move_finish frees the run: its item is read first. */
		move_finish(run);
		cmdq_continue(item);
	}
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
	char			*title, *line;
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
static void
move_finish(struct move_run *run)
{
	struct move_role	 r;
	char			*cause = NULL;

	if (EVBUFFER_LENGTH(run->start) != 0) {
		if (run->sessions) {
			options_set_string(global_options, MOVE_WINDOW_OPTION,
			    0, "%.*s", (int)EVBUFFER_LENGTH(run->start),
			    (const char *)EVBUFFER_DATA(run->start));
		} else
			server_move_start_windows(
			    (const char *)EVBUFFER_DATA(run->start),
			    EVBUFFER_LENGTH(run->start), run->exe);
	}
	if (run->sessions) {
		memset(&r, 0, sizeof r);
		r.role = (char *)"sessions";
		r.pid = run->sessions_pid;
		if (server_upgrade_request(run->exe, &cause) != 0) {
			move_outcome(run->item, run->m, &r,
			    AT__MOVE_OUTCOME__MOVE_FAILED, cause);
			free(cause);
		} else {
			move_outcome(run->item, run->m, &r,
			    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
		}
	}
	at_glue_answer_move(run->item, run->m);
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
	run->folder = xstrdup(folder);
	run->start = evbuffer_new();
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
		if (move_named(args, 'm', r->role)) {
			moving.folder = (char *)folder;
			moving.role = r->role;
			moving.exe = run->exe;
			if (server_tool_send_moving(r->pid, &moving) > 0) {
				move_outcome(item, run->m, r,
				    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
				continue;
			}
			/* Not listening: a pane's is respawned. */
		}
		if (r->wp == NULL) {
			move_outcome(item, run->m, r,
			    AT__MOVE_OUTCOME__MOVE_FAILED,
			    "it runs outside a pane and is not listening for "
			    "Moving");
			continue;
		}
		cause = NULL;
		if (move_respawn(item, r, folder, &cause) != 0) {
			move_outcome(item, run->m, r,
			    AT__MOVE_OUTCOME__MOVE_FAILED, cause);
			free(cause);
		} else {
			move_outcome(item, run->m, r,
			    AT__MOVE_OUTCOME__MOVE_MOVED, NULL);
		}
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
	if (run->waiting != 0)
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
	struct event	 timer;
	u_int		 tries;
};

#define MOVE_START_WAIT_MS 100
#define MOVE_START_TRIES 150	/* 15 seconds */

static void
move_start_try(__unused int fd, __unused short events, void *data)
{
	struct move_starting	*ms = data;
	struct timeval		 tv = { .tv_usec = MOVE_START_WAIT_MS * 1000 };
	char			*copy, *line, *next, *tab, **argv;
	int			 argc, waiting = 0;
	long			 old;

	copy = xstrdup(ms->lines);
	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		old = strtol(line, NULL, 10);
		if (old > 0 && move_alive((pid_t)old))
			waiting = 1;
	}
	free(copy);
	if (waiting && ms->tries++ < MOVE_START_TRIES) {
		evtimer_add(&ms->timer, &tv);
		return;
	}
	if (waiting)
		server_add_message("move: the old window didn't end; starting anyway");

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

	ms = xcalloc(1, sizeof *ms);
	ms->lines = xstrndup(lines, len);
	ms->exe = xstrdup(exe);
	evtimer_set(&ms->timer, move_start_try, ms);
	move_start_try(-1, 0, ms);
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
