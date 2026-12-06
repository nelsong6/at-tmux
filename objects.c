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
#ifndef _WIN32
#include <unistd.h>
#endif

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

int
pane_shell_words(u_int id, int *argc, char ***argv)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL || wp->argc != 1 || wp->shell == NULL)
		return (-1);
	*argc = 3;
	*argv = xcalloc(4, sizeof **argv);
	(*argv)[0] = xstrdup(wp->shell);
#ifdef _WIN32
	(*argv)[1] = xstrdup(win32_shell_command_flag(wp->shell));
#else
	(*argv)[1] = xstrdup("-c");
#endif
	(*argv)[2] = xstrdup(wp->argv[0]);
	return (0);
}

static int	(*pane_line_fn)(const char *, int *, char ***);

void
pane_line_register(int (*fn)(const char *, int *, char ***))
{
	pane_line_fn = fn;
}

int
pane_line_words(const char *line, int *argc, char ***argv)
{
	if (pane_line_fn == NULL)
		return (-1);
	return (pane_line_fn(line, argc, argv));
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

/*
 * A window as a client (objects.h, ORD-23): what the window link asks of the
 * core as a window attaches and sends its input, each the code server-window.c
 * ran on the client's struct.
 */

void
client_become_window(u_int id, const struct client_window_facts *wf)
{
	struct client	*c = client_by_id(id);
	const char	*home;
	char		*var;
	size_t		 i;

	if (c == NULL)
		return;
	c->flags |= CLIENT_CELLS|CLIENT_UTF8|CLIENT_TERMINAL;
	/* Its focus comes from its Focus messages, never assumed. */
	c->flags &= ~CLIENT_FOCUSED;
	if (wf->read_only)
		c->flags |= CLIENT_READONLY;
	if (wf->ignore_size)
		c->flags |= CLIENT_IGNORESIZE;

	if (*wf->cwd != '\0' && access(wf->cwd, X_OK) == 0)
		c->cwd = xstrdup(wf->cwd);
	else if ((home = find_home()) != NULL)
		c->cwd = xstrdup(home);
	else
		c->cwd = xstrdup("/");
	c->pid = wf->pid;

	for (i = 0; i < wf->nenvironment; i++) {
		xasprintf(&var, "%s=%s", wf->names[i], wf->values[i]);
		environ_put(c->environ, var, 0);
		free(var);
	}

	c->term_name = xstrdup("at-terminal");
	c->ttyname = xstrdup(""); /* a window is no terminal device */
}

void
client_window_tty(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	memset(&c->tty, 0, sizeof c->tty);
	c->tty.client = c;
	c->tty.cstyle = SCREEN_CURSOR_DEFAULT;
	c->tty.ccolour = -1;
	c->tty.fg = c->tty.bg = -1;
	c->tty.sx = 80;
	c->tty.sy = 24;
	c->flags |= CLIENT_CELLS|CLIENT_TERMINAL;
}

void
client_window_size(u_int id, u_int sx, u_int sy, u_int xpixel, u_int ypixel)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	if (sx == 0)
		sx = 80;
	if (sy == 0)
		sy = 24;
	tty_set_size(&c->tty, sx, sy, xpixel, ypixel);
}

void
client_identify_window(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	c->flags |= CLIENT_IDENTIFIED;
	server_client_set_name(c);
	log_debug("client %p is a window (%ux%u)", c, c->tty.sx, c->tty.sy);
}

void
client_start_config(u_int id)
{
	struct client	*c = client_by_id(id);

	/* The first client loads the configuration, as identify does. */
	if (c != NULL && !cfg_finished && c == TAILQ_FIRST(&clients))
		start_cfg();
}

void
client_set_theme(u_int id, enum terminal_theme t)
{
	struct client		*c = client_by_id(id);
	enum client_theme	 theme;

	if (c == NULL)
		return;
	switch (t) {
	case TERMINAL_THEME_DARK:
		theme = THEME_DARK;
		break;
	case TERMINAL_THEME_LIGHT:
		theme = THEME_LIGHT;
		break;
	default:
		theme = THEME_UNKNOWN;
		break;
	}
	if (c->session != NULL) {
		/* Panes that asked to be told (mode 2031) hear of it. */
		session_theme_changed(c->session);
	}
	if (theme == c->theme)
		return;
	c->theme = theme;
	if (c->session == NULL)
		return;
	if (theme == THEME_LIGHT)
		notify_client("client-light-theme", c);
	else if (theme == THEME_DARK)
		notify_client("client-dark-theme", c);
}

int
client_is_attached(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_ATTACHED));
}

int
client_is_exiting(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_EXIT));
}

void
client_exit(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c != NULL)
		c->flags |= CLIENT_EXIT;
}

int
client_is_low_trust(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_LOWTRUST));
}

/* A key for a client, as if its terminal sent it. */
static void
client_fire(struct client *c, key_code key, const struct mouse_event *m,
    const char *buf, size_t len)
{
	struct key_event	*event;

	event = xcalloc(1, sizeof *event);
	event->key = key;
	if (m != NULL)
		memcpy(&event->m, m, sizeof event->m);
	if (len != 0) {
		event->buf = xmalloc(len);
		memcpy(event->buf, buf, len);
		event->len = len;
	}
	if (!server_client_handle_key(c, event)) {
		free(event->buf);
		free(event);
	}
}

void
client_key(u_int id, key_code key, const char *buf, size_t len)
{
	struct client	*c = client_by_id(id);

	if (c != NULL)
		client_fire(c, key, NULL, buf, len);
}

key_code
key_of_text(const char *text)
{
	struct utf8_data	 ud;
	enum utf8_state		 more;
	utf8_char		 uc;
	size_t			 len, i;

	len = strlen(text);
	if (len == 0)
		return (KEYC_NONE);
	if (len == 1 && (u_char)text[0] < 0x80)
		return ((u_char)text[0]);
	if (len > sizeof ud.data)
		return (KEYC_UNKNOWN);
	more = utf8_open(&ud, (u_char)text[0]);
	for (i = 1; i < len && more == UTF8_MORE; i++)
		more = utf8_append(&ud, (u_char)text[i]);
	if (more != UTF8_DONE || utf8_from_data(&ud, &uc) != UTF8_DONE)
		return (KEYC_UNKNOWN);
	return (uc);
}

void
client_mouse(u_int id, const struct client_mouse_event *cm)
{
	struct client		*c = client_by_id(id);
	struct tty		*tty;
	struct mouse_event	 m;
	u_int			 b;

	if (c == NULL)
		return;
	tty = &c->tty;
	switch (cm->button) {
	case CLIENT_MOUSE_LEFT:
		b = MOUSE_BUTTON_1;
		break;
	case CLIENT_MOUSE_MIDDLE:
		b = MOUSE_BUTTON_2;
		break;
	case CLIENT_MOUSE_RIGHT:
		b = MOUSE_BUTTON_3;
		break;
	case CLIENT_MOUSE_WHEEL_UP:
		b = MOUSE_WHEEL_UP;
		break;
	case CLIENT_MOUSE_WHEEL_DOWN:
		b = MOUSE_WHEEL_DOWN;
		break;
	case CLIENT_MOUSE_WHEEL_LEFT:
		b = MOUSE_BUTTON_6;
		break;
	case CLIENT_MOUSE_WHEEL_RIGHT:
		b = MOUSE_BUTTON_7;
		break;
	case CLIENT_MOUSE_8:
	case CLIENT_MOUSE_9:
	case CLIENT_MOUSE_10:
	case CLIENT_MOUSE_11:
		b = MOUSE_BUTTON_8 + (cm->button - CLIENT_MOUSE_8);
		break;
	default:
		b = 3; /* no button: motion alone */
		break;
	}
	/* A wheel has no release. */
	if (cm->action == CLIENT_MOUSE_RELEASE && MOUSE_WHEEL(b))
		return;
	if (cm->shift)
		b |= MOUSE_MASK_SHIFT;
	if (cm->meta)
		b |= MOUSE_MASK_META;
	if (cm->ctrl)
		b |= MOUSE_MASK_CTRL;
	if (cm->action == CLIENT_MOUSE_MOTION)
		b |= MOUSE_MASK_DRAG;

	memset(&m, 0, sizeof m);
	m.lx = tty->mouse_last_x;
	m.x = cm->col;
	m.ly = tty->mouse_last_y;
	m.y = cm->row;
	m.lb = tty->mouse_last_b;
	m.sgr_b = b;
	if (cm->action == CLIENT_MOUSE_RELEASE) {
		m.sgr_type = 'm';
		m.b = 3;
	} else {
		m.sgr_type = 'M';
		m.b = b;
	}
	tty->mouse_last_x = m.x;
	tty->mouse_last_y = m.y;
	tty->mouse_last_b = m.b;
	client_fire(c, KEYC_MOUSE, &m, NULL, 0);
}

void
client_paste(u_int id, const char *data, size_t len)
{
	struct client		*c = client_by_id(id);
	struct window_pane	*wp;

	if (c == NULL || c->session == NULL || (c->flags & CLIENT_READONLY))
		return;
	wp = c->session->curw->window->active;
	if (wp == NULL || len == 0)
		return;
	server_client_update_latest(c);
	window_pane_paste(wp, KEYC_PASTE_START, (char *)"\033[200~", 6);
	window_pane_paste(wp, KEYC_NONE, (char *)data, len);
	window_pane_paste(wp, KEYC_PASTE_END, (char *)"\033[201~", 6);
}

void
client_focus(u_int id, int focused)
{
	struct client	*c = client_by_id(id);
	struct window	*w;

	if (c == NULL || c->session == NULL || c->session->curw == NULL)
		return;
	w = c->session->curw->window;
	if (focused) {
		c->flags |= CLIENT_FOCUSED;
		window_status_seen();
		notify_client("client-focus-in", c);
		window_update_focus(w);
		client_fire(c, KEYC_FOCUS_IN, NULL, NULL, 0);
	} else {
		c->flags &= ~CLIENT_FOCUSED;
		window_update_focus(w);
		notify_client("client-focus-out", c);
		client_fire(c, KEYC_FOCUS_OUT, NULL, NULL, 0);
	}
}

void
client_resized(u_int id, u_int sx, u_int sy, u_int xpixel, u_int ypixel)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	server_client_update_latest(c);
	client_window_size(id, sx, sy, xpixel, ypixel);
	tty_invalidate(&c->tty);
	recalculate_sizes();
	if (c->overlay_resize == NULL)
		server_client_clear_overlay(c);
	else
		c->overlay_resize(c, c->overlay_data);
	server_redraw_client(c);
	if (c->session != NULL) {
		notify_client("client-resized", c);
		session_set_offer_soon();
	}
}

void
client_clipboard_answer(u_int id, const char *data, size_t len)
{
	struct client				*c = client_by_id(id);
	struct tty				*tty;
	struct input_request_clipboard_data	 cd;
	char					*out;

	if (c == NULL)
		return;
	tty = &c->tty;
	out = xmalloc(len + 1);
	memcpy(out, data, len);
	out[len] = '\0';
	cd.buf = out;
	cd.len = len;
	input_request_reply(c, INPUT_REQUEST_CLIPBOARD, &cd);
	if (tty->flags & TTY_OSC52QUERY) {
		paste_add(NULL, out, len);
		out = NULL;
		evtimer_del(&tty->clipboard_timer);
		tty->flags &= ~TTY_OSC52QUERY;
	}
	free(out);
}

void
client_detach_asked(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return;
	if (c->session != NULL && (~c->flags & CLIENT_NODETACHFLAGS))
		server_client_detach(c, MSG_DETACH);
	else {
		c->flags |= CLIENT_EXIT;
		c->exit_type = CLIENT_EXIT_DETACH;
	}
}

/*
 * What the window link asks to place a client's spare space and deal its
 * tabs effects (tty-at.c, W2.3b): the core's own reads, by number.
 */

/* Every client in the core's list, in its order (held ones are not in it). */
u_int
client_list(u_int **list)
{
	struct client	*c;
	u_int		 n = 0;

	*list = NULL;
	TAILQ_FOREACH(c, &clients, entry) {
		*list = xreallocarray(*list, n + 1, sizeof **list);
		(*list)[n++] = c->id;
	}
	return (n);
}

int
client_is_control(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_CONTROL) != 0);
}

u_int
client_tab(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL || c->session == NULL || c->session->curw == NULL)
		return (ORDOS_NONE);
	return (c->session->curw->window->id);
}

int
client_tab_view(u_int id, u_int *ox, u_int *oy, u_int *sx, u_int *sy)
{
	struct client	*c = client_by_id(id);

	if (c == NULL) {
		*ox = *oy = *sx = *sy = 0;
		return (0);
	}
	return (tty_window_offset(&c->tty, ox, oy, sx, sy));
}

u_int
client_rows_above(u_int id)
{
	struct client	*c = client_by_id(id);
	u_int		 lines;

	if (c == NULL || c->session == NULL)
		return (0);
	lines = status_line_size(c);
	if (c->message_string != NULL || c->prompt_string != NULL)
		lines = (lines == 0) ? 1 : lines;
	if (lines != 0 &&
	    options_get_number(c->session->options, "status-position") == 0)
		return (lines);
	return (0);
}

u_int
tab_list(u_int **list)
{
	struct window	*w;
	u_int		 n = 0;

	*list = NULL;
	RB_FOREACH(w, windows, &windows) {
		*list = xreallocarray(*list, n + 1, sizeof **list);
		(*list)[n++] = w->id;
	}
	return (n);
}

int
tab_size(u_int id, u_int *sx, u_int *sy)
{
	struct window	*w = window_find_by_id(id);

	if (w == NULL)
		return (-1);
	*sx = w->sx;
	*sy = w->sy;
	return (0);
}

u_int
tab_active_pane(u_int id)
{
	struct window	*w = window_find_by_id(id);

	if (w == NULL || w->active == NULL)
		return (ORDOS_NONE);
	return (w->active->id);
}

u_int
tab_panes(u_int id, u_int **list)
{
	struct window		*w = window_find_by_id(id);
	struct window_pane	*wp;
	u_int			 n = 0;

	*list = NULL;
	if (w == NULL)
		return (0);
	TAILQ_FOREACH(wp, &w->panes, entry) {
		*list = xreallocarray(*list, n + 1, sizeof **list);
		(*list)[n++] = wp->id;
	}
	return (n);
}

int
pane_place(u_int id, u_int *xoff, u_int *yoff, u_int *sx, u_int *sy)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL)
		return (-1);
	*xoff = wp->xoff;
	*yoff = wp->yoff;
	*sx = wp->sx;
	*sy = wp->sy;
	return (0);
}

int
pane_visible(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	return (wp != NULL && window_pane_visible(wp));
}

/*
 * A pane's spare-space request (ATT-37): the window link's, kept in the pane
 * until the move carries it by piece (step 4).
 */
u_int
pane_spare_row(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL)
		return (UINT_MAX);
	return (wp->at_spare_row);
}

void
pane_set_spare_row(u_int id, u_int row)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp != NULL)
		wp->at_spare_row = row;
}

/* A tab's own option as text, or NULL if it has none of its own; set one. */
const char *
option_tab_get(u_int id, const char *name)
{
	struct window	*w = window_find_by_id(id);

	if (w == NULL || options_get_only(w->options, name) == NULL)
		return (NULL);
	return (options_get_string(w->options, name));
}

void
option_tab_set(u_int id, const char *name, const char *value)
{
	struct window	*w = window_find_by_id(id);

	if (w != NULL)
		options_set_string(w->options, name, 0, "%s", value);
}

/*
 * Press a key, by its name, on a client as its root table binds it, as the
 * person would; nothing if it is unbound or not a key (raise-window -K).
 */
void
client_press(u_int id, const char *keyname)
{
	struct client		*c = client_by_id(id);
	struct key_table	*table;
	struct key_binding	*bd;
	struct key_event	 event = { 0 };

	if (c == NULL || keyname == NULL)
		return;
	event.key = key_string_lookup_string(keyname);
	table = key_bindings_get_table("root", 0);
	if (table != NULL && (bd = key_bindings_get(table, event.key)) != NULL)
		key_bindings_dispatch(bd, NULL, c, &event, NULL);
}

/* When a client was last used, in microseconds; 0 for no client. */
uint64_t
client_activity(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL)
		return (0);
	return ((uint64_t)c->activity_time.tv_sec * 1000000 +
	    (uint64_t)c->activity_time.tv_usec);
}

const char *
option_pane_get(u_int id, const char *name)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL || options_get_only(wp->options, name) == NULL)
		return (NULL);
	return (options_get_string(wp->options, name));
}

long long
option_pane_number(u_int id, const char *name)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp == NULL)
		return (0);
	return (options_get_number(wp->options, name));
}

void
option_pane_set_number(u_int id, const char *name, long long value)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp != NULL)
		options_set_number(wp->options, name, value);
}

/* ------------------------------------------------- the move's calls */

int
pane_running(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	return (wp != NULL && wp->fd != -1 && (~wp->flags & PANE_EXITED) &&
	    wp->pid > 0);
}

int
pane_is_exited(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	return (wp != NULL && (wp->flags & PANE_EXITED));
}

int
pane_respawn(u_int id, int argc, char **argv, struct command_item *item,
    char **cause)
{
	struct window_pane	*wp = window_pane_find_by_id(id);
	struct spawn_context	 sc = { 0 };
	struct winlink		*wl;

	if (wp == NULL) {
		*cause = xstrdup("its pane has gone");
		return (-1);
	}
	wl = TAILQ_FIRST(&wp->window->winlinks);
	if (wl == NULL) {
		*cause = xstrdup("its pane is in no session");
		return (-1);
	}
	sc.item = (struct cmdq_item *)item;
	sc.s = wl->session;
	sc.wl = wl;
	sc.wp0 = wp;
#ifdef _WIN32
	/*
	 * The pane joins its words into one command line as given, so each is
	 * quoted for it, as a tool's are (requests' at_glue_program_word): the
	 * world's file under C:\Program Files, unquoted, was found only by
	 * Windows' guess at where the program's name ends, and an argument with
	 * a space came apart (ORD-68). roles reads them back as the program
	 * does.
	 */
	{
		int	 i;

		sc.argv = xcalloc(argc + 1, sizeof *sc.argv);
		for (i = 0; i < argc; i++)
			sc.argv[i] = win32_argv_to_cmdline(1, &argv[i]);
	}
#else
	sc.argv = cmd_copy_argv(argc, argv);
#endif
	sc.argc = argc;
	/* No -e of its own: spawn starts it with the pane's start environment. */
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

void
pane_destroy(u_int id)
{
	struct window_pane	*wp = window_pane_find_by_id(id);

	if (wp != NULL)
		server_destroy_pane(wp, 1);
}

int
client_is_focused(u_int id)
{
	struct client	*c = client_by_id(id);

	return (c != NULL && (c->flags & CLIENT_FOCUSED));
}

void
client_replace(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c == NULL || (c->flags & CLIENT_DEAD))
		return;
	c->exit_type = CLIENT_EXIT_REPLACED;
	c->flags |= CLIENT_EXIT;
}

/* A client_menu's choice, handed on as the piece asked. */
struct objects_menu {
	void	(*choice)(u_int, key_code, void *);
	void	 *data;
};

static void
objects_menu_choice(__unused struct menu *menu, u_int idx, key_code key,
    void *data)
{
	struct objects_menu	*om = data;

	om->choice(idx, key, om->data);
	free(om);
}

int
client_menu(u_int id, const char *title, const struct client_menu_line *lines,
    u_int n, void (*choice)(u_int, key_code, void *), void *data)
{
	struct client		*c = client_by_id(id);
	struct menu		*menu;
	struct menu_item	 mi;
	struct objects_menu	*om;
	u_int			 i, w, h, px, py;

	if (c == NULL)
		return (-1);
	menu = menu_create(title);
	for (i = 0; i < n; i++) {
		if (lines[i].name == NULL) {
			menu_add_item(menu, NULL, NULL, c, NULL);
			continue;
		}
		memset(&mi, 0, sizeof mi);
		mi.name = lines[i].name;
		mi.key = lines[i].key;
		menu_add_item(menu, &mi, NULL, c, NULL);
	}
	w = menu->width + 4;
	h = menu->count + 2;
	px = (c->tty.sx > w ? (c->tty.sx - w) / 2 : 0);
	py = (c->tty.sy > h ? (c->tty.sy - h) / 2 : 0);
	om = xmalloc(sizeof *om);
	om->choice = choice;
	om->data = data;
	if (menu_display(menu, 0, 0, NULL, px, py, c, BOX_LINES_DEFAULT, NULL,
	    NULL, NULL, NULL, objects_menu_choice, om) != 0) {
		menu_free(menu);
		free(om);
		return (-1);
	}
	return (0);
}

void
client_clear_overlay(u_int id)
{
	struct client	*c = client_by_id(id);

	if (c != NULL)
		server_client_clear_overlay(c);
}
