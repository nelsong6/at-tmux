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
 * defaults.h: the built-in defaults, ordos/ordos's (kb ordos-command-names), here
 * the entry stand-in's C (defaults/, which the root crate compiles). A defaults file
 * includes only the public headers of the core and the platform.
 */

#ifndef DEFAULTS_H
#define DEFAULTS_H

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"
#include "ordos/base.h"
#include "ordos/command.h"
#include "ordos/events.h"
#include "ordos/objects.h"
#include "ordos/options.h"

/* at-defaults.c */
void		 at_defaults_option(const void *);
void		 at_defaults_init(void);
void		 at_defaults_late(void);
const char	*at_defaults_text(u_int, const char **, int *);

/*
 * The defaults' registration with the core, as each piece's: the listeners of
 * EVENT_DEFAULTS, EVENT_DEFAULTS_LATE and EVENT_OPTION_DEFAULT (which only these
 * hear, so where they are registered changes no order).
 */
void		 defaults_register(void);

#endif /* DEFAULTS_H */
