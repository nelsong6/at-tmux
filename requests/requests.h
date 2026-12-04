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
 * requests' own header (ORD-23): server-tool.c sees the core only through
 * the public headers (include/ordos/) and the platform's, and the language
 * through its messages (at/wire.pb-c.h). The language's generated glue is the
 * one exception: it includes the core's tmux.h, so it is reached only through
 * glue.c, which this header's requests_* functions come from.
 */

#ifndef REQUESTS_H
#define REQUESTS_H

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

#include "at/wire.pb-c.h"

/* glue.c: the language's glue, behind names of requests' own. */
int		 requests_commands(const At__Request *, const At__CallerFacts *,
		     struct command_list **, char **);
const char	*requests_field_name(At__Field);
u_int		 requests_nfields(void);
At__Field	 requests_field_at(u_int);

/* server-tool.c */
At__Answer	*requests_new_answer(At__Answer__AnswerCase);
void		 requests_put(struct command_item *, At__Answer *);
int		 requests_caller_pane(const At__CallerFacts *, u_int *);
void		 requests_register(void);

#endif /* REQUESTS_H */
