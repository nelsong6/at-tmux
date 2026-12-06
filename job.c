/* $OpenBSD$ */

/*
 * Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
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
#include <sys/wait.h>
#endif

#include <fcntl.h>
#ifndef _WIN32
#include <signal.h>
#endif
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

/*
 * Job scheduling. Run queued commands in the background and record their
 * output.
 */

static void	job_read_callback(struct bufferevent *, void *);
static void	job_write_callback(struct bufferevent *, void *);
static void	job_error_callback(struct bufferevent *, short, void *);
static void	job_resident_written(struct evbuffer *,
		    const struct evbuffer_cb_info *, void *);
static void	job_resident_flush(int, short, void *);

/* A single job. */
struct job {
	enum {
		JOB_RUNNING,
		JOB_DEAD,
		JOB_CLOSED
	} state;

	int			 flags;
	u_int			 queue_id;	/* JOB_HOLDSQUEUE's, or 0 */

	char			*cmd;
	pid_t			 pid;
	u_int			 over_pane;	/* a popup's pane id + 1, or 0 */
	char			 tty[TTY_NAME_MAX];
	int			 status;

	int			 fd;
	struct bufferevent	*event;
#ifdef _WIN32
	struct win32_pty	*pty;
#endif
	struct resident_menu	*menu;	/* a menu in a resident (resident.c) */
	struct event		 flush;	/* its input, sent at the end of a turn */

	job_update_cb		 updatecb;
	job_complete_cb		 completecb;
	job_free_cb		 freecb;
	void			*data;

	LIST_ENTRY(job)		 entry;
};

/* All jobs list. */
static LIST_HEAD(joblist, job) all_jobs = LIST_HEAD_INITIALIZER(all_jobs);

/*
 * A JOB_HOLDSQUEUE job is one the global queue waits for: a run-shell, if-shell
 * or display-popup from a hook or a config file. Its program, and every tmux it
 * runs, has ORDOS_QUEUE_JOB set to this server's pid and the job's number, so a
 * command from one of those clients can be told it must never wait for the
 * global queue (job_holds_queue), which can't move until the job ends.
 */
static u_int	job_last_queue_id;

/* Close a job's fd. On Windows it is a socket, and the CRT's close aborts. */
static void
job_close_fd(int fd)
{
#ifdef _WIN32
	closesocket((SOCKET)fd);
#else
	close(fd);
#endif
}

/* A program's words with no session, no shell and no environment of its own (jobs.h). */
struct job *
job_start(int argc, char **argv, const char *cwd, job_update_cb updatecb,
    job_complete_cb completecb, job_free_cb freecb, void *data, int flags,
    int sx, int sy)
{
	return (job_run(NULL, argc, argv, NULL, NULL, cwd, updatecb, completecb,
	    freecb, data, flags, sx, sy, -1, -1));
}

/*
 * Start a job running. A JOB_PTY job's standard input and output are the pty
 * unless infd or outfd is given (-1 for none).
 */
struct job *
job_run(const char *cmd, int argc, char **argv, struct environ *e,
    struct session *s, const char *cwd, job_update_cb updatecb,
    job_complete_cb completecb, job_free_cb freecb, void *data, int flags,
    int sx, int sy, int infd, int outfd)
{
	struct job	 *job;
	struct environ	 *env;
	pid_t		  pid;
	u_int		  queue_id = 0;
	int		  world_argc = 0;
	char		**world_argv = NULL;
#ifdef _WIN32
	int		  out[2];
	const char	 *shell;
	char		 *cmdline, *argv0, *envblock;
	struct options	 *oo;
	struct win32_pty *pty = NULL;
#else
	int		  nullfd, out[2], master, do_close = 1;
	const char	 *home, *shell;
	sigset_t	  set, oldset;
	struct winsize	  ws;
	char		**argvp, tty[TTY_NAME_MAX], *argv0;
	struct options	 *oo;
#endif

	/*
	 * Do not set TERM during .tmux.conf (second argument here), it is nice
	 * to be able to use if-shell to decide on default-terminal based on
	 * outside TERM.
	 */
	env = environ_for_session(s, !cfg_finished);
	if (e != NULL)
		environ_copy(e, env);
	if (flags & JOB_HOLDSQUEUE) {
		if (++job_last_queue_id == 0)
			job_last_queue_id++;
		queue_id = job_last_queue_id;
		environ_set(env, "ORDOS_QUEUE_JOB", 0, "%ld-%u", (long)getpid(),
		    queue_id);
	} else
		environ_unset(env, "ORDOS_QUEUE_JOB");

	if (~flags & JOB_DEFAULTSHELL)
		shell = _PATH_BSHELL;
	else {
		if (s != NULL)
			oo = s->options;
		else
			oo = global_s_options;
		shell = options_get_string(oo, "default-shell");
		if (!checkshell(shell))
			shell = _PATH_BSHELL;
	}
	/*
	 * A popup's command for the world's own shell: its file, the role, -c
	 * and the command as one word, started as a program's words.
	 */
	if (cmd != NULL && shell_is_world(shell) &&
	    world_shell_words(cmd, &world_argc, &world_argv) == 0) {
		argc = world_argc;
		argv = world_argv;
		cmd = NULL;
	}
	argv0 = shell_argv0(shell, 0);

	if (cmd == NULL) {
		cmd_log_argv(argc, argv, "%s:", __func__);
		log_debug("%s: cwd=%s, shell=%s", __func__,
		    cwd == NULL ? "" : cwd, shell);
	} else {
		log_debug("%s: cmd=%s, cwd=%s, shell=%s", __func__, cmd,
		    cwd == NULL ? "" : cwd, shell);
	}

#ifdef _WIN32
	/* Windows: use ConPTY for PTY jobs, pipes + CreateProcess otherwise. */
	if (flags & JOB_PTY) {
		if (cmd != NULL)
			xasprintf(&cmdline, "\"%s\" %s %s", shell,
			    win32_shell_command_flag(shell), cmd);
		else
			cmdline = win32_argv_to_cmdline(argc, argv);
		envblock = environ_to_win32_block(env);
		pty = win32_pty_spawn(cmdline, cwd, envblock, sx, sy, &pid,
		    infd, outfd);
		free(envblock);
		free(cmdline);
		if (pty == NULL)
			goto fail;
	} else {
		if (socketpair(AF_UNIX, SOCK_STREAM, PF_UNSPEC, out) != 0)
			goto fail;
		if (cmd != NULL)
			xasprintf(&cmdline, "\"%s\" %s %s", shell,
			    win32_shell_command_flag(shell), cmd);
		else
			cmdline = win32_argv_to_cmdline(argc, argv);
		envblock = environ_to_win32_block(env);
		pid = win32_process_spawn(cmdline, cwd, envblock, out[1]);
		free(envblock);
		free(cmdline);
		if (pid == -1) {
			closesocket((SOCKET)out[0]);
			closesocket((SOCKET)out[1]);
			goto fail;
		}
	}

	environ_free(env);
	free(argv0);

	job = xcalloc(1, sizeof *job);
	job->state = JOB_RUNNING;
	job->flags = flags;
	job->queue_id = queue_id;

	if (cmd != NULL)
		job->cmd = xstrdup(cmd);
	else
		job->cmd = cmd_stringify_argv(argc, argv);
	cmd_free_argv(world_argc, world_argv);
	job->pid = pid;
	job->status = 0;

	LIST_INSERT_HEAD(&all_jobs, job, entry);

	job->updatecb = updatecb;
	job->completecb = completecb;
	job->freecb = freecb;
	job->data = data;

	/* out[1] now belongs to the process's stdio bridge. */
	if (flags & JOB_PTY) {
		job->pty = pty;
		job->fd = win32_pty_get_fd(pty);
		win32_process_watch(win32_pty_get_process(pty), pid);
	} else
		job->fd = out[0];
	setblocking(job->fd, 0);
#else
	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, &oldset);

	if (flags & JOB_PTY) {
		memset(&ws, 0, sizeof ws);
		ws.ws_col = sx;
		ws.ws_row = sy;
		pid = fdforkpty(ptm_fd, &master, tty, NULL, &ws);
	} else {
		if (socketpair(AF_UNIX, SOCK_STREAM, PF_UNSPEC, out) != 0)
			goto fail;
		pid = fork();
	}

	switch (pid) {
	case -1:
		if (~flags & JOB_PTY) {
			close(out[0]);
			close(out[1]);
		}
		goto fail;
	case 0:
		proc_clear_signals(server_proc, 1);
		sigprocmask(SIG_SETMASK, &oldset, NULL);

		if (cwd != NULL) {
			if (chdir(cwd) == 0)
				environ_set(env, "PWD", 0, "%s", cwd);
			else if ((home = find_home()) != NULL && chdir(home) == 0)
				environ_set(env, "PWD", 0, "%s", home);
			else if (chdir("/") == 0)
				environ_set(env, "PWD", 0, "/");
			else
				fatal("chdir failed");
		}

		environ_push(env);
		environ_free(env);

		if (~flags & JOB_PTY) {
			if (dup2(out[1], STDIN_FILENO) == -1)
				fatal("dup2 failed");
			do_close = do_close && out[1] != STDIN_FILENO;
			if (dup2(out[1], STDOUT_FILENO) == -1)
				fatal("dup2 failed");
			do_close = do_close && out[1] != STDOUT_FILENO;
			if (flags & JOB_SHOWSTDERR) {
				if (dup2(out[1], STDERR_FILENO) == -1)
					fatal("dup2 failed");
				do_close = do_close && out[1] != STDERR_FILENO;
			} else {
				nullfd = open(_PATH_DEVNULL, O_RDWR);
				if (nullfd == -1)
					fatal("open failed");
				if (dup2(nullfd, STDERR_FILENO) == -1)
					fatal("dup2 failed");
				if (nullfd != STDERR_FILENO)
					close(nullfd);
			}
			if (do_close)
				close(out[1]);
			close(out[0]);
		} else {
			if (infd != -1 && dup2(infd, STDIN_FILENO) == -1)
				fatal("dup2 failed");
			if (outfd != -1 && dup2(outfd, STDOUT_FILENO) == -1)
				fatal("dup2 failed");
		}
		closefrom(STDERR_FILENO + 1);

		if (cmd != NULL) {
			if (flags & JOB_DEFAULTSHELL)
				setenv("SHELL", shell, 1);
			execl(shell, argv0, "-c", cmd, (char *)NULL);
			fatal("execl failed");
		} else {
			argvp = cmd_copy_argv(argc, argv);
			execvp(argvp[0], argvp);
			fatal("execvp failed");
		}
	}

	sigprocmask(SIG_SETMASK, &oldset, NULL);
	environ_free(env);
	free(argv0);

	job = xcalloc(1, sizeof *job);
	job->state = JOB_RUNNING;
	job->flags = flags;
	job->queue_id = queue_id;

	if (cmd != NULL)
		job->cmd = xstrdup(cmd);
	else
		job->cmd = cmd_stringify_argv(argc, argv);
	cmd_free_argv(world_argc, world_argv);
	job->pid = pid;
	if (flags & JOB_PTY)
		strlcpy(job->tty, tty, sizeof job->tty);
	job->status = 0;

	LIST_INSERT_HEAD(&all_jobs, job, entry);

	job->updatecb = updatecb;
	job->completecb = completecb;
	job->freecb = freecb;
	job->data = data;

	if (~flags & JOB_PTY) {
		close(out[1]);
		job->fd = out[0];
	} else
		job->fd = master;
	setblocking(job->fd, 0);
#endif /* _WIN32 */

	job->event = bufferevent_new(job->fd, job_read_callback,
	    job_write_callback, job_error_callback, job);
	if (job->event == NULL)
		fatalx("out of memory");
	bufferevent_enable(job->event, EV_READ|EV_WRITE);

	log_debug("run job %p: %s, pid %ld", job, job->cmd, (long)job->pid);
	return (job);

fail:
#ifndef _WIN32
	sigprocmask(SIG_SETMASK, &oldset, NULL);
#endif
	environ_free(env);
	free(argv0);
	cmd_free_argv(world_argc, world_argv);
	return (NULL);
}

/*
 * Start a menu in program's resident (resident.c) as a popup's job: the popup
 * writes to its event and reads what the menu draws from it as it would a
 * program's, but no program starts. cwd is the folder it runs for, in the
 * menu's standard input, and what it writes to its standard output is added
 * to out.
 */
struct job *
job_run_resident(const char *program, int argc, char **argv, const char *cwd,
    job_update_cb updatecb, job_complete_cb completecb, void *data, u_int sx,
    u_int sy, const void *in, size_t inlen, struct evbuffer *out)
{
	const struct popup_provider	*provider;
	struct job	*job;

	job = xcalloc(1, sizeof *job);
	job->state = JOB_RUNNING;
	job->flags = JOB_NOWAIT;
	job->cmd = cmd_stringify_argv(argc, argv);
	job->pid = -1;
	job->fd = -1;
	job->updatecb = updatecb;
	job->completecb = completecb;
	job->data = data;

	/*
	 * An event with no descriptor, reading and writing nothing itself: what
	 * the popup writes to it is sent to the menu once the popup is done with
	 * this turn of the loop, so a key written in pieces (Meta's Escape, then
	 * the key) goes as one, and what the menu draws is put in its input.
	 */
	job->event = bufferevent_new(-1, NULL, NULL, NULL, job);
	if (job->event == NULL)
		fatalx("out of memory");
	bufferevent_disable(job->event, EV_READ|EV_WRITE);
	/*
	 * A socket's event holds the end of its input and the start of its
	 * output for the socket, adding and draining nothing there itself; with
	 * no socket, this job adds and drains there instead.
	 */
	evbuffer_unfreeze(job->event->input, 0);
	evbuffer_unfreeze(job->event->output, 1);
	evtimer_set(&job->flush, job_resident_flush, job);
	evbuffer_add_cb(job->event->output, job_resident_written, job);

	provider = popup_provider();
	job->menu = (provider == NULL) ? NULL : provider->start(program, argc,
	    argv, cwd, sx, sy, in, inlen, out, (struct popup_program *)job);
	if (job->menu == NULL) {
		bufferevent_free(job->event);
		free(job->cmd);
		free(job);
		return (NULL);
	}
	LIST_INSERT_HEAD(&all_jobs, job, entry);
	log_debug("run job %p: %s, menu in %s", job, job->cmd, program);
	return (job);
}

/* A resident's popup wrote to the menu: send it at the end of this turn. */
static void
job_resident_written(struct evbuffer *evb, const struct evbuffer_cb_info *info,
    void *data)
{
	struct job	*job = data;
	struct timeval	 tv = { 0, 0 };

	if (info->n_added != 0 && EVBUFFER_LENGTH(evb) != 0 &&
	    !evtimer_pending(&job->flush, NULL))
		evtimer_add(&job->flush, &tv);
}

static void
job_resident_flush(__unused int fd, __unused short events, void *data)
{
	struct job	*job = data;
	struct evbuffer	*evb = job->event->output;

	if (job->menu != NULL)
		popup_provider()->input(job->menu, EVBUFFER_DATA(evb),
		    EVBUFFER_LENGTH(evb));
	evbuffer_drain(evb, EVBUFFER_LENGTH(evb));
}

/* What a resident's menu drew, for its popup (popup.h). */
void
popup_program_output(struct popup_program *pp, const void *data, size_t len)
{
	struct job	*job = (struct job *)pp;

	evbuffer_add(job->event->input, data, len);
	if (job->updatecb != NULL)
		job->updatecb(job);
}

/*
 * A resident's menu has ended with status: the job completes and is freed
 * (popup.h).
 */
void
popup_program_exited(struct popup_program *pp, int status)
{
	struct job	*job = (struct job *)pp;

	log_debug("job died %p: %s", job, job->cmd);
	job->status = status;
	if (job->completecb != NULL)
		job->completecb(job);
	job_free(job);
}

/* Is this job a menu in a resident, which can't become a pane? */
int
job_is_resident(struct job *job)
{
	return (job->menu != NULL);
}

/* Take job's file descriptor and free the job. */
int
job_transfer(struct job *job, pid_t *pid, char *tty, size_t ttylen)
{
	int	fd = job->fd;

	log_debug("transfer job %p: %s", job, job->cmd);

	if (pid != NULL)
		*pid = job->pid;
	if (tty != NULL)
		strlcpy(tty, job->tty, ttylen);

	LIST_REMOVE(job, entry);
	free(job->cmd);

	if (job->freecb != NULL && job->data != NULL)
		job->freecb(job->data);

	if (job->event != NULL)
		bufferevent_free(job->event);

	free(job);
	return (fd);
}

/* Kill and free an individual job. */
void
job_free(struct job *job)
{
	log_debug("free job %p: %s", job, job->cmd);

	LIST_REMOVE(job, entry);
	free(job->cmd);

	if (job->freecb != NULL && job->data != NULL)
		job->freecb(job->data);

	if (job->menu != NULL)
		popup_provider()->stop(job->menu);
	if (event_initialized(&job->flush))
		evtimer_del(&job->flush);
	if (job->pid != -1)
		kill(job->pid, SIGTERM);
	if (job->event != NULL)
		bufferevent_free(job->event);
#ifdef _WIN32
	if (job->pty != NULL)
		win32_pty_close(job->pty);
	else
#endif
	if (job->fd != -1)
		job_close_fd(job->fd);

	free(job);
}

/* Resize job. */
void
job_resize(struct job *job, u_int sx, u_int sy)
{
#ifndef _WIN32
	struct winsize	 ws;
#endif

	if (job->menu != NULL) {
		popup_provider()->resize(job->menu, sx, sy);
		return;
	}
	if (job->fd == -1 || (~job->flags & JOB_PTY))
		return;

	log_debug("resize job %p: %ux%u", job, sx, sy);

#ifdef _WIN32
	win32_pty_resize(job->pty, sx, sy);
#else
	memset(&ws, 0, sizeof ws);
	ws.ws_col = sx;
	ws.ws_row = sy;
	if (ioctl(job->fd, TIOCSWINSZ, &ws) == -1)
		fatal("ioctl failed");
#endif
}

/* Job buffer read callback. */
static void
job_read_callback(__unused struct bufferevent *bufev, void *data)
{
	struct job	*job = data;

	if (job->updatecb != NULL)
		job->updatecb(job);
}

/*
 * Job buffer write callback. Fired when the buffer falls below watermark
 * (default is empty). If all the data has been written, disable the write
 * event.
 */
static void
job_write_callback(__unused struct bufferevent *bufev, void *data)
{
	struct job	*job = data;
	size_t		 len = EVBUFFER_LENGTH(EVBUFFER_OUTPUT(job->event));

	log_debug("job write %p: %s, pid %ld, output left %zu", job, job->cmd,
	    (long) job->pid, len);

	if (len == 0 && (~job->flags & JOB_KEEPWRITE)) {
		shutdown(job->fd, SHUT_WR);
		bufferevent_disable(job->event, EV_WRITE);
	}
}

/* Job buffer error callback. */
static void
job_error_callback(__unused struct bufferevent *bufev, __unused short events,
    void *data)
{
	struct job	*job = data;

	log_debug("job error %p: %s, pid %ld", job, job->cmd, (long) job->pid);

	if (job->state == JOB_DEAD) {
		if (job->completecb != NULL)
			job->completecb(job);
		job_free(job);
	} else {
		bufferevent_disable(job->event, EV_READ);
		job->state = JOB_CLOSED;
	}
}

/* Job died (waitpid() returned its pid). */
void
job_check_died(pid_t pid, int status)
{
	struct job	*job;

	LIST_FOREACH(job, &all_jobs, entry) {
		if (pid == job->pid)
			break;
	}
	if (job == NULL)
		return;
	if (WIFSTOPPED(status)) {
		if (WSTOPSIG(status) == SIGTTIN || WSTOPSIG(status) == SIGTTOU)
			return;
		killpg(job->pid, SIGCONT);
		return;
	}
	log_debug("job died %p: %s, pid %ld", job, job->cmd, (long) job->pid);

	job->status = status;
#ifdef _WIN32
	win32_pty_hangup(job->pty);
#endif

	if (job->state == JOB_CLOSED) {
		if (job->completecb != NULL)
			job->completecb(job);
		job_free(job);
	} else {
		job->pid = -1;
		job->state = JOB_DEAD;
	}
}

/* The pane a job is shown over (a popup's), its id + 1; 0 for none. */
void
job_set_pane(struct job *job, u_int id_plus_one)
{
	job->over_pane = id_plus_one;
	if (job->menu != NULL)
		popup_provider()->set_pane(job->menu, id_plus_one);
}

/*
 * Whether any of pids is a job the server is running: 0 if not, else 1, with
 * *over set to the pane it is shown over + 1 (0 for none).
 */
int
job_has_pid(const u_int *pids, size_t n, u_int *over)
{
	struct job	*job;
	size_t		 i;

	LIST_FOREACH(job, &all_jobs, entry) {
		if (job->pid <= 0 || job->state != JOB_RUNNING)
			continue;
		for (i = 0; i < n; i++) {
			if ((pid_t)pids[i] == job->pid) {
				*over = job->over_pane;
				/*
				 * A resident's process: a program it starts for a
				 * pick answers with the pane the menu was over.
				 */
				if (*over == 0 && popup_provider() != NULL) {
					*over = popup_provider()->over(
					    (struct popup_program *)job);
				}
				return (1);
			}
		}
	}
	return (0);
}

/* A job's process. */
pid_t
job_get_pid(struct job *job)
{
	return (job->pid);
}

/* Get job status. */
int
job_get_status(struct job *job)
{
	return (job->status);
}

/* Get job data. */
void *
job_get_data(struct job *job)
{
	return (job->data);
}

/* Get job event. */
struct bufferevent *
job_get_event(struct job *job)
{
	return (job->event);
}

/* Kill all jobs. */
void
job_kill_all(void)
{
	struct job	*job;

	LIST_FOREACH(job, &all_jobs, entry) {
		if (job->pid != -1)
			kill(job->pid, SIGTERM);
	}
}

/* Are any jobs still running? */
int
job_still_running(void)
{
	struct job	*job;

	LIST_FOREACH(job, &all_jobs, entry) {
		if ((~job->flags & JOB_NOWAIT) && job->state == JOB_RUNNING)
			return (1);
	}
	return (0);
}

/*
 * Whether a client is a program the global queue is waiting for, or a tmux one
 * runs: its ORDOS_QUEUE_JOB names a job of this server's that is still there.
 */
int
job_holds_queue(struct client *c)
{
	struct environ_entry	*envent;
	struct job		*job;
	long			 pid;
	u_int			 id;

	if (c == NULL || c->environ == NULL)
		return (0);
	envent = environ_find(c->environ, "ORDOS_QUEUE_JOB");
	if (envent == NULL || envent->value == NULL)
		return (0);
	if (sscanf(envent->value, "%ld-%u", &pid, &id) != 2 ||
	    pid != (long)getpid() || id == 0)
		return (0);
	LIST_FOREACH(job, &all_jobs, entry) {
		if (job->queue_id == id)
			return (1);
	}
	return (0);
}

/* Print job summary. */
void
job_print_summary(struct cmdq_item *item, int blank)
{
	struct job	*job;
	u_int		 n = 0;

	LIST_FOREACH(job, &all_jobs, entry) {
		if (blank) {
			cmdq_print(item, "%s", "");
			blank = 0;
		}
		cmdq_print(item, "Job %u: %s [fd=%d, pid=%ld, status=%d]",
		    n, job->cmd, job->fd, (long)job->pid, job->status);
		n++;
	}
}
