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
 * objects.h: sessions, tabs, panes and clients by number (docs/split/
 * interfaces.md 2.1 and 2.2). A piece holds numbers, never the core's
 * structs, and asks the core what it needs; its own state about an object it
 * keys by the number and drops when the core says the object is gone
 * (events.h). Numbers: session $N, tab @N, pane %N, and a client's, which the
 * core gives it when it connects.
 */

#ifndef ORDOS_OBJECTS_H
#define ORDOS_OBJECTS_H

#include "ordos/base.h"

/* Whether the object exists. */
int		 session_exists(unsigned int);
int		 tab_exists(unsigned int);
int		 pane_exists(unsigned int);
int		 client_exists(unsigned int);

/* A client's name (client-<pid>), or NULL. */
const char	*client_name(unsigned int);
/* A client by its name, or ORDOS_NONE. */
unsigned int	 client_find(const char *);

#endif /* ORDOS_OBJECTS_H */
