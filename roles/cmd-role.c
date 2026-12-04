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
 * ordos-no-polling-between-our-pieces).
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

	.args = "",
	.lower = 1,
	.upper = 1,
	.usage = "instance",

	.flags = 0,
	.exec = cmd_wait_role_exec
};

static enum command_result
cmd_role_ready_exec(__unused struct command *self, struct command_item *item)
{
	long	pid = client_pid(command_item_client(item));

	if (pid <= 0 || started_told((pid_t)pid) != 0) {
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
	switch (started_wait((uint64_t)id, item)) {
	case -1:
		command_error(item, "no role instance %llu in this world", id);
		return (COMMAND_ERROR);
	case 0:
		return (COMMAND_WAIT);
	}
	return (COMMAND_NORMAL);
}
