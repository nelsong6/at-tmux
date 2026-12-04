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
 * roles' registrations with the core (ORD-23): its commands, the popup
 * provider, the processes it owns, and the events it hears in place of the
 * core's by-name calls. Called by the program's entry before the server starts.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "roles.h"
#include "at/wire.pb-c.h"

/* Free one of the language's messages no sink took (answer_message). */
void
roles_message_free(void *m)
{
	protobuf_c_message_free_unpacked(m, NULL);
}

/* A tool connected: a role ready once it connects is up now. */
static void
roles_on_tool_connected(struct event_facts *ef, __unused void *data)
{
	started_connected((pid_t)ef->pid);
}

static void
roles_on_starting(__unused struct event_facts *ef, __unused void *data)
{
	listening_take();
}

static void
roles_on_listening(__unused struct event_facts *ef, __unused void *data)
{
	listening_tell();
}

static void
roles_on_child_exiting(struct event_facts *ef, __unused void *data)
{
	/* A successor that died before it was up: its asker carries on. */
	if (started_revert((pid_t)ef->pid, ef->status))
		ef->answer = 1;
}

static void
roles_on_pane_exited(struct event_facts *ef, __unused void *data)
{
	/* Its instance keeps its screen; the move hears. */
	if (pane_exists(ef->pane))
		started_pane_exited(ef->pane, ef->status);
}

static void
roles_on_child_exited(struct event_facts *ef, __unused void *data)
{
	started_died((pid_t)ef->pid, ef->status);
}

static void
roles_on_pane_spawned(struct event_facts *ef, __unused void *data)
{
	/* A pane the world waits on (the move's) runs an instance now. */
	if (pane_exists(ef->pane))
		started_pane_spawned(ef->pane);
}

static void
roles_on_pane_gone(struct event_facts *ef, __unused void *data)
{
	if (pane_exists(ef->pane))
		started_pane_gone(ef->pane);
}

static void
roles_on_client_lost(struct event_facts *ef, __unused void *data)
{
	/* Its wait-roles end: nobody is left to answer. */
	if (client_exists(ef->client))
		started_client_lost(ef->client);
}

static void
roles_on_defaults(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_init();
}

static void
roles_on_defaults_late(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_late();
}

static void
roles_on_option_default(struct event_facts *ef, __unused void *data)
{
	at_defaults_option(ef->data);
}

static void
roles_on_config_sourcing(struct event_facts *ef, __unused void *data)
{
	/* What the last programs.conf set goes before this one. */
	if (at_programs_conf(ef->text)) {
		at_programs_clear();
		ef->answer = 1;
	}
}

static void
roles_on_config_sourced(__unused struct event_facts *ef, __unused void *data)
{
	at_programs_compose();
}

/* roles' registrations with the core (ORD-23), before it starts. */
void
roles_register(void)
{
	command_register(&cmd_list_processes_entry);
	command_register(&cmd_list_roles_entry);
	command_register(&cmd_make_system_session_entry);
	command_register(&cmd_open_outside_entry);
	command_register(&cmd_role_ready_entry);
	command_register(&cmd_role_usage_entry);
	command_register(&cmd_start_program_entry);
	command_register(&cmd_wait_role_entry);

	started_part_register();
	process_owner_register(started_has_pid);
	pane_line_register(roles_role_line);
	popup_provider_register(&resident_provider);
	event_listen(EVENT_TOOL_CONNECTED, roles_on_tool_connected, NULL);
	event_listen(EVENT_STARTING, roles_on_starting, NULL);
	event_listen(EVENT_SERVER_LISTENING, roles_on_listening, NULL);
	event_listen(EVENT_CHILD_EXITING, roles_on_child_exiting, NULL);
	event_listen(EVENT_PANE_EXITED, roles_on_pane_exited, NULL);
	event_listen(EVENT_CHILD_EXITED, roles_on_child_exited, NULL);
	event_listen(EVENT_PANE_SPAWNED, roles_on_pane_spawned, NULL);
	event_listen(EVENT_PANE_GONE, roles_on_pane_gone, NULL);
	/* Before requests', as the lost client's wait-roles end first. */
	event_listen_first(EVENT_CLIENT_LOST, roles_on_client_lost, NULL);
	event_listen(EVENT_DEFAULTS, roles_on_defaults, NULL);
	event_listen(EVENT_DEFAULTS_LATE, roles_on_defaults_late, NULL);
	event_listen(EVENT_OPTION_DEFAULT, roles_on_option_default, NULL);
	event_listen(EVENT_CONFIG_SOURCING, roles_on_config_sourcing, NULL);
	event_listen(EVENT_CONFIG_SOURCED, roles_on_config_sourced, NULL);
}
