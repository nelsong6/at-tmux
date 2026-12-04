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
 * What the move calls until each piece hands over its own part (step 4): a
 * window client's drawing state written and read inside its client's record
 * (the restore -1 if it can't be read), the cells a carried window client is
 * drawn by, and raise-window's waits told that the move's window came to
 * nothing.
 */
void	tty_cells_upgrade_save(struct handover_writer *, unsigned int);
int	tty_cells_upgrade_restore(struct handover_reader *, unsigned int);
void	server_window_tty(unsigned int);
void	raise_window_settled(void);

#endif /* ORDOS_WINDOW_H */
