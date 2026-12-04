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

#include "tmux.h"

/*
 * A role the world started and the one who asked for it (started.c): the role
 * says it is up (role-ready), and the asker waits for it to be up or to end
 * (wait-role), told by the world, never asking again (kb
 * ordos-no-polling-between-our-pieces).
 */

static enum cmd_retval	cmd_role_ready_exec(struct cmd *, struct cmdq_item *);
static enum cmd_retval	cmd_wait_role_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_role_ready_entry = {
	.name = "role-ready",
	.alias = NULL,

	.args = { "", 0, 0, NULL },
	.usage = "",

	.flags = 0,
	.exec = cmd_role_ready_exec
};

const struct cmd_entry cmd_wait_role_entry = {
	.name = "wait-role",
	.alias = NULL,

	.args = { "", 1, 1, NULL },
	.usage = "instance",

	.flags = 0,
	.exec = cmd_wait_role_exec
};

/*
 * Whether pid is a running pane's own program: the world started it, in its
 * pane, whether or not it kept a start record (a pane made by new-window with
 * no readiness, a restored set's, a person's command).
 */
static int
cmd_role_in_pane(pid_t pid)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid == pid && wp->fd != -1 &&
		    (~wp->flags & PANE_EXITED))
			return (1);
	}
	return (0);
}

/*
 * A role says it is up: its start record, if it has one, is marked ready and
 * whoever waits is told. A pane's own program with no record is up all the
 * same, with nothing to mark: refusing it made a window that is up once it
 * listens for Moving (at-claude, readiness told) take the refusal for "can't
 * listen" and drop its Moving subscription, so the move respawned it instead
 * of telling it, losing its conversation (TMUX-292, w17 to C17).
 */
static enum cmd_retval
cmd_role_ready_exec(__unused struct cmd *self, struct cmdq_item *item)
{
	struct client	*c = cmdq_get_client(item);

	if (c == NULL || c->pid <= 0 ||
	    (started_told(c->pid) != 0 && !cmd_role_in_pane(c->pid))) {
		cmdq_error(item, "this process is no role the world started");
		return (CMD_RETURN_ERROR);
	}
	return (CMD_RETURN_NORMAL);
}

static enum cmd_retval
cmd_wait_role_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	const char		*text = args_string(args, 0);
	char			*end;
	unsigned long long	 id;

	errno = 0;
	id = strtoull(text, &end, 10);
	if (errno != 0 || *text == '\0' || *end != '\0' || id == 0) {
		cmdq_error(item, "not a role instance: %s", text);
		return (CMD_RETURN_ERROR);
	}
	switch (started_wait((uint64_t)id, item)) {
	case -1:
		cmdq_error(item, "no role instance %llu in this world", id);
		return (CMD_RETURN_ERROR);
	case 0:
		return (CMD_RETURN_WAIT);
	}
	return (CMD_RETURN_NORMAL);
}
