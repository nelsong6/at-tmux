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

/* The built-in defaults' registration with the core (ORD-23 step 5). */

#include "defaults.h"

static void
defaults_on_defaults(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_init();
}

static void
defaults_on_defaults_late(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_late();
}

static void
defaults_on_option_default(struct event_facts *ef, __unused void *data)
{
	at_defaults_option(ef->data);
}

void
defaults_register(void)
{
	event_listen(EVENT_DEFAULTS, defaults_on_defaults, NULL);
	event_listen(EVENT_DEFAULTS_LATE, defaults_on_defaults_late, NULL);
	event_listen(EVENT_OPTION_DEFAULT, defaults_on_option_default, NULL);
}
