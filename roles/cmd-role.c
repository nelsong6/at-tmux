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

#include <sys/types.h>

#include <errno.h>
#include <stdlib.h>

#include "roles.h"

/*
 * A role the world started and the one who asked for it (started.c): the role
 * says it is up (role-ready), and the asker waits for it to be up or to end
 * (wait-role), told by the world, never asking again (kb
 * ordos-no-polling-between-our-pieces). wait-role -e waits for it to end and
 * answers with all it printed: how a command run in a replicant runs a role
 * inside it (`ordos -L <name> <role>`, kb ordos-replicant).
 */

static enum command_result	cmd_role_ready_exec(struct command *,
				    struct command_item *);
static enum command_result	cmd_wait_role_exec(struct command *,
				    struct command_item *);

const struct command_entry cmd_role_ready_entry = {
	.piece = "roles",
	.noun = "role",
	.verb = "ready",
	.name = "role-ready",
	.alias = NULL,

	.args = "",
	.lower = 0,
	.upper = 0,
	.usage = "",

	.flags = 0,
	.exec = cmd_role_ready_exec
};

const struct command_entry cmd_wait_role_entry = {
	.piece = "roles",
	.noun = "role",
	.verb = "wait",
	.name = "wait-role",
	.alias = NULL,

	.args = "e",
	.lower = 1,
	.upper = 1,
	.usage = "[-e] instance",

	.flags = 0,
	.exec = cmd_wait_role_exec
};

/*
 * Whether pid is a running pane's own program: the world started it, in its
 * pane, whether or not it kept a start record (a pane made by new-window with
 * no readiness, a restored set's, a person's command).
 */
static int
cmd_role_in_pane(long pid)
{
	u_int	pane = pane_of_pid(pid, 1);

	return (pane != ORDOS_NONE && pane_running(pane));
}

/*
 * A role says it is up: its start record, if it has one, is marked ready and
 * whoever waits is told. A pane's own program with no record is up all the
 * same, with nothing to mark: refusing it made a window that is up once it
 * listens for Moving (at-claude, readiness told) take the refusal for "can't
 * listen" and drop its Moving subscription, so the move respawned it instead
 * of telling it, losing its conversation (TMUX-292, w17 to C17).
 */
static enum command_result
cmd_role_ready_exec(__unused struct command *self, struct command_item *item)
{
	long	pid = client_pid(command_item_client(item));

	if (pid <= 0 ||
	    (started_told((pid_t)pid) != 0 && !cmd_role_in_pane(pid))) {
		command_error(item, "this process is no role the world started");
		return (COMMAND_ERROR);
	}
	return (COMMAND_NORMAL);
}

static enum command_result
cmd_wait_role_exec(struct command *self, struct command_item *item)
{
	const char		*text = command_args_string(self, 0);
	char			*end;
	unsigned long long	 id;

	errno = 0;
	id = strtoull(text, &end, 10);
	if (errno != 0 || *text == '\0' || *end != '\0' || id == 0) {
		command_error(item, "not a role instance: %s", text);
		return (COMMAND_ERROR);
	}
	switch (started_wait((uint64_t)id, item, command_args_has(self, 'e'))) {
	case -1:
		command_error(item, "no role instance %llu in this world", id);
		return (COMMAND_ERROR);
	case 0:
		return (COMMAND_WAIT);
	}
	return (COMMAND_NORMAL);
}
