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
#ifdef __linux__
#include <sys/syscall.h>
#endif

#include "roles.h"
#include "at/wire.pb-c.h"

#ifdef _WIN32
#include <windows.h>
#endif

/*
 * A wait on an instance: a person's wait-role (item), a tool's WaitRole or
 * WaitRoleEnded held off its queue (tool, which the move carries), or the
 * world's own (cb).
 */
struct started_wait {
	struct command_item		*item;
	started_cb			 cb;	/* the world's own, instead of item */
	role_wait_cb			 tool;	/* a tool's, instead of item */
	uint64_t			 id;	/* a carried tool's instance */
	void				*arg;
	enum started_watch_for		 watch;
	pid_t				 after;	/* up means a process other than this */
	int				 whole;	/* until it ends, with all it printed */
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
	long long		 end;	/* where it ends, past its end's mark */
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
	u_int			 telling; /* its watches are being told: kept */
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

static void	started_answer(struct command_item *, struct started *, int);
static At__RoleState *started_role_state(struct started *, int);
static At__RoleState *started_role_state_message(uint64_t, const char *,
		    pid_t, int, int, long long, const char *, const char *);
static long long started_log_size(const char *);
static void	started_state_of(struct started *, struct started_state *);
static void	started_pane_program(u_int, struct started *);
static char	*started_tail(const char *, long long);
static void	started_forget_ended(void);
static int	started_answer_state(struct command_item *, uint64_t,
		    const char *, pid_t, int, int, long long, const char *,
		    const char *);
static int	started_answer_started(struct command_item *, uint64_t,
		    const char *, pid_t);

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
	words = words_join(st->argc, st->argv);
#endif
	xasprintf(&line, "--- %s world %s: %s started, pid %ld: %s\n", now,
	    socket_label(world_socket_path()), st->role, (long)st->pid,
	    words);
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

/*
 * The record as text, one line per process still running (roles' part of the
 * move): pid,id,readiness,ready,job,pane,role,held then the words, tab-separated.
 */
static char	*started_text;

static char *
started_record_text(void)
{
	struct started	*st;
	struct evbuffer	*evb = evbuffer_new();
	char		*text;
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
		 * pid,id,readiness,ready,job,pane,role,held,offset then the
		 * words; offset is where its output starts in its log, so a
		 * WaitRoleEnded the move carries answers with only its own.
		 */
		evbuffer_add_printf(evb, "%ld,%llu,%d,%d,%s,%u,%s,%d,%lld",
		    (long)st->pid, (unsigned long long)st->id, (int)st->readiness,
		    st->ready, job, st->pane, st->role, st->held, st->offset);
		for (i = 0; i < st->argc; i++)
			evbuffer_add_printf(evb, "\t%s", st->argv[i]);
		evbuffer_add(evb, "\n", 1);
	}
	/* An empty buffer has no data: the record is then empty text. */
	if (EVBUFFER_LENGTH(evb) == 0)
		text = xstrdup("");
	else {
		text = xstrndup((const char *)EVBUFFER_DATA(evb),
		    EVBUFFER_LENGTH(evb));
	}
	evbuffer_free(evb);
	return (text);
}

/*
 * Note the record as it is now, on every change: each process's job is named
 * while the job's first program can still be looked up (a successor joins its
 * asker's job, named for the asker), and roles' part writes what was noted.
 */
static void
started_save(void)
{
	free(started_text);
	started_text = started_record_text();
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
	st->argv = words_copy(argc, argv);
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
	words_free(st->argc, st->argv);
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
    struct environment *env, pid_t asker, int front, pid_t *pid, HANDLE *process,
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
	envblock = environment_block(env);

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

#else
static int
started_spawn(int argc, char **argv, const char *role, const char *cwd,
    struct environment *env, pid_t asker, pid_t *pid, long long *offset,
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
		world_child_signals();
		sigprocmask(SIG_SETMASK, &oldset, NULL);
		/* Its own process group: what it leaves is ended with it. */
		setsid();
		close(gate[1]);
		/* Wait for the mark to be written before running. */
		while (read(gate[0], &go, 1) == -1 && errno == EINTR)
			;
		if (cwd != NULL && *cwd != '\0' && chdir(cwd) == 0)
			environment_set(env, "PWD", cwd);
		environment_push(env);
		if (dup2(in, STDIN_FILENO) == -1 ||
		    dup2(out, STDOUT_FILENO) == -1 ||
		    dup2(out, STDERR_FILENO) == -1)
			_exit(127);
		closefrom(STDERR_FILENO + 1);
		argvp = words_copy(argc, argv);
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
		if (sw->whole && !st->ended)
			continue;
		if (sw->tool != NULL) {
			TAILQ_REMOVE(&st->waits, sw, entry);
			TAILQ_INSERT_TAIL(&told, sw, entry);
			continue;
		}
		started_answer(sw->item, st, sw->whole);
		TAILQ_REMOVE(&st->waits, sw, entry);
		command_continue(sw->item);
		free(sw);
	}
	/*
	 * A watch told may forget ended starts (started_unwatch), and st's waits
	 * are empty by now: st is kept until the last is told, which reads it.
	 */
	st->telling++;
	while ((sw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, sw, entry);
		if (sw->tool != NULL)
			sw->tool(sw->arg, started_role_state(st, sw->whole), NULL);
		else {
			started_state_of(st, &ss);
			sw->cb(sw->arg, &ss);
		}
		free(sw);
	}
	st->telling--;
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
    struct environment *env, u_int over, enum started_readiness readiness,
    pid_t asker, int front, pid_t *pid, uint64_t *id, char **cause)
{
	struct started		*st, *was = NULL;
	u_int			 pane = ORDOS_NONE;
	char			*name, pidtext[32];
	pid_t			 child = -1;
	long long		 offset = 0;
	int			 rc;
#ifdef _WIN32
	HANDLE			 process = NULL;
	void			*pane_process = NULL;
	long			 pane_child = -1;
#endif

	*cause = NULL;
	/*
	 * A successor's asker is a role the world started, or a pane's program
	 * (at-claude's host may be either): it starts in that one's job, a
	 * pane's on the pane's console.
	 */
	if (asker != 0) {
		if ((was = started_find_pid(asker)) != NULL && was->pane != 0) {
			pane = was->pane - 1;
			if (!pane_exists(pane))
				pane = ORDOS_NONE;
		} else if (was == NULL)
			pane = pane_of_pid(asker, 1);
		if ((was == NULL && pane == ORDOS_NONE) ||
		    (pane != ORDOS_NONE && pane_pid(pane) != asker)) {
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
	if (pane != ORDOS_NONE) {
		rc = pane_succeed(pane, argc, argv, cwd, env, &pane_child,
		    &pane_process, cause);
		child = (pid_t)pane_child;
		process = pane_process;
	} else {
		rc = started_spawn(argc, argv, name, cwd, env, asker, front,
		    &child, &process, &offset, cause);
	}
#else
	if (pane != ORDOS_NONE) {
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
	if (was == NULL && pane != ORDOS_NONE) {
		/* A pane's program's successor is a role of the world's from now on. */
		was = started_add(child, argc, argv, name, pane + 1);
		was->pane = pane + 1;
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
		words_free(st->argc, st->argv);
		st->argc = argc;
		st->argv = words_copy(argc, argv);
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
	if (pane != ORDOS_NONE)
		started_pane_program(pane, st);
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

/* The size of the log at path now; 0 if it can't be read. */
static long long
started_log_size(const char *path)
{
	FILE		*f;
	long long	 size = 0;

	if (path == NULL || (f = fopen(path, "rb")) == NULL)
		return (0);
	if (fseek(f, 0, SEEK_END) == 0)
		size = ftell(f);
	fclose(f);
	return (size < 0 ? 0 : size);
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
		if (st->ended && TAILQ_EMPTY(&st->waits) && st->telling == 0) {
			TAILQ_REMOVE(&started_list, st, entry);
			started_free(st);
			n--;
		}
	}
}

/*
 * All an ended start printed: its log from where its output starts to past its
 * end's mark. A pane's program's is its screen, as it ended.
 */
static char *
started_whole(struct started *st)
{
	FILE	*f;
	char	*buf;
	size_t	 n = 0;

	if (st->pane != 0 || st->log == NULL || st->end <= st->offset ||
	    (f = fopen(st->log, "rb")) == NULL)
		return (xstrdup(st->output != NULL ? st->output : ""));
	buf = xcalloc(1, (size_t)(st->end - st->offset) + 1);
	if (fseek(f, (long)st->offset, SEEK_SET) == 0)
		n = fread(buf, 1, (size_t)(st->end - st->offset), f);
	buf[n] = '\0';
	fclose(f);
	return (buf);
}

/*
 * Answer item with st's state: typed for a tool, as text for a person. whole
 * (wait-role -e, once it has ended) answers with all it printed, not the last.
 */
static void
started_answer(struct command_item *item, struct started *st, int whole)
{
	char	*output = whole ? started_whole(st) : NULL;
	int	 typed;

	typed = started_answer_state(item, st->id, st->role, st->pid, st->ready,
	    st->ended, st->exit, st->how, output != NULL ? output : st->output);
	if (typed) {
		free(output);
		return;
	}
	if (output != NULL) {
		command_print(item, "%s", output);
		free(output);
	}
	if (st->ended)
		command_print(item, "%s %llu ended: %s", st->role,
		    (unsigned long long)st->id, st->how);
	else
		command_print(item, "%s %llu ready", st->role,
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
	if (client_of_process(pid, 1) != ORDOS_NONE) {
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
started_pid_ended(pid_t pid, int connection, long long exit)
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
	ss.exit = exit;
	ss.how = "ended";
	ss.output = "";
	while ((pw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, pw, entry);
		pw->cb(pw->arg, &ss);
		free(pw);
	}
}

static void	started_end(struct started *, pid_t, const char *);

/* A process of the record's has ended: mark it in its log and forget it. */
void
started_died(pid_t pid, int status)
{
	struct started	*st;
	char		 how[64];
#ifdef _WIN32
	DWORD		 code;
#endif

	started_pid_ended(pid, 0, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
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
	started_end(st, pid, how);
}

/* st's process pid has ended, as how says: its log, its waits, its record. */
static void
started_end(struct started *st, pid_t pid, const char *how)
{
	char	 now[64], *line;

#ifndef _WIN32
	/* What it left in its process group ends with it (a pane's is the pane's). */
	if (st->pane == 0)
		killpg(pid, SIGTERM);
#endif
	started_now(now, sizeof now);
	xasprintf(&line, "--- %s world %s: %s, pid %ld, %s\n", now,
	    socket_label(world_socket_path()), st->role, (long)pid, how);
	started_log_append(st->log, line);
	free(line);
	st->end = started_log_size(st->log);
	st->ended = 1;
	st->how = xstrdup(how);
	/* A pane's program's is its screen, kept as it ended (started_pane_exited). */
	if (st->pane == 0)
		st->output = started_tail(st->log, st->offset);
	else if (st->output == NULL)
		st->output = xstrdup("");
	log_debug("%s: %s (pid %ld) %s, output in %s", __func__, st->role,
	    (long)pid, how, st->log == NULL ? "nothing" : st->log);
	started_answer_waits(st);
	started_forget_ended();
	started_save();
}

#ifdef __linux__
/*
 * A role this build took over in a move, outside panes: still the child of
 * the build that started it, which has exited, so no SIGCHLD of its reaches
 * this one. Its pidfd (Linux 5.3) is readable once it has ended, an event, not
 * a poll. Only a parent can read an exit status, so its went with that build:
 * ended, exit -1 (the language's exit has no absent), and how says so.
 */
struct started_pidfd {
	pid_t		pid;
	struct event	ev;
};

static void
started_pidfd_ended(int fd, __unused short events, void *arg)
{
	struct started_pidfd	*sp = arg;
	struct started		*st;
	pid_t			 pid = sp->pid;

	event_del(&sp->ev);
	close(fd);
	free(sp);
	started_pid_ended(pid, 0, -1);
	if ((st = started_find_pid(pid)) == NULL || st->ended)
		return;
	st->exit = -1;
	started_end(st, pid, "ended; its exit status went with the build that "
	    "started it");
}

/* Watch fd, pid's pidfd, for its end. */
static void
started_pidfd_watch(pid_t pid, int fd)
{
	struct started_pidfd	*sp;

	sp = xcalloc(1, sizeof *sp);
	sp->pid = pid;
	event_set(&sp->ev, fd, EV_READ, started_pidfd_ended, sp);
	event_add(&sp->ev, NULL);
	log_debug("%s: pid %ld, pidfd %d", __func__, (long)pid, fd);
}
#endif

/* --------------------------------------- a tool's held wait (requests') */

/*
 * Tools' WaitRoles and WaitRoleEnds the old build handed over (requests' part,
 * restored before roles'), each waiting on its record again once the records
 * are this build's (started_part_moved).
 */
static TAILQ_HEAD(, started_wait) started_carried_waits =
    TAILQ_HEAD_INITIALIZER(started_carried_waits);

/* Whether a carried wait is on instance id. */
static int
started_carried_wanted(uint64_t id)
{
	struct started_wait	*sw;

	if (id == 0)
		return (0);
	TAILQ_FOREACH(sw, &started_carried_waits, entry) {
		if (sw->id == id)
			return (1);
	}
	return (0);
}

/*
 * st ended while the world moved, after the old build wrote the record and
 * before this one took it: its end, as started_died marks one, for the
 * carried wait on it.
 */
static void
started_ended_moving(struct started *st)
{
	char	 now[64], *line;
#ifdef _WIN32
	DWORD	 code;

	if (st->process != NULL && GetExitCodeProcess(st->process, &code)) {
		st->exit = (long long)code;
		xasprintf(&st->how, code > 0xff ? "exited with 0x%lx" :
		    "exited with status %lu", (u_long)code);
	}
#endif
	if (st->how == NULL) {
		st->exit = -1;
		st->how = xstrdup("ended while the world moved");
	}
	started_now(now, sizeof now);
	xasprintf(&line, "--- %s world %s: %s, pid %ld, %s\n", now,
	    socket_label(world_socket_path()), st->role, (long)st->pid,
	    st->how);
	started_log_append(st->log, line);
	free(line);
	st->end = started_log_size(st->log);
	st->ended = 1;
	st->output = (st->pane == 0) ? started_tail(st->log, st->offset) :
	    xstrdup("");
}

/*
 * A tool's wait on instance id, held off its queue: 1 with its RoleState in
 * *answer if it is ready (whole: has ended), 0 if cb is told later, -1 with a
 * cause if the world has no such instance.
 */
static int
started_tool_wait(uint64_t id, int whole, role_wait_cb cb, void *data,
    void **answer, char **cause)
{
	struct started		*st;
	struct started_wait	*sw;

	if (id == 0 || (st = started_find_id(id)) == NULL) {
		xasprintf(cause, "no role instance %llu in this world",
		    (unsigned long long)id);
		return (-1);
	}
	if (st->ended || (st->ready && !whole)) {
		*answer = started_role_state(st, whole);
		return (1);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->tool = cb;
	sw->arg = data;
	sw->whole = whole;
	sw->id = id;
	TAILQ_INSERT_TAIL(&st->waits, sw, entry);
	return (0);
}

/* A tool's held wait whose connection has gone. */
static void
started_tool_wait_cancel(void *data)
{
	struct started		*st;
	struct started_wait	*sw, *sw1;

	TAILQ_FOREACH(st, &started_list, entry) {
		TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
			if (sw->tool != NULL && sw->arg == data) {
				TAILQ_REMOVE(&st->waits, sw, entry);
				free(sw);
			}
		}
	}
	TAILQ_FOREACH_SAFE(sw, &started_carried_waits, entry, sw1) {
		if (sw->arg == data) {
			TAILQ_REMOVE(&started_carried_waits, sw, entry);
			free(sw);
		}
	}
	started_forget_ended();
}

/* A tool's wait the old build handed over, kept until the records are taken. */
static void
started_tool_wait_carried(uint64_t id, int whole, role_wait_cb cb, void *data)
{
	struct started_wait	*sw;

	sw = xcalloc(1, sizeof *sw);
	sw->tool = cb;
	sw->arg = data;
	sw->whole = whole;
	sw->id = id;
	TAILQ_INSERT_TAIL(&started_carried_waits, sw, entry);
}

static const struct role_waits started_role_waits = {
	.wait = started_tool_wait,
	.cancel = started_tool_wait_cancel,
	.carried = started_tool_wait_carried
};

/*
 * Take back what an older build of the sessions role started, from
 * @ordos-started, as upgrade-server carried it: each still running goes back in
 * the record, its job held and its end watched.
 */
static void
started_adopt(const char *o)
{
	char			*copy, *line, *next, *tab, *end, *name;
	char			*fields, *field[8], job[128], role[128];
	char			**argv;
	int			 argc, readiness, ready, held, n, gone;
	long long		 offset;
	u_int			 pane;
	unsigned long long	 id;
	pid_t			 pid;
	struct started		*st;
#ifdef _WIN32
	HANDLE			 h;
#elif defined(__linux__)
	int			 pidfd;
#endif

	if (o == NULL)
		return;
	copy = xstrdup(o);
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
		offset = 0;
		/*
		 * Split on commas, so an empty field (a job name off Windows) is
		 * read as empty and the ones after it still are; an older build's
		 * record has fewer fields.
		 */
		n = 0;
		if (*fields == ',') {
			fields++;
			while (n < 8 && fields != NULL) {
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
		if (n > 7)
			offset = strtoll(field[7], NULL, 10);
		/*
		 * One that ended while the world moved is forgotten, unless a
		 * tool's carried wait is on it: that is answered with its end.
		 */
#ifdef _WIN32
		h = OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,
		    FALSE, (DWORD)pid);
		gone = (h == NULL || WaitForSingleObject(h, 0) != WAIT_TIMEOUT);
		if (gone && !started_carried_wanted(id)) {
			if (h != NULL)
				CloseHandle(h);
			continue;
		}
#elif defined(__linux__)
		/*
		 * Its pidfd, opened now, sees an end after this too; without
		 * pidfds (before Linux 5.3) only whether it runs now.
		 */
		pidfd = (pid > 0) ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
		if (pid <= 0)
			gone = 1;
		else if (pidfd == -1)
			gone = (errno == ESRCH || kill(pid, 0) != 0);
		else
			gone = 0;
		if (gone && !started_carried_wanted(id))
			continue;
#else
		gone = (pid <= 0 || kill(pid, 0) != 0);
		if (gone && !started_carried_wanted(id))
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
		st->offset = offset;
		free(name);
		words_free(argc, argv);
#ifdef _WIN32
		st->process = h;
#endif
		if (gone) {
			started_ended_moving(st);
			continue;
		}
#ifdef __linux__
		/* A pane's program: its pane watches its end. */
		if (pidfd != -1 && pane == 0)
			started_pidfd_watch(pid, pidfd);
		else if (pidfd != -1)
			close(pidfd);
#endif
#ifdef _WIN32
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
 * waits and is continued when it is, -1 if the world has no such start. whole
 * waits for its end, and answers with all it printed.
 */
int
started_wait(uint64_t id, struct command_item *item, int whole)
{
	struct started		*st;
	struct started_wait	*sw;

	if ((st = started_find_id(id)) == NULL)
		return (-1);
	if (st->ended || (st->ready && !whole)) {
		started_answer(item, st, whole);
		return (1);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->item = item;
	sw->whole = whole;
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
	u_int			 pane = ORDOS_NONE;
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
	if (st->pane != 0 && pane_exists(st->pane - 1) &&
	    pane_pid(st->pane - 1) == pid)
		pane = st->pane - 1;
	output = (st->pane != 0) ? xstrdup("") : started_tail(st->log, st->offset);

	/* The asker is the role's process again, in the same job. */
#ifdef _WIN32
	win32_pane_job_rekey(pid, st->prev);
	if (pane != ORDOS_NONE)
		pane_take_back(pane, st->prev_process, st->prev);
	if (st->process != NULL)
		CloseHandle(st->process);
	st->process = st->prev_process;
	st->prev_process = NULL;
#else
	if (pane != ORDOS_NONE)
		pane_take_back(pane, NULL, st->prev);
#endif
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
		if (sw->cb != NULL || sw->tool != NULL) {
			TAILQ_INSERT_TAIL(&told, sw, entry);
			continue;
		}
		if (!started_answer_state(sw->item, st->id, st->role, pid, 0, 1,
		    exit_code, how, output))
			command_print(sw->item, "%s %llu ended: %s", st->role,
			    (unsigned long long)st->id, how);
		command_continue(sw->item);
		free(sw);
	}
	while ((sw = TAILQ_FIRST(&told)) != NULL) {
		TAILQ_REMOVE(&told, sw, entry);
		if (sw->tool != NULL) {
			sw->tool(sw->arg, started_role_state_message(st->id,
			    st->role, pid, 0, 1, exit_code, how, output), NULL);
		} else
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

	TAILQ_FOREACH(st, &started_list, entry) {
		if (st->ended || strcmp(st->role, role) != 0)
			continue;
		if (client_of_process(st->pid, 0) == ORDOS_NONE)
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

/* The running instance that is pane's program, or NULL. */
static struct started *
started_of_pane(u_int pane)
{
	struct started	*st;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (!st->ended && st->pane == pane + 1 &&
		    st->pid == pane_pid(pane))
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
started_expect_pane(u_int pane, enum started_readiness readiness,
    started_cb cb, void *arg)
{
	struct started_expect	*se;

	se = xcalloc(1, sizeof *se);
	se->pane = pane;
	se->readiness = readiness;
	se->cb = cb;
	se->arg = arg;
	TAILQ_INSERT_TAIL(&started_expects, se, entry);
}


/*
 * Whether an expectation made with arg still waits for its pane's next program:
 * no successor has started there yet.
 */
int
started_expecting(void *arg)
{
	struct started_expect	*se;

	TAILQ_FOREACH(se, &started_expects, entry) {
		if (se->arg == arg)
			return (1);
	}
	return (0);
}

/* The expectation on pane, taken off the list, or NULL. */
static struct started_expect *
started_take_expect(u_int pane)
{
	struct started_expect	*se;

	TAILQ_FOREACH(se, &started_expects, entry) {
		if (se->pane == pane) {
			TAILQ_REMOVE(&started_expects, se, entry);
			return (se);
		}
	}
	return (NULL);
}

/* pane's new program is st: an expectation on pane watches it. */
static void
started_pane_program(u_int pane, struct started *st)
{
	struct started_expect	*se;

	if ((se = started_take_expect(pane)) == NULL)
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
started_pane_spawned(u_int pane)
{
	struct started	*st;
	char		*name;
	int		 argc;
	char		**argv;
	struct started_expect	*se;

	TAILQ_FOREACH(se, &started_expects, entry) {
		if (se->pane == pane)
			break;
	}
	if (se == NULL || pane_pid(pane) <= 0)
		return;
	roles_pane_words(pane, &argc, &argv);
	name = started_role_name(argc, argv,
	    argc > 1 && started_is_world_file(argv[0]));
	st = started_add((pid_t)pane_pid(pane), argc, argv, name, pane + 1);
	st->pane = pane + 1;
	free(st->log);
	st->log = NULL;
	st->readiness = se->readiness;
	st->ready = (se->readiness == STARTED_READY_STARTED);
	free(name);
	words_free(argc, argv);
	started_save();
	started_pane_program(pane, st);
}

/*
 * wp's program has ended (server_child_exited, before the pane goes): its
 * instance's output is what its screen shows, and an expectation on the pane is
 * told its program ended without a new one.
 */
void
started_pane_exited(u_int pane, int status)
{
	struct started		*st;
	struct started_expect	*se;
	struct started_state	 ss;
	char			 how[64], *text;

	/* What it printed last and the pane has read: on its screen before it is read. */
	pane_read_output(pane);
	if ((st = started_of_pane(pane)) != NULL) {
		free(st->output);
		st->output = pane_text(pane, STARTED_OUTPUT_TAIL);
	}
	if ((se = started_take_expect(pane)) == NULL)
		return;
	if (WIFEXITED(status))
		snprintf(how, sizeof how, "exited with status %d",
		    WEXITSTATUS(status));
	else
		strlcpy(how, "ended", sizeof how);
	text = pane_text(pane, STARTED_OUTPUT_TAIL);
	memset(&ss, 0, sizeof ss);
	ss.pid = (pid_t)pane_pid(pane);
	ss.ended = 1;
	ss.exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	ss.how = how;
	ss.output = text;
	se->cb(se->arg, &ss);
	free(text);
	free(se);
}

/* pane is closing: an expectation on it is told it ended. */
void
started_pane_gone(u_int pane)
{
	struct started_expect	*se;
	struct started_state	 ss;

	if ((se = started_take_expect(pane)) == NULL)
		return;
	memset(&ss, 0, sizeof ss);
	ss.pid = (pid_t)pane_pid(pane);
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
started_client_lost(u_int c)
{
	struct started		*st;
	struct started_wait	*sw, *sw1;

	/* A window's connection that something waits to see go. */
	if (client_is_window(c) && client_pid(c) > 0)
		started_pid_ended((pid_t)client_pid(c), 1, 0);
	TAILQ_FOREACH(st, &started_list, entry) {
		TAILQ_FOREACH_SAFE(sw, &st->waits, entry, sw1) {
			/*
			 * The world's own watches have no client, and a tool's
			 * held wait is requests' to cancel (role_wait_cancel).
			 */
			if (sw->item == NULL || command_item_client(sw->item) != c)
				continue;
			TAILQ_REMOVE(&st->waits, sw, entry);
			command_continue(sw->item);
			free(sw);
		}
	}
	started_forget_ended();
}

/* The instance a start made, as the language's RoleInstance. */
static At__RoleInstance *
started_instance_message(uint64_t id, const char *role, pid_t pid)
{
	At__RoleInstance	*m;

	m = xcalloc(1, sizeof *m);
	at__role_instance__init(m);
	m->id = id;
	m->role = xstrdup(role);
	m->pid = (uint32_t)pid;
	return (m);
}

/* The role a start started, for a tool. 1 if a tool is answered. */
static int
started_answer_started(struct command_item *item, uint64_t id,
    const char *role, pid_t pid)
{
	if (!answer_wanted(item))
		return (0);
	answer_message(item, AT__ANSWER__ANSWER_STARTED,
	    started_instance_message(id, role, pid), roles_message_free);
	return (1);
}

/* A start's state, as wait-role answers it. 1 if a tool is answered. */
static int
started_answer_state(struct command_item *item, uint64_t id, const char *role,
    pid_t pid, int ready, int ended, long long exit, const char *how,
    const char *output)
{
	if (!answer_wanted(item))
		return (0);
	answer_message(item, AT__ANSWER__ANSWER_ROLE_STATE,
	    started_role_state_message(id, role, pid, ready, ended, exit, how,
	    output), roles_message_free);
	return (1);
}

/* An instance's state, as the language's RoleState. */
static At__RoleState *
started_role_state_message(uint64_t id, const char *role, pid_t pid, int ready,
    int ended, long long exit, const char *how, const char *output)
{
	At__RoleState	*m;

	m = xcalloc(1, sizeof *m);
	at__role_state__init(m);
	m->instance = started_instance_message(id, role, pid);
	m->ready = ready;
	m->ended = ended;
	m->exit = exit;
	m->how = xstrdup(how == NULL ? "" : how);
	m->output = xstrdup(output == NULL ? "" : output);
	return (m);
}

/* st's state for a tool's held wait; whole, with all it printed. */
static At__RoleState *
started_role_state(struct started *st, int whole)
{
	At__RoleState	*m;
	char		*output = whole ? started_whole(st) : NULL;

	m = started_role_state_message(st->id, st->role, st->pid, st->ready,
	    st->ended, st->exit, st->how, output != NULL ? output : st->output);
	free(output);
	return (m);
}

/* Answer a start: the instance, typed for a tool, its id as text for a person. */
void
started_answer_start(struct command_item *item, uint64_t id)
{
	struct started	*st;

	if ((st = started_find_id(id)) == NULL)
		return;
	if (!started_answer_started(item, st->id, st->role, st->pid))
		command_print(item, "%llu", (unsigned long long)st->id);
}

/* --------------------------------------- the role a program runs (the move's) */

/* Where the file name starts in path, after its last separator. */
static const char *
roles_file_base(const char *path)
{
	const char	*slash = strrchr(path, '/'), *back = strrchr(path, '\\');

	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
	return (slash == NULL ? path : slash + 1);
}

/* The folder of path, or NULL for a bare name. */
char *
roles_file_folder(const char *path)
{
	const char	*base = roles_file_base(path);

	if (base == path)
		return (NULL);
	return (xstrndup(path, base - path - 1));
}

/* A file's name without .exe, lower-cased on Windows. */
char *
roles_file_stem(const char *path)
{
	char	*stem = xstrdup(roles_file_base(path)), *dot;
	size_t	 len = strlen(stem);

	if (len > 4 && strcasecmp(stem + len - 4, ".exe") == 0)
		stem[len - 4] = '\0';
#ifdef _WIN32
	for (dot = stem; *dot != '\0'; dot++)
		*dot = tolower((u_char)*dot);
#else
	(void)dot;
#endif
	return (stem);
}

/* One command line as words: spaces separate, double quotes group. */
static void
roles_split_line(const char *line, int *argc, char ***argv)
{
	char		*word = xmalloc(strlen(line) + 1);
	size_t		 n;
	int		 quoted;
	const char	*p = line;

	*argc = 0;
	*argv = NULL;
	for (;;) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\0')
			break;
		n = 0;
		quoted = 0;
		while (*p != '\0' && (quoted || (*p != ' ' && *p != '\t'))) {
			if (*p == '"')
				quoted = !quoted;
			else
				word[n++] = *p;
			p++;
		}
		word[n] = '\0';
		*argv = xreallocarray(*argv, *argc + 2, sizeof **argv);
		(*argv)[(*argc)++] = xstrdup(word);
		(*argv)[*argc] = NULL;
	}
	free(word);
}

/*
 * What a pane's shell reads in a command line beyond spaces and double quotes
 * (cmd.exe's on Windows, sh's elsewhere): redirection, &&, pipes, variables,
 * escapes, globs, groups, comments.
 */
#ifdef _WIN32
#define ROLES_SHELL_SYNTAX "&|<>^%()!\r\n"
#else
#define ROLES_SHELL_SYNTAX "&|<>;()$`\\'*?[]{}~#!\r\n"
#endif

/*
 * Whether a pane's one command line is a role of the world's, started as its
 * own process from its words rather than handed to the pane's shell
 * (TMUX-292): split as the move splits it (spaces separate, double quotes
 * group, balanced), it names a role (roles_role_of), and it holds nothing the
 * shell reads beyond that (ROLES_SHELL_SYNTAX; on Unix, no assignment in its
 * first word either). Then 0 with its words. Anything else is a shell line:
 * the shell runs it and the pane's program is the shell, never the role in
 * it; nothing is half of each. The core starts the pane by this rule
 * (pane_line_words, spawn.c) and the move reads it by the same rule
 * (roles_pane_words), so the pane's process is the one the move tells Moving,
 * watches and counts as a mover. Before, every one-string pane went through
 * the shell while the move read the role in it: Moving went to the shell's
 * pid, which nothing had subscribed with, and the pane was respawned instead
 * (at-claude's window closed, ending its host).
 */
int
roles_role_line(const char *line, int *argc, char ***argv)
{
	const char	*p;
	char		*role, *folder;
	u_int		 quotes = 0;

	for (p = line; *p != '\0'; p++) {
		if (*p == '"')
			quotes++;
	}
	if (quotes % 2 != 0 || strpbrk(line, ROLES_SHELL_SYNTAX) != NULL)
		return (-1);
	roles_split_line(line, argc, argv);
	if (*argc == 0 ||
#ifndef _WIN32
	    strchr((*argv)[0], '=') != NULL ||
#endif
	    roles_role_of(*argc, *argv, &role, &folder) != 0) {
		words_free(*argc, *argv);
		*argv = NULL;
		*argc = 0;
		return (-1);
	}
	free(role);
	free(folder);
	return (0);
}

/*
 * The words a pane runs, as a program's: a pane's one word is a command line,
 * split; so is a command line followed only by empty words, the form the
 * program table's system windows are made with ('<line>' '', so tmux joins it
 * as it is instead of handing it to a shell, at-programs.c). Otherwise its
 * words as they are. A one-word line that would read as a role but is a shell
 * line (roles_role_line) runs the shell, so its words are the shell's.
 */
void
roles_pane_words(u_int pane, int *argc, char ***argv)
{
	char	**words, *role, *folder;
	int	  nwords, i, last = 0;

	if (pane_words(pane, &nwords, &words) != 0) {
		*argc = 0;
		*argv = NULL;
		return;
	}
	for (i = 1; i < nwords; i++) {
		if (*words[i] != '\0')
			last = i;
	}
	if (nwords == 1 && roles_role_line(words[0], argc, argv) == 0) {
		words_free(nwords, words);
		return;
	}
	if (nwords >= 1 && last == 0) {
		roles_split_line(words[0], argc, argv);
		if (nwords == 1 &&
		    roles_role_of(*argc, *argv, &role, &folder) == 0) {
			free(role);
			free(folder);
			words_free(*argc, *argv);
			if (pane_shell_words(pane, argc, argv) != 0) {
				*argc = 0;
				*argv = NULL;
			}
		}
		words_free(nwords, words);
		return;
	}
	*argv = words;
	*argc = nwords;
}

/*
 * The role a program runs, if it is one of the world's: its file is
 * ordos[.exe] by its full path and its first argument the role, or a name
 * linked to ordos in a build folder (kb.exe). A command (an argument starting
 * with -, or tmux's command line) is no role here.
 */
int
roles_role_of(int argc, char **argv, char **role, char **folder)
{
	char	*stem;

	if (argc < 1 || (*folder = roles_file_folder(argv[0])) == NULL)
		return (-1);
	stem = roles_file_stem(argv[0]);
	if (strcmp(stem, "ordos") != 0) {
		*role = stem;
		return (0);
	}
	free(stem);
	if (argc < 2 || *argv[1] == '-' || *argv[1] == '\0') {
		free(*folder);
		return (-1);
	}
	*role = xstrdup(argv[1]);
	return (0);
}

/* The role pane's program is, if it is one of the world's (list-processes), or NULL. */
char *
roles_pane_role(u_int pane)
{
	char	**argv, *role, *folder;
	int	  argc;

	roles_pane_words(pane, &argc, &argv);
	if (argc == 0) {
		words_free(argc, argv);
		return (NULL);
	}
	if (roles_role_of(argc, argv, &role, &folder) != 0)
		role = NULL;
	else
		free(folder);
	words_free(argc, argv);
	return (role);
}

/* The move's role list: each process of the record still running, its words. */
void
roles_started_each(void (*cb)(void *, pid_t, int, char **), void *arg)
{
	struct started	*st;

	TAILQ_FOREACH(st, &started_list, entry) {
		if (!st->ended)
			cb(arg, st->pid, st->argc, st->argv);
	}
}

#ifdef HAVE_SERVER_UPGRADE
/*
 * roles' part of the move (docs/split/interfaces.md 4.2): the record of what
 * the world started and still runs, read in the new build and adopted (each
 * job held, each end watched) before the old build exits.
 */
static char	*started_carried;

static int
started_part_save(struct handover_writer *w,
    __unused const struct handover_child *child, __unused char **cause)
{
	if (started_text == NULL)
		started_save();
	handover_put_str(w, started_text);
	return (0);
}

static int
started_part_restore(struct handover_reader *r, uint32_t version,
    char **cause)
{
	const char	*o;

	free(started_carried);
	started_carried = NULL;
	if (HANDOVER_IS_OLD(version)) {
		/* The bridge: @ordos-started, where sessions put the options. */
		if ((o = option_server_get("@ordos-started")) != NULL)
			started_carried = xstrdup(o);
		option_server_remove("@ordos-started");
		return (0);
	}
	started_carried = handover_get_str(r);
	if (handover_failed(r)) {
		*cause = xstrdup("can't read the started record");
		return (-1);
	}
	return (0);
}

/*
 * Hold every job the old build holds before it exits: a job whose last handle
 * closes ends everything in it. A pane whose program is a successor holds its
 * first program's job, by that one's name, which no pid now running gives.
 */
static int
started_part_adopt(__unused char **cause)
{
	started_adopt(started_carried);
	free(started_carried);
	started_carried = NULL;
	return (0);
}

/*
 * Everything is up: each tool's wait the old build handed over waits on its
 * record again, answered now if the instance is ready or has ended (one that
 * ended while the world moved was kept for it), or when it is.
 */
static void
started_part_moved(void)
{
	struct started_wait	*sw;
	void			*answer;
	char			*cause;

	while ((sw = TAILQ_FIRST(&started_carried_waits)) != NULL) {
		TAILQ_REMOVE(&started_carried_waits, sw, entry);
		answer = NULL;
		cause = NULL;
		switch (started_tool_wait(sw->id, sw->whole, sw->tool, sw->arg,
		    &answer, &cause)) {
		case -1:
			sw->tool(sw->arg, NULL, cause);
			free(cause);
			break;
		case 1:
			sw->tool(sw->arg, answer, NULL);
			break;
		}
		free(sw);
	}
}

static const struct handover_part started_part = {
	.name = "roles",
	.version = 1,
	.oldest = 1,
	.may_start_empty = 0,

	.save = started_part_save,
	.restore = started_part_restore,
	.adopt = started_part_adopt,
	.moved = started_part_moved,
};
#endif

void
started_part_register(void)
{
#ifdef HAVE_SERVER_UPGRADE
	handover_part_register(&started_part);
#endif
	role_waits_register(&started_role_waits);
}
