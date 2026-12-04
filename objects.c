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
