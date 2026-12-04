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
#endif
#ifdef __APPLE__
#include <libproc.h>
#endif

/*
 * Start a program from the server with no shell and no pane, without waiting
 * for it. With -S, start it as one that stays running and draws menus for the
 * server (resident.c), unless it is running already, so the first menu that
 * asks for it doesn't wait for it to start.
 */

static enum cmd_retval	cmd_start_program_exec(struct cmd *, struct cmdq_item *);

#ifdef _WIN32
/* What start-program started on Windows, which runs as no job of tmux's. */
static HANDLE	cmd_start_program_started[64];
static u_int	cmd_start_program_over[64];	/* the pane it was started for, + 1 */
static u_int	cmd_start_program_nstarted;
#endif

#ifdef _WIN32
/* Keep a started program's handle while it runs; the oldest goes when full. */
static void
cmd_start_program_keep(HANDLE h, u_int over)
{
	u_int	i, n = 0;

	for (i = 0; i < cmd_start_program_nstarted; i++) {
		if (WaitForSingleObject(cmd_start_program_started[i], 0) == WAIT_TIMEOUT) {
			cmd_start_program_over[n] = cmd_start_program_over[i];
			cmd_start_program_started[n++] = cmd_start_program_started[i];
		} else
			CloseHandle(cmd_start_program_started[i]);
	}
	if (n == nitems(cmd_start_program_started)) {
		CloseHandle(cmd_start_program_started[0]);
		memmove(cmd_start_program_started, cmd_start_program_started + 1,
		    (n - 1) * sizeof *cmd_start_program_started);
		memmove(cmd_start_program_over, cmd_start_program_over + 1,
		    (n - 1) * sizeof *cmd_start_program_over);
		n--;
	}
	cmd_start_program_over[n] = over;
	cmd_start_program_started[n++] = h;
	cmd_start_program_nstarted = n;
}
#endif

/*
 * Whether any of pids is a program start-program started that still runs, with
 * *over the pane it was started for + 1 (a person's key or menu), or 0.
 */
int
start_program_has_pid(const u_int *pids, size_t n, u_int *over)
{
#ifdef _WIN32
	u_int	i;
	size_t	j;
	DWORD	id;

	for (i = 0; i < cmd_start_program_nstarted; i++) {
		if (WaitForSingleObject(cmd_start_program_started[i], 0) != WAIT_TIMEOUT)
			continue;
		id = GetProcessId(cmd_start_program_started[i]);
		for (j = 0; j < n; j++) {
			if (pids[j] == id) {
				*over = cmd_start_program_over[i];
				return (1);
			}
		}
	}
#else
	/* Elsewhere start-program runs a job, which job_has_pid finds. */
	(void)pids;
	(void)n;
	(void)over;
#endif
	return (0);
}

const struct cmd_entry cmd_start_program_entry = {
	.name = "start-program",
	.alias = NULL,

	.args = { "c:e:K:RS", 1, -1, NULL },
	.usage = "[-RS] [-c start-directory] [-e environment] [-K key] "
	    "program [argument ...]",

	.flags = CMD_AFTERHOOK,
	.exec = cmd_start_program_exec
};

#ifdef _WIN32
/*
 * The program outlives the server, so it has no console or inherited handles.
 * Its environment is the one job_run gives a program with no session, as on
 * other platforms: the global environment, so its PATH, not the server
 * process's (fixed when the server started and carried over by upgrade-server),
 * finds an unqualified program, and a folder home-sync puts on PATH later is
 * seen without a new server.
 */
static int
cmd_start_program_spawn(int argc, char **argv, struct args *args, pid_t *pid,
    u_int over)
{
	STARTUPINFOW		 si;
	PROCESS_INFORMATION	 pi;
	struct environ		*env;
	wchar_t			*application, *wcmd;
	char			*cmdline, *envblock;
	int			 n, ok = 0;
	struct args_value	*av;
	const char		*cwd = args != NULL ? args_get(args, 'c') : NULL;
	wchar_t			*wcwd = NULL;

	cmdline = win32_argv_to_cmdline(argc, argv);
	n = MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, NULL, 0);
	wcmd = xcalloc(n, sizeof *wcmd);
	MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, wcmd, n);
	free(cmdline);

	env = environ_for_session(NULL, !cfg_finished);
	for (av = args != NULL ? args_first_value(args, 'e') : NULL; av != NULL;
	    av = args_next_value(av))
		environ_put(env, av->string, 0);
	envblock = environ_to_win32_block(env);
	if (cwd != NULL && *cwd != '\0') {
		n = MultiByteToWideChar(CP_UTF8, 0, cwd, -1, NULL, 0);
		wcwd = xcalloc(n, sizeof *wcwd);
		MultiByteToWideChar(CP_UTF8, 0, cwd, -1, wcwd, n);
	}
	environ_free(env);

	if (win32_child_application(wcmd, envblock, &application)) {
		memset(&si, 0, sizeof si);
		si.cb = sizeof si;
		AllowSetForegroundWindow(ASFW_ANY);
		ok = CreateProcessW(application, wcmd, NULL, NULL, FALSE,
		    DETACHED_PROCESS|CREATE_UNICODE_ENVIRONMENT, envblock, wcwd,
		    &si, &pi);
		if (ok) {
			CloseHandle(pi.hThread);
			cmd_start_program_keep(pi.hProcess, over);
			*pid = (pid_t)pi.dwProcessId;
		}
		free(application);
	}
	free(envblock);
	free(wcwd);
	free(wcmd);
	return (ok);
}
#else
static int
cmd_start_program_spawn(int argc, char **argv, struct args *args, pid_t *pid,
    u_int over)
{
	struct environ		*env = environ_create();
	struct args_value	*av;
	struct job		*job;

	for (av = args != NULL ? args_first_value(args, 'e') : NULL; av != NULL;
	    av = args_next_value(av))
		environ_put(env, av->string, 0);
	job = job_run(NULL, argc, argv, env, NULL,
	    args != NULL ? args_get(args, 'c') : NULL, NULL,
	    NULL, NULL, NULL, JOB_NOWAIT, -1, -1, -1, -1);
	environ_free(env);
	if (job != NULL) {
		*pid = job_get_pid(job);
		if (over != 0)
			job_set_pane(job, over);
	}
	return (job != NULL);
}
#endif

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
	u_int		  over = 0;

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
	ok = cmd_start_program_spawn(argc, argv, args, &pid, over);
	/*
	 * Every start is recorded: a role started by its build's file (a program
	 * moving itself onto a new build starts its successor so) is one of the
	 * world's, which list-roles and the move find; the others are left out there.
	 */
	if (ok)
		server_move_started(pid, argc, argv);
	cmd_free_argv(argc, argv);
	if (!ok) {
		cmdq_error(item, "can't start %s", args_string(args, 0));
		return (CMD_RETURN_ERROR);
	}
	if (key != KEYC_NONE)
		options_set_string(global_s_options, "@start-program-key", 0,
		    "%s", keyname);
	return (CMD_RETURN_NORMAL);
}

/* Start a role of the world from argv[0] (a build's file), recorded for the move. */
int
start_program_role(int argc, char **argv)
{
	pid_t	pid = -1;

	if (!cmd_start_program_spawn(argc, argv, NULL, &pid, 0))
		return (0);
	server_move_started(pid, argc, argv);
	return (1);
}
