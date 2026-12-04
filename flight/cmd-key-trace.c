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
 * Show how recent keys travelled to their pane, or record a press as the
 * keyboard hook would, which is how a test or a person checks the path with
 * no key pressed.
 * Registered by flight as flight keys (kb ordos-command-names), typed by
 * its name today.
 */

#include <sys/types.h>

#include "flight.h"

static enum command_result
cmd_key_trace_exec(struct command *self, struct command_item *item)
{
	if (command_has(self, 'p'))
		key_trace_pressed(get_timer(), -1);
	else
		key_trace_print(item);
	return (COMMAND_NORMAL);
}

const struct command_entry cmd_key_trace_entry = {
	.piece = "flight",
	.noun = "flight",
	.verb = "keys",
	.name = "key-trace",
	.alias = NULL,

	.args = "p",
	.lower = 0,
	.upper = 0,
	.usage = "[-p]",

	.flags = COMMAND_AFTERHOOK,
	.exec = cmd_key_trace_exec
};
