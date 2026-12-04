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
 * The platform's calls upward, through the table sessions hands it
 * (ordos/platform.h), and what it gives everyone above it: the clock,
 * blocking, and the world's own file.
 */

#include <sys/types.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif
#endif

static const struct platform_calls	*platform_calls;

void
platform_set_calls(const struct platform_calls *calls)
{
	platform_calls = calls;
}

void
platform_debug(const char *fmt, ...)
{
	va_list	ap;

	if (platform_calls == NULL || platform_calls->debug == NULL)
		return;
	va_start(ap, fmt);
	platform_calls->debug(fmt, ap);
	va_end(ap);
}

int
platform_log_level(void)
{
	if (platform_calls == NULL || platform_calls->log_level == NULL)
		return (0);
	return (platform_calls->log_level());
}

void
platform_fatal(int with_errno, const char *fmt, ...)
{
	va_list	 ap;
	char	 msg[1024];
	int	 saved = errno;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	errno = saved;
	if (platform_calls != NULL && platform_calls->fatal != NULL)
		platform_calls->fatal(msg, with_errno);
	if (with_errno)
		fprintf(stderr, "fatal: %s: %s\n", msg, strerror(errno));
	else
		fprintf(stderr, "fatal: %s\n", msg);
	exit(1);
}

void
platform_global_key(key_code key, long foreground, uint64_t at)
{
	if (platform_calls != NULL && platform_calls->global_key != NULL)
		platform_calls->global_key(key, foreground, at);
}

const char *
platform_key_name(key_code key)
{
	if (platform_calls == NULL || platform_calls->key_name == NULL)
		return ("?");
	return (platform_calls->key_name(key));
}

void
platform_crashed(const char *what)
{
	if (platform_calls != NULL && platform_calls->crashed != NULL)
		platform_calls->crashed(what);
}

const char *
platform_state_get(const char *name)
{
	if (platform_calls == NULL || platform_calls->state_get == NULL)
		return (NULL);
	return (platform_calls->state_get(name));
}

void
platform_state_set(const char *name, const char *fmt, ...)
{
	va_list	 ap;
	char	*value;

	if (platform_calls == NULL || platform_calls->state_set == NULL)
		return;
	va_start(ap, fmt);
	xvasprintf(&value, fmt, ap);
	va_end(ap);
	platform_calls->state_set(name, value);
	free(value);
}

void
platform_state_remove(const char *name)
{
	if (platform_calls != NULL && platform_calls->state_remove != NULL)
		platform_calls->state_remove(name);
}

void
setblocking(int fd, int state)
{
#ifdef _WIN32
	u_long mode = state ? 0 : 1;
	ioctlsocket((SOCKET)fd, FIONBIO, &mode);
#else
	int mode;

	if ((mode = fcntl(fd, F_GETFL)) != -1) {
		if (!state)
			mode |= O_NONBLOCK;
		else
			mode &= ~O_NONBLOCK;
		fcntl(fd, F_SETFL, mode);
	}
#endif
}

uint64_t
get_timer(void)
{
	struct timespec	ts;

	/*
	 * We want a timestamp in milliseconds suitable for time measurement,
	 * so prefer the monotonic clock.
	 */
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		clock_gettime(CLOCK_REALTIME, &ts);
	return ((ts.tv_sec * 1000ULL) + (ts.tv_nsec / 1000000ULL));
}

/*
 * The world's file name in its folder ("ordos.exe"), set by the program tmux is
 * built into (at_tmux_set_world_file), or NULL: this process's own file.
 */
static char	*platform_world_name;

void
platform_set_world_file(const char *name)
{
	free(platform_world_name);
	platform_world_name = (name == NULL ? NULL : xstrdup(name));
}

/* The world's file name, or NULL when none was set. */
const char *
platform_world_file(void)
{
	return (platform_world_name);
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
platform_self_path(char *path, size_t size)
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
	if (platform_world_name == NULL)
		return (0);
	slash = strrchr(path, '/');
#if defined(_WIN32)
	if ((back = strrchr(path, '\\')) != NULL && (slash == NULL || back > slash))
		slash = back;
#endif
	used = (slash == NULL ? 0 : (size_t)(slash + 1 - path));
	if (used + strlen(platform_world_name) >= size)
		return (-1);
	strlcpy(path + used, platform_world_name, size - used);
	return (0);
}

/*
 * Whether a process runs, by its id. On Windows a process has ended once its
 * process object is signalled: its exit code is there as soon as it starts
 * exiting, while its handles (a window's one-window lock and its pipe) are
 * still open, and a window started in that gap handed itself to the dying one
 * and ended (treadmill's desktop proof, ATT-55).
 */
int
platform_process_alive(long pid)
{
#if defined(_WIN32)
	HANDLE	h;
	int	alive;

	h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
	if (h == NULL)
		return (0);
	alive = (WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
	CloseHandle(h);
	return (alive);
#else
	return (pid > 0 && kill((pid_t)pid, 0) == 0);
#endif
}

/* The file a process runs, by its id: 0, or -1. */
int
platform_process_file(long pid, char *path, size_t size)
{
#if defined(_WIN32)
	HANDLE	h;
	DWORD	n = (DWORD)size;
	int	ok;

	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
	if (h == NULL)
		return (-1);
	ok = QueryFullProcessImageNameA(h, 0, path, &n);
	CloseHandle(h);
	return (ok ? 0 : -1);
#elif defined(__linux__)
	char	link[64];
	ssize_t	n;

	snprintf(link, sizeof link, "/proc/%ld/exe", pid);
	if ((n = readlink(link, path, size - 1)) <= 0)
		return (-1);
	path[n] = '\0';
	return (0);
#elif defined(__APPLE__)
	return (proc_pidpath((pid_t)pid, path, (uint32_t)size) <= 0 ? -1 : 0);
#else
	(void)pid;
	(void)path;
	(void)size;
	return (-1);
#endif
}

/* The Rust entry's name for platform_set_world_file (src/lib.rs). */
void
at_tmux_set_world_file(const char *name)
{
	platform_set_world_file(name);
}
