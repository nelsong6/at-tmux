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

/*
 * What the sessions role starts outside panes (start-program, the program
 * table's background programs, the move's restarts), and the one way it starts
 * them. The world owns each (kb ordos-container-is-lifetime): it runs directly,
 * never through a shell, in a job of its own the sessions role holds (Windows;
 * elsewhere a process group of its own), which ends everything in it when it
 * ends; and its output is kept (kb ordos-keeps-background-output): stdout and
 * stderr are appended to its role's own log, <role>.log beside the world's
 * sessions.log, each start and each end marked with the world, the role, its
 * pid and the time.
 *
 * This record is the world's own answer to "is it running" and "which role is
 * this process": nothing scans the process table. It has no cap; a process
 * leaves it only when it has ended. @ordos-started carries it (pid and words)
 * through upgrade-server, and the new build takes each one back, job and all,
 * before the old build exits (started_adopt).
 */

#include <sys/types.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <paths.h>
#include <unistd.h>
#endif

#include "tmux.h"

#ifdef _WIN32
#include <windows.h>
#endif

/* A wait on an instance: a person's or tool's wait-role, or the world's own. */
struct started_wait {
	struct cmdq_item		*item;
	started_cb			 cb;	/* the world's own, instead of item */
	void				*arg;
	enum started_watch_for		 watch;
	pid_t				 after;	/* up means a process other than this */
	TAILQ_ENTRY(started_wait)	 entry;
};

/* A pane whose next program the world waits on (the move's). */
struct started_expect {
	u_int				 pane;	/* its id */
	enum started_readiness		 readiness;	/* of its next program */
	started_cb			 cb;
	void				*arg;
	TAILQ_ENTRY(started_expect)	 entry;
};
static TAILQ_HEAD(, started_expect) started_expects =
    TAILQ_HEAD_INITIALIZER(started_expects);



struct started {
	uint64_t		 id;	/* the world's, never reused */
	pid_t			 pid;	/* its process now (a successor's) */
	enum started_readiness	 readiness;
	int			 ready;
	int			 ended;
	long long		 exit;
	char			*how;
	char			*output;	/* the last of it, once ended */
	long long		 offset;	/* where its output starts in log */
	TAILQ_HEAD(, started_wait) waits;
	char			*role;
	char			*log;
	int			 argc;
	char			**argv;
	u_int			 over;	/* the pane it was started for, + 1 */
	u_int			 pane;	/* the pane it is the program of, + 1 */
	time_t			 when;
	pid_t			 prev;	/* a successor's asker, until it is up */
	int			 held;	/* holds a person's; the move keeps it */
#ifdef _WIN32
	HANDLE			 process;
	HANDLE			 prev_process;
#endif
	TAILQ_ENTRY(started)	 entry;
};
static TAILQ_HEAD(, started) started_list = TAILQ_HEAD_INITIALIZER(started_list);
static uint64_t	started_next_id = 1;
static u_int	started_nended;

/* Ended starts kept for WaitRole; a running one is never forgotten. */
#define STARTED_KEEP_ENDED 64
/* The most of a role's output an ended state carries. */
#define STARTED_OUTPUT_TAIL 4096

static void	started_answer(struct cmdq_item *, struct started *);
static void	started_state_of(struct started *, struct started_state *);
static void	started_pane_program(struct window_pane *, struct started *);
static char	*started_tail(const char *, long long);
static void	started_forget_ended(void);

/* The file name of path, without .exe. */
static char *
started_base(const char *path)
{
	const char	*slash = strrchr(path, '/'), *back = strrchr(path, '\\');
	char		*base, *dot;

	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
	base = xstrdup(slash == NULL ? path : slash + 1);
	if ((dot = strrchr(base, '.')) != NULL && strcasecmp(dot, ".exe") == 0)
		*dot = '\0';
	return (base);
}

/* Whether path is the world's own file (ordos, ordos.exe), in any folder. */
static int
started_is_world_file(const char *path)
{
	char	*base = started_base(path);
	int	 is = strcasecmp(base, "ordos") == 0;

	free(base);
	return (is);
}

/*
 * The role a start is: with role set, argv[1] (argv[0] is the world's file);
 * otherwise the program's own name. Only letters, digits, '-', '_' and '.' are
 * kept, so it names a file.
 */
static char *
started_role_name(int argc, char **argv, int role)
{
	char	*name, *cp;

	if (role && argc > 1)
		name = xstrdup(argv[1]);
	else
		name = started_base(argc > 0 ? argv[0] : "program");
	for (cp = name; *cp != '\0'; cp++) {
		if (!isalnum((u_char)*cp) && *cp != '-' && *cp != '_' &&
		    *cp != '.')
			*cp = '_';
	}
	if (*name == '\0' || *name == '.') {
		free(name);
		name = xstrdup("program");
	}
	return (name);
}

/* The folder the world's logs are in: ORDOS_LOG's, else the world's own. */
static char *
started_log_dir(void)
{
	const char	*file = getenv("ORDOS_LOG");
	char		*dir, *slash, *back;

	if (file != NULL && *file != '\0') {
		dir = xstrdup(file);
		slash = strrchr(dir, '/');
		back = strrchr(dir, '\\');
		if (back != NULL && (slash == NULL || back > slash))
			slash = back;
		if (slash != NULL) {
			*slash = '\0';
			return (dir);
		}
		free(dir);
		return (xstrdup("."));
	}
	return (ordos_dir(NULL));
}

/* The log a role's output goes to. */
char *
started_log_path(const char *role)
{
	char	*dir, *path;

	if ((dir = started_log_dir()) == NULL)
		return (NULL);
	xasprintf(&path, "%s/%s.log", dir, role);
	free(dir);
	return (path);
}

/* The time now as a log line gives it. */
static void
started_now(char *buf, size_t size)
{
	time_t		 t = time(NULL);
	struct tm	*tm = localtime(&t);

	if (tm == NULL || strftime(buf, size, "%Y-%m-%d %H:%M:%S %z", tm) == 0)
		strlcpy(buf, "?", size);
}

/* The line that marks a start in the role's log. */
static char *
started_start_line(struct started *st)
{
	char	 now[64], *words, *line;

	started_now(now, sizeof now);
	/* The words as the OS's command line has them, as a person reads one. */
#ifdef _WIN32
	words = win32_argv_to_cmdline(st->argc, st->argv);
#else
	words = cmd_stringify_argv(st->argc, st->argv);
#endif
	xasprintf(&line, "--- %s world %s: %s started, pid %ld: %s\n", now,
	    socket_label(socket_path), st->role, (long)st->pid, words);
	free(words);
	return (line);
}

/* Append a line to a role's log. */
static void
started_log_append(const char *path, const char *line)
{
	FILE	*f;

	if (path == NULL || (f = fopen(path, "ab")) == NULL)
		return;
	fputs(line, f);
	fclose(f);
}

/* Write the record to @ordos-started, which upgrade-server carries. */
static void
started_save(void)
{
	struct started	*st;
	struct evbuffer	*evb = evbuffer_new();
	int		 i;

	char		 job[128];

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->ended)
			continue;
		*job = '\0';
#ifdef _WIN32
		win32_pane_job_name(st->pid, job, sizeof job);
#endif
		/*
		 * pid,id,readiness,ready,job,pane,role,held then the words:
		 * list-roles reads the pid.
		 */
		evbuffer_add_printf(evb, "%ld,%llu,%d,%d,%s,%u,%s,%d",
		    (long)st->pid, (unsigned long long)st->id, (int)st->readiness,
		    st->ready, job, st->pane, st->role, st->held);
		for (i = 0; i < st->argc; i++)
			evbuffer_add_printf(evb, "\t%s", st->argv[i]);
		evbuffer_add(evb, "\n", 1);
	}
	options_set_string(global_options, "@ordos-started", 0, "%.*s",
	    (int)EVBUFFER_LENGTH(evb), (const char *)EVBUFFER_DATA(evb));
	evbuffer_free(evb);
}

static struct started *
started_add(pid_t pid, int argc, char **argv, const char *role, u_int over)
{
	struct started	*st;

	st = xcalloc(1, sizeof *st);
	st->id = started_next_id++;
	TAILQ_INIT(&st->waits);
	st->pid = pid;
	st->argc = argc;
	st->argv = cmd_copy_argv(argc, argv);
	st->role = xstrdup(role);
	st->log = started_log_path(role);
	st->over = over;
	st->when = time(NULL);
	TAILQ_INSERT_TAIL(&started_list, st, entry);
	return (st);
}

static void
started_free(struct started *st)
{
#ifdef _WIN32
	if (st->prev_process != NULL)
		CloseHandle(st->prev_process);
	if (st->process != NULL)
		CloseHandle(st->process);
#endif
	cmd_free_argv(st->argc, st->argv);
	free(st->role);
	free(st->log);
	free(st->how);
	free(st->output);
	free(st);
}

#ifdef _WIN32
/* An inheritable handle to the end of path, for appending, or NULL. */
static HANDLE
started_open_log(const char *path)
{
	SECURITY_ATTRIBUTES	 sa = { sizeof sa, NULL, TRUE };
	wchar_t			*wpath;
	HANDLE			 h;
	int			 n;

	if (path == NULL)
		return (NULL);
	n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
	wpath = xcalloc(n, sizeof *wpath);
	MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, n);
	h = CreateFileW(wpath, FILE_APPEND_DATA|SYNCHRONIZE,
	    FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, &sa,
	    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	free(wpath);
	return (h == INVALID_HANDLE_VALUE ? NULL : h);
}

static int
started_spawn(int argc, char **argv, const char *role, const char *cwd,
    struct environ *env, pid_t asker, int front, pid_t *pid, HANDLE *process,
    long long *offset, char **cause)
{
	LARGE_INTEGER		 end;
	STARTUPINFOEXW		 si;
	PROCESS_INFORMATION	 pi;
	SECURITY_ATTRIBUTES	 sa = { sizeof sa, NULL, TRUE };
	HANDLE			 out, in, inherit[2];
	wchar_t			*application = NULL, *wcmd, *wcwd = NULL;
	char			*cmdline, *envblock, *log, *line;
	SIZE_T			 size = 0;
	struct started		 mark;
	DWORD			 written;
	int			 n, ok = 0;

	log = started_log_path(role);
	if ((out = started_open_log(log)) == NULL) {
		xasprintf(cause, "can't open %s's log %s", role,
		    log == NULL ? "(no folder)" : log);
		free(log);
		return (-1);
	}
	in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE,
	    &sa, OPEN_EXISTING, 0, NULL);
	if (in == INVALID_HANDLE_VALUE) {
		CloseHandle(out);
		free(log);
		xasprintf(cause, "can't open NUL (error %lu)", GetLastError());
		return (-1);
	}

	cmdline = win32_argv_to_cmdline(argc, argv);
	n = MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, NULL, 0);
	wcmd = xcalloc(n, sizeof *wcmd);
	MultiByteToWideChar(CP_UTF8, 0, cmdline, -1, wcmd, n);
	free(cmdline);
	if (cwd != NULL && *cwd != '\0') {
		n = MultiByteToWideChar(CP_UTF8, 0, cwd, -1, NULL, 0);
		wcwd = xcalloc(n, sizeof *wcwd);
		MultiByteToWideChar(CP_UTF8, 0, cwd, -1, wcwd, n);
	}
	envblock = environ_to_win32_block(env);

	memset(&si, 0, sizeof si);
	si.StartupInfo.cb = sizeof si;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = in;
	si.StartupInfo.hStdOutput = out;
	si.StartupInfo.hStdError = out;
	inherit[0] = in;
	inherit[1] = out;
	InitializeProcThreadAttributeList(NULL, 1, 0, &size);
	si.lpAttributeList = xmalloc(size);
	if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0,
	    &size) && UpdateProcThreadAttribute(si.lpAttributeList, 0,
	    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL,
	    NULL) && win32_child_application(wcmd, envblock, &application)) {
		/*
		 * A console of its own with no window (kb no-popups-why): a
		 * console program it starts shares it. With none
		 * (DETACHED_PROCESS), each console program it started was given a
		 * console, and a window, of its own: the flash over the screen
		 * while an agent works (measured on upstairspc, ORD-17). Its
		 * output still goes to its log by the handles above.
		 */
		ok = CreateProcessW(application, wcmd, NULL, NULL, TRUE,
		    CREATE_NO_WINDOW|CREATE_UNICODE_ENVIRONMENT|CREATE_SUSPENDED|
		    EXTENDED_STARTUPINFO_PRESENT, envblock, wcwd,
		    &si.StartupInfo, &pi);
		if (!ok)
			xasprintf(cause, "can't start %s (error %lu)", argv[0],
			    GetLastError());
	} else
		xasprintf(cause, "can't start %s", argv[0]);
	DeleteProcThreadAttributeList(si.lpAttributeList);
	free(si.lpAttributeList);
	free(application);
	free(envblock);
	free(wcwd);
	free(wcmd);
	CloseHandle(in);

	/*
	 * A start meant to come to the front (a window a person opened) may take
	 * the foreground, it alone: granted while it is still suspended. No other
	 * start may, nor any other process (ASFW_ANY gave every process the
	 * right, and a window started behind took the front with it).
	 */
	if (ok && front)
		AllowSetForegroundWindow(pi.dwProcessId);

	/* A successor goes in its asker's job, which is from now on its. */
	if (ok && (asker != 0 ?
	    win32_pane_job_join(asker, (pid_t)pi.dwProcessId) :
	    win32_pane_job_start((pid_t)pi.dwProcessId)) != 0) {
		TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		xasprintf(cause, "can't give %s a job", argv[0]);
		ok = 0;
	}
	if (ok) {
		/* Marked before it runs, so the mark comes before its output. */
		memset(&mark, 0, sizeof mark);
		mark.pid = (pid_t)pi.dwProcessId;
		mark.role = (char *)role;
		mark.argc = argc;
		mark.argv = argv;
		line = started_start_line(&mark);
		WriteFile(out, line, (DWORD)strlen(line), &written, NULL);
		*offset = GetFileSizeEx(out, &end) ? (long long)end.QuadPart : 0;
		free(line);
		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);
		win32_process_watch(pi.hProcess, (pid_t)pi.dwProcessId);
		*pid = (pid_t)pi.dwProcessId;
		*process = pi.hProcess;
	}
	CloseHandle(out);
	free(log);
	return (ok ? 0 : -1);
}

/*
 * Start argv as the successor of wp's program: on the pane's own pseudo
 * console, in the pane's job, as the pane's program from then on. Its output is
 * the pane's, so it has no log.
 */
static int
started_spawn_pane(struct window_pane *wp, int argc, char **argv,
    const char *cwd, struct environ *env, pid_t *pid, HANDLE *process,
    char **cause)
{
	char	*cmdline, *envblock;
	int	 rc;

	if (wp->win32_pty == NULL) {
		xasprintf(cause, "pane %%%u has no console to start a successor "
		    "on", wp->id);
		return (-1);
	}
	cmdline = win32_argv_to_cmdline(argc, argv);
	envblock = environ_to_win32_block(env);
	rc = win32_pty_succeed(wp->win32_pty, cmdline,
	    (cwd != NULL && *cwd != '\0') ? cwd : wp->cwd, envblock, pid,
	    process);
	if (rc != 0) {
		xasprintf(cause, "can't start %s in pane %%%u (error %lu)",
		    argv[0], wp->id, GetLastError());
	}
	free(envblock);
	free(cmdline);
	if (rc != 0)
		return (-1);
	/* The pane runs it now: a respawn runs it again, and its end is the pane's. */
	cmd_free_argv(wp->argc, wp->argv);
	wp->argc = argc;
	wp->argv = cmd_copy_argv(argc, argv);
	wp->pid = *pid;
	win32_process_watch(*process, *pid);
	return (0);
}
#else
static int
started_spawn(int argc, char **argv, const char *role, const char *cwd,
    struct environ *env, pid_t asker, pid_t *pid, long long *offset,
    char **cause)
{
	sigset_t	 set, oldset;
	char		*log, **argvp, *line;
	struct started	 mark;
	int		 out, in, gate[2];
	pid_t		 child;
	char		 go;

	if (asker != 0) {
		/* A process group can't take a process of another session. */
		xasprintf(cause, "a successor in its asker's job is only on "
		    "Windows so far");
		return (-1);
	}
	log = started_log_path(role);
	if (log == NULL ||
	    (out = open(log, O_WRONLY|O_APPEND|O_CREAT|O_CLOEXEC, 0600)) == -1) {
		xasprintf(cause, "can't open %s's log %s", role,
		    log == NULL ? "(no folder)" : log);
		free(log);
		return (-1);
	}
	if ((in = open(_PATH_DEVNULL, O_RDONLY|O_CLOEXEC)) == -1 ||
	    pipe(gate) != 0) {
		if (in != -1)
			close(in);
		close(out);
		free(log);
		xasprintf(cause, "can't start %s: %s", argv[0], strerror(errno));
		return (-1);
	}

	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, &oldset);
	switch (child = fork()) {
	case -1:
		sigprocmask(SIG_SETMASK, &oldset, NULL);
		close(gate[0]);
		close(gate[1]);
		close(in);
		close(out);
		free(log);
		xasprintf(cause, "can't start %s: %s", argv[0], strerror(errno));
		return (-1);
	case 0:
		proc_clear_signals(server_proc, 1);
		sigprocmask(SIG_SETMASK, &oldset, NULL);
		/* Its own process group: what it leaves is ended with it. */
		setsid();
		close(gate[1]);
		/* Wait for the mark to be written before running. */
		while (read(gate[0], &go, 1) == -1 && errno == EINTR)
			;
		if (cwd != NULL && *cwd != '\0' && chdir(cwd) == 0)
			environ_set(env, "PWD", 0, "%s", cwd);
		environ_push(env);
		if (dup2(in, STDIN_FILENO) == -1 ||
		    dup2(out, STDOUT_FILENO) == -1 ||
		    dup2(out, STDERR_FILENO) == -1)
			_exit(127);
		closefrom(STDERR_FILENO + 1);
		argvp = cmd_copy_argv(argc, argv);
		execvp(argvp[0], argvp);
		dprintf(STDERR_FILENO, "can't run %s: %s\n", argvp[0],
		    strerror(errno));
		_exit(127);
	}
	sigprocmask(SIG_SETMASK, &oldset, NULL);
	close(gate[0]);
	memset(&mark, 0, sizeof mark);
	mark.pid = child;
	mark.role = (char *)role;
	mark.argc = argc;
	mark.argv = argv;
	line = started_start_line(&mark);
	if (write(out, line, strlen(line)) == -1)
		log_debug("%s: can't mark %s's start", __func__, role);
	*offset = (long long)lseek(out, 0, SEEK_END);
	free(line);
	close(gate[1]);
	close(in);
	close(out);
	free(log);
	*pid = child;
	return (0);
}
#endif

/* The live pane whose program is pid, or NULL. */
static struct window_pane *
started_pane_of(pid_t pid)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid == pid && (~wp->flags & PANE_EXITED))
			return (wp);
	}
	return (NULL);
}

/* The running start whose process is pid, or NULL. */
static struct started *
started_find_pid(pid_t pid)
{
	struct started	*st;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (!st->ended && st->pid == pid)
			return (st);
	}
	return (NULL);
}

/* The start id names, running or ended, or NULL. */
static struct started *
started_find_id(uint64_t id)
{
	struct started	*st;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->id == id)
			return (st);
	}
	return (NULL);
}

/* Answer every wait on st: it is ready, or has ended. */
static void
started_answer_waits(struct started *st)
{
	struct started_wait	*sw, *sw1;
	struct started_state	 ss;
	TAILQ_HEAD(, started_wait) told = TAILQ_HEAD_INITIALIZER(told);

	TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
		if (sw->cb != NULL) {
			if (!st->ended && (sw->watch == STARTED_WATCH_END ||
			    !st->ready || st->pid == sw->after))
				continue;
			/* Told once the list is done with: a watch may add one. */
			TAILQ_REMOVE(&st->waits, sw, entry);
			TAILQ_INSERT_TAIL(&told, sw, entry);
			continue;
		}
		started_answer(sw->item, st);
		TAILQ_REMOVE(&st->waits, sw, entry);
		cmdq_continue(sw->item);
		free(sw);
	}
	while ((sw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, sw, entry);
		started_state_of(st, &ss);
		sw->cb(sw->arg, &ss);
		free(sw);
	}
}

/* st is up and running. */
static void
started_set_ready(struct started *st)
{
	if (st->ready || st->ended)
		return;
	st->ready = 1;
	/* A successor that is up is the role's process: its asker may go. */
	st->prev = 0;
#ifdef _WIN32
	if (st->prev_process != NULL) {
		CloseHandle(st->prev_process);
		st->prev_process = NULL;
	}
#endif
	started_save();
	started_answer_waits(st);
}

/* st's state, as a watch is told it. */
static void
started_state_of(struct started *st, struct started_state *ss)
{
	/* Every field the watch reads: reverted is started_revert's alone. */
	memset(ss, 0, sizeof *ss);
	ss->id = st->id;
	ss->pid = st->pid;
	ss->ready = st->ready;
	ss->ended = st->ended;
	ss->exit = st->exit;
	ss->how = st->how != NULL ? st->how : "";
	ss->output = st->output != NULL ? st->output : "";
	ss->argc = st->argc;
	ss->argv = st->argv;
}

/*
 * Start argv as one of the world's own: with role, argv[1] is a role and
 * argv[0] the world's file. env is the whole environment it runs with; over is
 * the pane a person's key or menu started it for, + 1, or 0; readiness is when
 * it counts as up. With asker, the start is that running role's successor: it
 * starts in the asker's job, and the record's start is it from now on. *id is
 * the start's (the successor's is its asker's).
 */
int
started_start(int argc, char **argv, int role, const char *cwd,
    struct environ *env, u_int over, enum started_readiness readiness,
    pid_t asker, int front, pid_t *pid, uint64_t *id, char **cause)
{
	struct started		*st, *was = NULL;
	struct window_pane	*wp = NULL;
	char			*name, pidtext[32];
	pid_t			 child = -1;
	long long		 offset = 0;
	int			 rc;
#ifdef _WIN32
	HANDLE			 process = NULL;
#endif

	*cause = NULL;
	/*
	 * A successor's asker is a role the world started, or a pane's program
	 * (at-claude's host may be either): it starts in that one's job, a
	 * pane's on the pane's console.
	 */
	if (asker != 0) {
		if ((was = started_find_pid(asker)) != NULL && was->pane != 0)
			wp = window_pane_find_by_id(was->pane - 1);
		else if (was == NULL)
			wp = started_pane_of(asker);
		if ((was == NULL && wp == NULL) ||
		    (wp != NULL && wp->pid != asker)) {
			xasprintf(cause, "pid %ld is neither a role the world "
			    "started nor a pane's program, so it has no job to "
			    "start a successor in", (long)asker);
			return (-1);
		}
	}
	/*
	 * A successor is its asker's role, whichever build's file it runs; a
	 * start of the world's file runs the role its first argument names.
	 */
	if (was != NULL)
		name = xstrdup(was->role);
	else {
		name = started_role_name(argc, argv, role ||
		    (argc > 1 && started_is_world_file(argv[0])));
	}
#ifdef _WIN32
	if (wp != NULL) {
		rc = started_spawn_pane(wp, argc, argv, cwd, env, &child,
		    &process, cause);
	} else {
		rc = started_spawn(argc, argv, name, cwd, env, asker, front,
		    &child, &process, &offset, cause);
	}
#else
	if (wp != NULL) {
		xasprintf(cause, "a successor in a pane is only on Windows so far");
		rc = -1;
	} else {
		rc = started_spawn(argc, argv, name, cwd, env, asker, &child,
		    &offset, cause);
	}
#endif
	if (rc != 0) {
		free(name);
		return (-1);
	}
	if (was == NULL && wp != NULL) {
		/* A pane's program's successor is a role of the world's from now on. */
		was = started_add(child, argc, argv, name, wp->id + 1);
		was->pane = wp->id + 1;
		free(was->log);
		was->log = NULL;
	}
	if (was != NULL) {
		/* The role's process is the successor now; its asker may go. */
		st = was;
		/* Its asker carries on if it ends before it is up (started_revert). */
		if (was->ready && was->prev == 0) {
			st->prev = was->pid;
#ifdef _WIN32
			st->prev_process = st->process;
			st->process = NULL;
#endif
		}
		st->pid = child;
		cmd_free_argv(st->argc, st->argv);
		st->argc = argc;
		st->argv = cmd_copy_argv(argc, argv);
		st->offset = offset;
		st->ready = 0;
		st->readiness = readiness;
#ifdef _WIN32
		if (st->process != NULL)
			CloseHandle(st->process);
		st->process = process;
#endif
	} else {
		st = started_add(child, argc, argv, name, over);
		st->offset = offset;
		st->readiness = readiness;
#ifdef _WIN32
		st->process = process;
#endif
	}
	free(name);
	snprintf(pidtext, sizeof pidtext, "%ld", (long)child);
	log_event(was != NULL ? "started a successor" : "started", "role",
	    st->role, "pid", pidtext, "log", st->log != NULL ? st->log :
	    "(its pane's)", "front", front ? "1" : "0", (char *)NULL);
	if (readiness == STARTED_READY_STARTED)
		st->ready = 1;
	started_save();
	/* A successor up at once answers what waits on the instance. */
	if (st->ready)
		started_answer_waits(st);
	/* A pane's successor is the pane's new program, which the move may wait on. */
	if (wp != NULL)
		started_pane_program(wp, st);
	if (pid != NULL)
		*pid = child;
	if (id != NULL)
		*id = st->id;
	return (0);
}

/* The last of what path holds after offset, or "". */
static char *
started_tail(const char *path, long long offset)
{
	FILE		*f;
	long long	 size;
	char		*buf;
	size_t		 n;

	if (path == NULL || (f = fopen(path, "rb")) == NULL)
		return (xstrdup(""));
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0) {
		fclose(f);
		return (xstrdup(""));
	}
	if (size - offset > STARTED_OUTPUT_TAIL)
		offset = size - STARTED_OUTPUT_TAIL;
	if (offset < 0 || offset > size)
		offset = 0;
	buf = xcalloc(1, (size_t)(size - offset) + 1);
	n = 0;
	if (fseek(f, (long)offset, SEEK_SET) == 0)
		n = fread(buf, 1, (size_t)(size - offset), f);
	buf[n] = '\0';
	fclose(f);
	return (buf);
}

/* Keep only the newest STARTED_KEEP_ENDED ended starts nobody waits on. */
static void
started_forget_ended(void)
{
	struct started	*st, *st1;
	u_int		 n = 0;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->ended)
			n++;
	}
	TAILQ_FOREACH_SAFE(st, &started_list, entry, st1) {
		if (n <= STARTED_KEEP_ENDED)
			break;
		if (st->ended && TAILQ_EMPTY(&st->waits)) {
			TAILQ_REMOVE(&started_list, st, entry);
			started_free(st);
			n--;
		}
	}
}

/* Answer item with st's state: typed for a tool, as text for a person. */
static void
started_answer(struct cmdq_item *item, struct started *st)
{
	if (server_tool_role_state(item, st->id, st->role, st->pid, st->ready,
	    st->ended, st->exit, st->how, st->output))
		return;
	if (st->ended)
		cmdq_print(item, "%s %llu ended: %s", st->role,
		    (unsigned long long)st->id, st->how);
	else
		cmdq_print(item, "%s %llu ready", st->role,
		    (unsigned long long)st->id);
}

/* A wait on the end of a process the record doesn't hold (a window). */
struct started_pid_watch {
	pid_t				 pid;
	int				 connection;	/* its window's connection's end */
	started_cb			 cb;
	void				*arg;
	TAILQ_ENTRY(started_pid_watch)	 entry;
};
static TAILQ_HEAD(, started_pid_watch) started_pid_watches =
    TAILQ_HEAD_INITIALIZER(started_pid_watches);

/*
 * Tell cb once process pid has ended: by its instance's record if the world
 * started it, else (Windows) by its process object, which is signalled once it
 * has closed every handle (a window's one-window claim). 1 if it has ended
 * already (cb is not told), 0 if cb is told later, -1 if it can't be watched (a
 * process elsewhere that isn't the world's).
 */
int
started_watch_end_pid(pid_t pid, started_cb cb, void *arg)
{
	struct started			*st;
	struct started_pid_watch	*pw;
	struct client			*c;
#ifdef _WIN32
	HANDLE				 h;
#endif

	/* A running instance: its end is still to come. */
	if ((st = started_find_pid(pid)) != NULL) {
		started_watch(st->id, STARTED_WATCH_END, 0, cb, arg);
		return (0);
	}
	/*
	 * A window the world didn't start (one a test attached from its own
	 * process): the world holds nothing of it but its connection, so its
	 * end is that connection's (started_client_lost).
	 */
	TAILQ_FOREACH(c, &clients, entry) {
		if ((c->flags & CLIENT_CELLS) && (~c->flags & CLIENT_DEAD) &&
		    c->pid == pid)
			break;
	}
	if (c != NULL) {
		pw = xcalloc(1, sizeof *pw);
		pw->pid = pid;
		pw->connection = 1;
		pw->cb = cb;
		pw->arg = arg;
		TAILQ_INSERT_TAIL(&started_pid_watches, pw, entry);
		return (0);
	}
#ifdef _WIN32
	h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
	if (h == NULL)
		return (1);
	if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) {
		CloseHandle(h);
		return (1);
	}
	pw = xcalloc(1, sizeof *pw);
	pw->pid = pid;
	pw->cb = cb;
	pw->arg = arg;
	TAILQ_INSERT_TAIL(&started_pid_watches, pw, entry);
	win32_process_watch(h, pid);
	CloseHandle(h);
	return (0);
#else
	(void)pw;
	if (pid <= 0 || kill(pid, 0) != 0)
		return (1);
	return (-1);
#endif
}

/*
 * Process pid has ended (or, connection set, its window's connection has):
 * tell what waits on it outside the record.
 */
static void
started_pid_ended(pid_t pid, int connection, int status)
{
	struct started_pid_watch	*pw, *pw1;
	struct started_state		 ss;
	TAILQ_HEAD(, started_pid_watch)	 told = TAILQ_HEAD_INITIALIZER(told);

	TAILQ_FOREACH_SAFE(pw, &started_pid_watches, entry, pw1) {
		if (pw->pid != pid || pw->connection != connection)
			continue;
		TAILQ_REMOVE(&started_pid_watches, pw, entry);
		TAILQ_INSERT_TAIL(&told, pw, entry);
	}
	memset(&ss, 0, sizeof ss);
	ss.pid = pid;
	ss.ended = 1;
	ss.exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	ss.how = "ended";
	ss.output = "";
	while ((pw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, pw, entry);
		pw->cb(pw->arg, &ss);
		free(pw);
	}
}

/* A process of the record's has ended: mark it in its log and forget it. */
void
started_died(pid_t pid, int status)
{
	struct started	*st;
	char		 now[64], how[64], *line;
#ifdef _WIN32
	DWORD		 code;
#endif

	started_pid_ended(pid, 0, status);
	if ((st = started_find_pid(pid)) == NULL)
		return;
	st->exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#ifdef _WIN32
	/* The whole code: a crash's NTSTATUS doesn't fit a wait status. */
	if (st->process != NULL && GetExitCodeProcess(st->process, &code)) {
		st->exit = (long long)code;
		snprintf(how, sizeof how, code > 0xff ? "exited with 0x%lx" :
		    "exited with status %lu", (u_long)code);
	} else
#endif
	if (WIFEXITED(status))
		snprintf(how, sizeof how, "exited with status %d",
		    WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		snprintf(how, sizeof how, "ended by signal %d", WTERMSIG(status));
	else
		strlcpy(how, "ended", sizeof how);
#ifndef _WIN32
	/* What it left in its process group ends with it (a pane's is the pane's). */
	if (st->pane == 0)
		killpg(pid, SIGTERM);
#endif
	started_now(now, sizeof now);
	xasprintf(&line, "--- %s world %s: %s, pid %ld, %s\n", now,
	    socket_label(socket_path), st->role, (long)pid, how);
	started_log_append(st->log, line);
	free(line);
	st->ended = 1;
	st->how = xstrdup(how);
	/* A pane's program's is its screen, kept as it ended (started_pane_exited). */
	if (st->pane == 0)
		st->output = started_tail(st->log, st->offset);
	else if (st->output == NULL)
		st->output = xstrdup("");
	server_move_started_died(pid, st->role, how, st->log);
	started_answer_waits(st);
	started_forget_ended();
	started_save();
}

/*
 * Take back what an older build of the sessions role started, from
 * @ordos-started, as upgrade-server carried it: each still running goes back in
 * the record, its job held and its end watched.
 */
void
started_adopt(void)
{
	struct options_entry	*o;
	char			*copy, *line, *next, *tab, *end, *name;
	char			*fields, *field[8], job[128], role[128];
	char			**argv;
	int			 argc, readiness, ready, held, n;
	u_int			 pane;
	unsigned long long	 id;
	pid_t			 pid;
	struct started		*st;
#ifdef _WIN32
	HANDLE			 h;
#endif

	o = options_get_only(global_options, "@ordos-started");
	if (o == NULL)
		return;
	copy = xstrdup(options_get_string(global_options, "@ordos-started"));
	for (line = copy; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		if ((tab = strchr(line, '\t')) == NULL)
			continue;
		*tab++ = '\0';
		pid = (pid_t)strtol(line, &fields, 10);
		id = 0;
		readiness = 0;
		ready = 1;
		*job = '\0';
		*role = '\0';
		pane = 0;
		held = 0;
		/*
		 * Split on commas, so an empty field (a job name off Windows) is
		 * read as empty and the ones after it still are; an older build's
		 * record has fewer fields.
		 */
		n = 0;
		if (*fields == ',') {
			fields++;
			while (n < 7 && fields != NULL) {
				field[n++] = fields;
				if ((fields = strchr(fields, ',')) != NULL)
					*fields++ = '\0';
			}
		}
		if (n > 0)
			id = strtoull(field[0], NULL, 10);
		if (n > 1)
			readiness = (int)strtol(field[1], NULL, 10);
		if (n > 2)
			ready = (int)strtol(field[2], NULL, 10);
		if (n > 3)
			strlcpy(job, field[3], sizeof job);
		if (n > 4)
			pane = (u_int)strtoul(field[4], NULL, 10);
		if (n > 5)
			strlcpy(role, field[5], sizeof role);
		if (n > 6)
			held = (int)strtol(field[6], NULL, 10);
#ifdef _WIN32
		h = OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,
		    FALSE, (DWORD)pid);
		if (h == NULL)
			continue;
		if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) {
			CloseHandle(h);
			continue;
		}
#else
		if (pid <= 0 || kill(pid, 0) != 0)
			continue;
#endif
		argc = 0;
		argv = NULL;
		while (tab != NULL) {
			if ((end = strchr(tab, '\t')) != NULL)
				*end++ = '\0';
			argv = xreallocarray(argv, argc + 2, sizeof *argv);
			argv[argc++] = xstrdup(tab);
			argv[argc] = NULL;
			tab = end;
		}
		if (*role != '\0')
			name = xstrdup(role);
		else {
			name = started_role_name(argc, argv,
			    argc > 1 && started_is_world_file(argv[0]));
		}
		st = started_add(pid, argc, argv, name, pane);
		/* A pane's program: its pane carries it and watches its end. */
		if ((st->pane = pane) != 0) {
			free(st->log);
			st->log = NULL;
		}
		if (id != 0) {
			st->id = id;
			if (id >= started_next_id)
				started_next_id = id + 1;
		}
		st->readiness = readiness;
		st->ready = ready;
		st->held = held;
		free(name);
		cmd_free_argv(argc, argv);
#ifdef _WIN32
		st->process = h;
		if (*job != '\0')
			win32_pane_job_keep_named(pid, job);
		else
			win32_pane_job_keep(pid);
		if (pane == 0)
			win32_process_watch(h, pid);
#endif
	}
	free(copy);
	started_save();
}

/*
 * Whether any of pids is a process of the record's, with *over the pane it was
 * started for + 1 (a person's key or menu), or 0.
 */
int
started_has_pid(const u_int *pids, size_t n, u_int *over)
{
	struct started	*st;
	size_t		 i;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->ended)
			continue;
		for (i = 0; i < n; i++) {
			if ((u_int)st->pid == pids[i]) {
				*over = st->over;
				return (1);
			}
		}
	}
	return (0);
}

/*
 * Whether a process of the record's runs words after its file: its arguments
 * begin with lead, and hold also somewhere when also isn't NULL.
 */
int
started_running(char **lead, u_int nlead, const char *also)
{
	struct started	*st;
	u_int		 i;
	int		 found, j;

	TAILQ_FOREACH(st, &started_list, entry) {
		/* A pane's program is no background copy. */
		if (st->ended || st->pane != 0)
			continue;
		found = (u_int)st->argc > nlead;
		for (i = 0; found && i < nlead; i++)
			found = strcmp(st->argv[i + 1], lead[i]) == 0;
		if (found && also != NULL) {
			found = 0;
			for (j = 1; j < st->argc && !found; j++)
				found = strcmp(st->argv[j], also) == 0;
		}
		if (found)
			return (1);
	}
	return (0);
}

/* The role whose process is pid says it is up (role-ready): 0, or -1 if none. */
int
started_told(pid_t pid)
{
	struct started	*st;

	if ((st = started_find_pid(pid)) == NULL)
		return (-1);
	started_set_ready(st);
	return (0);
}

/*
 * Start id holds something a person started (start-program -H, tmux-throwaway's
 * hold): the move leaves it on its build and answers it kept.
 */
void
started_hold(uint64_t id)
{
	struct started	*st;

	if ((st = started_find_id(id)) == NULL || st->ended)
		return;
	st->held = 1;
	started_save();
}

/* Whether the running process pid was started holding a person's. */
int
started_held(pid_t pid)
{
	struct started	*st;

	return ((st = started_find_pid(pid)) != NULL && st->held);
}

/* A process connected to the world: a role ready on connecting is up. */
void
started_connected(pid_t pid)
{
	struct started	*st;

	if ((st = started_find_pid(pid)) != NULL &&
	    st->readiness == STARTED_READY_CONNECTED)
		started_set_ready(st);
}

/*
 * Wait on start id for item: 1 if answered now (ready, or ended), 0 if item
 * waits and is continued when it is, -1 if the world has no such start.
 */
int
started_wait(uint64_t id, struct cmdq_item *item)
{
	struct started		*st;
	struct started_wait	*sw;

	if ((st = started_find_id(id)) == NULL)
		return (-1);
	if (st->ready || st->ended) {
		started_answer(item, st);
		return (1);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->item = item;
	TAILQ_INSERT_TAIL(&st->waits, sw, entry);
	return (0);
}

/*
 * The world's own wait on instance id (the move's): cb is told once a process
 * other than after is up (STARTED_WATCH_UP) or once it has ended
 * (STARTED_WATCH_END), and an instance that ends first tells either. 1 if told
 * now, 0 if cb is told later, -1 if the world has no such instance.
 */
int
started_watch(uint64_t id, enum started_watch_for watch, pid_t after,
    started_cb cb, void *arg)
{
	struct started		*st;
	struct started_wait	*sw;
	struct started_state	 ss;

	if ((st = started_find_id(id)) == NULL)
		return (-1);
	if (st->ended || (watch == STARTED_WATCH_UP && st->ready &&
	    st->pid != after)) {
		started_state_of(st, &ss);
		cb(arg, &ss);
		return (1);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->cb = cb;
	sw->arg = arg;
	sw->watch = watch;
	sw->after = after;
	TAILQ_INSERT_TAIL(&st->waits, sw, entry);
	return (0);
}

/* Forget every watch and pane expectation made with arg. */
void
started_unwatch(void *arg)
{
	struct started		*st;
	struct started_wait	*sw, *sw1;
	struct started_expect	*se, *se1;
	struct started_pid_watch *pw, *pw1;

	TAILQ_FOREACH(st, &started_list, entry) {
		TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
			if (sw->cb != NULL && sw->arg == arg) {
				TAILQ_REMOVE(&st->waits, sw, entry);
				free(sw);
			}
		}
	}
	TAILQ_FOREACH_SAFE(se, &started_expects, entry, se1) {
		if (se->arg == arg) {
			TAILQ_REMOVE(&started_expects, se, entry);
			free(se);
		}
	}
	TAILQ_FOREACH_SAFE(pw, &started_pid_watches, entry, pw1) {
		if (pw->arg == arg) {
			TAILQ_REMOVE(&started_pid_watches, pw, entry);
			free(pw);
		}
	}
	started_forget_ended();
}

/*
 * A successor that ended before it was up while its asker still runs: the asker
 * is the role's process again (at-claude's host keeps its old copy when its new
 * build's dies), its job is not ended, and what waited on the successor is told
 * how it ended. 1 if pid was such a successor (its end needs nothing more).
 */
int
started_revert(pid_t pid, int status)
{
	struct started		*st;
	struct started_wait	*sw, *sw1;
	struct started_state	 ss;
	struct window_pane	*wp = NULL;
	char			 how[64], *output;
	long long		 exit_code;
	TAILQ_HEAD(, started_wait) told = TAILQ_HEAD_INITIALIZER(told);
#ifdef _WIN32
	DWORD			 code;
#endif

	if ((st = started_find_pid(pid)) == NULL || st->prev == 0 || st->ready)
		return (0);
#ifdef _WIN32
	if (st->prev_process == NULL ||
	    WaitForSingleObject(st->prev_process, 0) != WAIT_TIMEOUT)
		return (0);
#else
	if (kill(st->prev, 0) != 0)
		return (0);
#endif
	exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#ifdef _WIN32
	if (st->process != NULL && GetExitCodeProcess(st->process, &code))
		exit_code = (long long)code;
#endif
	if (WIFSIGNALED(status))
		snprintf(how, sizeof how, "ended by signal %d", WTERMSIG(status));
	else
		snprintf(how, sizeof how, "exited with status %lld", exit_code);
	if (st->pane != 0 &&
	    (wp = window_pane_find_by_id(st->pane - 1)) != NULL &&
	    wp->pid != pid)
		wp = NULL;
	output = (st->pane != 0) ? xstrdup("") : started_tail(st->log, st->offset);

	/* The asker is the role's process again, in the same job. */
#ifdef _WIN32
	win32_pane_job_rekey(pid, st->prev);
	if (wp != NULL && wp->win32_pty != NULL)
		win32_pty_restore(wp->win32_pty, st->prev_process, st->prev);
	if (st->process != NULL)
		CloseHandle(st->process);
	st->process = st->prev_process;
	st->prev_process = NULL;
#endif
	if (wp != NULL)
		wp->pid = st->prev;
	st->pid = st->prev;
	st->prev = 0;
	st->ready = 1;
	log_message("a successor ended before it was up; its asker carries on",
	    "role", st->role, "how", how, (char *)NULL);

	memset(&ss, 0, sizeof ss);
	ss.id = st->id;
	ss.pid = pid;
	ss.ended = 1;
	ss.reverted = 1;
	ss.exit = exit_code;
	ss.how = how;
	ss.output = output;
	TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
		TAILQ_REMOVE(&st->waits, sw, entry);
		if (sw->cb != NULL) {
			TAILQ_INSERT_TAIL(&told, sw, entry);
			continue;
		}
		if (!server_tool_role_state(sw->item, st->id, st->role, pid, 0, 1,
		    exit_code, how, output))
			cmdq_print(sw->item, "%s %llu ended: %s", st->role,
			    (unsigned long long)st->id, how);
		cmdq_continue(sw->item);
		free(sw);
	}
	while ((sw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, sw, entry);
		sw->cb(sw->arg, &ss);
		free(sw);
	}
	free(output);
	started_save();
	return (1);
}

/* End the instance whose process is pid, and everything in its job. */
void
started_stop(pid_t pid)
{
#ifdef _WIN32
	win32_pane_job_end(pid);
#else
	killpg(pid, SIGTERM);
#endif
}

/* The running instance whose process is pid: 1 with its id and readiness, or 0. */
int
started_instance(pid_t pid, uint64_t *id, enum started_readiness *readiness)
{
	struct started	*st;

	if ((st = started_find_pid(pid)) == NULL)
		return (0);
	*id = st->id;
	*readiness = st->readiness;
	return (1);
}

/*
 * Whether a copy of role the world started still runs and has not connected:
 * a window coming (raise-window waits for it rather than starting another).
 */
int
started_role_coming(const char *role)
{
	struct started	*st;
	struct client	*c;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->ended || strcmp(st->role, role) != 0)
			continue;
		TAILQ_FOREACH(c, &clients, entry) {
			if (c->pid == st->pid && (~c->flags & CLIENT_DEAD))
				break;
		}
		if (c == NULL)
			return (1);
	}
	return (0);
}

/*
 * The start whose process is, or last was, pid (list-processes): 1 with its
 * role, its id and its pane + 1 (0 outside panes), or 0.
 */
int
started_role_of(pid_t pid, char **role, uint64_t *id, u_int *pane)
{
	struct started	*st, *found = NULL;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->pid != pid)
			continue;
		found = st;
		if (!st->ended)
			break;
	}
	if (found == NULL)
		return (0);
	*role = xstrdup(found->role);
	*id = found->id;
	*pane = found->pane;
	return (1);
}

/* The text wp's screen shows now, its last STARTED_OUTPUT_TAIL bytes at most. */
static char *
started_pane_text(struct window_pane *wp)
{
	struct screen	*s = &wp->base;
	struct evbuffer	*evb = evbuffer_new();
	char		*line, *text;
	size_t		 len, keep = 0;
	u_int		 y;

	for (y = 0; y < screen_size_y(s); y++) {
		line = grid_view_string_cells(s->grid, 0, y, screen_size_x(s));
		len = strlen(line);
		while (len > 0 && line[len - 1] == ' ')
			len--;
		evbuffer_add(evb, line, len);
		evbuffer_add(evb, "\n", 1);
		if (len != 0)
			keep = EVBUFFER_LENGTH(evb);
		free(line);
	}
	/* Up to its last line with anything on it. */
	len = keep;
	text = (char *)EVBUFFER_DATA(evb);
	if (len > STARTED_OUTPUT_TAIL) {
		text += len - STARTED_OUTPUT_TAIL;
		len = STARTED_OUTPUT_TAIL;
	}
	text = xstrndup(text, len);
	evbuffer_free(evb);
	return (text);
}

/* The running instance that is wp's program, or NULL. */
static struct started *
started_of_pane(struct window_pane *wp)
{
	struct started	*st;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (!st->ended && st->pane == wp->id + 1 && st->pid == wp->pid)
			return (st);
	}
	return (NULL);
}

/*
 * Wait on wp's next program (the move's): when the pane is respawned, or its
 * program starts a successor, that program is an instance of the world's, ready
 * as readiness says (or as its successor said), and cb watches it up. If the
 * pane's program ends first, or the pane closes, cb is told it ended.
 */
void
started_expect_pane(struct window_pane *wp, enum started_readiness readiness,
    started_cb cb, void *arg)
{
	struct started_expect	*se;

	se = xcalloc(1, sizeof *se);
	se->pane = wp->id;
	se->readiness = readiness;
	se->cb = cb;
	se->arg = arg;
	TAILQ_INSERT_TAIL(&started_expects, se, entry);
}

/* The expectation on wp, taken off the list, or NULL. */
static struct started_expect *
started_take_expect(struct window_pane *wp)
{
	struct started_expect	*se;

	TAILQ_FOREACH(se, &started_expects, entry) {
		if (se->pane == wp->id) {
			TAILQ_REMOVE(&started_expects, se, entry);
			return (se);
		}
	}
	return (NULL);
}

/* wp's new program is st: an expectation on wp watches it. */
static void
started_pane_program(struct window_pane *wp, struct started *st)
{
	struct started_expect	*se;

	if ((se = started_take_expect(wp)) == NULL)
		return;
	started_watch(st->id, STARTED_WATCH_UP, 0, se->cb, se->arg);
	free(se);
}

/*
 * wp has been respawned: an expected pane's new program is an instance of the
 * world's from now on, up as its expectation's readiness says: at once for
 * started (launched; nothing is waited for), else once it tells or connects.
 */
void
started_pane_spawned(struct window_pane *wp)
{
	struct started	*st;
	char		*name;
	int		 argc;
	char		**argv;
	struct started_expect	*se;

	TAILQ_FOREACH(se, &started_expects, entry) {
		if (se->pane == wp->id)
			break;
	}
	if (se == NULL || wp->pid <= 0)
		return;
	server_move_pane_words(wp, &argc, &argv);
	name = started_role_name(argc, argv,
	    argc > 1 && started_is_world_file(argv[0]));
	st = started_add(wp->pid, argc, argv, name, wp->id + 1);
	st->pane = wp->id + 1;
	free(st->log);
	st->log = NULL;
	st->readiness = se->readiness;
	st->ready = (se->readiness == STARTED_READY_STARTED);
	free(name);
	cmd_free_argv(argc, argv);
	started_save();
	started_pane_program(wp, st);
}

/*
 * wp's program has ended (server_child_exited, before the pane goes): its
 * instance's output is what its screen shows, and an expectation on the pane is
 * told its program ended without a new one.
 */
void
started_pane_exited(struct window_pane *wp, int status)
{
	struct started		*st;
	struct started_expect	*se;
	struct started_state	 ss;
	char			 how[64], *text;

	/* What it printed last and the pane has read: on its screen before it is read. */
	if (wp->event != NULL)
		input_parse_pane(wp);
	if ((st = started_of_pane(wp)) != NULL) {
		free(st->output);
		st->output = started_pane_text(wp);
	}
	if ((se = started_take_expect(wp)) == NULL)
		return;
	if (WIFEXITED(status))
		snprintf(how, sizeof how, "exited with status %d",
		    WEXITSTATUS(status));
	else
		strlcpy(how, "ended", sizeof how);
	text = started_pane_text(wp);
	memset(&ss, 0, sizeof ss);
	ss.pid = wp->pid;
	ss.ended = 1;
	ss.exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	ss.how = how;
	ss.output = text;
	se->cb(se->arg, &ss);
	free(text);
	free(se);
}

/* wp is closing: an expectation on it is told it ended. */
void
started_pane_gone(struct window_pane *wp)
{
	struct started_expect	*se;
	struct started_state	 ss;

	if ((se = started_take_expect(wp)) == NULL)
		return;
	memset(&ss, 0, sizeof ss);
	ss.pid = wp->pid;
	ss.ended = 1;
	ss.exit = -1;
	ss.how = "its pane closed";
	ss.output = "";
	se->cb(se->arg, &ss);
	free(se);
}

/*
 * Client c has gone: drop its wait-roles, each continued unanswered so its
 * queue can empty and the client be freed.
 */
void
started_client_lost(struct client *c)
{
	struct started		*st;
	struct started_wait	*sw, *sw1;

	/* A window's connection that something waits to see go. */
	if ((c->flags & CLIENT_CELLS) && c->pid > 0)
		started_pid_ended(c->pid, 1, 0);
	/* And its wait-moves (server-move.c). */
	server_move_client_lost(c);
	raise_window_client_lost(c);
	server_window_shown_lost(c);
	TAILQ_FOREACH(st, &started_list, entry) {
		TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
			/* The world's own watches have no client. */
			if (sw->cb != NULL || cmdq_get_client(sw->item) != c)
				continue;
			TAILQ_REMOVE(&st->waits, sw, entry);
			cmdq_continue(sw->item);
			free(sw);
		}
	}
	started_forget_ended();
}

/* Answer a start: the instance, typed for a tool, its id as text for a person. */
void
started_answer_start(struct cmdq_item *item, uint64_t id)
{
	struct started	*st;

	if ((st = started_find_id(id)) == NULL)
		return;
	if (!server_tool_started(item, st->id, st->role, st->pid))
		cmdq_print(item, "%llu", (unsigned long long)st->id);
}

/* A tool connected: a role ready once it connects is up now. */
static void
started_on_tool_connected(struct event_facts *ef, __unused void *data)
{
	started_connected((pid_t)ef->pid);
}

/* What the core tells roles (events.h), in place of its by-name calls. */
static void
started_on_starting(__unused struct event_facts *ef, __unused void *data)
{
	listening_take();
}

static void
started_on_listening(__unused struct event_facts *ef, __unused void *data)
{
	listening_tell();
}

static void
started_on_child_exiting(struct event_facts *ef, __unused void *data)
{
	/* A successor that died before it was up: its asker carries on. */
	if (started_revert((pid_t)ef->pid, ef->status))
		ef->answer = 1;
}

static void
started_on_pane_exited(struct event_facts *ef, __unused void *data)
{
	struct window_pane	*wp = window_pane_find_by_id(ef->pane);

	/* Its instance keeps its screen; the move hears. */
	if (wp != NULL)
		started_pane_exited(wp, ef->status);
}

static void
started_on_child_exited(struct event_facts *ef, __unused void *data)
{
	started_died((pid_t)ef->pid, ef->status);
}

static void
started_on_pane_spawned(struct event_facts *ef, __unused void *data)
{
	struct window_pane	*wp = window_pane_find_by_id(ef->pane);

	/* A pane the world waits on (the move's) runs an instance now. */
	if (wp != NULL)
		started_pane_spawned(wp);
}

static void
started_on_pane_gone(struct event_facts *ef, __unused void *data)
{
	struct window_pane	*wp = window_pane_find_by_id(ef->pane);

	if (wp != NULL)
		started_pane_gone(wp);
}

static void
started_on_client_lost(struct event_facts *ef, __unused void *data)
{
	struct client	*c = client_by_id(ef->client);

	/* Its wait-roles end: nobody is left to answer. */
	if (c != NULL)
		started_client_lost(c);
}

static void
started_on_defaults(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_init();
}

static void
started_on_defaults_late(__unused struct event_facts *ef, __unused void *data)
{
	at_defaults_late();
}

static void
started_on_option_default(struct event_facts *ef, __unused void *data)
{
	struct options_entry	*o = (struct options_entry *)ef->data;

	at_defaults_option(options_owner(o), o);
}

static void
started_on_config_sourcing(struct event_facts *ef, __unused void *data)
{
	/* What the last programs.conf set goes before this one. */
	if (at_programs_conf(ef->text)) {
		at_programs_clear();
		ef->answer = 1;
	}
}

static void
started_on_config_sourced(__unused struct event_facts *ef, __unused void *data)
{
	at_programs_compose(NULL, NULL);
}

/* roles' registrations with the core (ORD-23), before it starts. */
void
roles_register(void)
{
	process_owner_register(started_has_pid);
	popup_provider_register(&resident_provider);
	event_listen(EVENT_TOOL_CONNECTED, started_on_tool_connected, NULL);
	event_listen(EVENT_STARTING, started_on_starting, NULL);
	event_listen(EVENT_SERVER_LISTENING, started_on_listening, NULL);
	event_listen(EVENT_CHILD_EXITING, started_on_child_exiting, NULL);
	event_listen(EVENT_PANE_EXITED, started_on_pane_exited, NULL);
	event_listen(EVENT_CHILD_EXITED, started_on_child_exited, NULL);
	event_listen(EVENT_PANE_SPAWNED, started_on_pane_spawned, NULL);
	event_listen(EVENT_PANE_GONE, started_on_pane_gone, NULL);
	/* Before requests', as the lost client's wait-roles end first. */
	event_listen_first(EVENT_CLIENT_LOST, started_on_client_lost, NULL);
	event_listen(EVENT_DEFAULTS, started_on_defaults, NULL);
	event_listen(EVENT_DEFAULTS_LATE, started_on_defaults_late, NULL);
	event_listen(EVENT_OPTION_DEFAULT, started_on_option_default, NULL);
	event_listen(EVENT_CONFIG_SOURCING, started_on_config_sourcing, NULL);
	event_listen(EVENT_CONFIG_SOURCED, started_on_config_sourced, NULL);
}
