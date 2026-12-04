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
 * ordos/requests.h: what the pieces that depend on requests call (the move,
 * interfaces.md 4.1). Everything else reaches requests by registration.
 */

#ifndef ORDOS_REQUESTS_H
#define ORDOS_REQUESTS_H

#include "ordos/base.h"

/* requests.c's register function (the entry calls it). */
void		 requests_register(void);

/*
 * Send Moving (the language's At__Moving, by pointer) on each connection the
 * process pid subscribed to it on: how many got it.
 */
unsigned int	 requests_tell_moving(long, void *);

#endif /* ORDOS_REQUESTS_H */
