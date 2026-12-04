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
 * flight's registrations (ORD-23): what it adds to the core at start and the
 * core's events it listens to. The core names nothing of flight's.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "flight.h"

extern const struct command_entry cmd_key_trace_entry;

static const struct option_entry flight_options[] = {
	{ .name = "record-output",
	  .type = OPTION_FLAG,
	  .scope = OPTION_SERVER,
	  .default_num = 0,
	  .text = "Whether to record every byte sent to each client's terminal. "
		  "Turning it off deletes the recording."
	},

	{ .name = "record-output-limit",
	  .type = OPTION_NUMBER,
	  .scope = OPTION_SERVER,
	  .minimum = 64,
	  .maximum = 1048576,
	  .default_num = 32768,
	  .unit = "kilobytes",
	  .text = "Size of each of the two files record-output keeps."
	}
};

static const struct draw_tap flight_tap = {
	.wanted = tty_record_wanted,
	.sent = tty_record_sent,
	.sent_cells = tty_record_window,
	.discarded = tty_record_discarded
};

static const struct ending_questions flight_ending = {
	.ended = flight_ended,
	.signed_in = flight_signed_in
};

static void
flight_on_started(struct event_facts *ef, __unused void *data)
{
	/* A recording belongs to one server and those it upgrades into. */
	if (!ef->status)
		tty_record_remove();
	flight_start();
}

static void
flight_on_ending(struct event_facts *ef, __unused void *data)
{
	flight_end("%s", ef->text);
}

static void
flight_on_loop(struct event_facts *ef, __unused void *data)
{
	flight_worked((time_t)ef->when);
}

static void
flight_on_expanding(struct event_facts *ef, __unused void *data)
{
	flight_expanding(ef->text);
}

static void
flight_on_crashing(struct event_facts *ef, __unused void *data)
{
	flight_crashed(ef->text);
}

static void
flight_on_command(struct event_facts *ef, __unused void *data)
{
	flight_note("command %s", ef->name);
}

static void
flight_on_client_session(struct event_facts *ef, __unused void *data)
{
	const char	*client = client_name(ef->client);
	const char	*session = session_name(ef->session);

	if (ef->status)
		flight_tell(ef->client);
	flight_note("client %s on session %s", client == NULL ? "" : client,
	    session == NULL ? "" : session);
}

static void
flight_on_server_lost(__unused struct event_facts *ef, __unused void *data)
{
	flight_lost_server();
}

static void
flight_on_key_pressed(struct event_facts *ef, __unused void *data)
{
	key_trace_pressed((uint64_t)ef->when, (pid_t)ef->pid);
}

static void
flight_on_key_read(struct event_facts *ef, __unused void *data)
{
	key_trace_read((key_code)ef->key);
}

static void
flight_on_key_taken(struct event_facts *ef, __unused void *data)
{
	key_trace_took(ef->name);
}

static void
flight_on_key_sent(struct event_facts *ef, __unused void *data)
{
	key_trace_sent(ef->pane);
}

static void
flight_on_key_answered(struct event_facts *ef, __unused void *data)
{
	key_trace_answered(ef->pane);
}

static void
flight_on_option(struct event_facts *ef, __unused void *data)
{
	if (strcmp(ef->name, "record-output") == 0)
		tty_record_changed();
}

/* Called by the program's entry before the core starts (src/lib.rs). */
void
flight_register(void)
{
	command_register(&cmd_key_trace_entry);
	option_table_register(flight_options, nitems(flight_options));
	draw_tap_register(&flight_tap);
	ending_questions_register(&flight_ending);

	event_listen(EVENT_SERVER_STARTED, flight_on_started, NULL);
	event_listen(EVENT_SERVER_ENDING, flight_on_ending, NULL);
	event_listen(EVENT_LOOP_PASS, flight_on_loop, NULL);
	event_listen(EVENT_FORMAT_EXPANDING, flight_on_expanding, NULL);
	event_listen(EVENT_CRASHING, flight_on_crashing, NULL);
	event_listen(EVENT_COMMAND_RUN, flight_on_command, NULL);
	event_listen(EVENT_CLIENT_SESSION, flight_on_client_session, NULL);
	event_listen(EVENT_SERVER_LOST, flight_on_server_lost, NULL);
	event_listen(EVENT_KEY_PRESSED, flight_on_key_pressed, NULL);
	event_listen(EVENT_KEY_READ, flight_on_key_read, NULL);
	event_listen(EVENT_KEY_TAKEN, flight_on_key_taken, NULL);
	event_listen(EVENT_KEY_SENT, flight_on_key_sent, NULL);
	event_listen(EVENT_KEY_ANSWERED, flight_on_key_answered, NULL);
	event_listen(EVENT_OPTION_APPLIED, flight_on_option, NULL);
}
