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
#include <sys/wait.h>
#include <sys/uio.h>
#endif

#ifndef _WIN32
#include <signal.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

static void	server_destroy_session_group(struct session *);

void
server_redraw_client(struct client *c)
{
	c->flags |= CLIENT_ALLREDRAWFLAGS;
}

void
server_status_client(struct client *c)
{
	c->flags |= CLIENT_REDRAWSTATUS;
}

void
server_redraw_session(struct session *s)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == s)
			server_redraw_client(c);
	}
}

void
server_redraw_session_group(struct session *s)
{
	struct session_group	*sg;

	if ((sg = session_group_contains(s)) == NULL)
		server_redraw_session(s);
	else {
		TAILQ_FOREACH(s, &sg->sessions, gentry)
			server_redraw_session(s);
	}
}

void
server_status_session(struct session *s)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == s)
			server_status_client(c);
	}
}

void
server_status_session_group(struct session *s)
{
	struct session_group	*sg;

	if ((sg = session_group_contains(s)) == NULL)
		server_status_session(s);
	else {
		TAILQ_FOREACH(s, &sg->sessions, gentry)
			server_status_session(s);
	}
}

void
server_redraw_window(struct window *w)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL && c->session->curw->window == w)
			server_redraw_client(c);
	}
}

void
server_redraw_window_borders(struct window *w)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL && c->session->curw->window == w)
			c->flags |= CLIENT_REDRAWBORDERS;
	}
}

void
server_status_window(struct window *w)
{
	struct session	*s;

	/*
	 * This is slightly different. We want to redraw the status line of any
	 * clients containing this window rather than anywhere it is the
	 * current window.
	 */

	RB_FOREACH(s, sessions, &sessions) {
		if (session_has(s, w))
			server_status_session(s);
	}
}

void
server_lock(void)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			server_lock_client(c);
	}
}

void
server_lock_session(struct session *s)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == s)
			server_lock_client(c);
	}
}

void
server_lock_client(struct client *c)
{
	const char	*cmd;

	if (c->flags & CLIENT_CONTROL)
		return;

	if (c->flags & CLIENT_SUSPENDED)
		return;

	cmd = options_get_string(c->session->options, "lock-command");
	if (*cmd == '\0' || strlen(cmd) + 1 > MAX_IMSGSIZE - IMSG_HEADER_SIZE)
		return;

	tty_stop_tty(&c->tty);
	tty_raw(&c->tty, tty_term_string(c->tty.term, TTYC_SMCUP));
	tty_raw(&c->tty, tty_term_string(c->tty.term, TTYC_CLEAR));
	tty_raw(&c->tty, tty_term_string(c->tty.term, TTYC_E3));

	c->flags |= CLIENT_SUSPENDED;
	proc_send(c->peer, MSG_LOCK, -1, cmd, strlen(cmd) + 1);
}

void
server_kill_pane(struct window_pane *wp)
{
	struct window	*w = wp->window;

	if (window_count_panes(w) == 1) {
		server_kill_window(w, 1);
		recalculate_sizes();
	} else {
		server_unzoom_window(w);
		server_client_remove_pane(wp);
		layout_close_pane(wp);
		window_remove_pane(w, wp);
		server_redraw_window(w);
	}
}

void
server_kill_window(struct window *w, int renumber)
{
	struct session	*s, *s1;
	struct winlink	*wl;

	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (!session_has(s, w))
			continue;

		server_unzoom_window(w);
		while ((wl = winlink_find_by_window(&s->windows, w)) != NULL) {
			if (session_detach(s, wl)) {
				server_destroy_session_group(s);
				break;
			}
			server_redraw_session_group(s);
		}

		if (renumber)
			server_renumber_session(s);
	}
	recalculate_sizes();
}

/*
 * Ask a pane's programs to close; the pane goes when they have exited, whatever
 * remain-on-exit says. On Windows its console sends them the close event and
 * Windows ends any still running a few seconds later. Elsewhere kill-pane
 * already asks: closing the pty sends SIGHUP.
 */
void
server_close_pane(struct window_pane *wp)
{
	if (wp->flags & PANE_CLOSING)
		return;
#ifdef _WIN32
	if (wp->fd != -1 && (~wp->flags & PANE_EXITED) &&
	    win32_pty_close_request((struct win32_pty *)wp->win32_pty) == 0) {
		wp->flags |= PANE_CLOSING;
		return;
	}
#endif
	server_kill_pane(wp);
}

/* Close every pane of a window. */
void
server_close_window(struct window *w)
{
	struct window_pane	*wp, *wp1;

	window_add_ref(w, __func__);
	TAILQ_FOREACH_SAFE(wp, &w->panes, entry, wp1)
		server_close_pane(wp);
	window_remove_ref(w, __func__);
}

/*
 * Close a session's windows; it ends with its last one, with no keep-alive
 * window. A window linked to another session is only unlinked, and in a
 * session group, where every window stays in the rest of the group, the
 * session ends as kill-session ends it.
 */
void
server_close_session(struct session *s)
{
	struct session_group	*sg;
	struct winlink		*wl, *wl1;

	sg = session_group_contains(s);
	if (sg != NULL && session_group_count(sg) > 1) {
		server_destroy_session(s);
		session_destroy(s, 1, __func__);
		return;
	}

	session_add_ref(s, __func__);
	s->flags |= SESSION_CLOSING;
	RB_FOREACH_SAFE(wl, winlinks, &s->windows, wl1) {
		if (session_is_linked(s, wl->window))
			server_unlink_window(s, wl);
		else
			server_close_window(wl->window);
	}
	session_remove_ref(s, __func__);
}

void
server_renumber_session(struct session *s)
{
	struct session_group	*sg;

	if (options_get_number(s->options, "renumber-windows")) {
		if ((sg = session_group_contains(s)) != NULL) {
			TAILQ_FOREACH(s, &sg->sessions, gentry)
			    session_renumber_windows(s);
		} else
			session_renumber_windows(s);
	}
}

void
server_renumber_all(void)
{
	struct session	*s;

	RB_FOREACH(s, sessions, &sessions)
		server_renumber_session(s);
}

int
server_link_window(struct session *src, struct winlink *srcwl,
    struct session *dst, int dstidx, int killflag, int selectflag,
    char **cause)
{
	struct winlink		*dstwl;
	struct session_group	*srcsg, *dstsg;

	srcsg = session_group_contains(src);
	dstsg = session_group_contains(dst);
	if (src != dst && srcsg != NULL && dstsg != NULL && srcsg == dstsg) {
		xasprintf(cause, "sessions are grouped");
		return (-1);
	}

	dstwl = NULL;
	if (dstidx != -1)
		dstwl = winlink_find_by_index(&dst->windows, dstidx);
	if (dstwl != NULL) {
		if (dstwl->window == srcwl->window) {
			xasprintf(cause, "same index: %d", dstidx);
			return (-1);
		}
		if (killflag) {
			/*
			 * Can't use session_detach as it will destroy session
			 * if this makes it empty.
			 */
			notify_session_window("window-unlinked", dst,
			    dstwl->window);
			dstwl->flags &= ~WINLINK_ALERTFLAGS;
			winlink_stack_remove(&dst->lastw, dstwl);
			winlink_remove(&dst->windows, dstwl);

			/* Force select/redraw if current. */
			if (dstwl == dst->curw) {
				selectflag = 1;
				dst->curw = NULL;
			}
		}
	}

	if (dstidx == -1)
		dstidx = -1 - options_get_number(dst->options, "base-index");
	dstwl = session_attach(dst, srcwl->window, dstidx, cause);
	if (dstwl == NULL)
		return (-1);

	if (marked_pane.wl == srcwl)
		marked_pane.wl = dstwl;
	if (selectflag)
		session_select(dst, dstwl->idx);
	server_redraw_session_group(dst);

	return (0);
}

void
server_unlink_window(struct session *s, struct winlink *wl)
{
	if (session_detach(s, wl))
		server_destroy_session_group(s);
	else
		server_redraw_session_group(s);
}

/*
 * The row for a dead pane's message: the one below the last row with
 * anything on it, so a program's last lines stay on screen. The screen's
 * height means it is full and has to scroll.
 */
static u_int
server_dead_line(struct screen *s)
{
	struct grid	*gd = s->grid;
	u_int		 y = screen_size_y(s);

	while (y > 0 && grid_line_length(gd, gd->hsize + y - 1) == 0)
		y--;
	return (y);
}

/* The line below remain-on-exit's when an exit 75 isn't relaunched. */
#define SERVER_RELAUNCH_REFUSED \
	"It asked to be relaunched (exit 75) but drew nothing, so it wasn't."

/*
 * A program that exited 75 to be relaunched (remain-on-exit relaunch) is
 * started again at once, as Enter on its dead pane would, keeping its screen
 * until the new run draws (TMUX-193). A run that drew nothing isn't, so a
 * release that can't start doesn't loop; nor is a pane in no session. Returns
 * 1 if it was started (a start that fails leaves the pane dead with why).
 */
static int
server_relaunch_pane(struct window_pane *wp)
{
	struct winlink	*wl;
	char		*cause = NULL, *pane;

	if (~wp->flags & PANE_DREW)
		return (0);
	if ((wl = TAILQ_FIRST(&wp->window->winlinks)) == NULL)
		return (0);

	xasprintf(&pane, "%%%u", wp->id);
	log_event("pane relaunched", "pane", pane, "program",
	    wp->argc > 1 ? wp->argv[0] : wp->shell, "status", "75",
	    (char *)NULL);
	free(pane);
	if (spawn_relaunch(NULL, wl->session, wl, wp, &cause) != 0) {
		log_debug("%s: %%%u: %s", __func__, wp->id, cause);
		free(cause);
	}
	return (1);
}

void
server_destroy_pane(struct window_pane *wp, int notify)
{
	struct window		*w = wp->window;
	struct screen_write_ctx	 ctx;
	struct grid_cell	 gc;
	struct event_facts	 ef;
	int			 remain_on_exit, refused;
	const char		*s;
	char			*expanded;
	u_int			 sx = screen_size_x(&wp->base);
	u_int			 sy = screen_size_y(&wp->base);
	u_int			 y;

	/*
	 * What it wrote before exiting may not have been parsed yet; whether an
	 * exit 75 relaunches depends on it too.
	 */
	if ((wp->draw_wait != NULL || window_pane_asks_relaunch(wp)) &&
	    wp->event != NULL)
		input_parse_pane(wp);
	/* A pane asked to close goes whatever remain-on-exit says. */
	if (wp->flags & PANE_CLOSING)
		remain_on_exit = 0;
	else
		remain_on_exit = options_get_number(wp->options,
		    "remain-on-exit");
	/*
	 * A pane that stays (remain-on-exit) keeps a new-window -W waiting until
	 * its dead message is drawn, which then switches to it.
	 */
	if (remain_on_exit == 0)
		new_window_draw_end(wp, "exited before drawing");

	if (wp->fd != -1) {
#ifdef HAVE_UTEMPTER
		utempter_remove_record(wp->fd);
		kill(getpid(), SIGCHLD);
#endif
		bufferevent_free(wp->event);
		wp->event = NULL;
#ifdef _WIN32
		if (wp->win32_pty != NULL) {
			win32_pty_close((struct win32_pty *)wp->win32_pty);
			wp->win32_pty = NULL;
			wp->fd = -1;
		} else
#endif
		close(wp->fd);
		wp->fd = -1;
	}
	/* Its program's spare-space request ends with it (ATT-37). */
	event_facts_init(&ef, EVENT_PANE_RESET);
	ef.pane = wp->id;
	event_raise(&ef);

	if (remain_on_exit != 0 && (~wp->flags & PANE_STATUSREADY))
		return;
	switch (remain_on_exit) {
	case 0:
		break;
	case 2:
		if (WIFEXITED(wp->status) && WEXITSTATUS(wp->status) == 0) {
			new_window_draw_end(wp, "exited before drawing");
			break;
		}
		/* FALLTHROUGH */
	case 1:
	case REMAIN_ON_EXIT_RELAUNCH:
		if (wp->flags & PANE_STATUSDRAWN)
			return;
		refused = 0;
		if (window_pane_asks_relaunch(wp)) {
			if (server_relaunch_pane(wp))
				return;
			refused = 1;
		}
		wp->flags |= PANE_STATUSDRAWN;

		gettimeofday(&wp->dead_time, NULL);
		if (notify)
			notify_pane("pane-died", wp);

		s = options_get_string(wp->options, "remain-on-exit-format");
		if (*s != '\0') {
			/* A program that ended without drawing shows that. */
			window_pane_release(wp);
			screen_write_start_pane(&ctx, wp, &wp->base);
			screen_write_scrollregion(&ctx, 0, sy - 1);
			y = server_dead_line(&wp->base);
			if (y < sy)
				screen_write_cursormove(&ctx, 0, y, 0);
			else {
				screen_write_cursormove(&ctx, 0, sy - 1, 0);
				screen_write_linefeed(&ctx, 1, 8);
			}
			memcpy(&gc, &grid_default_cell, sizeof gc);

			expanded = format_single(NULL, s, NULL, NULL, NULL, wp);
			format_draw(&ctx, &gc, sx, expanded, NULL, 0);
			free(expanded);

			if (refused) {
				if (y + 1 < sy)
					screen_write_cursormove(&ctx, 0, y + 1, 0);
				else {
					screen_write_cursormove(&ctx, 0, sy - 1, 0);
					screen_write_linefeed(&ctx, 1, 8);
				}
				format_draw(&ctx, &gc, sx, SERVER_RELAUNCH_REFUSED,
				    NULL, 0);
			}

			screen_write_stop(&ctx);
		}
		wp->base.mode &= ~MODE_CURSOR;

		wp->flags |= PANE_REDRAW;
		/* An empty remain-on-exit-format may leave nothing drawn. */
		new_window_draw_check(wp);
		new_window_draw_end(wp, "exited before drawing");
		return;
	}

	if (notify)
		notify_pane("pane-exited", wp);

	server_unzoom_window(w);
	server_client_remove_pane(wp);
	layout_close_pane(wp);
	window_remove_pane(w, wp);

	if (TAILQ_EMPTY(&w->panes))
		server_kill_window(w, 1);
	else
		server_redraw_window(w);
}

static void
server_destroy_session_group(struct session *s)
{
	struct session_group	*sg;
	struct session		*s1;

	if ((sg = session_group_contains(s)) == NULL) {
		server_destroy_session(s);
		session_destroy(s, 1, __func__);
	} else {
		TAILQ_FOREACH_SAFE(s, &sg->sessions, gentry, s1) {
			server_destroy_session(s);
			session_destroy(s, 1, __func__);
		}
	}
}

static struct session *
server_find_session(struct session *s,
    int (*f)(struct session *, struct session *))
{
	struct session *s_loop, *s_out = NULL;

	RB_FOREACH(s_loop, sessions, &sessions) {
		if (s_loop != s && f(s_loop, s_out))
			s_out = s_loop;
	}
	return (s_out);
}

static int
server_newer_session(struct session *s_loop, struct session *s_out)
{
	if (s_out == NULL)
		return (1);
	return (timercmp(&s_loop->activity_time, &s_out->activity_time, >));
}

static int
server_newer_detached_session(struct session *s_loop, struct session *s_out)
{
	if (s_loop->attached)
		return (0);
	return (server_newer_session(s_loop, s_out));
}

void
server_destroy_session(struct session *s)
{
	struct client	*c;
	struct session	*s_new = NULL, *cs_new = NULL, *use_s;
	int		 detach_on_destroy;

	detach_on_destroy = options_get_number(s->options, "detach-on-destroy");
	if (detach_on_destroy == 0)
		s_new = server_find_session(s, server_newer_session);
	else if (detach_on_destroy == 2)
		s_new = server_find_session(s, server_newer_detached_session);
	else if (detach_on_destroy == 3)
		s_new = session_previous_session(s, NULL);
	else if (detach_on_destroy == 4)
		s_new = session_next_session(s, NULL);

	/*
	 * If no suitable new session was found above, then look for any
	 * session as an alternative in case a client needs it.
	 */
	if (s_new == NULL &&
	    (detach_on_destroy == 1 || detach_on_destroy == 2))
		cs_new = server_find_session(s, server_newer_session);

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != s)
			continue;
		use_s = s_new;
		if (use_s == NULL && (c->flags & CLIENT_NO_DETACH_ON_DESTROY))
			use_s = cs_new;

		c->session = NULL;
		c->last_session = NULL;
		server_client_set_session(c, use_s);
		if (use_s == NULL)
			c->flags |= CLIENT_EXIT;
	}
	recalculate_sizes();
}

void
server_check_unattached(void)
{
	struct session		*s;
	struct session_group	*sg;

	/*
	 * If any sessions are no longer attached and have destroy-unattached
	 * set, collect them.
	 */
	RB_FOREACH(s, sessions, &sessions) {
		if (s->attached != 0)
			continue;
		switch (options_get_number(s->options, "destroy-unattached")) {
		case 0: /* off */
			continue;
		case 1: /* on */
			break;
		case 2: /* keep-last */
			sg = session_group_contains(s);
			if (sg == NULL || session_group_count(sg) <= 1)
				continue;
			break;
		case 3: /* keep-group */
			sg = session_group_contains(s);
			if (sg != NULL && session_group_count(sg) == 1)
				continue;
			break;
		}
		session_destroy(s, 1, __func__);
	}
}

void
server_unzoom_window(struct window *w)
{
	if (window_unzoom(w, 1) == 0)
		server_redraw_window(w);
}
