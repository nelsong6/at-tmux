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
 * connection.h: message types a piece takes on a client's connection, and
 * sending on it (docs/split/interfaces.md 3.4). A client is named by its
 * number, which the core gives it when it connects.
 */

#ifndef ORDOS_CONNECTION_H
#define ORDOS_CONNECTION_H

#include "ordos/base.h"

/* The language's messages on a tool's connection (the core's message types). */
#define CONNECTION_LANGUAGE_REQUEST 500
#define CONNECTION_LANGUAGE_ANSWER 501
#define CONNECTION_LANGUAGE_EVENT 502
/* The language's messages on a window's connection, both ways (MSG_WINDOW). */
#define CONNECTION_LANGUAGE_WINDOW 503

/* One message as it arrived: its type, its bytes, and a descriptor or -1. */
struct connection_message {
	unsigned int	 type;
	const void	*data;
	size_t		 size;
	int		 fd;
};

typedef void (*connection_handler)(unsigned int client,
    const struct connection_message *);

/*
 * Deliver messages of types first..last on any client's connection to this
 * handler. Ranges may not overlap; an overlap is fatal.
 */
void	connection_handle(unsigned int first, unsigned int last,
	    connection_handler);

/* Send a message on a client's connection; -1 if it has none. */
int	connection_send(unsigned int client, unsigned int type, int fd,
	    const void *data, size_t size);
/* End a client's connection. */
void	connection_end(unsigned int client);
/* How many messages wait to go on a client's connection. */
int	connection_queued(unsigned int client);

/* The version of the protocol clients speak (carried across a move). */
unsigned int connection_protocol_version(void);

#endif /* ORDOS_CONNECTION_H */
