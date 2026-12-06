/* $OpenBSD$ */

/*
 * Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
 *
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

#include <errno.h>
#ifndef _WIN32
#include <signal.h>
#endif
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

#ifdef _WIN32
/*
 * Build a Windows Unicode environment block from a tmux environ struct.
 * The block format is: L"KEY=VALUE\0KEY=VALUE\0\0" (wide strings).
 * Returns an allocated block suitable for CreateProcessW with
 * CREATE_UNICODE_ENVIRONMENT, or NULL on failure. Caller must free().
 */
char *
environ_to_win32_block(struct environ *env)
{
	struct environ_entry	*ee;
	size_t			 total = 0;
	wchar_t			*block, *p;
	int			 nlen, vlen;

	/* First pass: calculate total wchar_t count needed. */
	for (ee = environ_first(env); ee != NULL; ee = environ_next(ee)) {
		if (ee->value == NULL || *ee->name == '\0')
			continue;
		nlen = MultiByteToWideChar(CP_UTF8, 0, ee->name, -1, NULL, 0);
		vlen = MultiByteToWideChar(CP_UTF8, 0, ee->value, -1, NULL, 0);
		/* name (without NUL) + '=' + value (with NUL as separator) */
		total += (nlen - 1) + 1 + vlen;
	}
	total += 1; /* final NUL terminator */

	block = xcalloc(total, sizeof(wchar_t));
	p = block;

	/* Second pass: build the block. */
	for (ee = environ_first(env); ee != NULL; ee = environ_next(ee)) {
		if (ee->value == NULL || *ee->name == '\0')
			continue;
		nlen = MultiByteToWideChar(CP_UTF8, 0, ee->name, -1, p,
		    (int)(total - (p - block)));
		p += nlen - 1; /* advance past name, overwrite NUL */
		*p++ = L'=';
		vlen = MultiByteToWideChar(CP_UTF8, 0, ee->value, -1, p,
		    (int)(total - (p - block)));
		p += vlen; /* advance past value including its NUL separator */
	}
	*p = L'\0'; /* final double-NUL terminator */

	return ((char *)block);
}

/* Why a program couldn't start, from the error CreateProcess or ConPTY left. */
static char *
spawn_win32_error(const char *program)
{
	DWORD	 error = GetLastError();
	char	 msg[512], *cause;
	size_t	 len;

	if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM|
	    FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0, msg, sizeof msg,
	    NULL) == 0)
		snprintf(msg, sizeof msg, "error %lu", error);
	len = strlen(msg);
	while (len > 0 && strchr(" \r\n.", msg[len - 1]) != NULL)
		msg[--len] = '\0';
	xasprintf(&cause, "can't start %s: %s", program, msg);
	return (cause);
}
#endif

static void
spawn_pane_died(__unused int fd, __unused short events, void *arg)
{
	struct window_pane	*wp;

	wp = window_pane_find_by_id((u_int)(uintptr_t)arg);
	if (wp != NULL && wp->fd == -1 && (wp->flags & PANE_EXITED))
		server_destroy_pane(wp, 1);
}

/*
 * A respawn whose program couldn't start leaves the pane as if the program had
 * printed why and exited 1 at once, as a failed exec does on Unix.
 */
static void
spawn_respawn_failed(struct window_pane *wp, const char *cause)
{
	struct screen_write_ctx	ctx;

	wp->fd = -1;
	/* The old program's exit, still to come, is not this pane's. */
	wp->pid = -1;
	/* A respawn freed the parser; a dead pane still needs one. */
	wp->ictx = input_init(wp, NULL, &wp->palette, NULL);

	/* At the bottom, so remain-on-exit's line scrolls it up, not away. */
	window_pane_release(wp);
	screen_write_start_pane(&ctx, wp, &wp->base);
	screen_write_cursormove(&ctx, 0, screen_size_y(&wp->base) - 1, 0);
	screen_write_puts(&ctx, &grid_default_cell, "%s", cause);
	screen_write_stop(&ctx);

	wp->status = 1 << 8;
	wp->flags |= PANE_STATUSREADY|PANE_EXITED;

	/*
	 * Later, as a real exit is: without remain-on-exit the pane closes, and
	 * the respawn's caller still holds it.
	 */
	event_once(-1, EV_TIMEOUT, spawn_pane_died, (void *)(uintptr_t)wp->id,
	    NULL);
}

/*
 * Set up the environment and create a new window and pane or a new pane.
 *
 * We need to set up the following items:
 *
 * - history limit, comes from the session;
 *
 * - base index, comes from the session;
 *
 * - current working directory, may be specified - if it isn't it comes from
 *   either the client or the session;
 *
 * - PATH variable, comes from the client if any, otherwise from the session
 *   environment;
 *
 * - shell, comes from default-shell;
 *
 * - termios, comes from the session;
 *
 * - remaining environment, comes from the session.
 */

static void
spawn_log(const char *from, struct spawn_context *sc)
{
	struct session		*s = sc->s;
	struct winlink		*wl = sc->wl;
	struct window_pane	*wp0 = sc->wp0;
	const char		*name;
	char			 tmp[128];

	name = sc->item != NULL ? cmdq_get_name(sc->item) : "server";

	log_debug("%s: %s, flags=%#x", from, name, sc->flags);

	if (wl != NULL && wp0 != NULL)
		xsnprintf(tmp, sizeof tmp, "wl=%d wp0=%%%u", wl->idx, wp0->id);
	else if (wl != NULL)
		xsnprintf(tmp, sizeof tmp, "wl=%d wp0=none", wl->idx);
	else if (wp0 != NULL)
		xsnprintf(tmp, sizeof tmp, "wl=none wp0=%%%u", wp0->id);
	else
		xsnprintf(tmp, sizeof tmp, "wl=none wp0=none");
	log_debug("%s: s=$%u %s idx=%d", from, s->id, tmp, sc->idx);
	log_debug("%s: name=%s", from, sc->name == NULL ? "none" : sc->name);
}

struct winlink *
spawn_window(struct spawn_context *sc, char **cause)
{
	struct cmdq_item	*item = sc->item;
	struct client		*c = item != NULL ? cmdq_get_client(item) : NULL;
	struct session		*s = sc->s;
	struct window		*w;
	struct window_pane	*wp;
	struct winlink		*wl;
	int			 idx = sc->idx;
	u_int			 sx, sy, xpixel, ypixel;

	spawn_log(__func__, sc);

	/*
	 * If the window already exists, we are respawning, so destroy all the
	 * panes except one.
	 */
	if (sc->flags & SPAWN_RESPAWN) {
		w = sc->wl->window;
		if (~sc->flags & SPAWN_KILL) {
			TAILQ_FOREACH(wp, &w->panes, entry) {
				if (wp->fd != -1)
					break;
			}
			if (wp != NULL) {
				xasprintf(cause, "window %s:%d still active",
				    s->name, sc->wl->idx);
				return (NULL);
			}
		}

		sc->wp0 = TAILQ_FIRST(&w->panes);
		TAILQ_REMOVE(&w->panes, sc->wp0, entry);

		layout_free(w);
		window_destroy_panes(w);

		TAILQ_INSERT_HEAD(&w->panes, sc->wp0, entry);
		window_pane_resize(sc->wp0, w->sx, w->sy);

		layout_init(w, sc->wp0);
		w->active = NULL;
		window_set_active_pane(w, sc->wp0, 0);
	}

	/*
	 * Otherwise we have no window so we will need to create one. First
	 * check if the given index already exists and destroy it if so.
	 */
	if ((~sc->flags & SPAWN_RESPAWN) && idx != -1) {
		wl = winlink_find_by_index(&s->windows, idx);
		if (wl != NULL && (~sc->flags & SPAWN_KILL)) {
			xasprintf(cause, "index %d in use", idx);
			return (NULL);
		}
		if (wl != NULL) {
			/*
			 * Can't use session_detach as it will destroy session
			 * if this makes it empty.
			 */
			wl->flags &= ~WINLINK_ALERTFLAGS;
			notify_session_window("tab-unlinked", s, wl->window);
			winlink_stack_remove(&s->lastw, wl);
			winlink_remove(&s->windows, wl);

			if (s->curw == wl) {
				s->curw = NULL;
				sc->flags &= ~SPAWN_DETACHED;
			}
		}
	}

	/* Then create a window if needed. */
	if (~sc->flags & SPAWN_RESPAWN) {
		if (idx == -1)
			idx = -1 - options_get_number(s->options, "base-index");
		if ((sc->wl = winlink_add(&s->windows, idx)) == NULL) {
			xasprintf(cause, "couldn't add window %d", idx);
			return (NULL);
		}
		default_window_size(sc->tc, s, NULL, &sx, &sy, &xpixel, &ypixel,
		    -1);
		if ((w = window_create(sx, sy, xpixel, ypixel)) == NULL) {
			winlink_remove(&s->windows, sc->wl);
			xasprintf(cause, "couldn't create window %d", idx);
			return (NULL);
		}
		if (s->curw == NULL)
			s->curw = sc->wl;
		sc->wl->session = s;
		w->latest = sc->tc;
		winlink_set_window(sc->wl, w);
	} else
		w = NULL;
	sc->flags |= SPAWN_NONOTIFY;

	/* Spawn the pane. */
	wp = spawn_pane(sc, cause);
	if (wp == NULL) {
		if (~sc->flags & SPAWN_RESPAWN)
			winlink_remove(&s->windows, sc->wl);
		return (NULL);
	}

	/* Set the name of the new window. */
	if (~sc->flags & SPAWN_RESPAWN) {
		free(w->name);
		if (sc->name != NULL) {
			w->name = format_single(item, sc->name, c, s, NULL,
			    NULL);
			options_set_number(w->options, "automatic-rename", 0);
		} else
			w->name = default_window_name(w);
	}

	/* Switch to the new window if required. */
	if (~sc->flags & SPAWN_DETACHED)
		session_select(s, sc->wl->idx);

	/* Fire notification if new window. */
	if (~sc->flags & SPAWN_RESPAWN)
		notify_session_window("tab-linked", s, w);

	session_group_synchronize_from(s);
	return (sc->wl);
}

struct window_pane *
spawn_pane(struct spawn_context *sc, char **cause)
{
	struct event_facts	 ef;
	struct cmdq_item	 *item = sc->item;
	struct client		 *c = item != NULL ? cmdq_get_client(item) : NULL;
	struct session		 *s = sc->s;
	struct session		 *ts = item != NULL ? cmdq_get_target(item)->s : s;
	struct window		 *w = sc->wl->window;
	struct window_pane	 *new_wp;
	struct environ		 *child;
	struct environ_entry	 *ee;
	char			**argv, *cp, **argvp, *argv0, *cwd, *new_cwd;
	char			  path[PATH_MAX];
	const char		 *cmd, *tmp, *home = find_home();
	const char		 *actual_cwd = NULL;
	int			  argc;
	u_int			  idx;
	struct termios		  now;
	u_int			  hlimit;
	struct winsize		  ws;
	sigset_t		  set, oldset;
	key_code		  key;

	spawn_log(__func__, sc);

	/*
	 * Work out the current working directory. If respawning, use
	 * the pane's stored one unless specified.
	 */
	if (sc->cwd != NULL) {
		cwd = format_single(item, sc->cwd, c, ts, NULL, NULL);
#ifdef _WIN32
		if (!win32_path_is_absolute(cwd)) {
#else
		if (*cwd != '/') {
#endif
			xasprintf(&new_cwd, "%s%s%s",
			    server_client_get_cwd(c, ts),
			    *cwd != '\0' ? "/" : "", cwd);
			free(cwd);
			cwd = new_cwd;
		}
	} else if (~sc->flags & SPAWN_RESPAWN)
		cwd = xstrdup(server_client_get_cwd(c, ts));
	else
		cwd = NULL;

	/*
	 * If we are respawning then get rid of the old process. Otherwise
	 * either create a new cell or assign to the one we are given.
	 */
	hlimit = options_get_number(s->options, "history-limit");
	if (sc->flags & SPAWN_RESPAWN) {
		if (sc->wp0->fd != -1 && (~sc->flags & SPAWN_KILL)) {
			window_pane_index(sc->wp0, &idx);
			xasprintf(cause, "pane %s:%d.%u still active",
			    s->name, sc->wl->idx, idx);
			free(cwd);
			return (NULL);
		}
		if (sc->wp0->fd != -1) {
			bufferevent_free(sc->wp0->event);
#ifdef _WIN32
			/*
			 * The fd is the ConPTY's; closing it alone leaves the
			 * pseudo console, its bridge threads and the old
			 * process running.
			 */
			if (sc->wp0->win32_pty != NULL) {
				win32_pty_close(
				    (struct win32_pty *)sc->wp0->win32_pty);
				sc->wp0->win32_pty = NULL;
			} else
#endif
			close(sc->wp0->fd);
			sc->wp0->fd = -1;
		}
		window_pane_reset_mode_all(sc->wp0);
		window_pane_hold(sc->wp0);
		screen_reinit(&sc->wp0->base);
		input_free(sc->wp0->ictx);
		sc->wp0->ictx = NULL;
		new_wp = sc->wp0;
		new_wp->flags &= ~(PANE_STATUSREADY|PANE_STATUSDRAWN|PANE_DREW);
		/* The old program's spare-space request goes (ATT-37). */
		event_facts_init(&ef, EVENT_PANE_RESET);
		ef.pane = new_wp->id;
		event_raise(&ef);
	} else if (sc->lc == NULL) {
		new_wp = window_add_pane(w, NULL, hlimit, sc->flags);
		layout_init(w, new_wp);
	} else {
		new_wp = window_add_pane(w, sc->wp0, hlimit, sc->flags);
		if (sc->flags & SPAWN_ZOOM)
			layout_assign_pane(sc->lc, new_wp, 1);
		else
			layout_assign_pane(sc->lc, new_wp, 0);
	}

	/*
	 * Now we have a pane with nothing running in it ready for the new
	 * process. Work out the command and arguments and store the working
	 * directory.
	 */
	if (sc->argc == 0 && (~sc->flags & SPAWN_RESPAWN)) {
		cmd = options_get_string(s->options, "default-command");
		if (cmd != NULL && *cmd != '\0') {
			argc = 1;
			argv = (char **)&cmd;
		} else {
			argc = 0;
			argv = NULL;
		}
	} else {
		argc = sc->argc;
		argv = sc->argv;
	}
	if (cwd != NULL) {
		free(new_wp->cwd);
		new_wp->cwd = cwd;
	}

	/*
	 * Replace the stored arguments if there are new ones. If not, the
	 * existing ones will be used (they will only exist for respawn).
	 */
	if (argc > 0) {
		cmd_free_argv(new_wp->argc, new_wp->argv);
		new_wp->argc = argc;
		new_wp->argv = cmd_copy_argv(argc, argv);
	}

	/*
	 * The pane's start environment: what -e gave its program. A respawn
	 * keeps the one the pane was started with and adds its own -e to it,
	 * so every later copy is started alike: the move's respawn
	 * (pane_respawn) and a role's respawn of itself onto a new build
	 * (RespawnPane, respawn-pane -k with its argv and no -e: tuimail's
	 * Moving), and the restore of the old copy after either.
	 */
	if ((~sc->flags & SPAWN_RESPAWN) || new_wp->start_environ == NULL) {
		if (new_wp->start_environ != NULL)
			environ_free(new_wp->start_environ);
		new_wp->start_environ = environ_create();
	}
	if (sc->environ != NULL)
		environ_copy(sc->environ, new_wp->start_environ);

	/* Create an environment for this pane. */
	child = environ_for_session(s, 0);
	environ_copy(new_wp->start_environ, child);
	environ_set(child, "ORDOS_PANE", 0, "%%%u", new_wp->id);

	/*
	 * Then the PATH environment variable. The session one is replaced from
	 * the client if there is one because otherwise running "tmux new
	 * myprogram" wouldn't work if myprogram isn't in the session's path.
	 * A PATH given with -e is the caller's word and stays (upstream tmux
	 * replaced it too, so -e PATH reached no pane made from a shell).
	 */
	if (c != NULL && c->session == NULL && /* only unattached clients */
	    environ_find(new_wp->start_environ, "PATH") == NULL) {
		ee = environ_find(c->environ, "PATH");
		if (ee != NULL)
			environ_set(child, "PATH", 0, "%s", ee->value);
	}
	if (environ_find(child, "PATH") == NULL)
		environ_set(child, "PATH", 0, "%s", _PATH_DEFPATH);

	/* Then the shell. If respawning, use the old one. */
	if (~sc->flags & SPAWN_RESPAWN) {
		tmp = options_get_string(s->options, "default-shell");
		if (!checkshell(tmp))
			tmp = _PATH_BSHELL;
		free(new_wp->shell);
		new_wp->shell = xstrdup(tmp);
	}
	environ_set(child, "SHELL", 0, "%s", new_wp->shell);

	/* Log the arguments we are going to use. */
	log_debug("%s: shell=%s", __func__, new_wp->shell);
	if (new_wp->argc != 0) {
		cp = cmd_stringify_argv(new_wp->argc, new_wp->argv);
		log_debug("%s: cmd=%s", __func__, cp);
		free(cp);
	}
	log_debug("%s: cwd=%s", __func__, new_wp->cwd);
	cmd_log_argv(new_wp->argc, new_wp->argv, "%s", __func__);
	environ_log(child, "%s: environment ", __func__);

	/* Initialize the window size. */
	memset(&ws, 0, sizeof ws);
	ws.ws_col = screen_size_x(&new_wp->base);
	ws.ws_row = screen_size_y(&new_wp->base);
	ws.ws_xpixel = w->xpixel * ws.ws_col;
	ws.ws_ypixel = w->ypixel * ws.ws_row;

	/* Block signals until fork has completed. */
#ifndef _WIN32
	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, &oldset);
#endif

	/* If the command is empty, don't fork a child process. */
	if (sc->flags & SPAWN_EMPTY) {
		new_wp->flags |= PANE_EMPTY;
		new_wp->base.mode &= ~MODE_CURSOR;
		new_wp->base.mode |= MODE_CRLF;
		goto complete;
	}

#ifdef _WIN32
	{
		/*
		 * Windows: use ConPTY + CreateProcess instead of fdforkpty.
		 * Build command line, create pseudo console, launch process.
		 */
		struct win32_pty	*pty;
		char			*cmdline, *envblock, **role_argv;
		const char		*shell = new_wp->shell;
		DWORD			 lone;
		int			 role_argc;

	start:
		/*
		 * A lone word naming a file is that program, started directly
		 * (a tool's lone Program.argv); any other lone word is a command
		 * for the default shell. Several words are a command line's
		 * pieces, joined as given: whoever made them quoted each (a
		 * tool's through at_glue_program_word, the program table and the
		 * session set their own).
		 */
		if (new_wp->argc == 1 &&
		    (lone = GetFileAttributesA(new_wp->argv[0])) !=
		    INVALID_FILE_ATTRIBUTES &&
		    (~lone & FILE_ATTRIBUTE_DIRECTORY))
			cmdline = win32_argv_to_cmdline(1, new_wp->argv);
		else if (new_wp->argc == 1 &&
		    pane_line_words(new_wp->argv[0], &role_argc,
		    &role_argv) == 0) {
			/*
			 * A role of the world's with no shell syntax is its own
			 * process, as the move reads it (TMUX-292).
			 */
			cmdline = win32_argv_to_cmdline(role_argc, role_argv);
			cmd_free_argv(role_argc, role_argv);
		} else if (new_wp->argc == 1 && shell_is_world(shell) &&
		    world_shell_words(new_wp->argv[0], &role_argc,
		    &role_argv) == 0) {
			/*
			 * A shell line goes to the world's shell as one word,
			 * quoted, so its quotes and spaces reach the shell as
			 * typed.
			 */
			cmdline = win32_argv_to_cmdline(role_argc, role_argv);
			cmd_free_argv(role_argc, role_argv);
		} else if (new_wp->argc == 1) {
			xasprintf(&cmdline, "\"%s\" %s %s", shell,
			    win32_shell_command_flag(shell), new_wp->argv[0]);
		} else if (new_wp->argc > 1) {
			int i;
			size_t total = 0;
			for (i = 0; i < new_wp->argc; i++)
				total += strlen(new_wp->argv[i]) + 1;
			cmdline = xmalloc(total + 1);
			*cmdline = '\0';
			for (i = 0; i < new_wp->argc; i++) {
				if (i > 0)
					strlcat(cmdline, " ", total + 1);
				strlcat(cmdline, new_wp->argv[i], total + 1);
			}
		} else if (shell_is_world(shell) &&
		    world_shell_words(NULL, &role_argc, &role_argv) == 0) {
			/* The world's own shell, where a person types. */
			cmdline = win32_argv_to_cmdline(role_argc, role_argv);
			cmd_free_argv(role_argc, role_argv);
		} else {
			/*
			 * Login shell. pwsh and Windows PowerShell print a
			 * version banner on start; a Unix shell starts quiet.
			 */
			const char *base = shell, *p;

			for (p = shell; *p != '\0'; p++) {
				if (*p == '\\' || *p == '/')
					base = p + 1;
			}
			if (_stricmp(base, "pwsh.exe") == 0 ||
			    _stricmp(base, "powershell.exe") == 0)
				xasprintf(&cmdline, "\"%s\" -NoLogo", shell);
			else
				xasprintf(&cmdline, "\"%s\"", shell);
		}

		/* As on Unix, a folder that's gone starts in home instead. */
		{
			const char	*dir = new_wp->cwd ? new_wp->cwd : ".";
			DWORD		 attr = GetFileAttributesA(dir);

			if ((attr == INVALID_FILE_ATTRIBUTES ||
			    (~attr & FILE_ATTRIBUTE_DIRECTORY)) &&
			    find_home() != NULL)
				dir = find_home();
			environ_set(child, "PWD", 0, "%s", dir);
			actual_cwd = dir;
		}
		envblock = environ_to_win32_block(child);
		pty = win32_pty_spawn(cmdline, actual_cwd, envblock,
		    (int)ws.ws_col, (int)ws.ws_row,
		    &new_wp->pid, -1, -1);
		if (pty == NULL)
			*cause = spawn_win32_error(new_wp->argc > 1 ?
			    new_wp->argv[0] : shell);
		free(envblock);
		free(cmdline);

		if (pty == NULL && new_wp->argc != 0 &&
		    (sc->flags & SPAWN_SHELLFALLBACK)) {
			session_set_start_failed(*cause);
			free(*cause);
			*cause = NULL;
			cmd_free_argv(new_wp->argc, new_wp->argv);
			new_wp->argc = 0;
			new_wp->argv = NULL;
			goto start;
		}
		if (pty == NULL) {
			new_wp->fd = -1;
			if (~sc->flags & SPAWN_RESPAWN) {
				server_client_remove_pane(new_wp);
				layout_close_pane(new_wp);
				window_remove_pane(w, new_wp);
			} else
				spawn_respawn_failed(new_wp, *cause);
			environ_free(child);
			return (NULL);
		}

		new_wp->fd = win32_pty_get_fd(pty);
		new_wp->win32_pty = pty;
		strlcpy(new_wp->tty, "conpty", sizeof new_wp->tty);

		/* Watch for child exit. */
		win32_process_watch(win32_pty_get_process(pty), new_wp->pid);
		goto complete;
	}
#else
    /* Store current working directory and change to new one. */
	if (getcwd(path, sizeof path) != NULL) {
		if (chdir(new_wp->cwd) == 0)
			actual_cwd = new_wp->cwd;
		else if (home != NULL && chdir(home) == 0)
			actual_cwd = home;
		else if (chdir("/") == 0)
			actual_cwd = "/";
	}

	/* Fork the new process. */
	new_wp->pid = fdforkpty(ptm_fd, &new_wp->fd, new_wp->tty, NULL, &ws);
	if (new_wp->pid == -1) {
		xasprintf(cause, "fork failed: %s", strerror(errno));
		new_wp->fd = -1;
		if (~sc->flags & SPAWN_RESPAWN) {
			server_client_remove_pane(new_wp);
			layout_close_pane(new_wp);
			window_remove_pane(w, new_wp);
		} else
			spawn_respawn_failed(new_wp, *cause);
		sigprocmask(SIG_SETMASK, &oldset, NULL);
		environ_free(child);
		return (NULL);
	}
#endif

#ifndef _WIN32
	/*
	 * In the parent process, everything is done now. Change the working
	 * directory back.
	 */
	if (new_wp->pid != 0) {
		if (actual_cwd != NULL &&
		    chdir(path) != 0 &&
		    (home == NULL || chdir(home) != 0))
			chdir("/");
		goto complete;
	}

#if defined(HAVE_SYSTEMD) && defined(ENABLE_CGROUPS)
	/*
	 * Move the child process into a new cgroup for systemd-oomd isolation.
	 */
	if (systemd_move_to_new_cgroup(cause) < 0) {
		log_debug("%s: moving pane to new cgroup failed: %s",
		    __func__, *cause);
		free (*cause);
	}
#endif
	/*
	 * Child process. Set PWD to the working directory.
	 */
	if (actual_cwd != NULL)
		environ_set(child, "PWD", 0, "%s", actual_cwd);

	/*
	 * Update terminal escape characters from the session if available and
	 * force VERASE to tmux's backspace.
	 */
	if (tcgetattr(STDIN_FILENO, &now) != 0)
		_exit(1);
	if (s->tio != NULL)
		memcpy(now.c_cc, s->tio->c_cc, sizeof now.c_cc);
	key = options_get_number(global_options, "backspace");
	if (key >= 0x7f)
		now.c_cc[VERASE] = '\177';
	else
		now.c_cc[VERASE] = key;
#ifdef IUTF8
	now.c_iflag |= IUTF8;
#endif
	if (tcsetattr(STDIN_FILENO, TCSANOW, &now) != 0)
		_exit(1);

	/* Clean up file descriptors and signals and update the environment. */
	proc_clear_signals(server_proc, 1);
	closefrom(STDERR_FILENO + 1);
	sigprocmask(SIG_SETMASK, &oldset, NULL);
	log_close();
	environ_push(child);
#endif /* !_WIN32 */

#ifndef _WIN32
	/*
	 * If given multiple arguments, use execvp(). Copy the arguments to
	 * ensure they end in a NULL.
	 */
	if (new_wp->argc != 0 && new_wp->argc != 1) {
		argvp = cmd_copy_argv(new_wp->argc, new_wp->argv);
		execvp(argvp[0], argvp);
		_exit(1);
	}

	/*
	 * If one argument, pass it to $SHELL -c. Otherwise create a login
	 * shell.
	 */
	/*
	 * A role of the world's with no shell syntax is its own process, as
	 * the move reads it (pane_line_words, roles', TMUX-292).
	 */
	if (new_wp->argc == 1 &&
	    pane_line_words(new_wp->argv[0], &argc, &argvp) == 0) {
		execvp(argvp[0], argvp);
		_exit(1);
	}
	/*
	 * The world's own shell: its file with the role, and a shell line as the
	 * one word after -c.
	 */
	if (shell_is_world(new_wp->shell) &&
	    world_shell_words(new_wp->argc == 1 ? new_wp->argv[0] : NULL,
	    &argc, &argv) == 0) {
		argvp = cmd_copy_argv(argc, argv);
		execv(argvp[0], argvp);
		_exit(1);
	}
	cp = strrchr(new_wp->shell, '/');
	if (new_wp->argc == 1) {
		tmp = new_wp->argv[0];
		if (cp != NULL && cp[1] != '\0')
			xasprintf(&argv0, "%s", cp + 1);
		else
			xasprintf(&argv0, "%s", new_wp->shell);
		execl(new_wp->shell, argv0, "-c", tmp, (char *)NULL);
		_exit(1);
	}
	if (cp != NULL && cp[1] != '\0')
		xasprintf(&argv0, "-%s", cp + 1);
	else
		xasprintf(&argv0, "-%s", new_wp->shell);
	execl(new_wp->shell, argv0, (char *)NULL);
	_exit(1);
#endif /* !_WIN32 */

complete:
#ifdef HAVE_UTEMPTER
	if (~new_wp->flags & PANE_EMPTY) {
		xasprintf(&cp, "tmux(%lu).%%%u", (long)getpid(), new_wp->id);
		utempter_add_record(new_wp->fd, cp);
		kill(getpid(), SIGCHLD);
		free(cp);
	}
#endif

	new_wp->flags &= ~PANE_EXITED;

#ifndef _WIN32
	sigprocmask(SIG_SETMASK, &oldset, NULL);
#endif
	window_pane_set_event(new_wp);

	environ_free(child);

	if (sc->flags & SPAWN_RESPAWN) {
		/* A pane the world waits on (the move's) runs an instance now. */
		event_facts_init(&ef, EVENT_PANE_SPAWNED);
		ef.pane = new_wp->id;
		ef.pid = new_wp->pid;
		event_raise(&ef);
		return (new_wp);
	}
	if ((~sc->flags & SPAWN_DETACHED) || w->active == NULL) {
		if (sc->flags & SPAWN_NONOTIFY)
			window_set_active_pane(w, new_wp, 0);
		else
			window_set_active_pane(w, new_wp, 1);
	}
	if (~sc->flags & SPAWN_NONOTIFY)
		notify_window("window-layout-changed", w);
	return (new_wp);
}

/*
 * Start a dead pane's own program again, in its folder (remain-on-exit
 * relaunch: Enter in the pane, or new-window -M finding it dead). A program
 * that can't start leaves the pane dead with why, as a respawn does.
 */
int
spawn_relaunch(struct cmdq_item *item, struct session *s, struct winlink *wl,
    struct window_pane *wp, char **cause)
{
	struct spawn_context	 sc = { 0 };
	struct window_pane	*new_wp;

	sc.item = item;
	sc.s = s;
	sc.wl = wl;
	sc.wp0 = wp;
	sc.idx = -1;
	sc.environ = environ_create();
	sc.flags = SPAWN_RESPAWN;

	new_wp = spawn_pane(&sc, cause);
	environ_free(sc.environ);

	wp->flags |= PANE_REDRAW;
	server_redraw_window_borders(wp->window);
	server_status_window(wp->window);
	return (new_wp == NULL ? -1 : 0);
}
