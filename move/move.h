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
 * move.h: the move's own header (move/). A move file includes this and nothing
 * of the core's but its public headers (include/ordos/), the platform's, and
 * the public headers of the pieces the move depends on (roles, requests, the
 * window): the move depends on every piece, and nothing depends on it.
 */

#ifndef MOVE_H
#define MOVE_H

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"
#include "ordos/base.h"
#include "ordos/answer.h"
#include "ordos/command.h"
#include "ordos/connection.h"
#include "ordos/events.h"
#include "ordos/format.h"
#include "ordos/handover.h"
#include "ordos/objects.h"
#include "ordos/options.h"
#include "ordos/roles.h"
#include "ordos/requests.h"
#include "ordos/window.h"

/* The move's register function (the entry calls it). */
void		 move_register(void);

/* conductor.c */
int		 server_upgrade_request(const char *, char **);
const char	*server_upgrade_status(void);
void		 conductor_register(void);

/* server-move.c */
void		 server_move_start_asked(pid_t, uint64_t, const char *);
void		 server_move_start_windows(const char *, size_t, const char *);
void		 server_move_restored(void);
void		 server_move_upgrade_failed(const char *);
struct At__MoveAnswer;
typedef void	(*server_move_wait_cb)(void *, struct At__MoveAnswer *,
		     const char *);
int		 server_move_wait(uint64_t, server_move_wait_cb, void *,
		     struct At__MoveAnswer **, char **);
void		 server_move_wait_carried(uint64_t, server_move_wait_cb, void *);
void		 server_move_wait_cancel(void *);

/* cmd-upgrade-server.c, registered by server-move.c. */
extern const struct command_entry cmd_upgrade_server_entry;

#endif /* MOVE_H */
