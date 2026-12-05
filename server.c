/* $OpenBSD$ */

/*
 * Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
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
#ifndef _WIN32
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#endif

#include <errno.h>
#include <fcntl.h>
#ifndef _WIN32
#include <signal.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <termios.h>
#endif
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

/*
 * Main server functions.
 */

struct clients		 clients;

struct tmuxproc		*server_proc;
static int		 server_fd = -1;
static uint64_t		 server_client_flags;
static int		 server_exit;
static struct event	 server_ev_accept;
static struct event	 server_ev_tidy;

#if defined(HAVE_SERVER_UPGRADE) && !defined(_WIN32)
/* The listening socket, for a server's replacement. */
int
server_listen_fd(void)
{
	return (server_fd);
}

/* A Unix client brings its terminal with it; none waits apart. */
u_int
server_pending_ttys(void)
{
	return (0);
}
#endif

#ifdef _WIN32
/*
 * Pending tty channel connections waiting to be matched with a client.
 * When a TTY channel connection arrives in server_accept(), we store it
 * here until the client sends MSG_IDENTIFY_TTYTOKEN to claim it.
 * Each is a socket, so it is closed with closesocket(): the C runtime's
 * close() takes it for a bad argument and that ends the server (TMUX-229).
 */
#define MAX_PENDING_TTYS    16
#define PENDING_TTY_EXPIRY  30  /* seconds */

struct pending_tty {
	char			 token[65];
	int			 fd;
	int			 low;	/* from below the server's level */
	time_t			 created;
	TAILQ_ENTRY(pending_tty) entry;
};
static TAILQ_HEAD(, pending_tty) pending_ttys =
    TAILQ_HEAD_INITIALIZER(pending_ttys);

/* The listening socket, for a server's replacement. */
int
server_listen_fd(void)
{
	return (server_fd);
}

/* Tty channels not yet claimed by a client. */
u_int
server_pending_ttys(void)
{
	struct pending_tty	*pt;
	u_int			 n = 0;

	TAILQ_FOREACH(pt, &pending_ttys, entry)
		n++;
	return (n);
}

void
server_add_pending_tty(const char *token, int fd, int low)
{
	struct pending_tty	*pt, *pt_next;
	time_t			 now;
	u_int			 count = 0;

	now = time(NULL);

	/* Expire stale entries. */
	TAILQ_FOREACH_SAFE(pt, &pending_ttys, entry, pt_next) {
		if (now - pt->created >= PENDING_TTY_EXPIRY) {
			log_debug("expiring pending tty: token=%s fd=%d",
			    pt->token, pt->fd);
			closesocket((SOCKET)pt->fd);
			TAILQ_REMOVE(&pending_ttys, pt, entry);
			free(pt);
		} else
			count++;
	}

	/* Enforce cap. */
	if (count >= MAX_PENDING_TTYS) {
		log_debug("pending tty queue full, rejecting fd=%d", fd);
		closesocket((SOCKET)fd);
		return;
	}

	pt = xcalloc(1, sizeof *pt);
	strlcpy(pt->token, token, sizeof pt->token);
	pt->fd = fd;
	pt->low = low;
	pt->created = now;
	TAILQ_INSERT_TAIL(&pending_ttys, pt, entry);
	log_debug("added pending tty: token=%s fd=%d", token, fd);
}

/*
 * Claim the tty channel for TOKEN, for a client that is low-trust if LOW: a
 * channel from below the server's integrity level is never a full client's.
 */
int
server_get_pending_tty(const char *token, int low)
{
	struct pending_tty	*pt, *pt_next;
	int			 fd;

	TAILQ_FOREACH_SAFE(pt, &pending_ttys, entry, pt_next) {
		if (strcmp(pt->token, token) == 0 && (low || !pt->low)) {
			fd = pt->fd;
			TAILQ_REMOVE(&pending_ttys, pt, entry);
			free(pt);
			log_debug("matched pending tty: token=%s fd=%d",
			    token, fd);
			return (fd);
		}
	}
	return (-1);
}
#endif

struct cmd_find_state	 marked_pane;

static u_int		 message_next;
struct message_list	 message_log;

time_t			 current_time;

static int	server_loop(void);
static void	server_send_exit(void);
static void	server_accept(int, short, void *);
static void	server_signal(int);
static void	server_child_signal(void);
static void	server_child_exited(pid_t, int);
static void	server_child_stopped(pid_t, int);

/* Set marked pane. */
void
server_set_marked(struct session *s, struct winlink *wl, struct window_pane *wp)
{
	cmd_find_clear_state(&marked_pane, 0);
	marked_pane.s = s;
	marked_pane.wl = wl;
	if (wl != NULL)
		marked_pane.w = wl->window;
	marked_pane.wp = wp;
}

/* Clear marked pane. */
void
server_clear_marked(void)
{
	cmd_find_clear_state(&marked_pane, 0);
}

/* Is this the marked pane? */
int
server_is_marked(struct session *s, struct winlink *wl, struct window_pane *wp)
{
	if (s == NULL || wl == NULL || wp == NULL)
		return (0);
	if (marked_pane.s != s || marked_pane.wl != wl)
		return (0);
	if (marked_pane.wp != wp)
		return (0);
	return (server_check_marked());
}

/* Check if the marked pane is still valid. */
int
server_check_marked(void)
{
	return (cmd_find_valid_state(&marked_pane));
}

/* Create server socket. */
int
server_create_socket(uint64_t flags, char **cause)
{
#ifdef _WIN32
	int		 fd;
	uint16_t	 port;

	(void)flags;
	fd = win32_ipc_create_server(socket_path, &port);
	if (fd == -1) {
		if (cause != NULL)
			xasprintf(cause, "error creating server socket for %s",
			    socket_path);
		return (-1);
	}
	setblocking(fd, 0);
	return (fd);
#else
	struct sockaddr_un	sa;
	size_t			size;
	mode_t			mask;
	int			fd, saved_errno;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	size = strlcpy(sa.sun_path, socket_path, sizeof sa.sun_path);
	if (size >= sizeof sa.sun_path) {
		errno = ENAMETOOLONG;
		goto fail;
	}
	unlink(sa.sun_path);

	if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		goto fail;

	if (flags & CLIENT_DEFAULTSOCKET)
		mask = umask(S_IXUSR|S_IXGRP|S_IRWXO);
	else
		mask = umask(S_IXUSR|S_IRWXG|S_IRWXO);
	if (bind(fd, (struct sockaddr *)&sa, sizeof sa) == -1) {
		saved_errno = errno;
		close(fd);
		errno = saved_errno;
		goto fail;
	}
	umask(mask);

	if (listen(fd, 128) == -1) {
		saved_errno = errno;
		close(fd);
		errno = saved_errno;
		goto fail;
	}
	setblocking(fd, 0);

	return (fd);

fail:
	if (cause != NULL) {
		xasprintf(cause, "error creating %s (%s)", socket_path,
		    strerror(errno));
	}
	return (-1);
#endif
}

#ifdef HAVE_SERVER_UPGRADE
/*
 * A server upgrade-server moved here runs with the socket the build before
 * gave it (-S), which that build may have named otherwise. Serve under this
 * build's own name for the same label, where the world's language dials it,
 * and close the one carried over. When the two are the same, nothing moves.
 */
static int
server_own_endpoint(int fd, uint64_t flags)
{
	const char	*old = socket_path;
	char		*own, *cause = NULL;
#ifndef _WIN32
	int		 newfd;
#endif

	own = socket_label_path(socket_label(old), &cause);
	if (own == NULL) {
		log_debug("upgrade: no socket of this build's for %s: %s", old,
		    cause);
		free(cause);
		return (fd);
	}
	if (strcmp(own, old) == 0) {
		free(own);
		return (fd);
	}
	log_debug("upgrade: serving at %s, not %s", own, old);
	log_event("upgrade-server takes over", "step", "serving under this "
	    "build's name", "at", own, "not", old, (char *)NULL);
#ifdef _WIN32
	(void)flags;
	if (win32_ipc_rename(own) != 0) {
		log_debug("upgrade: can't make the pipes for %s", own);
		free(own);
		return (fd);
	}
	socket_path = own;
	return (fd);
#else
	socket_path = own;
	if ((newfd = server_create_socket(flags, &cause)) == -1) {
		log_debug("upgrade: %s", cause);
		free(cause);
		socket_path = old;
		free(own);
		return (fd);
	}
	close(fd);
	unlink(old);
	return (newfd);
#endif
}
#endif

/* Tidy up every hour. */
static void
server_tidy_event(__unused int fd, __unused short events, __unused void *data)
{
    struct timeval	tv = { .tv_sec = 3600 };
    uint64_t		t = get_timer();

    format_tidy_jobs();

#ifdef HAVE_MALLOC_TRIM
    malloc_trim(0);
#endif

    log_debug("%s: took %llu milliseconds", __func__,
        (unsigned long long)(get_timer() - t));
    evtimer_add(&server_ev_tidy, &tv);
}

/* Fork new server. */
int
server_start(struct tmuxproc *client, uint64_t flags, struct event_base *base,
    int lockfd, char *lockfile)
{
	int		 fd;
#ifndef _WIN32
	sigset_t	 set, oldset;
#endif
	struct client	*c = NULL;
	char		*cause = NULL;
	struct timeval	 tv = { .tv_sec = 3600 };
	struct event_facts ef;
	int		 handed;
#ifdef HAVE_SYSTEMD
	char		*activated = NULL;
#endif

#ifndef _WIN32
	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, &oldset);
#endif

	if (~flags & CLIENT_NOFORK) {
		if (proc_fork_and_daemon(&fd) != 0) {
#ifndef _WIN32
			sigprocmask(SIG_SETMASK, &oldset, NULL);
#endif
			return (fd);
		}
	}
	proc_clear_signals(client, 0);
	server_client_flags = flags;
	server_low_register();

	if (event_reinit(base) != 0)
		fatalx("event_reinit failed");
	server_proc = proc_start("server");

	proc_set_signals(server_proc, server_signal);
#ifndef _WIN32
	sigprocmask(SIG_SETMASK, &oldset, NULL);
#else
	/*
	 * Ctrl+C pressed in a pane ends its program, however the world was
	 * started: a starter in a new process group (an SSH session's, a task's)
	 * marks Ctrl+C ignored, and the mark passes to every pane's program
	 * from here (a ping under cmd went on through Ctrl+C, ORD-17).
	 */
	SetConsoleCtrlHandler(NULL, FALSE);
#endif

	if (log_get_level() > 1)
		tty_create_log();
	if (pledge("stdio rpath wpath cpath fattr unix getpw recvfd proc exec "
	    "tty ps", NULL) != 0)
		fatal("pledge failed");

	input_key_build();
	utf8_update_width_cache();
	RB_INIT(&windows);
	RB_INIT(&all_window_panes);
	TAILQ_INIT(&clients);
	RB_INIT(&sessions);
	key_bindings_init();
	TAILQ_INIT(&message_log);
	gettimeofday(&start_time, NULL);

	/* Whether this server is one an older build handed over. */
	handed = (getenv("TMUX_UPGRADE") != NULL);

#ifdef HAVE_SERVER_UPGRADE
	server_upgrade_register();
	if (getenv("TMUX_UPGRADE") != NULL) {
		server_fd = handover_restore_run();
		server_fd = server_own_endpoint(server_fd, flags);
		setblocking(server_fd, 0);
	} else
#endif
#ifdef HAVE_SYSTEMD
	server_fd = systemd_create_socket(&activated, &cause);
	if (server_fd >= 0)
		socket_path = activated;
	else if (server_fd == -2)
		server_fd = server_create_socket(flags, &cause);
#else
	server_fd = server_create_socket(flags, &cause);
#endif
	if (server_fd != -1)
		server_update_socket();
	if (~flags & CLIENT_NOFORK)
		c = server_client_create(fd);
#ifndef _WIN32
	else
		options_set_number(global_options, "exit-empty", 0);
#else
	else if (server_keep_empty)
		options_set_number(global_options, "exit-empty", 0);
#endif

	if (lockfd >= 0) {
		unlink(lockfile);
		free(lockfile);
		close(lockfd);
	}

	if (cause != NULL) {
		if (c != NULL) {
			c->exit_message = cause;
			c->flags |= CLIENT_EXIT;
		} else {
			fprintf(stderr, "%s\n", cause);
			exit(1);
		}
	}

	evtimer_set(&server_ev_tidy, server_tidy_event, NULL);
	evtimer_add(&server_ev_tidy, &tv);

	server_acl_init();

	event_facts_init(&ef, EVENT_SERVER_STARTED);
	ef.status = handed;
	event_raise(&ef);
	server_add_accept(0);
	/* Whoever started this sessions role may connect now. */
	if (server_fd != -1)
		event_raise_text(EVENT_SERVER_LISTENING, NULL);
	if (handed) {
		log_event("upgrade-server takes over", "step", "listening", "at",
		    socket_path, (char *)NULL);
	}
	proc_loop(server_proc, server_loop);

	job_kill_all();
	status_prompt_save_history();

#ifdef _WIN32
	/* Shut down the discovery pipe and accept thread. */
	win32_ipc_cleanup(socket_path);
	/*
	 * The world ends what it runs, but a Windows program handed to Windows
	 * (osdep-windows.c) outlives it; closing the jobs at exit would not.
	 */
	win32_pane_jobs_end_all();
#endif

	event_raise_text(EVENT_SERVER_ENDING,
	    server_exit ? "told to exit" : "its last session closed");
	exit(0);
}

/* Server loop callback. */
static int
server_loop(void)
{
	struct client		*c;
	struct event_facts	 ef;
	u_int			 items;

	current_time = time(NULL);
	event_facts_init(&ef, EVENT_LOOP_PASS);
	ef.when = current_time;
	event_raise(&ef);

	do {
		items = cmdq_next(NULL);
		TAILQ_FOREACH(c, &clients, entry) {
			if (c->flags & (CLIENT_IDENTIFIED|CLIENT_TOOL))
				items += cmdq_next(c);
		}
		event_facts_init(&ef, EVENT_QUEUE_PASS);
		items += event_raise(&ef);
	} while (items != 0);

	server_client_loop();
	event_raise_text(EVENT_LOOP_DONE, NULL);

	if (!options_get_number(global_options, "exit-empty") && !server_exit)
		return (0);

	if (!options_get_number(global_options, "exit-unattached")) {
		if (!RB_EMPTY(&sessions))
			return (0);
	}

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			return (0);
	}

	/*
	 * No attached clients therefore want to exit - flush any waiting
	 * clients but don't actually exit until they've gone.
	 */
	cmd_wait_for_flush();
	if (!TAILQ_EMPTY(&clients))
		return (0);

	if (job_still_running())
		return (0);

	log_debug("server_loop: exiting (exit-empty=%lld exit-unatt=%lld "
	    "sessions=%d server_exit=%d)",
	    (long long)options_get_number(global_options, "exit-empty"),
	    (long long)options_get_number(global_options, "exit-unattached"),
	    !RB_EMPTY(&sessions), server_exit);
	return (1);
}

/* Exit the server by killing all clients and windows. */
static void
server_send_exit(void)
{
	struct client	*c, *c1;
	struct session	*s, *s1;

	session_set_stop();
	cmd_wait_for_flush();

	TAILQ_FOREACH_SAFE(c, &clients, entry, c1) {
		/*
		 * A tool's connection speaks no MSG_EXIT and may be waiting for
		 * this very request's answer (Kill{server}): it is closed now, so
		 * the tool sees its connection end rather than both waiting.
		 */
		if (c->flags & (CLIENT_SUSPENDED|CLIENT_TOOL))
			server_client_lost(c);
		else {
			c->flags |= CLIENT_EXIT;
			c->exit_type = CLIENT_EXIT_SHUTDOWN;
		}
		c->session = NULL;
	}

	RB_FOREACH_SAFE(s, sessions, &sessions, s1)
		session_destroy(s, 1, __func__);
}

/* Update socket execute permissions based on whether sessions are attached. */
void
server_update_socket(void)
{
#ifdef _WIN32
	/* No socket file permissions to manage on Windows. */
#else
	struct session	*s;
	static int	 last = -1;
	int		 n, mode;
	struct stat      sb;

	n = 0;
	RB_FOREACH(s, sessions, &sessions) {
		if (s->attached != 0) {
			n++;
			break;
		}
	}

	if (n != last) {
		last = n;

		if (stat(socket_path, &sb) != 0)
			return;
		mode = sb.st_mode & ACCESSPERMS;
		if (n != 0) {
			if (mode & S_IRUSR)
				mode |= S_IXUSR;
			if (mode & S_IRGRP)
				mode |= S_IXGRP;
			if (mode & S_IROTH)
				mode |= S_IXOTH;
		} else
			mode &= ~(S_IXUSR|S_IXGRP|S_IXOTH);
		chmod(socket_path, mode);
	}
#endif
}

/* Callback for server socket. */
static void
server_accept(int fd, short events, __unused void *data)
{
	struct sockaddr_storage	 sa;
	socklen_t		 slen = sizeof sa;
	int			 newfd, low = 0;
	struct client		*c;

	server_add_accept(0);
	if (!(events & EV_READ))
		return;

	newfd = accept(fd, (struct sockaddr *) &sa, &slen);
	if (newfd == -1) {
		if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED)
			return;
		if (errno == ENFILE || errno == EMFILE) {
			/* Delete and don't try again for 1 second. */
			server_add_accept(1);
			return;
		}
		fatal("accept failed");
	}

#ifdef _WIN32
	/*
	 * On Windows, the client sends an auth line before the imsg
	 * protocol. This can be either:
	 *   "<auth_token>\n" - regular imsg connection
	 *   "TTY:<token>:<auth_token>\n" - tty data channel
	 */
	{
		char tty_token[65] = {0};
		int auth_result;

		auth_result = win32_ipc_verify_auth(newfd, socket_path,
		    tty_token, sizeof tty_token, &low);
		if (auth_result == -1) {
			closesocket((SOCKET)newfd);
			return;
		}
		if (auth_result == 1) {
			/*
			 * TTY channel. Try to find a client already
			 * waiting for this token; otherwise queue it. One
			 * from below the server's integrity level is only
			 * for a client from there too.
			 */
			struct client *tc;
			TAILQ_FOREACH(tc, &clients, entry) {
				if (tc->tty_token != NULL &&
				    strcmp(tc->tty_token, tty_token) == 0) {
					if (low &&
					    (~tc->flags & CLIENT_LOWTRUST)) {
						closesocket((SOCKET)newfd);
						server_add_accept(0);
						return;
					}
					tc->fd = newfd;
					log_debug("matched tty fd %d for "
					    "client %p", newfd, tc);
					free(tc->tty_token);
					tc->tty_token = NULL;
					if ((tc->flags & CLIENT_IDENTIFIED) &&
					    !(tc->flags & CLIENT_TERMINAL)) {
						u_int sx = tc->tty.sx;
						u_int sy = tc->tty.sy;
						if (tc->flags & CLIENT_CONTROL)
							control_set_fd(tc);
						else if (tty_init(&tc->tty, tc) == 0) {
							if (sx == 0)
								sx = 80;
							if (sy == 0)
								sy = 24;
							tty_set_size(&tc->tty,
							    sx, sy, 0, 0);
							tc->flags |= CLIENT_TERMINAL;
							recalculate_sizes();
							server_redraw_client(tc);
						}
						if (event_initialized(
						    &tc->tty_wait_timer))
							evtimer_del(
							    &tc->tty_wait_timer);
						if (tc->tty_wait_item != NULL) {
							cmdq_continue(
							    tc->tty_wait_item);
							tc->tty_wait_item = NULL;
						}
					}
					server_add_accept(0);
					return;
				}
			}
			server_add_pending_tty(tty_token, newfd, low);
			return;
		}
	}
#endif

	if (server_exit) {
#ifdef _WIN32
		closesocket((SOCKET)newfd);
#else
		close(newfd);
#endif
		return;
	}
	c = server_client_create(newfd);
	if (low) {
		c->flags |= CLIENT_LOWTRUST;
		log_debug("client %p is below the server's integrity level", c);
	}
	if (!server_acl_join(c)) {
		c->exit_message = xstrdup("access not allowed");
		c->flags |= CLIENT_EXIT;
	}
}

/*
 * Add accept event. If timeout is nonzero, add as a timeout instead of a read
 * event - used to backoff when running out of file descriptors.
 */
void
server_add_accept(int timeout)
{
	struct timeval tv = { timeout, 0 };

	if (server_fd == -1)
		return;

	if (event_initialized(&server_ev_accept))
		event_del(&server_ev_accept);

	if (timeout == 0) {
		event_set(&server_ev_accept, server_fd, EV_READ, server_accept,
		    NULL);
		event_add(&server_ev_accept, NULL);
	} else {
		event_set(&server_ev_accept, server_fd, EV_TIMEOUT,
		    server_accept, NULL);
		event_add(&server_ev_accept, &tv);
	}
}

#ifdef _WIN32
/*
 * What a pane runs has changed (osdep-windows.c's naming thread, told by the
 * pane's job): redraw the status lines that may show it; window names are
 * checked again on the way out of this loop.
 */
static void
server_pane_names_changed(void)
{
	struct session	*s;

	RB_FOREACH(s, sessions, &sessions)
		server_status_session(s);
}
#endif

/* Signal handler. */
static void
server_signal(int sig)
{
	int	fd;

	log_debug("%s: %s", __func__, strsignal(sig));
	switch (sig) {
	case SIGINT:
	case SIGTERM:
		server_exit = 1;
		server_send_exit();
		break;
	case SIGCHLD:
		server_child_signal();
		break;
#ifndef _WIN32
	case SIGUSR1:
		event_del(&server_ev_accept);
		fd = server_create_socket(server_client_flags, NULL);
		if (fd != -1) {
			close(server_fd);
			server_fd = fd;
			server_update_socket();
		}
		server_add_accept(0);
		break;
	case SIGUSR2:
		proc_toggle_log(server_proc);
		break;
#else
	case SIGUSR1:
		/* What a pane runs changed (its job told the naming thread). */
		server_pane_names_changed();
		break;
#endif
	case SIGWINCH:
		/* On Windows, SIGWINCH from resize polling. */
		break;
	}
}

/* Handle SIGCHLD. */
static void
server_child_signal(void)
{
	int	 status;
	pid_t	 pid;

	for (;;) {
		switch (pid = waitpid(WAIT_ANY, &status, WNOHANG|WUNTRACED)) {
		case -1:
			if (errno == ECHILD)
				return;
#ifndef _WIN32
			fatal("waitpid failed");
#else
			return;
#endif
		case 0:
			return;
		}
		if (WIFSTOPPED(status))
			server_child_stopped(pid, status);
		else if (WIFEXITED(status) || WIFSIGNALED(status))
			server_child_exited(pid, status);
	}
}

/* Handle exited children. */
static void
server_child_exited(pid_t pid, int status)
{
	struct event_facts	 ef;
	struct window		*w, *w1;
	struct window_pane	*wp;
	char			*message, *tmp, *pane;

	/* A successor that died before it was up: its asker carries on. */
	event_facts_init(&ef, EVENT_CHILD_EXITING);
	ef.pid = pid;
	ef.status = status;
	if (event_raise(&ef)) {
		job_check_died(pid, status);
		return;
	}

	RB_FOREACH_SAFE(w, windows, &windows, w1) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->pid == pid) {
				/* Its instance keeps its screen; the move hears. */
				event_facts_init(&ef, EVENT_PANE_EXITED);
				ef.pane = wp->id;
				ef.pid = wp->pid;
				ef.status = status;
				event_raise(&ef);
				wp->status = status;
				wp->flags |= PANE_STATUSREADY;
				message = NULL;
				/* Whether an exit 75 relaunches is what it drew. */
				if (window_pane_asks_relaunch(wp) &&
				    wp->event != NULL)
					input_parse_pane(wp);
				/* A pane asked to close is expected to end. */
				if (wp->flags & PANE_CLOSING)
					;
				/* Nor is one relaunched onto a new release. */
				else if (window_pane_asks_relaunch(wp) &&
				    (wp->flags & PANE_DREW))
					;
				else if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
					xasprintf(&message, "pane %%%u (%s in %s) exited with status %d",
					    wp->id, wp->argc > 1 ? wp->argv[0] : wp->shell,
					    wp->cwd, WEXITSTATUS(status));
				else if (WIFSIGNALED(status))
					xasprintf(&message, "pane %%%u (%s in %s) ended by signal %d",
					    wp->id, wp->argc > 1 ? wp->argv[0] : wp->shell,
					    wp->cwd, WTERMSIG(status));
				if (message != NULL) {
					xasprintf(&pane, "%%%u", wp->id);
					if (WIFEXITED(status))
						xasprintf(&tmp, "%d", WEXITSTATUS(status));
					else
						xasprintf(&tmp, "%d", WTERMSIG(status));
					log_message(WIFEXITED(status) ? "pane exited" :
					    "pane ended by signal", "pane", pane, "program",
					    wp->argc > 1 ? wp->argv[0] : wp->shell, "dir", wp->cwd,
					    WIFEXITED(status) ? "status" : "signal", tmp,
					    (char *)NULL);
					free(tmp);
					free(pane);
					server_add_message("%s", message);
					free(message);
				}

				log_debug("%%%u exited", wp->id);
				wp->flags |= PANE_EXITED;

				if (window_pane_destroy_ready(wp))
					server_destroy_pane(wp, 1);
				break;
			}
		}
	}
#ifdef _WIN32
	/* Its program has ended: so has everything left in its job. */
	win32_pane_job_end(pid);
#endif
	event_facts_init(&ef, EVENT_CHILD_EXITED);
	ef.pid = pid;
	ef.status = status;
	event_raise(&ef);
	job_check_died(pid, status);
}

/* Handle stopped children. */
static void
server_child_stopped(pid_t pid, int status)
{
	struct window		*w;
	struct window_pane	*wp;

	if (WSTOPSIG(status) == SIGTTIN || WSTOPSIG(status) == SIGTTOU)
		return;

	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->pid == pid) {
				if (killpg(pid, SIGCONT) != 0)
					kill(pid, SIGCONT);
			}
		}
	}
	job_check_died(pid, status);
}

/* Add to message log. */
void
server_add_message(const char *fmt, ...)
{
	struct message_entry	*msg, *msg1;
	char			*s;
	va_list			 ap;
	u_int			 limit;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);

	log_debug("message: %s", s);

	msg = xcalloc(1, sizeof *msg);
	gettimeofday(&msg->msg_time, NULL);
	msg->msg_num = message_next++;
	msg->msg = s;
	TAILQ_INSERT_TAIL(&message_log, msg, entry);

	limit = options_get_number(global_options, "message-limit");
	TAILQ_FOREACH_SAFE(msg, &message_log, entry, msg1) {
		if (msg->msg_num + limit >= message_next)
			break;
		free(msg->msg);
		TAILQ_REMOVE(&message_log, msg, entry);
		free(msg);
	}
}
