/* $OpenBSD$ */

#include <sys/types.h>

#include <stdlib.h>

#include "move.h"

/*
 * Move the server to another build without restarting anything in it: the
 * sessions role's own move in place (interfaces.md 4.1's second half). The
 * names phase gives it its noun and verb.
 */

static enum command_result	cmd_upgrade_server_exec(struct command *,
				    struct command_item *);

const struct command_entry cmd_upgrade_server_entry = {
	.piece = "move",
	.noun = NULL,
	.verb = NULL,
	.name = "upgrade-server",
	.alias = NULL,

	.args = "",
	.lower = 1,
	.upper = 1,
	.usage = "tmux-path",

	.flags = 0,
	.exec = cmd_upgrade_server_exec
};

static enum command_result
cmd_upgrade_server_exec(struct command *self, struct command_item *item)
{
#ifdef HAVE_SERVER_UPGRADE
	char	*cause;

	if (server_upgrade_request(command_args_string(self, 0), &cause) != 0) {
		command_error(item, "%s", cause);
		free(cause);
		return (COMMAND_ERROR);
	}
	return (COMMAND_NORMAL);
#else
	(void)self;
	command_error(item, "upgrade-server is only on Windows, Linux and macOS");
	return (COMMAND_ERROR);
#endif
}
