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

#include "tmux.h"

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
	cmd_free_argv(*argc, *argv);
	*argc = n;
	*argv = words;
}
#endif

/*
 * Start a program from the server with no shell and no pane, without waiting
 * for it. With -S, start it as one that stays running and draws menus for the
 * server (resident.c), unless it is running already, so the first menu that
 * asks for it doesn't wait for it to start.
 */

static enum cmd_retval	cmd_start_program_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_start_program_entry = {
	.name = "start-program",
	.alias = NULL,

	.args = { "c:e:HK:NRSrw", 1, -1, NULL },
	.usage = "[-HNRSrw] [-c start-directory] [-e environment] [-K key] "
	    "program [argument ...]",

	.flags = CMD_AFTERHOOK,
	.exec = cmd_start_program_exec
};

/*
 * Start a program the world owns (started.c): in a job of its own, its output in
 * its role's log. Its environment is the one job_run gives a program with no
 * session: the global environment, so its PATH, not the server process's (fixed
 * when the server started and carried over by upgrade-server), finds an
 * unqualified program, and a folder home-sync puts on PATH later is seen
 * without a new server.
 */
static int
cmd_start_program_spawn(int argc, char **argv, struct args *args, int role,
    enum started_readiness readiness, pid_t asker, pid_t *pid, uint64_t *id,
    u_int over, char **cause)
{
	struct environ		*env;
	struct args_value	*av;
	int			 ok;

	/* A role draws even before the config ends: TERM, COLORTERM. */
	env = environ_for_session(NULL, 0);
	for (av = args != NULL ? args_first_value(args, 'e') : NULL; av != NULL;
	    av = args_next_value(av))
		environ_put(env, av->string, 0);
	ok = started_start(argc, argv, role,
	    args != NULL ? args_get(args, 'c') : NULL, env, over, readiness,
	    asker, 0, pid, id, cause) == 0;
	environ_free(env);
	return (ok);
}

/*
 * The world's file name in its folder ("ordos.exe"), set by the program tmux is
 * built into (at_tmux_set_world_file), or NULL: this process's own file.
 */
static char	*start_program_world_file;

void
at_tmux_set_world_file(const char *name)
{
	free(start_program_world_file);
	start_program_world_file = (name == NULL ? NULL : xstrdup(name));
}

/* The world's file name, or NULL when none was set. */
const char *
start_program_world_name(void)
{
	return (start_program_world_file);
}

/*
 * The file the world runs from: with -R, the program is a role of the world's
 * one executable (ordos.md 2.1), so the world starts its own roles, and its
 * server, as copies of itself, never by a name on PATH. A command typed by its
 * own name reaches this process through a hard link named for it (Windows
 * reports the link's path as the running file), so the file is the world's
 * own name in the same folder, where every link sits beside it.
 */
int
start_program_self(char *path, size_t size)
{
	char	*slash;
	size_t	 used;
#if defined(_WIN32)
	char	*back;
	DWORD	 n =GetModuleFileNameA(NULL, path, (DWORD)size);

	if (n == 0 || n >= size)
		return (-1);
#elif defined(__APPLE__)
	if (proc_pidpath(getpid(), path, (uint32_t)size) <= 0)
		return (-1);
#elif defined(__linux__)
	ssize_t	 n = readlink("/proc/self/exe", path, size - 1);
	char	*deleted;

	if (n <= 0)
		return (-1);
	path[n] = '\0';
	/* Moved over, the file is "<path> (deleted)": the new build is at <path>. */
	if ((deleted = strstr(path, " (deleted)")) != NULL && deleted[10] == '\0')
		*deleted = '\0';
#else
	(void)path;
	(void)size;
	return (-1);
#endif
	if (start_program_world_file == NULL)
		return (0);
	slash = strrchr(path, '/');
#if defined(_WIN32)
	if ((back = strrchr(path, '\\')) != NULL && (slash == NULL || back > slash))
		slash = back;
#endif
	used = (slash == NULL ? 0 : (size_t)(slash + 1 - path));
	if (used + strlen(start_program_world_file) >= size)
		return (-1);
	strlcpy(path + used, start_program_world_file, size - used);
	return (0);
}

static enum cmd_retval
cmd_start_program_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args	*args = cmd_get_args(self);
	char		**argv;
	int		  argc, ok;
	key_code	  key = KEYC_NONE;
	const char	 *keyname = args_get(args, 'K');
	char		  self_path[4096];
	pid_t		  pid = -1;
	struct client	 *c;
	u_int		  over = 0, caller_pane;
	char		 *cause = NULL;
	enum started_readiness readiness = STARTED_READY_STARTED;
	pid_t		  asker = 0;
	uint64_t	  id = 0;

	if (keyname != NULL) {
		key = key_string_lookup_string(keyname);
		if (key == KEYC_NONE || key == KEYC_UNKNOWN) {
			cmdq_error(item, "unknown key: %s", keyname);
			return (CMD_RETURN_ERROR);
		}
	}

	if (args_has(args, 'S')) {
		if (resident_prepare(args_string(args, 0)) != 0) {
			cmdq_error(item, "can't start %s", args_string(args, 0));
			return (CMD_RETURN_ERROR);
		}
		return (CMD_RETURN_NORMAL);
	}

	args_to_vector(args, &argc, &argv);
#ifdef _WIN32
	/* A tool's (a typed request's) words; a lone one is never quoted. */
	if (cmdq_get_answer(item) != NULL && argc > 1)
		start_program_unquote(&argc, &argv);
#endif
	if (args_has(args, 'R')) {
		if (start_program_self(self_path, sizeof self_path) != 0) {
			cmd_free_argv(argc, argv);
			cmdq_error(item, "can't find this program's own file");
			return (CMD_RETURN_ERROR);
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
	c = cmdq_get_client(item);
	if (c != NULL && (~c->flags & CLIENT_TOOL) && c->session != NULL &&
	    c->session->curw != NULL && c->session->curw->window->active != NULL)
		over = c->session->curw->window->active->id + 1;
	/*
	 * Asked by a tool, the pane its caller is in (a role's descendant is in
	 * the pane the role was started for): what the role starts resolves
	 * there too, as when the caller started it itself (at-claude's host).
	 */
	else if (c != NULL && (c->flags & CLIENT_TOOL) &&
	    server_tool_caller_pane(c, &caller_pane) == 0)
		over = caller_pane + 1;
	/*
	 * Every start is recorded (started.c): a role started by its build's file
	 * (a program moving itself onto a new build starts its successor so) is
	 * one of the world's, which list-roles and the move find; the others are
	 * left out there.
	 */
	if (args_has(args, 'r'))
		readiness = STARTED_READY_TOLD;
	else if (args_has(args, 'w'))
		readiness = STARTED_READY_CONNECTED;
	/* -N: the asking role's successor, in its job (started.c). */
	if (args_has(args, 'N')) {
		if (c == NULL || c->pid <= 0) {
			cmd_free_argv(argc, argv);
			cmdq_error(item, "only a role can start its successor");
			return (CMD_RETURN_ERROR);
		}
		asker = c->pid;
	}
	ok = cmd_start_program_spawn(argc, argv, args, args_has(args, 'R'),
	    readiness, asker, &pid, &id, over, &cause);
	cmd_free_argv(argc, argv);
	/*
	 * A role told Moving moves itself by what it starts (at-claude's
	 * update): the move watches it (server-move.c). A successor (-N) is
	 * the move's own wait already.
	 */
	if (c != NULL && (c->flags & CLIENT_TOOL) && c->pid > 0 && asker == 0) {
		server_move_start_asked(c->pid, ok ? id : 0,
		    ok ? NULL : (cause != NULL ? cause : "can't start"));
	}
	if (!ok) {
		cmdq_error(item, "%s", cause != NULL ? cause : "can't start");
		free(cause);
		return (CMD_RETURN_ERROR);
	}
	/* -H: it holds something a person started; the move leaves it be. */
	if (args_has(args, 'H'))
		started_hold(id);
	if (key != KEYC_NONE)
		options_set_string(global_s_options, "@start-program-key", 0,
		    "%s", keyname);
	started_answer_start(item, id);
	return (CMD_RETURN_NORMAL);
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
