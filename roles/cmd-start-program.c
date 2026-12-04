/* $OpenBSD$ */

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

#include <sys/types.h>

#include <stdlib.h>

#include "roles.h"

#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#ifdef __APPLE__
#include <libproc.h>
#endif

#ifdef _WIN32
/*
 * A tool's program words come quoted for a Windows command line
 * (at_glue_program_word: a pane's words are joined as given), so they are read
 * back into the words themselves, which started.c quotes once. Unread, a word
 * with a space reached the program quoted twice.
 */
static void
start_program_unquote(int *argc, char ***argv)
{
	struct evbuffer	*evb = evbuffer_new();
	wchar_t		*wline, **wargv;
	char		**words, *line;
	int		  i, n, size;

	for (i = 0; i < *argc; i++)
		evbuffer_add_printf(evb, "%s%s", i == 0 ? "" : " ", (*argv)[i]);
	line = xstrndup((const char *)EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
	evbuffer_free(evb);
	n = MultiByteToWideChar(CP_UTF8, 0, line, -1, NULL, 0);
	wline = xcalloc(n, sizeof *wline);
	MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, n);
	free(line);
	wargv = CommandLineToArgvW(wline, &n);
	free(wline);
	if (wargv == NULL)
		return;
	words = xcalloc(n + 1, sizeof *words);
	for (i = 0; i < n; i++) {
		size = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0,
		    NULL, NULL);
		words[i] = xcalloc(1, size > 0 ? size : 1);
		WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, words[i], size, NULL,
		    NULL);
	}
	LocalFree(wargv);
	words_free(*argc, *argv);
	*argc = n;
	*argv = words;
}
#endif

/*
 * Start a program from the server with no shell and no pane, without waiting
 * for it. With -S, start it as one that stays running and draws menus for the
 * server (resident.c), unless it is running already, so the first menu that
 * asks for it doesn't wait for it to start. With -M, it is the asking role's
 * mover: what that role, told Moving, starts to move itself (RoleStart.mover).
 */

static enum command_result	cmd_start_program_exec(struct command *,
				    struct command_item *);

const struct command_entry cmd_start_program_entry = {
	.piece = "roles",
	.noun = "role",
	.verb = "start",
	.name = "start-program",
	.alias = NULL,

	.args = "c:e:HK:MNRSrw",
	.lower = 1,
	.upper = -1,
	.usage = "[-HMNRSrw] [-c start-directory] [-e environment] [-K key] "
	    "program [argument ...]",

	.flags = COMMAND_AFTERHOOK,
	.exec = cmd_start_program_exec
};

/* Who hears what a tool's start-program started (the move, by registering). */
static roles_tool_start_cb	start_program_told;

void
roles_tool_start_listen(roles_tool_start_cb cb)
{
	start_program_told = cb;
}

/*
 * Start a program the world owns (started.c): in a job of its own, its output in
 * its role's log. Its environment is the one job_run gives a program with no
 * session: the global environment, so its PATH, not the server process's (fixed
 * when the server started and carried over by upgrade-server), finds an
 * unqualified program, and a folder home-sync puts on PATH later is seen
 * without a new server.
 */
static int
cmd_start_program_spawn(int argc, char **argv, struct command *self, int role,
    enum started_readiness readiness, pid_t asker, pid_t *pid, uint64_t *id,
    u_int over, char **cause)
{
	struct environment	*env;
	struct command_value	*cv;
	int			 ok;

	/* A role draws even before the config ends: TERM, COLORTERM. */
	env = environment_for_session(ORDOS_NONE);
	for (cv = self != NULL ? command_args_first_value(self, 'e') : NULL;
	    cv != NULL; cv = command_args_next_value(cv))
		environment_put(env, command_value_string(cv));
	ok = started_start(argc, argv, role,
	    self != NULL ? command_args_get(self, 'c') : NULL, env, over,
	    readiness, asker, 0, pid, id, cause) == 0;
	environment_free(env);
	return (ok);
}

static enum command_result
cmd_start_program_exec(struct command *self, struct command_item *item)
{
	char		**argv;
	int		  argc, ok;
	const char	 *keyname = command_args_get(self, 'K');
	char		  self_path[4096];
	pid_t		  pid = -1;
	u_int		  c = command_item_client(item);
	u_int		  over = 0, caller_pane;
	char		 *cause = NULL;
	enum started_readiness readiness = STARTED_READY_STARTED;
	pid_t		  asker = 0;
	uint64_t	  id = 0;

	if (keyname != NULL) {
		if (!key_known(keyname)) {
			command_error(item, "unknown key: %s", keyname);
			return (COMMAND_ERROR);
		}
	}

	if (command_has(self, 'S')) {
		if (resident_prepare(command_args_string(self, 0)) != 0) {
			command_error(item, "can't start %s",
			    command_args_string(self, 0));
			return (COMMAND_ERROR);
		}
		return (COMMAND_NORMAL);
	}

	command_args_vector(self, &argc, &argv);
#ifdef _WIN32
	/* A tool's (a typed request's) words; a lone one is never quoted. */
	if (answer_wanted(item) && argc > 1)
		start_program_unquote(&argc, &argv);
#endif
	if (command_has(self, 'R')) {
		if (platform_self_path(self_path, sizeof self_path) != 0) {
			words_free(argc, argv);
			command_error(item, "can't find this program's own file");
			return (COMMAND_ERROR);
		}
		argv = xreallocarray(argv, argc + 2, sizeof *argv);
		memmove(argv + 1, argv, (argc + 1) * sizeof *argv);
		argv[0] = xstrdup(self_path);
		argc++;
	}
	/*
	 * Started by a person's key or menu, it answers with the pane the menu is
	 * over, that client's active pane (which-world, gap f).
	 */
	if (c != ORDOS_NONE && !client_is_tool(c) &&
	    client_active_pane(c) != ORDOS_NONE)
		over = client_active_pane(c) + 1;
	/*
	 * Asked by a tool, the pane its caller is in (a role's descendant is in
	 * the pane the role was started for): what the role starts resolves
	 * there too, as when the caller started it itself (at-claude's host).
	 */
	else if (c != ORDOS_NONE && client_is_tool(c) &&
	    client_caller_pane(c, &caller_pane) == 0)
		over = caller_pane + 1;
	/*
	 * Every start is recorded (started.c): a role started by its build's file
	 * (a program moving itself onto a new build starts its successor so) is
	 * one of the world's, which list-roles and the move find; the others are
	 * left out there.
	 */
	if (command_has(self, 'r'))
		readiness = STARTED_READY_TOLD;
	else if (command_has(self, 'w'))
		readiness = STARTED_READY_CONNECTED;
	/* -N: the asking role's successor, in its job (started.c). */
	if (command_has(self, 'N')) {
		if (c == ORDOS_NONE || client_pid(c) <= 0) {
			words_free(argc, argv);
			command_error(item, "only a role can start its successor");
			return (COMMAND_ERROR);
		}
		asker = (pid_t)client_pid(c);
	}
	ok = cmd_start_program_spawn(argc, argv, self, command_has(self, 'R'),
	    readiness, asker, &pid, &id, over, &cause);
	words_free(argc, argv);
	/*
	 * A role told Moving moves itself by the program it marks as its mover
	 * (-M; at-claude's update): the move watches it
	 * (roles_tool_start_listen). Anything else it starts is not its move,
	 * and a successor (-N) is the move's own wait already.
	 */
	if (command_has(self, 'M') && c != ORDOS_NONE && client_is_tool(c) &&
	    client_pid(c) > 0 && asker == 0 && start_program_told != NULL) {
		start_program_told((pid_t)client_pid(c), ok ? id : 0,
		    ok ? NULL : (cause != NULL ? cause : "can't start"));
	}
	if (!ok) {
		command_error(item, "%s", cause != NULL ? cause : "can't start");
		free(cause);
		return (COMMAND_ERROR);
	}
	/* -H: it holds something a person started; the move leaves it be. */
	if (command_has(self, 'H'))
		started_hold(id);
	if (keyname != NULL)
		option_session_set("@start-program-key", keyname);
	started_answer_start(item, id);
	return (COMMAND_NORMAL);
}

/*
 * Start a role of the world from argv[0] (a build's file), recorded for the
 * move: 1 and its pid, or 0 and why.
 */
int
start_program_role(int argc, char **argv, pid_t *pid, char **cause)
{
	return (cmd_start_program_spawn(argc, argv, NULL, 1,
	    STARTED_READY_STARTED, 0, pid, NULL, 0, cause));
}
