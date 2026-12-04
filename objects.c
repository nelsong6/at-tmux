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
 * Sessions, tabs, panes and clients by number (include/ordos/objects.h): the
 * questions a piece asks the core, which keeps its structs to itself.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

static struct client	*client_held(u_int);

/* A client by its number, or NULL. */
struct client *
client_by_id(u_int id)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->id == id)
			return (c);
	}
	return (client_held(id));
}

int
session_exists(u_int id)
{
	return (session_find_by_id(id) != NULL);
}

int
tab_exists(u_int id)
{
	return (window_find_by_id(id) != NULL);
}

int
pane_exists(u_int id)
{
	return (window_pane_find_by_id(id) != NULL);
}

int
client_exists(u_int id)
{
	return (client_by_id(id) != NULL);
}

const char *
client_name(u_int id)
{
	struct client	*c;

	c = client_by_id(id);
	return (c == NULL ? NULL : c->name);
}

u_int
client_find(const char *name)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->name != NULL && strcmp(c->name, name) == 0)
			return (c->id);
	}
	return (ORDOS_NONE);
}

u_int
client_best(void)
{
	struct client	*c;

	c = cmd_find_best_client(NULL);
	return (c == NULL ? ORDOS_NONE : c->id);
}

long
client_pid(u_int id)
{
	struct client	*c;

	c = client_by_id(id);
	return (c == NULL ? -1 : (long)c->pid);
}

int
client_size(u_int id, u_int *sx, u_int *sy)
{
	struct client	*c;

	c = client_by_id(id);
	if (c == NULL)
		return (-1);
	*sx = c->tty.sx;
	*sy = c->tty.sy;
	return (0);
}

void
client_show_message(u_int id, const char *fmt, ...)
{
	struct client	*c;
	va_list		 ap;
	char		*s;

	c = client_by_id(id);
	if (c == NULL)
		return;
	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	status_message_set(c, -1, 1, 0, 0, "%s", s);
	free(s);
}

const char *
session_name(u_int id)
{
	struct session	*s;

	s = session_find_by_id(id);
	return (s == NULL ? NULL : s->name);
}

u_int
pane_tab(u_int id)
{
	struct window_pane	*wp;

	wp = window_pane_find_by_id(id);
	return (wp == NULL ? ORDOS_NONE : wp->window->id);
}

const char *
tab_name(u_int id)
{
	struct window	*w;

	w = window_find_by_id(id);
	return (w == NULL ? NULL : w->name);
}

int
pane_input_state(u_int id, size_t *queued, uint64_t *blocked)
{
	struct window_pane	*wp;

	*queued = 0;
	*blocked = 0;
	wp = window_pane_find_by_id(id);
	if (wp == NULL || wp->event == NULL)
		return (-1);
	*queued = EVBUFFER_LENGTH(wp->event->output);
#ifdef _WIN32
	*blocked = win32_pty_input_blocked(wp->win32_pty);
#endif
	return (0);
}

long long
option_server_number(const char *name)
{
	return (options_get_number(global_options, name));
}

int
command_has(struct command *cmd, u_char flag)
{
	return (args_has(cmd_get_args((struct cmd *)cmd), flag));
}

void
command_print(struct command_item *item, const char *fmt, ...)
{
	va_list	 ap;
	char	*s;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	cmdq_print((struct cmdq_item *)item, "%s", s);
	free(s);
}

const char *
world_socket_path(void)
{
	return (socket_path);
}

long long
world_start_seconds(void)
{
	return ((long long)start_time.tv_sec);
}

void
client_status_message(u_int id, int delay, int ignore_styles, int ignore_keys,
    int no_freeze, const char *fmt, ...)
{
	struct client	*c;
	va_list		 ap;
	char		*s;

	c = client_by_id(id);
	if (c == NULL)
		return;
	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	status_message_set(c, delay, ignore_styles, ignore_keys, no_freeze,
	    "%s", s);
	free(s);
}

enum client_leaving
client_leaving(u_int id, const char **message)
{
	struct client	*c;

	*message = NULL;
	c = client_by_id(id);
	if (c == NULL)
		return (CLIENT_LEAVING_SESSION_ENDED);
	switch (c->exit_type) {
	case CLIENT_EXIT_SHUTDOWN:
		return (CLIENT_LEAVING_SERVER_ENDED);
	case CLIENT_EXIT_REPLACED:
		return (CLIENT_LEAVING_REPLACED);
	case CLIENT_EXIT_DETACH:
		*message = c->exit_session;
		return (CLIENT_LEAVING_DETACHED);
	default:
		*message = c->exit_message;
		return (CLIENT_LEAVING_SESSION_ENDED);
	}
}

void
client_redraw(u_int id)
{
	struct client	*c;

	c = client_by_id(id);
	if (c != NULL)
		server_redraw_client(c);
}

void
message_add(const char *fmt, ...)
{
	va_list	 ap;
	char	*s;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	server_add_message("%s", s);
	free(s);
}

/*
 * Clients a piece holds past their end (client_hold): kept here so their
 * number still finds them until released.
 */
static struct client	**objects_held;
static u_int		  objects_nheld;

/* A client held past its end, by number. */
static struct client *
client_held(u_int id)
{
	u_int	i;

	for (i = 0; i < objects_nheld; i++) {
		if (objects_held[i]->id == id)
			return (objects_held[i]);
	}
	return (NULL);
}

void
client_hold(u_int id)
{
	struct client	*c;

	if ((c = client_by_id(id)) == NULL)
		return;
	c->references++;
	objects_held = xreallocarray(objects_held, objects_nheld + 1,
	    sizeof *objects_held);
	objects_held[objects_nheld++] = c;
}

void
client_release(u_int id)
{
	u_int	i;

	for (i = 0; i < objects_nheld; i++) {
		if (objects_held[i]->id != id)
			continue;
		server_client_unref(objects_held[i]);
		objects_held[i] = objects_held[--objects_nheld];
		return;
	}
}

int
client_is_dead(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c == NULL || (c->flags & CLIENT_DEAD));
}

int
client_is_tool(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_TOOL));
}

int
client_is_identified(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & (CLIENT_CELLS|CLIENT_IDENTIFIED)));
}

u_int
client_session(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL || c->session == NULL)
		return (ORDOS_NONE);
	return (c->session->id);
}

void
client_become_tool(u_int id, long pid)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	c->flags |= CLIENT_TOOL|CLIENT_UTF8;
	c->pid = (pid_t)pid;
	c->ttyname = xstrdup(""); /* a tool has no terminal */
	xasprintf((char **)&c->name, "tool-%ld", (long)c->pid);
	log_debug("client %p is a tool (%s)", c, c->name);
}

void
client_rename_tool(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	free((void *)c->name);
	xasprintf((char **)&c->name, "tool-%ld", (long)c->pid);
	if (c->ttyname == NULL)
		c->ttyname = xstrdup("");
}

int
client_has_cwd(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && c->cwd != NULL);
}

void
client_set_cwd(u_int id, const char *cwd)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	free((void *)c->cwd);
	c->cwd = xstrdup(cwd);
}

u_int
pane_of_process(long pid, const long *parents, size_t n, const char *tty)
{
	struct window		*w;
	struct window_pane	*wp;
	size_t			 i;

	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->fd == -1 || (wp->flags & PANE_EXITED))
				continue;
			if (wp->pid > 0 && (pid_t)pid == wp->pid)
				return (wp->id);
			/* A program a pane's program started, on any terminal. */
			for (i = 0; i < n; i++) {
				if (wp->pid > 0 && (pid_t)parents[i] == wp->pid)
					return (wp->id);
			}
			if (tty != NULL && *tty != '\0' && *wp->tty != '\0' &&
			    strcmp(tty, wp->tty) == 0)
				return (wp->id);
		}
	}
	return (ORDOS_NONE);
}

/* Who else owns processes the world started (roles' started record). */
static int	(**objects_owners)(const u_int *, size_t, u_int *);
static u_int	  objects_nowners;

void
process_owner_register(int (*fn)(const u_int *, size_t, u_int *))
{
	objects_owners = xreallocarray(objects_owners, objects_nowners + 1,
	    sizeof *objects_owners);
	objects_owners[objects_nowners++] = fn;
}

int
process_owner(const u_int *pids, size_t n, u_int *over)
{
	u_int	i;

	if (job_has_pid(pids, n, over))
		return (1);
	for (i = 0; i < objects_nowners; i++) {
		if (objects_owners[i](pids, n, over))
			return (1);
	}
	return (0);
}

int
pane_exit(u_int id, int *status, const char **signal)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	*status = 0;
	*signal = NULL;
	if (wp == NULL || (~wp->flags & PANE_STATUSREADY))
		return (0);
	if (WIFEXITED(wp->status))
		*status = WEXITSTATUS(wp->status);
	else if (WIFSIGNALED(wp->status))
		*signal = sig2name(WTERMSIG(wp->status));
	return (1);
}

int
world_handing_over(void)
{
#ifdef HAVE_SERVER_UPGRADE
	return (server_upgrading);
#else
	return (0);
#endif
}

const char *
home_folder(void)
{
	return (find_home());
}

const char *
signal_name(int signo)
{
	return (sig2name(signo));
}

/* ------------------------------------------------ what roles asks (ORD-23) */

char **
words_copy(int argc, char **argv)
{
	return (cmd_copy_argv(argc, argv));
}

void
words_free(int argc, char **argv)
{
	cmd_free_argv(argc, argv);
}

char *
words_join(int argc, char **argv)
{
	return (cmd_stringify_argv(argc, argv));
}

void
world_child_signals(void)
{
	proc_clear_signals(server_proc, 1);
}

int
client_is_window(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_CELLS));
}

u_int
client_of_process(long pid, int window)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (window && (~c->flags & CLIENT_CELLS))
			continue;
		if ((~c->flags & CLIENT_DEAD) && c->pid == pid)
			return (c->id);
	}
	return (ORDOS_NONE);
}

u_int
client_active_pane(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL || c->session == NULL || c->session->curw == NULL ||
	    c->session->curw->window->active == NULL)
		return (ORDOS_NONE);
	return (c->session->curw->window->active->id);
}

static int	(*client_caller_fn)(u_int, u_int *);

void
client_caller_register(int (*fn)(u_int, u_int *))
{
	client_caller_fn = fn;
}

int
client_caller_pane(u_int id, u_int *pane)
{
	if (client_caller_fn == NULL)
		return (-1);
	return (client_caller_fn(id, pane));
}

long
pane_pid(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	return (wp == NULL ? -1 : (long)wp->pid);
}

u_int
pane_of_pid(long pid, int live)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid != pid)
			continue;
		if (live && (wp->flags & PANE_EXITED))
			continue;
		return (wp->id);
	}
	return (ORDOS_NONE);
}

int
pane_words(u_int id, int *argc, char ***argv)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL)
		return (-1);
	*argc = wp->argc;
	*argv = cmd_copy_argv(wp->argc, wp->argv);
	return (0);
}

const char *
pane_folder(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	return (wp == NULL ? NULL : wp->cwd);
}

void
pane_read_output(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp != NULL && wp->event != NULL)
		input_parse_pane(wp);
}

char *
pane_text(u_int id, size_t tail)
{
	struct window_pane	*wp = window_pane_find_by_id(id);
	struct screen		*s;
	struct evbuffer		*evb;
	char			*line, *text;
	size_t			 len, keep = 0;
	u_int			 y;

	if (wp == NULL)
		return (xstrdup(""));
	s = &wp->base;
	evb = evbuffer_new();
	for (y = 0; y < screen_size_y(s); y++) {
		line = grid_view_string_cells(s->grid, 0, y, screen_size_x(s));
		len = strlen(line);
		while (len > 0 && line[len - 1] == ' ')
			len--;
		evbuffer_add(evb, line, len);
		evbuffer_add(evb, "\n", 1);
		if (len != 0)
			keep = EVBUFFER_LENGTH(evb);
		free(line);
	}
	/* Up to its last line with anything on it. */
	len = keep;
	text = (char *)EVBUFFER_DATA(evb);
	if (len > tail) {
		text += len - tail;
		len = tail;
	}
	text = xstrndup(text, len);
	evbuffer_free(evb);
	return (text);
}

#ifdef _WIN32
int
pane_succeed(u_int id, int argc, char **argv, const char *cwd,
    struct environment *env, long *pid, void **process, char **cause)
{
	struct window_pane	*wp = window_pane_find_by_id(id);
	char			*cmdline, *envblock;
	pid_t			 child;
	HANDLE			 h;
	int			 rc;

	if (wp == NULL || wp->win32_pty == NULL) {
		xasprintf(cause, "pane %%%u has no console to start a successor "
		    "on", id);
		return (-1);
	}
	cmdline = win32_argv_to_cmdline(argc, argv);
	envblock = environ_to_win32_block((struct environ *)env);
	rc = win32_pty_succeed(wp->win32_pty, cmdline,
	    (cwd != NULL && *cwd != '\0') ? cwd : wp->cwd, envblock, &child,
	    &h);
	if (rc != 0) {
		xasprintf(cause, "can't start %s in pane %%%u (error %lu)",
		    argv[0], wp->id, GetLastError());
	}
	free(envblock);
	free(cmdline);
	if (rc != 0)
		return (-1);
	/* The pane runs it now: a respawn runs it again, and its end is the pane's. */
	cmd_free_argv(wp->argc, wp->argv);
	wp->argc = argc;
	wp->argv = cmd_copy_argv(argc, argv);
	wp->pid = child;
	win32_process_watch(h, child);
	*pid = (long)child;
	*process = h;
	return (0);
}
#else
int
pane_succeed(u_int id, __unused int argc, __unused char **argv,
    __unused const char *cwd, __unused struct environment *env,
    __unused long *pid, __unused void **process, char **cause)
{
	xasprintf(cause, "pane %%%u: a successor in a pane is only on Windows "
	    "so far", id);
	return (-1);
}
#endif

void
pane_take_back(u_int id, void *process, long pid)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL)
		return;
#ifdef _WIN32
	if (wp->win32_pty != NULL)
		win32_pty_restore(wp->win32_pty, process, (pid_t)pid);
#else
	(void)process;
#endif
	wp->pid = (pid_t)pid;
}

int
key_known(const char *name)
{
	key_code	key = key_string_lookup_string(name);

	return (key != KEYC_NONE && key != KEYC_UNKNOWN);
}

void
session_set_queue_started(const char *then)
{
	cmdq_append(NULL, cmdq_get_callback(session_set_started, (void *)then));
}
