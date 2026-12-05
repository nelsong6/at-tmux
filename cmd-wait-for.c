/* $OpenBSD$ */

/*
 * Copyright (c) 2013 Nicholas Marriott <nicholas.marriott@gmail.com>
 * Copyright (c) 2013 Thiago de Arruda <tpadilha84@gmail.com>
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

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Block or wake a client on a named wait channel. A tool's Wait and
 * LockChannel (server-tool.c) wait without holding its queue: the waiter is a
 * callback, called with 1 when the channel is signalled or its lock taken and
 * with 0 when the server ends.
 */

static enum cmd_retval cmd_wait_for_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_wait_for_entry = {
	.name = "wait-for",
	.alias = "wait",
	.noun = "channel",
	.verb = "wait",

	.args = { "LSU", 1, 1, NULL },
	.usage = "[-L|-S|-U] channel",

	.flags = 0,
	.exec = cmd_wait_for_exec
};

struct wait_item {
	struct cmdq_item	*item;
	void			(*cb)(void *, int);	/* a tool's */
	void			*data;
	TAILQ_ENTRY(wait_item)	 entry;
};

/* Wake one waiter: continue its command, or call the tool's callback. */
static void
cmd_wait_for_wake(struct wait_item *wi, int done)
{
	if (wi->item != NULL)
		cmdq_continue(wi->item);
	else
		wi->cb(wi->data, done);
}

struct wait_channel {
	const char	       *name;
	int			locked;
	int			woken;
	int			latched;	/* woken for every wait */

	TAILQ_HEAD(, wait_item)	waiters;
	TAILQ_HEAD(, wait_item)	lockers;

	RB_ENTRY(wait_channel)	entry;
};
RB_HEAD(wait_channels, wait_channel);
static struct wait_channels wait_channels = RB_INITIALIZER(wait_channels);

static int wait_channel_cmp(struct wait_channel *, struct wait_channel *);
RB_GENERATE_STATIC(wait_channels, wait_channel, entry, wait_channel_cmp);

static int
wait_channel_cmp(struct wait_channel *wc1, struct wait_channel *wc2)
{
	return (strcmp(wc1->name, wc2->name));
}

static enum cmd_retval	cmd_wait_for_signal(struct cmdq_item *, const char *,
			    struct wait_channel *);
static enum cmd_retval	cmd_wait_for_wait(struct cmdq_item *, const char *,
			    struct wait_channel *);
static enum cmd_retval	cmd_wait_for_lock(struct cmdq_item *, const char *,
			    struct wait_channel *);
static enum cmd_retval	cmd_wait_for_unlock(struct cmdq_item *, const char *,
			    struct wait_channel *);

static struct wait_channel	*cmd_wait_for_add(const char *);
static void			 cmd_wait_for_remove(struct wait_channel *);

static struct wait_channel *
cmd_wait_for_add(const char *name)
{
	struct wait_channel *wc;

	wc = xmalloc(sizeof *wc);
	wc->name = xstrdup(name);

	wc->locked = 0;
	wc->woken = 0;
	wc->latched = 0;

	TAILQ_INIT(&wc->waiters);
	TAILQ_INIT(&wc->lockers);

	RB_INSERT(wait_channels, &wait_channels, wc);

	log_debug("add wait channel %s", wc->name);

	return (wc);
}

static void
cmd_wait_for_remove(struct wait_channel *wc)
{
	if (wc->locked || wc->latched)
		return;
	if (!TAILQ_EMPTY(&wc->waiters) || !wc->woken)
		return;

	log_debug("remove wait channel %s", wc->name);

	RB_REMOVE(wait_channels, &wait_channels, wc);

	free((void *)wc->name);
	free(wc);
}

static enum cmd_retval
cmd_wait_for_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args     	*args = cmd_get_args(self);
	const char		*name = args_string(args, 0);
	struct wait_channel	*wc, find;

	find.name = name;
	wc = RB_FIND(wait_channels, &wait_channels, &find);

	if (args_has(args, 'S'))
		return (cmd_wait_for_signal(item, name, wc));
	if (args_has(args, 'L'))
		return (cmd_wait_for_lock(item, name, wc));
	if (args_has(args, 'U'))
		return (cmd_wait_for_unlock(item, name, wc));
	return (cmd_wait_for_wait(item, name, wc));
}

static enum cmd_retval
cmd_wait_for_signal(__unused struct cmdq_item *item, const char *name,
    struct wait_channel *wc)
{
	struct wait_item	*wi, *wi1;

	if (wc == NULL)
		wc = cmd_wait_for_add(name);

	event_raise_name(EVENT_CHANNEL_SIGNALLED, name);

	if (TAILQ_EMPTY(&wc->waiters) && !wc->woken) {
		log_debug("signal wait channel %s, no waiters", wc->name);
		wc->woken = 1;
		return (CMD_RETURN_NORMAL);
	}
	log_debug("signal wait channel %s, with waiters", wc->name);

	TAILQ_FOREACH_SAFE(wi, &wc->waiters, entry, wi1) {
		TAILQ_REMOVE(&wc->waiters, wi, entry);
		cmd_wait_for_wake(wi, 1);
		free(wi);
	}

	cmd_wait_for_remove(wc);
	return (CMD_RETURN_NORMAL);
}

static enum cmd_retval
cmd_wait_for_wait(struct cmdq_item *item, const char *name,
    struct wait_channel *wc)
{
	struct client		*c = cmdq_get_client(item);
	struct wait_item	*wi;

	if (c == NULL) {
		cmdq_error(item, "not able to wait");
		return (CMD_RETURN_ERROR);
	}

	if (wc == NULL)
		wc = cmd_wait_for_add(name);

	if (wc->woken) {
		log_debug("wait channel %s already woken (%p)", wc->name, c);
		cmd_wait_for_remove(wc);	/* a latched one stays woken */
		return (CMD_RETURN_NORMAL);
	}
	log_debug("wait channel %s not woken (%p)", wc->name, c);

	wi = xcalloc(1, sizeof *wi);
	wi->item = item;
	TAILQ_INSERT_TAIL(&wc->waiters, wi, entry);

	return (CMD_RETURN_WAIT);
}

static enum cmd_retval
cmd_wait_for_lock(struct cmdq_item *item, const char *name,
    struct wait_channel *wc)
{
	struct wait_item	*wi;

	if (cmdq_get_client(item) == NULL) {
		cmdq_error(item, "not able to lock");
		return (CMD_RETURN_ERROR);
	}

	if (wc == NULL)
		wc = cmd_wait_for_add(name);

	if (wc->locked) {
		wi = xcalloc(1, sizeof *wi);
		wi->item = item;
		TAILQ_INSERT_TAIL(&wc->lockers, wi, entry);
		return (CMD_RETURN_WAIT);
	}
	wc->locked = 1;

	return (CMD_RETURN_NORMAL);
}

static enum cmd_retval
cmd_wait_for_unlock(struct cmdq_item *item, const char *name,
    struct wait_channel *wc)
{
	struct wait_item	*wi;

	if (wc == NULL || !wc->locked) {
		cmdq_error(item, "channel %s not locked", name);
		return (CMD_RETURN_ERROR);
	}

	if ((wi = TAILQ_FIRST(&wc->lockers)) != NULL) {
		TAILQ_REMOVE(&wc->lockers, wi, entry);
		cmd_wait_for_wake(wi, 1);
		free(wi);
	} else {
		wc->locked = 0;
		cmd_wait_for_remove(wc);
	}

	return (CMD_RETURN_NORMAL);
}

void
cmd_wait_for_flush(void)
{
	struct wait_channel	*wc, *wc1;
	struct wait_item	*wi, *wi1;

	RB_FOREACH_SAFE(wc, wait_channels, &wait_channels, wc1) {
		TAILQ_FOREACH_SAFE(wi, &wc->waiters, entry, wi1) {
			TAILQ_REMOVE(&wc->waiters, wi, entry);
			cmd_wait_for_wake(wi, 0);
			free(wi);
		}
		wc->woken = 1;
		TAILQ_FOREACH_SAFE(wi, &wc->lockers, entry, wi1) {
			TAILQ_REMOVE(&wc->lockers, wi, entry);
			cmd_wait_for_wake(wi, 0);
			free(wi);
		}
		wc->locked = 0;
		cmd_wait_for_remove(wc);
	}
}

/*
 * A tool waits on a channel (lock 0) or for its lock (lock 1) without holding
 * its queue. Returns 1 if that is so already, or 0 when cb is to be called.
 */
int
cmd_wait_for_tool(const char *name, int lock, void (*cb)(void *, int),
    void *data)
{
	struct wait_channel	*wc, find;
	struct wait_item	*wi;

	find.name = name;
	if ((wc = RB_FIND(wait_channels, &wait_channels, &find)) == NULL)
		wc = cmd_wait_for_add(name);

	if (lock && !wc->locked) {
		wc->locked = 1;
		return (1);
	}
	if (!lock && wc->woken) {
		log_debug("wait channel %s already woken (a tool)", wc->name);
		cmd_wait_for_remove(wc);
		return (1);
	}

	wi = xcalloc(1, sizeof *wi);
	wi->cb = cb;
	wi->data = data;
	if (lock)
		TAILQ_INSERT_TAIL(&wc->lockers, wi, entry);
	else
		TAILQ_INSERT_TAIL(&wc->waiters, wi, entry);
	return (0);
}

/*
 * A channel the server itself holds signalled while a state lasts (the
 * session set's restore having ended, session-set.c): on, every waiter is woken
 * and every later wait returns at once, nobody waiting first included, until it
 * is turned off; off, waits wait again.
 */
void
cmd_wait_for_latch(const char *name, int on)
{
	struct wait_channel	*wc, find;
	struct wait_item	*wi, *wi1;

	find.name = name;
	if ((wc = RB_FIND(wait_channels, &wait_channels, &find)) == NULL) {
		if (!on)
			return;
		wc = cmd_wait_for_add(name);
	}
	if (!on) {
		wc->latched = 0;
		wc->woken = 0;
		cmd_wait_for_remove(wc);
		return;
	}
	if (wc->latched)
		return;
	wc->latched = 1;
	wc->woken = 1;
	event_raise_name(EVENT_CHANNEL_SIGNALLED, name);
	TAILQ_FOREACH_SAFE(wi, &wc->waiters, entry, wi1) {
		TAILQ_REMOVE(&wc->waiters, wi, entry);
		cmd_wait_for_wake(wi, 1);
		free(wi);
	}
}

/*
 * A tool's waiter is no longer wanted (its connection has gone), or a carried
 * command's (its client has gone). Returns how many were waiting.
 */
int
cmd_wait_for_cancel(void *data)
{
	struct wait_channel	*wc, *wc1;
	struct wait_item	*wi, *wi1;
	int			 n = 0;

	RB_FOREACH_SAFE(wc, wait_channels, &wait_channels, wc1) {
		TAILQ_FOREACH_SAFE(wi, &wc->waiters, entry, wi1) {
			if (wi->item == NULL && wi->data == data) {
				TAILQ_REMOVE(&wc->waiters, wi, entry);
				free(wi);
				n++;
			}
		}
		TAILQ_FOREACH_SAFE(wi, &wc->lockers, entry, wi1) {
			if (wi->item == NULL && wi->data == data) {
				TAILQ_REMOVE(&wc->lockers, wi, entry);
				free(wi);
				n++;
			}
		}
	}
	return (n);
}

/*
 * A command client waiting on a channel only waits for an event, so a move
 * carries it as it does a tool's Wait (the hub's ruling, TMUX-301): its
 * connection goes with the clients, and the new build waits on the channel
 * again for it. Once signalled the client exits as its command would have
 * (server_client_command_done). A wait for a lock is not carried, as a
 * channel's lock is not.
 */
static void
cmd_wait_for_carried_done(void *data, __unused int done)
{
	struct client	*c = data;

	if (~c->flags & CLIENT_DEAD)
		c->flags |= CLIENT_EXIT;
	server_client_unref(c);
}

/*
 * The channel c waits on, if that wait is all it has left to run (wait-for
 * typed or run by a script; or one a move carried), else NULL: such a client
 * holds no move.
 */
const char *
cmd_wait_for_client_channel(struct client *c)
{
	struct wait_channel	*wc;
	struct wait_item	*wi;

	RB_FOREACH(wc, wait_channels, &wait_channels) {
		TAILQ_FOREACH(wi, &wc->waiters, entry) {
			if (wi->item != NULL) {
				if (cmdq_get_client(wi->item) == c &&
				    server_client_command_waits_last(wi->item))
					return (wc->name);
			} else if (wi->cb == cmd_wait_for_carried_done &&
			    wi->data == c)
				return (wc->name);
		}
	}
	return (NULL);
}

/*
 * The channels signalled with nobody waiting, whose signal the next wait takes
 * (a move carries them, so no wake-up is lost), in *names; their count. One
 * the server latches is its owner's to set again.
 */
u_int
cmd_wait_for_woken(char ***names)
{
	struct wait_channel	*wc;
	u_int			 n = 0;

	*names = NULL;
	RB_FOREACH(wc, wait_channels, &wait_channels) {
		if (!wc->woken || wc->latched || !TAILQ_EMPTY(&wc->waiters))
			continue;
		*names = xreallocarray(*names, n + 1, sizeof **names);
		(*names)[n++] = xstrdup(wc->name);
	}
	return (n);
}

/* On the new build: c, carried, waits on name again. */
void
cmd_wait_for_carry(const char *name, struct client *c)
{
	c->references++;
	if (cmd_wait_for_tool(name, 0, cmd_wait_for_carried_done, c))
		cmd_wait_for_carried_done(c, 1);
}

/* On the new build: name was signalled with nobody waiting. */
void
cmd_wait_for_carry_woken(const char *name)
{
	struct wait_channel	*wc, find;

	find.name = name;
	if ((wc = RB_FIND(wait_channels, &wait_channels, &find)) == NULL)
		wc = cmd_wait_for_add(name);
	if (TAILQ_EMPTY(&wc->waiters))
		wc->woken = 1;
}
