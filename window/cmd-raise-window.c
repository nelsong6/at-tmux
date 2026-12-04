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

#include "window.h"
#include "at/wire.pb-c.h"
#include "ordos/roles.h"

static enum command_result	cmd_raise_window_exec(struct command *,
				    struct command_item *);

/* Registered by the window link (window_register). */
const struct command_entry cmd_raise_window_entry = {
	.piece = "window",
	.noun = "window",
	.verb = "raise",
	.name = "raise-window",
	.alias = NULL,

	.args = "bK:",
	.lower = 0,
	.upper = 0,
	.usage = "[-b] [-K key]",

	.flags = 0,
	.exec = cmd_raise_window_exec
};

/* An ask waiting for a window to connect. */
struct raise_wait {
	struct command_item		*item;
	TAILQ_ENTRY(raise_wait)		 entry;
};
static TAILQ_HEAD(, raise_wait) raise_waits = TAILQ_HEAD_INITIALIZER(raise_waits);
/* The window this request started, until it connects or ends. */
static uint64_t	raise_started;
/* Windows a move is starting (window_move_coming): raise-window waits for them. */
static u_int	raise_move_coming;

/* The world's running window: its connection, or ORDOS_NONE. */
static u_int
raise_window_client(void)
{
	u_int	*clients, n, i, found = ORDOS_NONE;

	n = client_list(&clients);
	for (i = 0; i < n; i++) {
		if (client_is_window(clients[i]) &&
		    !client_is_dead(clients[i]) &&
		    !client_is_exiting(clients[i])) {
			found = clients[i];
			break;
		}
	}
	free(clients);
	return (found);
}

/* Free an answer no sink took (answer_message). */
static void
raise_message_free(void *m)
{
	protobuf_c_message_free_unpacked(m, NULL);
}

static void
raise_answer(struct command_item *item, pid_t pid, int started)
{
	At__WindowShown	*m;

	m = xcalloc(1, sizeof *m);
	at__window_shown__init(m);
	m->pid = (uint32_t)pid;
	m->started = started;
	command_print(item, "%s the window, pid %ld", started ? "started" :
	    "brought forward", (long)pid);
	answer_message(item, AT__ANSWER__ANSWER_WINDOW, m, raise_message_free);
}

/* The window this request started ended before it connected. */
static void
raise_ended(__unused void *arg, const struct started_state *ss)
{
	struct raise_wait	*rw;

	if (raise_started != ss->id)
		return;
	raise_started = 0;
	if (raise_window_client() != ORDOS_NONE)
		return;	/* another one connected: raise_window_connected */
	while ((rw = TAILQ_FIRST(&raise_waits)) != NULL) {
		TAILQ_REMOVE(&raise_waits, rw, entry);
		command_error(rw->item, "the window %s before it connected%s%s",
		    ss->how, *ss->output != '\0' ? ": " : "", ss->output);
		command_continue(rw->item);
		free(rw);
	}
}

/* Start the world's window from this role's own file: 0, or -1 with why. */
static int
raise_start(int behind, const char *keyname, char **cause)
{
	char			 self[4096], *argv[6];
	int			 argc = 0;
	struct environment	*env;
	pid_t			 pid;
	uint64_t		 id;
	int			 rc;

	if (platform_self_path(self, sizeof self) != 0) {
		*cause = xstrdup("can't find this program's own file");
		return (-1);
	}
	argv[argc++] = self;
	argv[argc++] = (char *)"window";
	argv[argc++] = (char *)"--world";
	argv[argc++] = (char *)socket_label(world_socket_path());
	if (behind)
		argv[argc++] = (char *)"--behind";
	argv[argc] = NULL;
	/* A role draws even before the config ends: TERM, COLORTERM. */
	env = environment_for_session(ORDOS_NONE);
	/* Opened in front, it may take the foreground; behind, never. */
	rc = started_start(argc, argv, 1, NULL, env, 0,
	    STARTED_READY_CONNECTED, 0, !behind, &pid, &id, cause);
	environment_free(env);
	if (rc != 0)
		return (-1);
	if (keyname != NULL)
		option_session_set("@start-program-key", keyname);
	raise_started = id;
	started_watch(id, STARTED_WATCH_END, 0, raise_ended, NULL);
	return (0);
}

static enum command_result
cmd_raise_window_exec(struct command *self, struct command_item *item)
{
	const char		*keyname = command_args_get(self, 'K');
	u_int			 c;
	struct raise_wait	*rw;
	char			*cause = NULL;

	if (keyname != NULL && !key_known(keyname)) {
		command_error(item, "unknown key: %s", keyname);
		return (COMMAND_ERROR);
	}
	if ((c = raise_window_client()) != ORDOS_NONE) {
		if (!command_has(self, 'b'))
			tty_cells_raise_client(c);
		client_press(c, keyname);
		raise_answer(item, (pid_t)client_pid(c), 0);
		return (COMMAND_NORMAL);
	}
	/* One coming already (this request's, a move's, a binding's): wait for it. */
	if (raise_started == 0 && !started_role_coming("window") &&
	    raise_move_coming == 0 &&
	    raise_start(command_has(self, 'b'), keyname, &cause) != 0) {
		command_error(item, "can't start the window: %s", cause);
		free(cause);
		return (COMMAND_ERROR);
	}
	rw = xcalloc(1, sizeof *rw);
	rw->item = item;
	TAILQ_INSERT_TAIL(&raise_waits, rw, entry);
	return (COMMAND_WAIT);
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
		command_continue(rw->item);
		free(rw);
	}
}

/*
 * A move's window came to nothing (it failed with nothing started, or its
 * starting is over): asks still waiting start one, as if just asked.
 */
static void
raise_window_settled(void)
{
	struct raise_wait	*rw;
	char			*cause = NULL;

	if (TAILQ_EMPTY(&raise_waits) || raise_window_client() != ORDOS_NONE ||
	    raise_started != 0 || started_role_coming("window") ||
	    raise_move_coming != 0)
		return;
	if (raise_start(0, NULL, &cause) == 0)
		return;
	while ((rw = TAILQ_FIRST(&raise_waits)) != NULL) {
		TAILQ_REMOVE(&raise_waits, rw, entry);
		command_error(rw->item, "can't start the window: %s", cause);
		command_continue(rw->item);
		free(rw);
	}
	free(cause);
}

/* A client has gone: its asks end unanswered, so its queue can empty. */
void
raise_window_client_lost(u_int client)
{
	struct raise_wait	*rw, *rw1;

	TAILQ_FOREACH_SAFE(rw, &raise_waits, entry, rw1) {
		if (command_item_client(rw->item) != client)
			continue;
		TAILQ_REMOVE(&raise_waits, rw, entry);
		command_continue(rw->item);
		free(rw);
	}
}

/* How many windows a move is starting, as the move tells it. */
void
window_move_coming(u_int n)
{
	raise_move_coming = n;
	if (n == 0)
		raise_window_settled();
}
