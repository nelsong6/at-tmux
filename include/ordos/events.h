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
 * events.h: what the core tells the pieces (docs/split/interfaces.md 3.2).
 *
 * A piece listens at start. Listeners are called in the order they were
 * registered, at the moment the core reaches that point, with the numbers of
 * what changed: nothing is queued and nothing polls (kb
 * ordos-no-polling-between-our-pieces). A piece may raise an event too (a tool
 * connecting is raised by requests), so another hears it without naming it.
 *
 * A listener that needs to answer (a key taken or not) sets the facts' answer.
 */

#ifndef ORDOS_EVENTS_H
#define ORDOS_EVENTS_H

#include "ordos/base.h"

enum event_kind {
	EVENT_STARTING,		/* the process starts, before anything reads its
				   environment */
	EVENT_SERVER_STARTED,	/* the server is up, before its first loop */
	EVENT_SERVER_LISTENING,	/* it accepts connections */
	EVENT_SERVER_ENDING,	/* it is about to exit; text: why */
	EVENT_LOOP_PASS,	/* each pass of the server loop; when: its time */
	EVENT_QUEUE_PASS,	/* each pass of the queues: add what ran to answer */
	EVENT_CHILD_EXITING,	/* pid, status: a child ended; a listener that
				   owns it whole answers 1 and nothing else
				   hears of it */
	EVENT_CHILD_EXITED,	/* pid, status: a child process ended */
	EVENT_PANE_SPAWNED,	/* pane, pid */
	EVENT_PANE_EXITED,	/* pane, pid, status: its program ended */
	EVENT_PANE_GONE,	/* pane: freed */
	EVENT_TAB_CLOSED,	/* tab */
	EVENT_CLIENT_LOST,	/* client */
	EVENT_CLIENT_SESSION,	/* client, session; status 1 if it had none */
	EVENT_SERVER_LOST,	/* a client process lost its server */
	EVENT_OPTION_CHANGED,	/* name; data: the options it is in, for
				   option_where and option_typed */
	EVENT_OPTION_APPLIED,	/* name: a set option's effect is applied */
	EVENT_CONFIG_SOURCING,	/* text: a file about to be sourced; a listener
				   that composes over it answers 1 */
	EVENT_CONFIG_SOURCED,	/* such a file's commands have run */
	EVENT_DEFAULTS,		/* the built-in bindings are being made */
	EVENT_DEFAULTS_LATE,	/* the bindings are made and any old state read:
				   queue what starts after them */
	EVENT_OPTION_DEFAULT,	/* name; data: the new option (option_default) */
	EVENT_NOTIFICATION,	/* name; session, tab, pane, client; text:
				   the client's name (a client-detached
				   client has left the list) */
	EVENT_CHANNEL_SIGNALLED, /* name: a wait-for channel */
	EVENT_ERROR_LOGGED,	/* text: message; data: struct log_fields */
	EVENT_CRASHING,		/* text: the cause */
	EVENT_COMMAND_RUN,	/* text: the command; client */
	EVENT_FORMAT_EXPANDING,	/* text: the format */
	EVENT_KEY_PRESSED,	/* when: it went down; pid: the foreground's */
	EVENT_KEY_READ,		/* client, key, data */
	EVENT_KEY_TAKEN,	/* client, key, name: by what */
	EVENT_KEY_SENT,		/* pane, key */
	EVENT_KEY_ANSWERED,	/* pane */
	EVENT_PANE_MESSAGE,	/* pane, data: an at-protocol message it wrote */
	EVENT_TOOL_CONNECTED,	/* client, pid */
	EVENT_PANE_RESET,	/* pane: its program is replaced or gone, so
				   what that program asked of the terminal
				   (at-protocol spare space) ends */
	EVENT_CLIENT_REDRAWN,	/* client: its screen was drawn again whole */
	EVENT_DRAWN,		/* every client's drawing of this pass is sent */
	EVENT_LOOP_DONE,	/* a pass of the server loop has run its queues
				   and drawn its clients */
	EVENT_ENVIRONMENT_CHANGED, /* session (ORDOS_NONE: the global one);
				   name: a variable; text: what a program
				   would now start with, NULL for none */
	EVENT_SET_OFFERED,	/* client; name: the offer's title; data: its
				   lines (char *const *), size: how many: the
				   previous session set is offered on that
				   client. A listener that shows it (a window's
				   splash, ORD-60) answers 1 and later calls
				   set_offer_answer; else the client gets the
				   menu */
	EVENT_COUNT
};

struct event_facts {
	enum event_kind	 kind;
	unsigned int	 session;	/* ORDOS_NONE when none */
	unsigned int	 tab;
	unsigned int	 pane;
	unsigned int	 client;
	long long	 pid;
	int		 status;
	long long	 when;
	unsigned long long key;
	const char	*name;
	const char	*text;
	const void	*data;
	size_t		 size;
	int		 answer;	/* a listener's answer, 0 by default */
};

/* An error line's fields, as the log masked them. */
struct log_fields {
	const char	**keys;
	const char	**values;
	size_t		  n;
};

typedef void (*event_listener)(struct event_facts *, void *);

void	event_listen(enum event_kind, event_listener, void *);
/* Listen before every listener registered so far. */
void	event_listen_first(enum event_kind, event_listener, void *);
/* Fill facts with no objects (ORDOS_NONE) for this kind. */
void	event_facts_init(struct event_facts *, enum event_kind);
/* Call every listener of facts->kind; returns the last answer set. */
int	event_raise(struct event_facts *);
/* Whether anything listens to this kind. */
int	event_heard(enum event_kind);

/*
 * How the server before this one ended, which a piece that keeps the record
 * answers (flight): the core asks when it offers that server's sessions.
 */
enum ending_how {
	ENDING_UNKNOWN,
	ENDING_KILLED,
	ENDING_CRASHED,
	ENDING_WINDOWS,
	ENDING_SIGNED_IN
};
struct ending_questions {
	/*
	 * How the server with this pid, last seen at this time (unix seconds),
	 * ended: with its report and crash text, allocated, or NULL.
	 */
	enum ending_how	 (*ended)(long long, long long, char **, char **);
	/* When this sign-in began (unix seconds), or 0 if unknown. */
	int64_t		 (*signed_in)(void);
};
void	ending_questions_register(const struct ending_questions *);

/*
 * The answer to an offer a listener of EVENT_SET_OFFERED showed (ORD-60):
 * restore the previous set (1), or archive it and start fresh (0). An answer
 * from a client the offer isn't on is dropped.
 */
void	set_offer_answer(unsigned int, int);

#endif /* ORDOS_EVENTS_H */
