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
#ifndef _WIN32
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#endif

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "move.h"

#ifdef HAVE_SERVER_UPGRADE

/*
 * The conductor of the move of the sessions process to another build
 * (docs/split/interfaces.md 4.2 to 4.7). Each piece registers its part, which
 * writes and reads its own state; the conductor only holds the order, waits for
 * a quiet moment, spawns the new build, frames the parts into one stream and
 * hands it over. The rule it keeps: the old build carries on if anything fails
 * before the new one says it holds everything, and exits only after that.
 *
 * The stream (version 6): "ordos-move", 6, the client protocol version, the
 * number of parts, then each part's name, version and bytes, in the save order.
 * A stream from tmux's upgrade-server ("tmux-upgrade", version 5) is read only
 * for the cutover's bridge: its bytes are the sessions part's, read at
 * HANDOVER_OLD_STREAM plus its version.
 */

#define MOVE_MAGIC "ordos-move"
#define MOVE_STREAM 6
#define MOVE_OLD_MAGIC "tmux-upgrade"
#define MOVE_OLD_STREAM 5
#define MOVE_ACK_TIMEOUT 30000

/* The phases, and the order each asks the parts in (interfaces.md 4.3). */
enum move_phase {
	MOVE_BUSY,	/* old: what would be lost now */
	MOVE_PREPARE,	/* old: before the new build starts */
	MOVE_QUIESCE,	/* old: stop taking input */
	MOVE_SAVE,	/* old: write each part; resume runs in reverse */
	MOVE_FAILED,	/* old: the move failed, tell whoever waits */
	MOVE_RESTORE,	/* new: read each part */
	MOVE_ADOPT,	/* new: hold what must outlive the old build */
	MOVE_START,	/* new: the old build has gone */
	MOVE_MOVED,	/* new: everything is up */
	MOVE_NPHASES
};
static const char *const move_phase_names[MOVE_NPHASES] = {
	"busy", "prepare", "quiesce", "save", "failed", "restore", "adopt",
	"start", "moved"
};
#define MOVE_MAXPARTS 8
static const char *const move_order[MOVE_NPHASES][MOVE_MAXPARTS] = {
	[MOVE_BUSY] = { "platform", "sessions", "requests" },
	[MOVE_PREPARE] = { "sessions" },
	[MOVE_QUIESCE] = { "sessions" },
	[MOVE_SAVE] = { "platform", "sessions", "requests", "window", "roles",
	    "move" },
	[MOVE_FAILED] = { "requests", "roles", "move" },
	[MOVE_RESTORE] = { "platform", "sessions", "requests", "window",
	    "roles", "move" },
	[MOVE_ADOPT] = { "platform", "roles", "sessions" },
	[MOVE_START] = { "sessions" },
	[MOVE_MOVED] = { "roles", "sessions", "requests", "move" },
};

/* Whether a part has the function a phase calls. */
static int
move_has(const struct handover_part *part, enum move_phase phase)
{
	switch (phase) {
	case MOVE_BUSY:
		return (part->busy != NULL);
	case MOVE_PREPARE:
		return (part->prepare != NULL);
	case MOVE_QUIESCE:
		return (part->quiesce != NULL);
	case MOVE_SAVE:
		return (part->save != NULL || part->resume != NULL);
	case MOVE_FAILED:
		return (part->failed != NULL);
	case MOVE_RESTORE:
		return (part->restore != NULL);
	case MOVE_ADOPT:
		return (part->adopt != NULL);
	case MOVE_START:
		return (part->start != NULL);
	case MOVE_MOVED:
		return (part->moved != NULL);
	case MOVE_NPHASES:
		break;
	}
	return (0);
}

/* Whether a phase's row names a part. */
static int
move_listed(enum move_phase phase, const char *name)
{
	u_int	i;

	for (i = 0; i < MOVE_MAXPARTS && move_order[phase][i] != NULL; i++) {
		if (strcmp(move_order[phase][i], name) == 0)
			return (1);
	}
	return (0);
}

/*
 * Every registered part has a place in the save order, and a place in each
 * phase it has a function for: a part the table leaves out would be dropped
 * from the move without a word, so the move is refused instead.
 */
static int
move_check_order(char **cause)
{
	const struct handover_part	*part;
	u_int				 i;
	int				 phase;

	/*
	 * And every part the table names is registered: one compiled out or
	 * never registered would leave its state behind (roles' part, before
	 * its header saw HAVE_SERVER_UPGRADE).
	 */
	for (i = 0; i < MOVE_MAXPARTS && move_order[MOVE_SAVE][i] != NULL;
	    i++) {
		if (handover_part_find(move_order[MOVE_SAVE][i]) == NULL) {
			xasprintf(cause, "the move's order names %s, which no "
			    "piece registered", move_order[MOVE_SAVE][i]);
			return (-1);
		}
	}
	for (i = 0; (part = handover_part_at(i)) != NULL; i++) {
		if (!move_listed(MOVE_SAVE, part->name)) {
			xasprintf(cause, "hand-over part %s has no place in the "
			    "move's order", part->name);
			return (-1);
		}
		for (phase = 0; phase < MOVE_NPHASES; phase++) {
			if (move_has(part, phase) &&
			    !move_listed(phase, part->name)) {
				xasprintf(cause, "hand-over part %s has no place "
				    "in the move's %s order", part->name,
				    move_phase_names[phase]);
				return (-1);
			}
		}
	}
	return (0);
}

/* The parts a phase asks, in its order; the slots of parts not here are NULL. */
static u_int
move_parts(enum move_phase phase, const struct handover_part **parts)
{
	u_int	i;

	for (i = 0; i < MOVE_MAXPARTS && move_order[phase][i] != NULL; i++)
		parts[i] = handover_part_find(move_order[phase][i]);
	return (i);
}

/* The old build's side. */

static char		*move_exe;
static char		*move_status;
static struct event	 move_timer;

/* The server is ending, handed over to the new build (flight marks it). */
static void
move_raise_ending(const char *handed)
{
	struct event_facts	ef;

	event_facts_init(&ef, EVENT_SERVER_ENDING);
	ef.text = handed;
	event_raise(&ef);
}
/* Asked for, but the server was busy: tried again as its state changes. */
static int		 move_waiting;

/*
 * A step of the hand-over, in the world's log as it starts: a hand-over that
 * doesn't finish says which step it is on and what it waits for, the old build
 * ("hands over", with the new build's pid) and the new one ("takes over")
 * alike, so a stall is never silent (TMUX-292). Each part logs its own steps
 * (sessions' stopping the panes) the same way.
 */
#define MOVE_HANDS "upgrade-server hands over"
#define MOVE_TAKES "upgrade-server takes over"
static void
move_step(const char *side, const char *step, long pid)
{
	char	text[32];

	if (pid > 0) {
		xsnprintf(text, sizeof text, "%ld", pid);
		log_event(side, "step", step, "new_pid", text, (char *)NULL);
	} else
		log_event(side, "step", step, (char *)NULL);
}

static void printflike(1, 2)
move_set_status(const char *fmt, ...)
{
	va_list	ap;

	free(move_status);
	va_start(ap, fmt);
	xvasprintf(&move_status, fmt, ap);
	va_end(ap);
	log_debug("upgrade: %s", move_status);
}

/* The first part's reason not to move now, in the busy order, or NULL. */
static char *
move_busy(void)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	u_int				 i, n;
	char				*reason;

	n = move_parts(MOVE_BUSY, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->busy != NULL &&
		    (reason = parts[i]->busy()) != NULL)
			return (reason);
	}
	return (NULL);
}

static int
move_prepare(enum move_phase phase, char **cause)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	u_int				 i, n;
	int				 (*fn)(char **);

	n = move_parts(phase, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] == NULL)
			continue;
		fn = (phase == MOVE_PREPARE ? parts[i]->prepare :
		    parts[i]->quiesce);
		if (fn != NULL && fn(cause) != 0)
			return (-1);
	}
	return (0);
}

/* The move failed: each part carries on as before, the last saved first. */
static void
move_resume(void)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	u_int				 n;

	n = move_parts(MOVE_SAVE, parts);
	while (n-- != 0) {
		if (parts[n] != NULL && parts[n]->resume != NULL)
			parts[n]->resume();
	}
}

static void
move_failed(const char *cause)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	u_int				 i, n;

	n = move_parts(MOVE_FAILED, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->failed != NULL)
			parts[i]->failed(cause);
	}
}

/* Write the stream: the frame, then each part's own bytes. */
static int
move_save(struct handover_writer *w, const struct handover_child *child,
    char **cause)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	struct handover_writer		*pw;
	const void			*data;
	size_t				 size;
	u_int				 i, n, count = 0;

	n = move_parts(MOVE_SAVE, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->save != NULL)
			count++;
	}
	handover_put_str(w, MOVE_MAGIC);
	handover_put_u32(w, MOVE_STREAM);
	handover_put_u32(w, connection_protocol_version());
	handover_put_u32(w, count);
	for (i = 0; i < n; i++) {
		if (parts[i] == NULL || parts[i]->save == NULL)
			continue;
		pw = handover_writer_new();
		if (parts[i]->save(pw, child, cause) != 0) {
			handover_writer_free(pw);
			return (-1);
		}
		data = handover_writer_data(pw, &size);
		handover_put_str(w, parts[i]->name);
		handover_put_u32(w, parts[i]->version);
		handover_put_data(w, data, size);
		log_debug("upgrade: part %s version %u is %zu bytes",
		    parts[i]->name, parts[i]->version, size);
		handover_writer_free(pw);
	}
	return (0);
}

#ifdef _WIN32
/* Start the new build, with the two pipes it talks to us on. */
static int
move_spawn(HANDLE state, HANDLE ack, PROCESS_INFORMATION *pi, char **cause)
{
	STARTUPINFOEXA	 si;
	SIZE_T		 size = 0;
	HANDLE		 inherit[2] = { state, ack };
	DWORD		 flags;
	char		 env[64], *cmdline;
	int		 ok;

	snprintf(env, sizeof env, "%llu,%llu",
	    (unsigned long long)(uintptr_t)state,
	    (unsigned long long)(uintptr_t)ack);
	xasprintf(&cmdline, "\"%s\" %s%s-D -S \"%s\"", move_exe,
	    log_get_level() > 0 ? "-v " : "", log_get_level() > 1 ? "-v " : "",
	    world_socket_path());

	memset(&si, 0, sizeof si);
	si.StartupInfo.cb = sizeof si;
	InitializeProcThreadAttributeList(NULL, 2, 0, &size);
	si.lpAttributeList = xmalloc(size);
	InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &size);
	UpdateProcThreadAttribute(si.lpAttributeList, 0,
	    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL,
	    NULL);
	win32_leave_package(si.lpAttributeList);

	SetEnvironmentVariableA("TMUX_UPGRADE", env);
	flags = DETACHED_PROCESS|CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT;
	ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
	    flags|CREATE_BREAKAWAY_FROM_JOB, NULL, NULL, &si.StartupInfo, pi);
	if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
		ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, flags,
		    NULL, NULL, &si.StartupInfo, pi);
	}
	if (!ok)
		xasprintf(cause, "can't start %s (error %lu)", move_exe,
		    GetLastError());
	SetEnvironmentVariableA("TMUX_UPGRADE", NULL);

	DeleteProcThreadAttributeList(si.lpAttributeList);
	free(si.lpAttributeList);
	free(cmdline);
	return (ok ? 0 : -1);
}

static int
move_write_all(HANDLE h, const void *data, size_t size)
{
	const char	*p = data;
	DWORD		 n;

	while (size != 0) {
		if (!WriteFile(h, p, size > 65536 ? 65536 : (DWORD)size, &n,
		    NULL))
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

/*
 * The state goes from a thread so a new server that stops reading can't hold
 * this one up: the wait for its answer times out and ends it.
 */
struct move_write {
	HANDLE		 h;
	const void	*data;
	uint64_t	 size;
};

static DWORD WINAPI
move_writer(LPVOID arg)
{
	struct move_write	*mw = arg;

	if (move_write_all(mw->h, &mw->size, sizeof mw->size) == 0)
		move_write_all(mw->h, mw->data, (size_t)mw->size);
	return (0);
}

/* Wait for the new server's line: "ok" once it holds everything. */
static int
move_wait_ack(HANDLE ack, HANDLE child, char **cause)
{
	uint64_t	 start = get_timer();
	char		 line[512];
	size_t		 len = 0;
	DWORD		 avail, n;

	for (;;) {
		if (PeekNamedPipe(ack, NULL, 0, NULL, &avail, NULL) &&
		    avail != 0) {
			if (!ReadFile(ack, line + len, 1, &n, NULL) || n == 0)
				break;
			if (line[len] == '\n') {
				line[len] = '\0';
				if (strcmp(line, "ok") == 0)
					return (0);
				*cause = xstrdup(line);
				return (-1);
			}
			if (++len == sizeof line - 1)
				break;
			continue;
		}
		if (WaitForSingleObject(child, 10) == WAIT_OBJECT_0) {
			*cause = xstrdup("the new server exited");
			return (-1);
		}
		if (get_timer() - start > MOVE_ACK_TIMEOUT) {
			*cause = xstrdup("the new server did not answer");
			return (-1);
		}
	}
	*cause = xstrdup("lost the new server");
	return (-1);
}

static int
move_run(char **cause)
{
	SECURITY_ATTRIBUTES	 sa = { sizeof sa, NULL, TRUE };
	PROCESS_INFORMATION	 pi;
	struct handover_child	 child;
	struct handover_writer	*w;
	const void		*data;
	size_t			 size;
	char			 handed[64];
	HANDLE			 state_r, state_w, ack_r, ack_w, writer;
	struct move_write	 mw;

	if (move_check_order(cause) != 0 ||
	    move_prepare(MOVE_PREPARE, cause) != 0)
		return (-1);

	if (!CreatePipe(&state_r, &state_w, &sa, 0)) {
		*cause = xstrdup("can't create a pipe");
		return (-1);
	}
	if (!CreatePipe(&ack_r, &ack_w, &sa, 0)) {
		CloseHandle(state_r);
		CloseHandle(state_w);
		*cause = xstrdup("can't create a pipe");
		return (-1);
	}
	SetHandleInformation(state_w, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(ack_r, HANDLE_FLAG_INHERIT, 0);

	if (move_spawn(state_r, ack_w, &pi, cause) != 0) {
		CloseHandle(state_r);
		CloseHandle(state_w);
		CloseHandle(ack_r);
		CloseHandle(ack_w);
		return (-1);
	}
	CloseHandle(state_r);
	CloseHandle(ack_w);
	child.process = pi.hProcess;
	child.pid = pi.dwProcessId;

	log_debug("upgrade: started %s (pid %lu)", move_exe, pi.dwProcessId);
	move_step(MOVE_HANDS, "started the new build; quiescing the parts",
	    (long)pi.dwProcessId);
	w = handover_writer_new();
	writer = NULL;
	if (move_prepare(MOVE_QUIESCE, cause) == 0 &&
	    (move_step(MOVE_HANDS, "saving the state and handing over the "
	    "pipes", (long)pi.dwProcessId), move_save(w, &child, cause)) == 0) {
		data = handover_writer_data(w, &size);
		mw.h = state_w;
		mw.size = size;
		mw.data = data;
		writer = CreateThread(NULL, 0, move_writer, &mw, 0, NULL);
		if (writer == NULL)
			*cause = xstrdup("can't send the new server its state");
		log_debug("upgrade: state is %zu bytes", size);
	}

	if (*cause == NULL) {
		move_step(MOVE_HANDS, "sent the state; waiting for the new "
		    "build to take everything over", (long)pi.dwProcessId);
	}
	if (*cause == NULL && move_wait_ack(ack_r, pi.hProcess, cause) == 0) {
		/*
		 * The new server holds every console and socket now. Nothing
		 * here may close one on the way out, so no exit handlers run.
		 */
		log_debug("upgrade: handed over to %s (pid %lu)", move_exe,
		    pi.dwProcessId);
		xsnprintf(handed, sizeof handed, "handed over to %lu",
		    pi.dwProcessId);
		move_raise_ending(handed);
		TerminateProcess(GetCurrentProcess(), 0);
	}

	TerminateProcess(pi.hProcess, 1);
	WaitForSingleObject(pi.hProcess, 5000);
	if (writer != NULL) {
		WaitForSingleObject(writer, INFINITE);
		CloseHandle(writer);
	}
	CloseHandle(state_w);
	handover_writer_free(w);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	CloseHandle(ack_r);
	move_resume();
	return (-1);
}
#else
/*
 * Start the new build as a child of this server, which it outlives. It keeps
 * every descriptor handed over at the same number, and the state pipe and
 * the answer pipe besides.
 */
static pid_t
move_spawn(int state, int ack, char **cause)
{
	char		 env[64], *argv[7];	/* exe, -v, -v, -D, -S, path, NULL */
	const int	*fds;
	pid_t		 pid;
	u_int		 i, nfds;
	int		 argc = 0;

	argv[argc++] = move_exe;
	if (log_get_level() > 0)
		argv[argc++] = (char *)"-v";
	if (log_get_level() > 1)
		argv[argc++] = (char *)"-v";
	argv[argc++] = (char *)"-D";
	argv[argc++] = (char *)"-S";
	argv[argc++] = (char *)world_socket_path();
	argv[argc] = NULL;

	fds = handover_kept_fds(&nfds);
	switch (pid = fork()) {
	case -1:
		xasprintf(cause, "can't fork: %s", strerror(errno));
		return (-1);
	case 0:
		for (i = 0; i < nfds; i++)
			fcntl(fds[i], F_SETFD, 0);
		fcntl(state, F_SETFD, 0);
		fcntl(ack, F_SETFD, 0);
		snprintf(env, sizeof env, "%d,%d", state, ack);
		setenv("TMUX_UPGRADE", env, 1);
		setsid();
		execv(move_exe, argv);
		/* Said on the answer pipe, so the old build can say why. */
		dprintf(ack, "can't run %s: %s\n", move_exe, strerror(errno));
		_exit(127);
	}
	return (pid);
}

static int
move_write_all(int fd, const void *data, size_t size)
{
	const char	*p = data;
	ssize_t		 n;

	while (size != 0) {
		n = write(fd, p, size);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

/*
 * The new build closed its end of the state pipe before taking all of it
 * (write's error): why. It has ended or is ending, since it closes that end
 * only by exiting (a state it can't read it says on the answer pipe first), so
 * the read of the answer pipe and the wait for it are for its end: what it
 * said (an exec that failed, a state it couldn't read), else how it ended.
 * Reaped here, so nothing later kills its pid.
 */
static void
move_lost_child(pid_t pid, int ack, int error, char **cause)
{
	char	 line[512], how[64];
	ssize_t	 n;
	size_t	 len = 0;
	int	 status = 0;
	pid_t	 waited;

	while (len < sizeof line - 1) {
		n = read(ack, line + len, sizeof line - 1 - len);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		len += n;
	}
	line[len] = '\0';
	line[strcspn(line, "\r\n")] = '\0';
	while ((waited = waitpid(pid, &status, 0)) == -1 && errno == EINTR)
		;
	if (waited != pid)
		strlcpy(how, "ended", sizeof how);
	else if (WIFEXITED(status))
		xsnprintf(how, sizeof how, "exited with status %d",
		    WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		xsnprintf(how, sizeof how, "ended by signal %d",
		    WTERMSIG(status));
	else
		strlcpy(how, "ended", sizeof how);
	xasprintf(cause, "can't send the new server its state (%s): it %s%s%s",
	    strerror(error), how, *line != '\0' ? ": " : "", line);
	log_debug("upgrade: new build (pid %ld) %s%s%s", (long)pid, how,
	    *line != '\0' ? ": " : "", line);
}

/* Wait for the new server's line: "ok" once it holds everything. */
static int
move_wait_ack(int ack, char **cause)
{
	uint64_t	 start = get_timer();
	struct pollfd	 pfd = { .fd = ack, .events = POLLIN };
	char		 line[512];
	size_t		 len = 0;
	ssize_t		 n;

	for (;;) {
		if (get_timer() - start > MOVE_ACK_TIMEOUT) {
			*cause = xstrdup("the new server did not answer");
			return (-1);
		}
		if (poll(&pfd, 1, 100) <= 0)
			continue;
		n = read(ack, line + len, 1);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0) {
			*cause = xstrdup("the new server exited");
			return (-1);
		}
		if (line[len] == '\n') {
			line[len] = '\0';
			if (strcmp(line, "ok") == 0)
				return (0);
			*cause = xstrdup(line);
			return (-1);
		}
		if (++len == sizeof line - 1) {
			*cause = xstrdup("lost the new server");
			return (-1);
		}
	}
}

static int
move_run(char **cause)
{
	struct handover_child	 child = { .pid = -1 };
	struct handover_writer	*w;
	const void		*data;
	size_t			 size64;
	char			 handed[64];
	int			 state[2], ack[2];
	pid_t			 pid;
	uint64_t		 size;

	if (move_check_order(cause) != 0 ||
	    move_prepare(MOVE_PREPARE, cause) != 0)
		return (-1);

	handover_kept_reset();
	w = handover_writer_new();
	if (move_prepare(MOVE_QUIESCE, cause) != 0 ||
	    move_save(w, &child, cause) != 0)
		goto resume;
	data = handover_writer_data(w, &size64);
	size = size64;
	log_debug("upgrade: state is %zu bytes", size64);

	if (pipe(state) != 0) {
		*cause = xstrdup("can't create a pipe");
		goto resume;
	}
	if (pipe(ack) != 0) {
		close(state[0]);
		close(state[1]);
		*cause = xstrdup("can't create a pipe");
		goto resume;
	}
	fcntl(state[1], F_SETFD, FD_CLOEXEC);
	fcntl(ack[0], F_SETFD, FD_CLOEXEC);
	pid = move_spawn(state[0], ack[1], cause);
	close(state[0]);
	close(ack[1]);
	if (pid == -1) {
		close(state[1]);
		close(ack[0]);
		goto resume;
	}
	log_debug("upgrade: started %s (pid %ld)", move_exe, (long)pid);
	move_step(MOVE_HANDS, "started the new build; sending the state",
	    (long)pid);

	if (move_write_all(state[1], &size, sizeof size) != 0 ||
	    move_write_all(state[1], data, size64) != 0) {
		move_lost_child(pid, ack[0], errno, cause);
		close(state[1]);
		close(ack[0]);
		goto resume;
	}
	close(state[1]);

	if (*cause == NULL) {
		move_step(MOVE_HANDS, "sent the state; waiting for the new "
		    "build to take everything over", (long)pid);
	}
	if (*cause == NULL && move_wait_ack(ack[0], cause) == 0) {
		/*
		 * The new server holds every pty and socket now. Nothing here
		 * may close one on the way out, so no exit handlers run.
		 */
		log_debug("upgrade: handed over to %s (pid %ld)", move_exe,
		    (long)pid);
		xsnprintf(handed, sizeof handed, "handed over to %ld",
		    (long)pid);
		move_raise_ending(handed);
		_exit(0);
	}
	kill(pid, SIGKILL);
	close(ack[0]);

resume:
	handover_writer_free(w);
	move_resume();
	return (-1);
}
#endif

/*
 * Waiting for reason, said once each time it changes: in the status, and in the
 * world's log with since when, so the log says what holds the hand-over (a
 * client's open menu, a running command) rather than only the debug log.
 */
static char	**move_logged;	/* reasons this wait has logged */
static u_int	  move_nlogged;

/* A wait is over (or starts): its reasons may be logged again. */
static void
move_forget_logged(void)
{
	u_int	i;

	for (i = 0; i < move_nlogged; i++)
		free(move_logged[i]);
	free(move_logged);
	move_logged = NULL;
	move_nlogged = 0;
}

static void
move_set_waiting(char *reason)
{
	char		*status, when[32];
	time_t		 now;
	struct tm	*tm;
	u_int		 i;

	xasprintf(&status, "waiting: %s", reason);
	if (move_status == NULL || strcmp(move_status, status) != 0)
		move_set_status("%s", status);
	free(status);

	/*
	 * Each reason once per wait: a wait that goes back and forth between
	 * a tool's request and an open menu logs each the first time, not every
	 * turn.
	 */
	for (i = 0; i < move_nlogged; i++) {
		if (strcmp(move_logged[i], reason) == 0)
			break;
	}
	if (i == move_nlogged) {
		move_logged = xreallocarray(move_logged, move_nlogged + 1,
		    sizeof *move_logged);
		move_logged[move_nlogged++] = xstrdup(reason);
		now = time(NULL);
		if ((tm = localtime(&now)) == NULL ||
		    strftime(when, sizeof when, "%H:%M:%S", tm) == 0)
			strlcpy(when, "?", sizeof when);
		log_event("upgrade-server waits", "for", reason, "since", when,
		    (char *)NULL);
	}
	free(reason);
}

/*
 * The move itself, run from the event loop. A busy server waits for no timer:
 * what it waits on is the server's own state (a request running, a popup
 * open, a job), which changes only in a pass of its loop, and the conductor
 * looks again after each (EVENT_LOOP_DONE).
 */
static void
move_timer_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	char	*reason, *cause = NULL;

	if (move_exe == NULL)
		return;
	if ((reason = move_busy()) != NULL) {
		move_set_waiting(reason);
		move_waiting = 1;
		return;
	}
	move_waiting = 0;
	if (move_run(&cause) != 0) {
		log_event("upgrade-server failed", "why", cause, "after",
		    "this build carries on", (char *)NULL);
		move_set_status("failed: %s", cause);
		message_add("upgrade to %s failed: %s", move_exe,
		    cause);
		move_failed(cause);
		free(cause);
	}
	free(move_exe);
	move_exe = NULL;
}

/*
 * After each pass of the server's loop: if a move waits for a quiet moment and
 * this is one, it runs.
 */
static void
move_on_loop_done(__unused struct event_facts *ef, __unused void *data)
{
	char	*reason;

	if (!move_waiting || move_exe == NULL)
		return;
	if ((reason = move_busy()) != NULL) {
		move_set_waiting(reason);
		return;
	}
	move_waiting = 0;
	if (move_status != NULL && strncmp(move_status, "waiting: ", 9) == 0) {
		log_event("upgrade-server goes on", "after", move_status + 9,
		    (char *)NULL);
	}
	move_forget_logged();
	event_active(&move_timer, EV_TIMEOUT, 1);
}

/*
 * Ask for the server to move to another build once it is quiet: tried once
 * the command asking has finished, then after each pass of the loop while
 * the server is busy.
 */
int
server_upgrade_request(const char *exe, char **cause)
{
	struct timeval	tv = { 0 };
#ifdef _WIN32
	DWORD		attr;

	attr = GetFileAttributesA(exe);
	if (attr == INVALID_FILE_ATTRIBUTES ||
	    (attr & FILE_ATTRIBUTE_DIRECTORY)) {
		xasprintf(cause, "no such file: %s", exe);
		return (-1);
	}
#else
	if (*exe != '/' || access(exe, X_OK) != 0) {
		xasprintf(cause, "no such file: %s", exe);
		return (-1);
	}
#endif
	free(move_exe);
	move_exe = xstrdup(exe);
	move_forget_logged();
	move_set_status("waiting");
	if (!event_initialized(&move_timer))
		evtimer_set(&move_timer, move_timer_callback, NULL);
	evtimer_add(&move_timer, &tv);
	return (0);
}

/* "", "waiting[: reason]" or "failed: reason". */
const char *
server_upgrade_status(void)
{
	return (move_status == NULL ? "" : move_status);
}

/* #{server_upgrade}. */
static char *
move_format_status(__unused const struct format_place *place)
{
	return (xstrdup(server_upgrade_status()));
}

/* The new build's side. */

#ifdef _WIN32
typedef HANDLE move_pipe;
#else
typedef int move_pipe;
#endif

static void
move_answer(move_pipe ack, const char *line)
{
	move_write_all(ack, line, strlen(line));
	move_write_all(ack, "\n", 1);
}

#ifdef _WIN32
static int
move_read_state(HANDLE state, u_char **data, size_t *size)
{
	uint64_t	 n;
	size_t		 done = 0;
	DWORD		 got;

	if (!ReadFile(state, &n, sizeof n, &got, NULL) || got != sizeof n ||
	    n > (uint64_t)SIZE_MAX)
		return (-1);
	*data = xmalloc(n == 0 ? 1 : (size_t)n);
	while (done < n) {
		if (!ReadFile(state, *data + done, (DWORD)(n - done > 65536 ?
		    65536 : n - done), &got, NULL) || got == 0) {
			free(*data);
			return (-1);
		}
		done += got;
	}
	*size = (size_t)n;
	return (0);
}
#else
static int
move_read_all(int fd, void *data, size_t size)
{
	char	*p = data;
	ssize_t	 n;

	while (size != 0) {
		n = read(fd, p, size);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

static int
move_read_state(int state, u_char **data, size_t *size)
{
	uint64_t	n;

	if (move_read_all(state, &n, sizeof n) != 0 || n > (uint64_t)SIZE_MAX)
		return (-1);
	*data = xmalloc(n == 0 ? 1 : (size_t)n);
	if (move_read_all(state, *data, (size_t)n) != 0) {
		free(*data);
		return (-1);
	}
	*size = (size_t)n;
	return (0);
}
#endif

/* One part as the stream holds it. */
struct move_got {
	char		*name;
	uint32_t	 version;
	const void	*data;
	size_t		 size;
};

/*
 * Read a version 6 stream's parts and restore each in the restore order. Every
 * part in the stream must be one this build has a piece for, at a version it
 * reads; a part this build has and the stream lacks is restored from nothing
 * (left as a fresh server has it) only if it says it may be.
 */
static int
move_restore_parts(struct handover_reader *r, char **cause)
{
	const struct handover_part	*parts[MOVE_MAXPARTS], *part;
	struct handover_reader		*pr;
	struct move_got			*got;
	u_int				 count, i, j, n;
	int				 retval = -1;

	count = handover_get_u32(r);
	if (handover_failed(r) || count > handover_left(r)) {
		*cause = xstrdup("can't read the parts");
		return (-1);
	}
	got = xcalloc(count == 0 ? 1 : count, sizeof *got);
	for (i = 0; i < count; i++) {
		got[i].name = handover_get_str(r);
		got[i].version = handover_get_u32(r);
		got[i].data = handover_get_data(r, &got[i].size);
		if (handover_failed(r) || got[i].name == NULL) {
			*cause = xstrdup("can't read the parts");
			goto out;
		}
		if ((part = handover_part_find(got[i].name)) == NULL ||
		    part->restore == NULL) {
			xasprintf(cause, "the old build handed over %s, which "
			    "this build has no piece for", got[i].name);
			goto out;
		}
		if (got[i].version < part->oldest ||
		    got[i].version > part->version) {
			xasprintf(cause, "%s is version %u, this build reads %u "
			    "to %u", got[i].name, got[i].version, part->oldest,
			    part->version);
			goto out;
		}
	}

	n = move_parts(MOVE_RESTORE, parts);
	for (i = 0; i < n; i++) {
		if ((part = parts[i]) == NULL || part->restore == NULL)
			continue;
		for (j = 0; j < count; j++) {
			if (strcmp(got[j].name, part->name) == 0)
				break;
		}
		if (j == count) {
			if (part->may_start_empty) {
				log_debug("upgrade: no %s part, starting it "
				    "empty", part->name);
				continue;
			}
			xasprintf(cause, "the old build handed over no %s",
			    part->name);
			goto out;
		}
		pr = handover_reader_new(got[j].data, got[j].size);
		if (part->restore(pr, got[j].version, cause) != 0) {
			handover_done(pr);
			if (*cause == NULL)
				xasprintf(cause, "can't restore %s", part->name);
			goto out;
		}
		handover_done(pr);
		log_debug("upgrade: restored %s version %u", part->name,
		    got[j].version);
	}
	retval = 0;

out:
	for (i = 0; i < count; i++)
		free(got[i].name);
	free(got);
	return (retval);
}

/*
 * The cutover's bridge: a stream tmux's upgrade-server wrote. Its whole body is
 * the sessions part's; every other part restores at the same version from
 * where the old build kept its state, with nothing to read here.
 */
static int
move_restore_old(struct handover_reader *r, uint32_t stream, char **cause)
{
	const struct handover_part	*parts[MOVE_MAXPARTS], *part;
	struct handover_reader		*empty;
	uint32_t			 version = HANDOVER_OLD_STREAM | stream;
	u_int				 i, n;

	n = move_parts(MOVE_RESTORE, parts);
	for (i = 0; i < n; i++) {
		if ((part = parts[i]) == NULL || part->restore == NULL)
			continue;
		if (strcmp(part->name, "sessions") == 0) {
			if (part->restore(r, version, cause) != 0)
				return (-1);
			continue;
		}
		empty = handover_reader_new("", 0);
		if (part->restore(empty, version, cause) != 0) {
			handover_done(empty);
			return (-1);
		}
		handover_done(empty);
	}
	return (0);
}

/*
 * Rebuild the server handed over in TMUX_UPGRADE and answer. Returns the
 * listening socket, or exits if this build can't take it over, leaving the
 * old server to carry on. Nothing handed over is read or written until the
 * old server is told: it may still need them.
 */
static int
move_restore(void)
{
	const struct handover_part	*parts[MOVE_MAXPARTS];
	struct handover_reader		*r;
	move_pipe			 state, ack;
	u_char				*data;
	size_t				 size;
	char				*magic = NULL, *cause = NULL;
	uint32_t			 version;
	u_int				 i, n;
#ifdef _WIN32
	unsigned long long		 hstate, hack;
#else
	int				 istate, iack;
#endif

#ifdef _WIN32
	if (sscanf(getenv("TMUX_UPGRADE"), "%llu,%llu", &hstate, &hack) != 2)
		exit(1);
	state = (HANDLE)(uintptr_t)hstate;
	ack = (HANDLE)(uintptr_t)hack;
	_putenv("TMUX_UPGRADE=");
#else
	if (sscanf(getenv("TMUX_UPGRADE"), "%d,%d", &istate, &iack) != 2)
		exit(1);
	state = istate;
	ack = iack;
	unsetenv("TMUX_UPGRADE");
#endif

	move_step(MOVE_TAKES, "reading the old build's state", 0);
	if (move_read_state(state, &data, &size) != 0) {
		log_event(MOVE_TAKES, "step", "can't read the state; the old "
		    "build carries on", (char *)NULL);
		move_answer(ack, "can't read the state");
		exit(1);
	}
	move_step(MOVE_TAKES, "read the state; restoring the parts", 0);
#ifdef _WIN32
	CloseHandle(state);
#else
	close(state);
#endif
	r = handover_reader_new(data, size);
	if (move_check_order(&cause) != 0)
		goto fail;

	magic = handover_get_str(r);
	version = handover_get_u32(r);
	if (magic != NULL && strcmp(magic, MOVE_MAGIC) == 0) {
		if (version != MOVE_STREAM) {
			xasprintf(&cause, "state version %u is not %u", version,
			    MOVE_STREAM);
			goto fail;
		}
	} else if (magic != NULL && strcmp(magic, MOVE_OLD_MAGIC) == 0) {
		if (version != MOVE_OLD_STREAM) {
			xasprintf(&cause, "state version %u is not %u", version,
			    MOVE_STREAM);
			goto fail;
		}
	} else {
		cause = xstrdup("not a move's state");
		goto fail;
	}

	/* Clients keep talking as they did, so they must be understood. */
	n = handover_get_u32(r);
	if (n != connection_protocol_version()) {
		xasprintf(&cause, "clients use protocol %u, not %u", n,
		    connection_protocol_version());
		goto fail;
	}

	if (strcmp(magic, MOVE_MAGIC) == 0) {
		if (move_restore_parts(r, &cause) != 0)
			goto fail;
	} else {
		log_debug("upgrade: reading tmux's stream version %u", version);
		if (move_restore_old(r, version, &cause) != 0)
			goto fail;
	}
	handover_done(r);
	free(data);
	free(magic);
	magic = NULL;

	n = move_parts(MOVE_ADOPT, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->adopt != NULL &&
		    parts[i]->adopt(&cause) != 0)
			goto fail;
	}

	move_answer(ack, "ok");
	move_step(MOVE_TAKES, "holds everything; told the old build, "
	    "starting the parts", 0);
#ifdef _WIN32
	CloseHandle(ack);
#else
	close(ack);
#endif

	n = move_parts(MOVE_START, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->start != NULL)
			parts[i]->start();
	}
	n = move_parts(MOVE_MOVED, parts);
	for (i = 0; i < n; i++) {
		if (parts[i] != NULL && parts[i]->moved != NULL)
			parts[i]->moved();
	}
	move_step(MOVE_TAKES, "started the parts; the server listens next", 0);
	log_debug("upgrade: took over from the old server");
	return (handover_listen());

fail:
	if (cause == NULL)
		cause = xstrdup("can't take the server over");
	log_debug("upgrade: %s", cause);
	log_event(MOVE_TAKES, "step", "failed; the old build carries on", "why",
	    cause, (char *)NULL);
	move_answer(ack, cause);
#ifdef _WIN32
	TerminateProcess(GetCurrentProcess(), 1);
#else
	_exit(1);
#endif
	return (-1);
}

/*
 * The conductor's registrations, from the move's: the server's start from a
 * handed-over state, the end of each loop pass, and #{server_upgrade}.
 */
void
conductor_register(void)
{
	handover_restore_set(move_restore);
	event_listen(EVENT_LOOP_DONE, move_on_loop_done, NULL);
	format_register("server_upgrade", move_format_status);
}

#else

void
conductor_register(void)
{
}

#endif /* HAVE_SERVER_UPGRADE */
