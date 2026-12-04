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

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Display a picker for a script (FZTA-25): a popup on target-client whose
 * program stays running and draws it (resident.c), so none starts for it. The
 * rows are what this command's client was given on its standard input, the
 * pick goes to its standard output, and it exits with the picker's status, as
 * a picker run in place would.
 */

static enum cmd_retval	cmd_display_picker_exec(struct cmd *,
			    struct cmdq_item *);

const struct cmd_entry cmd_display_picker_entry = {
	.name = "display-picker",
	.alias = NULL,
	.noun = "picker",
	.verb = "open",

	.args = { "b:c:h:t:w:", 1, -1, NULL },
	.usage = "[-b border-lines] [-c target-client] [-h height] "
		 CMD_TARGET_PANE_USAGE " [-w width] program [argument ...]",

	.target = { 't', CMD_FIND_PANE, 0 },

	.flags = CMD_AFTERHOOK|CMD_CLIENT_CFLAG,
	.exec = cmd_display_picker_exec
};

struct picker {
	struct cmdq_item	*item;
	struct client		*c;	/* the client that asked, or NULL */
	struct client		*tc;	/* the client the popup is on */
	struct session		*s;
	enum box_lines		 lines;
	u_int			 px, py, sx, sy;
	int			 argc;
	char			**argv;
	char			*cwd;
	struct evbuffer		*out;
};

static void
picker_free(struct picker *pk)
{
	if (pk->c != NULL)
		server_client_unref(pk->c);
	server_client_unref(pk->tc);
	session_remove_ref(pk->s, __func__);
	cmd_free_argv(pk->argc, pk->argv);
	free(pk->cwd);
	evbuffer_free(pk->out);
	free(pk);
}

/* The picker has closed: its pick is the asking client's output. */
static void
picker_close(int status, void *arg)
{
	struct picker	*pk = arg;
	struct client	*c = pk->c;

	/* A tool's Picker is answered with the pick, typed. */
	answer_picked(pk->item, status, pk->out);
	if (status == 0 && c != NULL && (~c->flags & CLIENT_DEAD) &&
	    EVBUFFER_LENGTH(pk->out) != 0)
		file_print_buffer(c, EVBUFFER_DATA(pk->out),
		    EVBUFFER_LENGTH(pk->out));
	picker_free(pk);
}

/*
 * Open the popup with the rows; the queue waits until it closes. On failure
 * the picker is freed and -1 returned, its error given.
 */
static int
picker_open(struct picker *pk, const void *in, size_t inlen)
{
	struct cmdq_item	*item = pk->item;

	if (pk->tc->flags & CLIENT_DEAD)
		cmdq_error(item, "the client to show the picker on has gone");
	else if (pk->tc->overlay_draw != NULL)
		cmdq_error(item, "a popup or menu is already open");
	/*
	 * A picker that fails (not 0, nor 130 for a cancel) leaves the popup
	 * open on what it printed until a key, as display-palette's does.
	 */
	else if (popup_display_resident(POPUP_CLOSEEXITCANCEL|POPUP_CLOSEANYKEY,
	    pk->lines, item, pk->px, pk->py, pk->sx, pk->sy, pk->argc, pk->argv,
	    pk->tc, pk->s, pk->cwd, picker_close, pk, in, inlen, pk->out) != 0) {
		cmdq_error(item, "can't open a %ux%u popup running %s", pk->sx,
		    pk->sy, pk->argv[0]);
	} else
		return (0);
	picker_free(pk);
	return (-1);
}

static void
picker_read_done(__unused struct client *c, __unused const char *path,
    int error, int closed, struct evbuffer *buffer, void *data)
{
	struct picker		*pk = data;
	struct cmdq_item	*item = pk->item;

	if (!closed)
		return;
	if (error != 0) {
		cmdq_error(item, "reading the rows: %s", strerror(error));
		picker_free(pk);
		cmdq_continue(item);
		return;
	}
	if (picker_open(pk, EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer)) != 0)
		cmdq_continue(item);
}

static enum cmd_retval
cmd_display_picker_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	struct cmd_find_state	*target = cmdq_get_target(item);
	struct client		*tc = cmdq_get_target_client(item);
	struct client		*c = cmdq_get_client(item);
	struct tty		*tty = &tc->tty;
	struct options		*o = target->s->curw->window->options;
	struct options_entry	*oe;
	struct picker		*pk;
	enum box_lines		 lines = BOX_LINES_DEFAULT;
	const char		*value;
	char			*cause = NULL;
	u_int			 w, h, i, count;
	struct evbuffer		*rows;
	int			 n;

	if (tc->overlay_draw != NULL) {
		cmdq_error(item, "a popup or menu is already open");
		return (CMD_RETURN_ERROR);
	}

	h = tty->sy * 6 / 10;
	if (args_has(args, 'h')) {
		h = args_percentage(args, 'h', 3, tty->sy, tty->sy, &cause);
		if (cause != NULL) {
			cmdq_error(item, "height %s", cause);
			free(cause);
			return (CMD_RETURN_ERROR);
		}
	}
	w = tty->sx * 8 / 10;
	if (args_has(args, 'w')) {
		w = args_percentage(args, 'w', 3, tty->sx, tty->sx, &cause);
		if (cause != NULL) {
			cmdq_error(item, "width %s", cause);
			free(cause);
			return (CMD_RETURN_ERROR);
		}
	}
	value = args_get(args, 'b');
	if (value != NULL) {
		oe = options_get(o, "popup-border-lines");
		lines = options_find_choice(options_table_entry(oe), value,
		    &cause);
		if (cause != NULL) {
			cmdq_error(item, "popup-border-lines %s", cause);
			free(cause);
			return (CMD_RETURN_ERROR);
		}
	}

	pk = xcalloc(1, sizeof *pk);
	pk->item = item;
	pk->tc = tc;
	tc->references++;
	pk->s = target->s;
	session_add_ref(pk->s, __func__);
	pk->lines = lines;
	pk->sx = w;
	pk->sy = h;
	pk->px = (tty->sx - w) / 2;
	pk->py = (tty->sy - h) / 2;
	pk->cwd = xstrdup(server_client_get_cwd(c != NULL ? c : tc, target->s));
	if ((pk->out = evbuffer_new()) == NULL)
		fatalx("out of memory");

	/* The program and its arguments may name options, as #{@fzt-automate}. */
	count = args_count(args);
	pk->argc = count;
	pk->argv = xcalloc(count + 1, sizeof *pk->argv);
	for (i = 0; i < count; i++) {
		pk->argv[i] = format_single_from_target(item,
		    args_string(args, i));
	}

	/* A tool's Picker gives its rows typed. */
	if ((rows = answer_picker_rows(item)) != NULL) {
		n = picker_open(pk, EVBUFFER_DATA(rows), EVBUFFER_LENGTH(rows));
		evbuffer_free(rows);
		return (n != 0 ? CMD_RETURN_ERROR : CMD_RETURN_WAIT);
	}

	/*
	 * A command-line client's standard input is the rows; a client showing
	 * a session (a key binding) has none, and the picker gets none.
	 */
	if (c != NULL && c->session == NULL && (~c->flags & CLIENT_CONTROL)) {
		pk->c = c;
		c->references++;
		file_read(c, "-", picker_read_done, pk);
		return (CMD_RETURN_WAIT);
	}
	if (picker_open(pk, NULL, 0) != 0)
		return (CMD_RETURN_ERROR);
	return (CMD_RETURN_WAIT);
}
