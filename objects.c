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

/* A client by its number, or NULL. */
struct client *
client_by_id(u_int id)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->id == id)
			return (c);
	}
	return (NULL);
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
