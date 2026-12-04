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
#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "roles.h"

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

/*
 * Hand a link, file, folder or program past the fence to the PC (kb
 * ordos-windows-apps-handed-to-windows): it is opened as the desktop opens it
 * (Windows: the shell's open, as Explorer would; elsewhere xdg-open or open),
 * by the sessions role, which is in no job of the world's, so it runs in none
 * and is no longer the world's: it outlives the pane or popup that asked. This
 * is the one way out of a container, so nothing of the world's own may leave
 * by it: a target whose file is the world's own (ordos, or a name linked to it,
 * which is a role) is refused, and a role is started with start-program -R.
 */

static enum command_result	cmd_open_outside_exec(struct command *,
				    struct command_item *);

const struct command_entry cmd_open_outside_entry = {
	.piece = "roles",
	.noun = "outside",
	.verb = "open",
	.name = "hand-outside",
	.alias = NULL,

	.args = "c:",
	.lower = 1,
	.upper = -1,
	.usage = "[-c start-directory] target [argument ...]",

	.flags = 0,
	.exec = cmd_open_outside_exec
};

/* Whether target is a link (scheme:...) rather than a file. */
static int
cmd_open_outside_is_link(const char *target)
{
	const char	*cp;

	for (cp = target; *cp != '\0'; cp++) {
		if (*cp == ':')
			break;
		if (!isalnum((u_char)*cp) && *cp != '+' && *cp != '-' &&
		    *cp != '.')
			return (0);
	}
	/* A drive letter (C:\x) is a file, not a scheme. */
	return (*cp == ':' && cp - target > 1);
}

#ifdef _WIN32
static wchar_t *
cmd_open_outside_wide(const char *s)
{
	wchar_t	*w;
	int	 n;

	n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	w = xcalloc(n == 0 ? 1 : n, sizeof *w);
	if (n != 0)
		MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
	return (w);
}

/* A file's identity (volume and index; hard links share it), or -1. */
static int
cmd_open_outside_id(const wchar_t *path, BY_HANDLE_FILE_INFORMATION *info)
{
	HANDLE	h;
	BOOL	ok;

	h = CreateFileW(path, 0, FILE_SHARE_READ|FILE_SHARE_WRITE|
	    FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
	    NULL);
	if (h == INVALID_HANDLE_VALUE)
		return (-1);
	ok = GetFileInformationByHandle(h, info);
	CloseHandle(h);
	return (ok ? 0 : -1);
}

/* Whether path is relative: no root (\\x, /x) and no drive (C:). */
static int
cmd_open_outside_relative(const wchar_t *path)
{
	if (path[0] == L'\\' || path[0] == L'/')
		return (0);
	return (!(path[0] != L'\0' && path[1] == L':'));
}

/*
 * Whether target names the world's own file: as given (from dir), or as a
 * program found on PATH the way the shell finds one.
 */
static int
cmd_open_outside_is_world(const char *target, const char *dir)
{
	BY_HANDLE_FILE_INFORMATION	 self_id, id;
	char				 self[4096];
	wchar_t				*wself, *wtarget, *wdir = NULL, found[MAX_PATH];
	wchar_t				 joined[MAX_PATH];
	int				 is = 0, have = 0;

	if (platform_self_path(self, sizeof self) != 0)
		return (0);
	wself = cmd_open_outside_wide(self);
	if (cmd_open_outside_id(wself, &self_id) != 0) {
		free(wself);
		return (0);
	}
	free(wself);

	wtarget = cmd_open_outside_wide(target);
	if (dir != NULL && *dir != '\0')
		wdir = cmd_open_outside_wide(dir);
	if (wdir != NULL && cmd_open_outside_relative(wtarget) &&
	    _snwprintf_s(joined, MAX_PATH, _TRUNCATE, L"%ls\\%ls", wdir,
	    wtarget) > 0)
		have = cmd_open_outside_id(joined, &id) == 0;
	if (!have)
		have = cmd_open_outside_id(wtarget, &id) == 0;
	if (!have && SearchPathW(NULL, wtarget, L".exe", MAX_PATH, found,
	    NULL) != 0)
		have = cmd_open_outside_id(found, &id) == 0;
	if (have) {
		is = id.dwVolumeSerialNumber == self_id.dwVolumeSerialNumber &&
		    id.nFileIndexHigh == self_id.nFileIndexHigh &&
		    id.nFileIndexLow == self_id.nFileIndexLow;
	}
	free(wdir);
	free(wtarget);
	return (is);
}

struct open_outside {
	wchar_t	*file;
	wchar_t	*parameters;
	wchar_t	*dir;
};

/*
 * The shell's open, off the server's thread: a handler may take a moment to
 * start, and the server's one thread reads every key.
 */
static DWORD WINAPI
cmd_open_outside_thread(LPVOID arg)
{
	struct open_outside	*oo = arg;
	SHELLEXECUTEINFOW	 sei;

	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
	memset(&sei, 0, sizeof sei);
	sei.cbSize = sizeof sei;
	sei.fMask = SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
	sei.lpVerb = L"open";
	sei.lpFile = oo->file;
	sei.lpParameters = oo->parameters;
	sei.lpDirectory = oo->dir;
	sei.nShow = SW_SHOWNORMAL;
	if (!ShellExecuteExW(&sei))
		log_debug("hand-outside: error %lu", GetLastError());
	CoUninitialize();
	free(oo->file);
	free(oo->parameters);
	free(oo->dir);
	free(oo);
	return (0);
}
#endif

static enum command_result
cmd_open_outside_exec(struct command *self, struct command_item *item)
{
	const char	*target = command_args_string(self, 0);
	const char	*dir = command_args_get(self, 'c');
	char		**argv;
	int		  argc;
#ifdef _WIN32
	struct open_outside	*oo;
	char			*parameters;
	HANDLE			 thread;
#else
	pid_t		  pid;
	char		**words;
	int		  i;
#endif

	if (target == NULL || *target == '\0') {
		command_error(item, "nothing to open");
		return (COMMAND_ERROR);
	}
	if (!cmd_open_outside_is_link(target)) {
#ifdef _WIN32
		if (cmd_open_outside_is_world(target, dir)) {
#else
		char	self_path[4096];
		struct stat	sa, sb;

		if (platform_self_path(self_path, sizeof self_path) == 0 &&
		    stat(self_path, &sa) == 0 && stat(target, &sb) == 0 &&
		    sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino) {
#endif
			command_error(item, "%s is the world's own file: a role "
			    "is started with start-program -R, never handed "
			    "outside", target);
			return (COMMAND_ERROR);
		}
	}

	command_args_vector(self, &argc, &argv);
#ifdef _WIN32
	oo = xcalloc(1, sizeof *oo);
	oo->file = cmd_open_outside_wide(target);
	if (argc > 1) {
		parameters = win32_argv_to_cmdline(argc - 1, argv + 1);
		oo->parameters = cmd_open_outside_wide(parameters);
		free(parameters);
	}
	if (dir != NULL && *dir != '\0')
		oo->dir = cmd_open_outside_wide(dir);
	words_free(argc, argv);
	/*
	 * Handed to Windows on a person's asking, a window it opens may take the
	 * foreground. Which process opens it isn't known until the shell has
	 * started it, and may be an app already running (a browser takes a link
	 * in its own process), so no one process can be named here (started.c
	 * grants a role's start to that process alone).
	 */
	AllowSetForegroundWindow(ASFW_ANY);
	thread = CreateThread(NULL, 0, cmd_open_outside_thread, oo, 0, NULL);
	if (thread == NULL) {
		free(oo->file);
		free(oo->parameters);
		free(oo->dir);
		free(oo);
		command_error(item, "can't open %s", target);
		return (COMMAND_ERROR);
	}
	CloseHandle(thread);
#else
	words = xcalloc(argc + 2, sizeof *words);
#ifdef __APPLE__
	words[0] = xstrdup("open");
#else
	words[0] = xstrdup("xdg-open");
#endif
	for (i = 0; i < argc; i++)
		words[i + 1] = argv[i];
	free(argv);	/* its words are words' now */
	switch (pid = fork()) {
	case -1:
		command_error(item, "can't open %s", target);
		words_free(argc + 1, words);
		return (COMMAND_ERROR);
	case 0:
		world_child_signals();
		/* A session of its own: nothing of the world's ends it. */
		setsid();
		if (dir != NULL && *dir != '\0' && chdir(dir) != 0)
			_exit(127);
		closefrom(STDERR_FILENO + 1);
		execvp(words[0], words);
		_exit(127);
	}
	words_free(argc + 1, words);
#endif
	return (COMMAND_NORMAL);
}
