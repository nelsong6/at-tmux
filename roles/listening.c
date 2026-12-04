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
 * The sessions role tells whoever started it that it is listening (kb
 * ordos-no-polling-between-our-pieces): a starter never retries its connection
 * on a timer, it is told.
 *
 * ORDOS_LISTENING names the write end of a pipe the starter made and the
 * sessions role inherited: on Windows the handle's value, elsewhere the file
 * descriptor's number, in decimal. Once the role accepts connections (its pipes
 * or socket made) it writes "listening\n" there and closes it. A starter reads
 * the other end: the line means connect now; the end of the pipe with no line
 * means the role ended before it listened (its own copy of the write end must
 * be closed once the role has started, or that end never comes).
 *
 * The role takes the name out of its environment before anything copies it (the
 * world's global environment, a pane, a role it starts), and keeps the pipe from
 * being inherited, so nothing it starts holds the pipe open.
 */

#include <sys/types.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include "roles.h"

#ifdef _WIN32
#include <windows.h>
#endif

#define LISTENING_NAME "ORDOS_LISTENING"
#define LISTENING_LINE "listening\n"

#ifdef _WIN32
static HANDLE	listening_pipe = NULL;
#else
static int	listening_fd = -1;
#endif

/* Take the starter's pipe, if there is one, out of the environment. */
void
listening_take(void)
{
	const char		*value;
	char			*end;
	unsigned long long	 n;

	value = getenv(LISTENING_NAME);
	if (value == NULL || *value == '\0')
		goto out;
	errno = 0;
	n = strtoull(value, &end, 10);
	if (errno != 0 || *end != '\0' || n == 0)
		goto out;
#ifdef _WIN32
	listening_pipe = (HANDLE)(uintptr_t)n;
	if (!SetHandleInformation(listening_pipe, HANDLE_FLAG_INHERIT, 0))
		listening_pipe = NULL;
#else
	if (n > INT_MAX || fcntl((int)n, F_SETFD, FD_CLOEXEC) == -1)
		goto out;
	listening_fd = (int)n;
#endif
out:
#ifdef _WIN32
	SetEnvironmentVariableA(LISTENING_NAME, NULL);
	_putenv(LISTENING_NAME "=");
#else
	unsetenv(LISTENING_NAME);
#endif
}

/* The sessions role listens: tell the starter, once. */
void
listening_tell(void)
{
#ifdef _WIN32
	DWORD	written;

	if (listening_pipe == NULL)
		return;
	if (!WriteFile(listening_pipe, LISTENING_LINE,
	    (DWORD)strlen(LISTENING_LINE), &written, NULL))
		log_debug("can't tell the starter it listens: %lu", GetLastError());
	CloseHandle(listening_pipe);
	listening_pipe = NULL;
#else
	ssize_t	n;

	if (listening_fd == -1)
		return;
	do
		n = write(listening_fd, LISTENING_LINE, strlen(LISTENING_LINE));
	while (n == -1 && errno == EINTR);
	if (n == -1)
		log_debug("can't tell the starter it listens: %s", strerror(errno));
	close(listening_fd);
	listening_fd = -1;
#endif
}
