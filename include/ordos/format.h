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
 * format.h: format fields a piece adds (#{name}), and expanding formats
 * (docs/split/interfaces.md 2.2 and 3.3).
 */

#ifndef ORDOS_FORMAT_H
#define ORDOS_FORMAT_H

#include "ordos/base.h"

/* What a field is expanded for: numbers, ORDOS_NONE where none. */
struct format_place {
	unsigned int	 client;
	unsigned int	 session;
	unsigned int	 tab;
	unsigned int	 pane;
};

/*
 * A field's value, allocated (the core frees it), or NULL for an empty one.
 */
typedef char *(*format_field_cb)(const struct format_place *);

/*
 * Add the field #{name}. A name the core or another piece has is fatal; the
 * core's own table is looked in first.
 */
void	format_register(const char *, format_field_cb);

#endif /* ORDOS_FORMAT_H */
