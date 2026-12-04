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
 * ordos/window.h: what other pieces call in the window link (the link half of
 * ordos/window). The core calls none of it: the link registers itself.
 */

#ifndef ORDOS_WINDOW_H
#define ORDOS_WINDOW_H

#include "ordos/base.h"
#include "ordos/handover.h"

/* The link's registrations with the core, before it starts (the entry's). */
void	window_register(void);

/*
 * The move tells the link how many windows it is starting (interfaces.md
 * 4.1): raise-window waits for one of them rather than starting its own, and
 * once none is coming, a raise still waiting starts one.
 */
void	window_move_coming(unsigned int);

#endif /* ORDOS_WINDOW_H */
