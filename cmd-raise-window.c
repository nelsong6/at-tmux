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
 * The world's one window, kept by the sessions role (raise-window, the
 * language's RaiseWindow): `ordos open`, the shortcut and the Win key ask the
 * world, which knows whether its window runs. A running window is told to come
 * forward (ToWindow Raise); one starting (this request's, a move's, or one a
 * binding started) is waited for; with none, one starts from this role's own
 * file. The request is answered once the window has been told, or once the new
 * one connects. Nothing finds the window by a name or retries on a timer, so
 * the window keeps no one-window lock of its own (at-terminal's instance.rs).
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "at-glue.h"
#include "ordos/roles.h"

static enum cmd_retval	cmd_raise_window_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_raise_window_entry = {
	.name = "raise-window",
	.alias = NULL,

	.args = { "bK:", 0, 0, NULL },
	.usage = "[-b] [-K key]",

	.flags = 0,
	.exec = cmd_raise_window_exec
};

/* An ask waiting for a window to connect. */
struct raise_wait {
	struct cmdq_item		*item;
	TAILQ_ENTRY(raise_wait)		 entry;
};
static TAILQ_HEAD(, raise_wait) raise_waits = TAILQ_HEAD_INITIALIZER(raise_waits);
/* The window this request started, until it connects or ends. */
static uint64_t	raise_started;

/* The world's running window: its connection, or NULL. */
static struct client *
raise_window_client(void)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if ((c->flags & CLIENT_CELLS) &&
		    (~c->flags & (CLIENT_DEAD|CLIENT_EXIT)))
			return (c);
	}
	return (NULL);
}

static void
raise_answer(struct cmdq_item *item, pid_t pid, int started)
{
	At__WindowShown	*m;

	m = xcalloc(1, sizeof *m);
	at__window_shown__init(m);
	m->pid = (uint32_t)pid;
	m->started = started;
	cmdq_print(item, "%s the window, pid %ld", started ? "started" :
	    "brought forward", (long)pid);
	at_glue_answer_window(item, m);
}

/* Press key on c as its root table binds it, as the person would. */
static void
raise_press(struct client *c, const char *keyname)
{
	struct key_table	*table;
	struct key_binding	*bd;
	struct key_event	 event = { 0 };

	if (keyname == NULL)
		return;
	event.key = key_string_lookup_string(keyname);
	table = key_bindings_get_table("root", 0);
	if (table != NULL && (bd = key_bindings_get(table, event.key)) != NULL)
		key_bindings_dispatch(bd, NULL, c, &event, NULL);
}

/* The window this request started ended before it connected. */
static void
raise_ended(__unused void *arg, const struct started_state *ss)
{
	struct raise_wait	*rw;

	if (raise_started != ss->id)
		return;
	raise_started = 0;
	if (raise_window_client() != NULL)
		return;	/* another one connected: raise_window_connected */
	while ((rw = TAILQ_FIRST(&raise_waits)) != NULL) {
		TAILQ_REMOVE(&raise_waits, rw, entry);
		cmdq_error(rw->item, "the window %s before it connected%s%s",
		    ss->how, *ss->output != '\0' ? ": " : "", ss->output);
		cmdq_continue(rw->item);
		free(rw);
	}
}

/* Start the world's window from this role's own file: 0, or -1 with why. */
static int
raise_start(int behind, const char *keyname, char **cause)
{
	char		 self[4096], *argv[6];
	int		 argc = 0;
	struct environ	*env;
	pid_t		 pid;
	uint64_t	 id;
	int		 rc;

	if (platform_self_path(self, sizeof self) != 0) {
		*cause = xstrdup("can't find this program's own file");
		return (-1);
	}
	argv[argc++] = self;
	argv[argc++] = (char *)"window";
	argv[argc++] = (char *)"--world";
	argv[argc++] = (char *)socket_label(socket_path);
	if (behind)
		argv[argc++] = (char *)"--behind";
	argv[argc] = NULL;
	/* A role draws even before the config ends: TERM, COLORTERM. */
	env = environ_for_session(NULL, 0);
	/* Opened in front, it may take the foreground; behind, never. */
	rc = started_start(argc, argv, 1, NULL, (struct environment *)env, 0,
	    STARTED_READY_CONNECTED, 0, !behind, &pid, &id, cause);
	environ_free(env);
	if (rc != 0)
		return (-1);
	if (keyname != NULL) {
		options_set_string(global_s_options, "@start-program-key", 0,
		    "%s", keyname);
	}
	raise_started = id;
	started_watch(id, STARTED_WATCH_END, 0, raise_ended, NULL);
	return (0);
}

static enum cmd_retval
cmd_raise_window_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	const char		*keyname = args_get(args, 'K');
	struct client		*c;
	struct raise_wait	*rw;
	key_code		 key;
	char			*cause = NULL;

	if (keyname != NULL) {
		key = key_string_lookup_string(keyname);
		if (key == KEYC_NONE || key == KEYC_UNKNOWN) {
			cmdq_error(item, "unknown key: %s", keyname);
			return (CMD_RETURN_ERROR);
		}
	}
	if ((c = raise_window_client()) != NULL) {
		if (!args_has(args, 'b'))
			tty_cells_raise_client(c->id);
		raise_press(c, keyname);
		raise_answer(item, c->pid, 0);
		return (CMD_RETURN_NORMAL);
	}
	/* One coming already (this request's, a move's, a binding's): wait for it. */
	if (raise_started == 0 && !started_role_coming("window") &&
	    !server_move_window_coming() &&
	    raise_start(args_has(args, 'b'), keyname, &cause) != 0) {
		cmdq_error(item, "can't start the window: %s", cause);
		free(cause);
		return (CMD_RETURN_ERROR);
	}
	rw = xcalloc(1, sizeof *rw);
	rw->item = item;
	TAILQ_INSERT_TAIL(&raise_waits, rw, entry);
	return (CMD_RETURN_WAIT);
}

/* A window has connected (server-window.c): every ask waiting is answered. */
void
raise_window_connected(u_int client)
{
	struct raise_wait	*rw;

	raise_started = 0;
	while ((rw = TAILQ_FIRST(&raise_waits)) != NULL) {
		TAILQ_REMOVE(&raise_waits, rw, entry);
		raise_answer(rw->item, (pid_t)client_pid(client), 1);
		cmdq_continue(rw->item);
		free(rw);
	}
}

/*
 * A move's window came to nothing (it failed with nothing started, or its
 * starting is over): asks still waiting start one, as if just asked.
 */
void
raise_window_settled(void)
{
	struct raise_wait	*rw;
	char			*cause = NULL;

	if (TAILQ_EMPTY(&raise_waits) || raise_window_client() != NULL ||
	    raise_started != 0 || started_role_coming("window") ||
	    server_move_window_coming())
		return;
	if (raise_start(0, NULL, &cause) == 0)
		return;
	while ((rw = TAILQ_FIRST(&raise_waits)) != NULL) {
		TAILQ_REMOVE(&raise_waits, rw, entry);
		cmdq_error(rw->item, "can't start the window: %s", cause);
		cmdq_continue(rw->item);
		free(rw);
	}
	free(cause);
}

/* A client has gone: its asks end unanswered, so its queue can empty. */
void
raise_window_client_lost(u_int client)
{
	struct raise_wait	*rw, *rw1;
	struct client		*c;

	TAILQ_FOREACH_SAFE(rw, &raise_waits, entry, rw1) {
		c = cmdq_get_client(rw->item);
		if (c == NULL || c->id != client)
			continue;
		TAILQ_REMOVE(&raise_waits, rw, entry);
		cmdq_continue(rw->item);
		free(rw);
	}
}
