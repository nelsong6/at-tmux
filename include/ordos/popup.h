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
 * popup.h: popup programs a piece runs (docs/split/interfaces.md 3.8). A
 * popup or palette opened with -S asks the provider for a running program
 * instead of starting one; the provider draws its frames into the popup and
 * takes its input. Residents (roles) are the provider.
 */

#ifndef ORDOS_POPUP_H
#define ORDOS_POPUP_H

#include "ordos/base.h"

/* The core's side of one open popup program (its job): how it is answered. */
struct popup_program;
struct evbuffer;

struct popup_provider {
	/*
	 * A running program for this popup: the provider's handle, or NULL
	 * (none to give; the core says so). out is where a failure's words go.
	 */
	void	*(*start)(const char *program, int argc, char **argv,
		    const char *cwd, unsigned int sx, unsigned int sy,
		    const void *in, size_t inlen, struct evbuffer *out,
		    struct popup_program *);
	void	 (*input)(void *, const void *, size_t);
	void	 (*resize)(void *, unsigned int, unsigned int);
	void	 (*set_pane)(void *, unsigned int);
	void	 (*stop)(void *);
	/* The pane a popup program's own programs answer as, + 1; 0 none. */
	unsigned int (*over)(struct popup_program *);
};

/* One provider; a second replaces it. */
void	popup_provider_register(const struct popup_provider *);

/* The provider's answers to the core, for an open program. */
void	popup_program_output(struct popup_program *, const void *, size_t);
void	popup_program_exited(struct popup_program *, int);

#endif /* ORDOS_POPUP_H */
