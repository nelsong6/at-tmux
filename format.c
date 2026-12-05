/* $OpenBSD$ */

/*
 * Copyright (c) 2011 Nicholas Marriott <nicholas.marriott@gmail.com>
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
#endif

#include <ctype.h>
#include <errno.h>
#ifndef _WIN32
#include <fnmatch.h>
#include <libgen.h>
#endif
#include <math.h>
#ifndef _WIN32
#include <pwd.h>
#endif
#ifndef _WIN32
#include <regex.h>
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"
#include "ordos/format-fields.h"

/*
 * Build a list of key-value pairs and use them to expand #{key} entries in a
 * string.
 */

struct format_expand_state;

static char	*format_job_get(struct format_expand_state *, const char *);
static char	*format_expand1(struct format_expand_state *, const char *);
static int	 format_replace(struct format_expand_state *, const char *,
		     size_t, char **, size_t *, size_t *);
static void	 format_defaults_session(struct format_tree *,
		     struct session *);
static void	 format_defaults_client(struct format_tree *, struct client *);
static void	 format_defaults_winlink(struct format_tree *,
		     struct winlink *);

/* Entry in format job tree. */
struct format_job {
	struct client		*client;
	u_int			 tag;
	const char		*cmd;
	const char		*expanded;

	time_t			 last;
	char			*out;
	int			 updated;

	struct job		*job;
	int			 status;

	RB_ENTRY(format_job)	 entry;
};

/* Format job tree. */
static int format_job_cmp(struct format_job *, struct format_job *);
static RB_HEAD(format_job_tree, format_job) format_jobs = RB_INITIALIZER();
RB_GENERATE_STATIC(format_job_tree, format_job, entry, format_job_cmp);

/* Format job tree comparison function. */
static int
format_job_cmp(struct format_job *fj1, struct format_job *fj2)
{
	if (fj1->tag < fj2->tag)
		return (-1);
	if (fj1->tag > fj2->tag)
		return (1);
	return (strcmp(fj1->cmd, fj2->cmd));
}

/* Format modifiers. */
#define FORMAT_TIMESTRING 0x1
#define FORMAT_BASENAME 0x2
#define FORMAT_DIRNAME 0x4
#define FORMAT_QUOTE_SHELL 0x8
#define FORMAT_LITERAL 0x10
#define FORMAT_EXPAND 0x20
#define FORMAT_EXPANDTIME 0x40
#define FORMAT_SESSIONS 0x80
#define FORMAT_WINDOWS 0x100
#define FORMAT_PANES 0x200
#define FORMAT_PRETTY 0x400
#define FORMAT_LENGTH 0x800
#define FORMAT_WIDTH 0x1000
#define FORMAT_QUOTE_STYLE 0x2000
#define FORMAT_WINDOW_NAME 0x4000
#define FORMAT_SESSION_NAME 0x8000
#define FORMAT_CHARACTER 0x10000
#define FORMAT_COLOUR 0x20000
#define FORMAT_CLIENTS 0x40000
#define FORMAT_NOT 0x80000
#define FORMAT_NOT_NOT 0x100000
#define FORMAT_REPEAT 0x200000

/* Limit on recursion. */
#define FORMAT_LOOP_LIMIT 100

/* Format expand flags. */
#define FORMAT_EXPAND_TIME 0x1
#define FORMAT_EXPAND_NOJOBS 0x2

/* Entry in format tree. */
struct format_entry {
	char			*key;
	char			*value;
	time_t			 time;
	format_cb		 cb;
	RB_ENTRY(format_entry)	 entry;
};

/* Format type. */
enum format_type {
	FORMAT_TYPE_UNKNOWN,
	FORMAT_TYPE_SESSION,
	FORMAT_TYPE_WINDOW,
	FORMAT_TYPE_PANE
};

static struct sort_criteria sort_crit;

struct format_tree {
	enum format_type	 type;

	struct client		*c;
	struct session		*s;
	struct winlink		*wl;
	struct window		*w;
	struct window_pane	*wp;
	struct paste_buffer	*pb;

	struct cmdq_item	*item;
	struct client		*client;
	int			 flags;
	u_int			 tag;

	struct mouse_event	 m;

	RB_HEAD(format_entry_tree, format_entry) tree;
};
static int format_entry_cmp(struct format_entry *, struct format_entry *);
RB_GENERATE_STATIC(format_entry_tree, format_entry, entry, format_entry_cmp);

/* Format expand state. */
struct format_expand_state {
	struct format_tree	*ft;
	u_int			 loop;
	time_t			 time;
	struct tm		 tm;
	int			 flags;
};

/* Format modifier. */
struct format_modifier {
	char	  modifier[3];
	u_int	  size;

	char	**argv;
	int	  argc;
};

/* Format entry tree comparison function. */
static int
format_entry_cmp(struct format_entry *fe1, struct format_entry *fe2)
{
	return (strcmp(fe1->key, fe2->key));
}

/* Single-character uppercase aliases. */
static const char *format_upper[] = {
	NULL,		/* A */
	NULL,		/* B */
	NULL,		/* C */
	"pane_id",	/* D */
	NULL,		/* E */
	"tab_flags",	/* F */
	NULL,		/* G */
	"host",		/* H */
	"tab_index",	/* I */
	NULL,		/* J */
	NULL,		/* K */
	NULL,		/* L */
	NULL,		/* M */
	NULL,		/* N */
	NULL,		/* O */
	"pane_index",	/* P */
	NULL,		/* Q */
	NULL,		/* R */
	"session_name",	/* S */
	"pane_title",	/* T */
	NULL,		/* U */
	NULL,		/* V */
	"tab_name",	/* W */
	NULL,		/* X */
	NULL,		/* Y */
	NULL		/* Z */
};

/* Single-character lowercase aliases. */
static const char *format_lower[] = {
	NULL,		/* a */
	NULL,		/* b */
	NULL,		/* c */
	NULL,		/* d */
	NULL,		/* e */
	NULL,		/* f */
	NULL,		/* g */
	"host_short",	/* h */
	NULL,		/* i */
	NULL,		/* j */
	NULL,		/* k */
	NULL,		/* l */
	NULL,		/* m */
	NULL,		/* n */
	NULL,		/* o */
	NULL,		/* p */
	NULL,		/* q */
	NULL,		/* r */
	NULL,		/* s */
	NULL,		/* t */
	NULL,		/* u */
	NULL,		/* v */
	NULL,		/* w */
	NULL,		/* x */
	NULL,		/* y */
	NULL		/* z */
};

/* Is logging enabled? */
static inline int
format_logging(struct format_tree *ft)
{
	return (log_get_level() != 0 || (ft->flags & FORMAT_VERBOSE));
}

/* Log a message if verbose. */
static void printflike(3, 4)
format_log1(struct format_expand_state *es, const char *from, const char *fmt,
    ...)
{
	struct format_tree	*ft = es->ft;
	va_list			 ap;
	char			*s;
	static const char	 spaces[] = "          ";

	if (!format_logging(ft))
		return;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);

	log_debug("%s: %s", from, s);
	if (ft->item != NULL && (ft->flags & FORMAT_VERBOSE))
		cmdq_print(ft->item, "#%.*s%s", es->loop, spaces, s);

	free(s);
}
#define format_log(es, fmt, ...) format_log1(es, __func__, fmt, ##__VA_ARGS__)

/* Copy expand state. */
static void
format_copy_state(struct format_expand_state *to,
    struct format_expand_state *from, int flags)
{
	to->ft = from->ft;
	to->loop = from->loop;
	to->time = from->time;
	memcpy(&to->tm, &from->tm, sizeof to->tm);
	to->flags = from->flags|flags;
}

/* Format job update callback. */
static void
format_job_update(struct job *job)
{
	struct format_job	*fj = job_get_data(job);
	struct evbuffer		*evb = job_get_event(job)->input;
	char			*line = NULL, *next;
	time_t			 t;

	while ((next = evbuffer_readline(evb)) != NULL) {
		free(line);
		line = next;
	}
	if (line == NULL)
		return;
	fj->updated = 1;

	free(fj->out);
	fj->out = line;

	log_debug("%s: %p %s: %s", __func__, fj, fj->cmd, fj->out);

	t = time(NULL);
	if (fj->status && fj->last != t) {
		if (fj->client != NULL)
			server_status_client(fj->client);
		fj->last = t;
	}
}

/* Format job complete callback. */
static void
format_job_complete(struct job *job)
{
	struct format_job	*fj = job_get_data(job);
	struct evbuffer		*evb = job_get_event(job)->input;
	char			*line, *buf;
	size_t			 len;

	fj->job = NULL;

	buf = NULL;
	if ((line = evbuffer_readline(evb)) == NULL) {
		len = EVBUFFER_LENGTH(evb);
		buf = xmalloc(len + 1);
		if (len != 0)
			memcpy(buf, EVBUFFER_DATA(evb), len);
		buf[len] = '\0';
	} else
		buf = line;

	log_debug("%s: %p %s: %s", __func__, fj, fj->cmd, buf);

	if (*buf != '\0' || !fj->updated) {
		free(fj->out);
		fj->out = buf;
	} else
		free(buf);

	if (fj->status) {
		if (fj->client != NULL)
			server_status_client(fj->client);
		fj->status = 0;
	}
}

/* Find a job. */
static char *
format_job_get(struct format_expand_state *es, const char *cmd)
{
	struct format_tree		*ft = es->ft;
	struct format_job_tree		*jobs;
	struct format_job		 fj0, *fj;
	time_t				 t;
	char				*expanded;
	int				 force;
	struct format_expand_state	 next;

	if (ft->client == NULL)
		jobs = &format_jobs;
	else if (ft->client->jobs != NULL)
		jobs = ft->client->jobs;
	else {
		jobs = ft->client->jobs = xmalloc(sizeof *ft->client->jobs);
		RB_INIT(jobs);
	}

	fj0.tag = ft->tag;
	fj0.cmd = cmd;
	if ((fj = RB_FIND(format_job_tree, jobs, &fj0)) == NULL) {
		fj = xcalloc(1, sizeof *fj);
		fj->client = ft->client;
		fj->tag = ft->tag;
		fj->cmd = xstrdup(cmd);

		RB_INSERT(format_job_tree, jobs, fj);
	}

	format_copy_state(&next, es, FORMAT_EXPAND_NOJOBS);
	next.flags &= ~FORMAT_EXPAND_TIME;

	expanded = format_expand1(&next, cmd);
	if (fj->expanded == NULL || strcmp(expanded, fj->expanded) != 0) {
		free((void *)fj->expanded);
		fj->expanded = xstrdup(expanded);
		force = 1;
	} else
		force = (ft->flags & FORMAT_FORCE);

	t = time(NULL);
	if (force && fj->job != NULL)
	       job_free(fj->job);
	if (force || (fj->job == NULL && fj->last != t &&
	    (~ft->flags & FORMAT_JOBEVENT))) {
		fj->job = job_run(expanded, 0, NULL, NULL, NULL,
		    server_client_get_cwd(ft->client, NULL), format_job_update,
		    format_job_complete, NULL, fj, JOB_NOWAIT, -1, -1, -1,
		    -1);
		if (fj->job == NULL) {
			free(fj->out);
			xasprintf(&fj->out, "<'%s' didn't start>", fj->cmd);
		}
		fj->last = t;
		fj->updated = 0;
	} else if (fj->job != NULL && (t - fj->last) > 1 && fj->out == NULL)
		xasprintf(&fj->out, "<'%s' not ready>", fj->cmd);
	else if (fj->job == NULL) /* still on show, so the tidy keeps it */
		fj->last = t;
	free(expanded);

	if (ft->flags & FORMAT_STATUS)
		fj->status = 1;
	if (fj->out == NULL)
		return (xstrdup(""));
	return (format_expand1(&next, fj->out));
}

/* Remove old jobs. */
static void
format_job_tidy(struct format_job_tree *jobs, int force)
{
	struct format_job	*fj, *fj1;
	time_t			 now;

	now = time(NULL);
	RB_FOREACH_SAFE(fj, format_job_tree, jobs, fj1) {
		if (!force && (fj->last > now || now - fj->last < 3600))
			continue;
		RB_REMOVE(format_job_tree, jobs, fj);

		log_debug("%s: %s", __func__, fj->cmd);

		if (fj->job != NULL)
			job_free(fj->job);

		free((void *)fj->expanded);
		free((void *)fj->cmd);
		free(fj->out);

		free(fj);
	}
}

#ifdef _WIN32
/*
 * The conversions the C runtime's strftime accepts, each after %, an optional
 * # and an optional E or O. Any other ends the process.
 */
#define FORMAT_STRFTIME_CONVERSIONS "%ABCDFGHIMRSTUVWXYZabcdeghjmnprtuwxyz"

/* Report a format with an unknown conversion once, so its source is found. */
static void
format_strftime_report(const char *fmt)
{
	static char	*reported[64];
	static u_int	 nreported;
	u_int		 i;

	for (i = 0; i < nreported; i++) {
		if (strcmp(reported[i], fmt) == 0)
			return;
	}
	if (nreported == nitems(reported))
		return;
	reported[nreported++] = xstrdup(fmt);
	server_add_message("time format has a %% sequence strftime can't "
	    "expand, left as text: %s", fmt);
}
#endif

/* Work around needless -Wformat-nonliteral gcc warning. */
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
static size_t
format_strftime(char *s, size_t max, const char *fmt, const struct tm *tm)
{
#ifdef _WIN32
	const char	*cp, *end;
	char		*safe, *out;
	size_t		 n;
	int		 escaped = 0;

	/*
	 * Double the % of a sequence the C runtime doesn't know, so it is
	 * printed as written, as glibc does.
	 */
	safe = out = xmalloc(2 * strlen(fmt) + 1);
	for (cp = fmt; *cp != '\0'; cp++) {
		*out++ = *cp;
		if (*cp != '%')
			continue;
		end = cp + 1;
		if (*end == '#')
			end++;
		if (*end == 'E' || *end == 'O')
			end++;
		if (*end != '\0' &&
		    strchr(FORMAT_STRFTIME_CONVERSIONS, *end) != NULL) {
			memcpy(out, cp + 1, end - cp);
			out += end - cp;
			cp = end;
		} else {
			*out++ = '%';
			escaped = 1;
		}
	}
	*out = '\0';

	n = strftime(s, max, safe, tm);
	free(safe);
	if (escaped)
		format_strftime_report(fmt);
	return (n);
#else
	return (strftime(s, max, fmt, tm));
#endif
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

/* Tidy old jobs for all clients. */
void
format_tidy_jobs(void)
{
	struct client	*c;

	format_job_tidy(&format_jobs, 0);
	TAILQ_FOREACH(c, &clients, entry) {
		if (c->jobs != NULL)
			format_job_tidy(c->jobs, 0);
	}
}

/* Remove old jobs for client. */
void
format_lost_client(struct client *c)
{
	if (c->jobs != NULL)
		format_job_tidy(c->jobs, 1);
	free(c->jobs);
}

/* Wrapper for asprintf. */
static char * printflike(1, 2)
format_printf(const char *fmt, ...)
{
	va_list	 ap;
	char	*s;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	return (s);
}

/*
 * The table's callbacks return their value typed (struct format_text and the
 * rest, tmux.h). FORMAT_UNSET(type) is no value of that type here (no pane,
 * say); these make a value.
 */
#define FORMAT_UNSET(t) ((struct format_##t) { 0 })

static struct format_text
format_text(char *s)
{
	struct format_text	v = { s };

	return (v);
}

static struct format_number
format_number(long long n)
{
	struct format_number	v = { 1, n };

	return (v);
}

static struct format_flag
format_flag(int on)
{
	struct format_flag	v = { 1, on != 0 };

	return (v);
}

static struct format_time
format_time(const struct timeval *tv)
{
	struct format_time	v = { 1 };

	v.tv = *tv;
	return (v);
}

static struct format_pane
format_pane(u_int id)
{
	struct format_pane	v = { 1, id };

	return (v);
}

static struct format_tab
format_tab(u_int id)
{
	struct format_tab	v = { 1, id };

	return (v);
}

static struct format_session
format_session(u_int id)
{
	struct format_session	v = { 1, id };

	return (v);
}

/*
 * A typed value as #{...} shows it, as the callbacks printed it before they
 * were typed: a number in decimal, a flag 1 or 0, a time its seconds, ids as
 * tmux writes them (%1, @1, $1). NULL if there is no value. Takes the text.
 */
static char *
format_value_text(struct format_value *fv)
{
	switch (fv->type) {
	case FORMAT_VALUE_TEXT:
		return (fv->u.text.s);
	case FORMAT_VALUE_NUMBER:
		if (!fv->u.number.set)
			return (NULL);
		return (format_printf("%lld", fv->u.number.n));
	case FORMAT_VALUE_FLAG:
		if (!fv->u.flag.set)
			return (NULL);
		return (xstrdup(fv->u.flag.on ? "1" : "0"));
	case FORMAT_VALUE_TIME:
		if (!fv->u.time.set)
			return (NULL);
		return (format_printf("%lld", (long long)fv->u.time.tv.tv_sec));
	case FORMAT_VALUE_PANE:
		if (!fv->u.pane.set)
			return (NULL);
		return (format_printf("%%%u", fv->u.pane.id));
	case FORMAT_VALUE_TAB:
		if (!fv->u.tab.set)
			return (NULL);
		return (format_printf("@%u", fv->u.tab.id));
	case FORMAT_VALUE_SESSION:
		if (!fv->u.session.set)
			return (NULL);
		return (format_printf("$%u", fv->u.session.id));
	}
	return (NULL);
}

/* Callback for host. */
static struct format_text
format_cb_host(__unused struct format_tree *ft)
{
	char host[HOST_NAME_MAX + 1];

	if (gethostname(host, sizeof host) != 0)
		return (format_text(xstrdup("")));
	return (format_text(xstrdup(host)));
}

/* Callback for host_short. */
static struct format_text
format_cb_host_short(__unused struct format_tree *ft)
{
	char host[HOST_NAME_MAX + 1], *cp;

	if (gethostname(host, sizeof host) != 0)
		return (format_text(xstrdup("")));
	if ((cp = strchr(host, '.')) != NULL)
		*cp = '\0';
	return (format_text(xstrdup(host)));
}

/* Callback for pid. */
static struct format_number
format_cb_pid(__unused struct format_tree *ft)
{
	return (format_number((long)getpid()));
}

/* Callback for session_attached_list. */
static struct format_text
format_cb_session_attached_list(struct format_tree *ft)
{
	struct session	*s = ft->s;
	struct client	*loop;
	struct evbuffer	*buffer;
	int		 size;
	char		*value = NULL;

	if (s == NULL)
		return (FORMAT_UNSET(text));

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(loop, &clients, entry) {
		if (loop->session == s) {
			if (EVBUFFER_LENGTH(buffer) > 0)
				evbuffer_add(buffer, ",", 1);
			evbuffer_add_printf(buffer, "%s", loop->name);
		}
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for server_restore. */
static struct format_text
format_cb_server_restore(__unused struct format_tree *ft)
{
	return (format_text(session_set_restore_status()));
}

/* Callback for session_alert. */
static struct format_text
format_cb_session_alert(struct format_tree *ft)
{
	struct session	*s = ft->s;
	struct winlink	*wl;
	char		 alerts[1024];
	int		 alerted = 0;

	if (s == NULL)
		return (FORMAT_UNSET(text));

	*alerts = '\0';
	RB_FOREACH(wl, winlinks, &s->windows) {
		if ((wl->flags & WINLINK_ALERTFLAGS) == 0)
			continue;
		if (~alerted & wl->flags & WINLINK_ACTIVITY) {
			strlcat(alerts, "#", sizeof alerts);
			alerted |= WINLINK_ACTIVITY;
		}
		if (~alerted & wl->flags & WINLINK_BELL) {
			strlcat(alerts, "!", sizeof alerts);
			alerted |= WINLINK_BELL;
		}
		if (~alerted & wl->flags & WINLINK_SILENCE) {
			strlcat(alerts, "~", sizeof alerts);
			alerted |= WINLINK_SILENCE;
		}
	}
	return (format_text(xstrdup(alerts)));
}

/* Callback for session_alerts. */
static struct format_text
format_cb_session_alerts(struct format_tree *ft)
{
	struct session	*s = ft->s;
	struct winlink	*wl;
	char		 alerts[1024], tmp[16];

	if (s == NULL)
		return (FORMAT_UNSET(text));

	*alerts = '\0';
	RB_FOREACH(wl, winlinks, &s->windows) {
		if ((wl->flags & WINLINK_ALERTFLAGS) == 0)
			continue;
		xsnprintf(tmp, sizeof tmp, "%u", wl->idx);

		if (*alerts != '\0')
			strlcat(alerts, ",", sizeof alerts);
		strlcat(alerts, tmp, sizeof alerts);
		if (wl->flags & WINLINK_ACTIVITY)
			strlcat(alerts, "#", sizeof alerts);
		if (wl->flags & WINLINK_BELL)
			strlcat(alerts, "!", sizeof alerts);
		if (wl->flags & WINLINK_SILENCE)
			strlcat(alerts, "~", sizeof alerts);
	}
	return (format_text(xstrdup(alerts)));
}

/* Callback for session_stack. */
static struct format_text
format_cb_session_stack(struct format_tree *ft)
{
	struct session	*s = ft->s;
	struct winlink	*wl;
	char		 result[1024], tmp[16];

	if (s == NULL)
		return (FORMAT_UNSET(text));

	xsnprintf(result, sizeof result, "%u", s->curw->idx);
	TAILQ_FOREACH(wl, &s->lastw, sentry) {
		xsnprintf(tmp, sizeof tmp, "%u", wl->idx);

		if (*result != '\0')
			strlcat(result, ",", sizeof result);
		strlcat(result, tmp, sizeof result);
	}
	return (format_text(xstrdup(result)));
}

/* Callback for tab_stack_index. */
static struct format_number
format_cb_tab_stack_index(struct format_tree *ft)
{
	struct session	*s;
	struct winlink	*wl;
	u_int		 idx;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(number));
	s = ft->wl->session;

	idx = 0;
	TAILQ_FOREACH(wl, &s->lastw, sentry) {
		idx++;
		if (wl == ft->wl)
			break;
	}
	if (wl == NULL)
		return (format_number(0));
	return (format_number(idx));
}

/* Callback for tab_linked_sessions_list. */
static struct format_text
format_cb_tab_linked_sessions_list(struct format_tree *ft)
{
	struct window	*w;
	struct winlink	*wl;
	struct evbuffer	*buffer;
	int		 size;
	char		*value = NULL;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(text));
	w = ft->wl->window;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(wl, &w->winlinks, wentry) {
		if (EVBUFFER_LENGTH(buffer) > 0)
			evbuffer_add(buffer, ",", 1);
		evbuffer_add_printf(buffer, "%s", wl->session->name);
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for tab_active_sessions. */
static struct format_number
format_cb_tab_active_sessions(struct format_tree *ft)
{
	struct window	*w;
	struct winlink	*wl;
	u_int		 n = 0;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(number));
	w = ft->wl->window;

	TAILQ_FOREACH(wl, &w->winlinks, wentry) {
		if (wl->session->curw == wl)
			n++;
	}

	return (format_number(n));
}

/* Callback for tab_active_sessions_list. */
static struct format_text
format_cb_tab_active_sessions_list(struct format_tree *ft)
{
	struct window	*w;
	struct winlink	*wl;
	struct evbuffer	*buffer;
	int		 size;
	char		*value = NULL;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(text));
	w = ft->wl->window;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(wl, &w->winlinks, wentry) {
		if (wl->session->curw == wl) {
			if (EVBUFFER_LENGTH(buffer) > 0)
				evbuffer_add(buffer, ",", 1);
			evbuffer_add_printf(buffer, "%s", wl->session->name);
		}
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for tab_active_clients. */
static struct format_number
format_cb_tab_active_clients(struct format_tree *ft)
{
	struct window	*w;
	struct client	*loop;
	struct session	*client_session;
	u_int		 n = 0;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(number));
	w = ft->wl->window;

	TAILQ_FOREACH(loop, &clients, entry) {
		client_session = loop->session;
		if (client_session == NULL)
			continue;

		if (w == client_session->curw->window)
			n++;
	}

	return (format_number(n));
}

/* Callback for tab_active_clients_list. */
static struct format_text
format_cb_tab_active_clients_list(struct format_tree *ft)
{
	struct window	*w;
	struct client	*loop;
	struct session	*client_session;
	struct evbuffer	*buffer;
	int		 size;
	char		*value = NULL;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(text));
	w = ft->wl->window;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(loop, &clients, entry) {
		client_session = loop->session;
		if (client_session == NULL)
			continue;

		if (w == client_session->curw->window) {
			if (EVBUFFER_LENGTH(buffer) > 0)
				evbuffer_add(buffer, ",", 1);
			evbuffer_add_printf(buffer, "%s", loop->name);
		}
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for tab_layout. */
static struct format_text
format_cb_tab_layout(struct format_tree *ft)
{
	struct window	*w = ft->w;

	if (w == NULL)
		return (FORMAT_UNSET(text));

	if (w->saved_layout_root != NULL)
		return (format_text(layout_dump(w->saved_layout_root)));
	return (format_text(layout_dump(w->layout_root)));
}

/* Callback for tab_visible_layout. */
static struct format_text
format_cb_tab_visible_layout(struct format_tree *ft)
{
	struct window	*w = ft->w;

	if (w == NULL)
		return (FORMAT_UNSET(text));

	return (format_text(layout_dump(w->layout_root)));
}

/* Callback for pane_start_command. */
static struct format_text
format_cb_pane_start_command(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	return (format_text(cmd_stringify_argv(wp->argc, wp->argv)));
}

/* Callback for pane_start_path. */
static struct format_text
format_cb_pane_start_path(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	if (wp->cwd == NULL)
		return (format_text(xstrdup("")));
	return (format_text(xstrdup(wp->cwd)));
}

/* Callback for pane_current_command. */
static struct format_text
format_cb_pane_current_command(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	char			*cmd, *value;

	if (wp == NULL || wp->shell == NULL)
		return (FORMAT_UNSET(text));

#ifdef _WIN32
	cmd = win32_pane_command_kept(wp->pid);
#else
	cmd = osdep_get_name(wp->fd, wp->tty);
#endif
	if (cmd == NULL || *cmd == '\0') {
		free(cmd);
		cmd = cmd_stringify_argv(wp->argc, wp->argv);
		if (cmd == NULL || *cmd == '\0') {
			free(cmd);
			cmd = xstrdup(wp->shell);
		}
	}
	value = parse_window_name(cmd);
	free(cmd);
	return (format_text(value));
}

/* Callback for pane_current_path. */
static struct format_text
format_cb_pane_current_path(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	char			*cwd;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	cwd = osdep_get_cwd(wp->fd);
#ifdef _WIN32
	/*
	 * No process cwd on Windows (see osdep-windows.c): use the folder the
	 * pane reported with OSC 7, file://HOST/D:/x -> D:/x.
	 */
	if (cwd == NULL && wp->base.path != NULL) {
		const char *p = wp->base.path;

		if (strncmp(p, "file://", 7) == 0 &&
		    (p = strchr(p + 7, '/')) != NULL)
			p++;
		if (*p != '\0')
			return (format_text(xstrdup(p)));
	}
#endif
	if (cwd == NULL)
		return (FORMAT_UNSET(text));
	return (format_text(xstrdup(cwd)));
}

/* Callback for history_bytes. */
static struct format_number
format_cb_history_bytes(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct grid		*gd;
	struct grid_line	*gl;
	size_t			 size = 0;
	u_int			 i;

	if (wp == NULL)
		return (FORMAT_UNSET(number));
	gd = wp->base.grid;

	for (i = 0; i < gd->hsize + gd->sy; i++) {
		gl = grid_get_line(gd, i);
		size += gl->cellsize * sizeof *gl->celldata;
		size += gl->extdsize * sizeof *gl->extddata;
	}
	size += (gd->hsize + gd->sy) * sizeof *gl;

	return (format_number(size));
}

/* Callback for history_all_bytes. */
static struct format_text
format_cb_history_all_bytes(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct grid		*gd;
	struct grid_line	*gl;
	u_int			 i, lines, cells = 0, extended_cells = 0;
	char			*value;

	if (wp == NULL)
		return (FORMAT_UNSET(text));
	gd = wp->base.grid;

	lines = gd->hsize + gd->sy;
	for (i = 0; i < lines; i++) {
		gl = grid_get_line(gd, i);
		cells += gl->cellsize;
		extended_cells += gl->extdsize;
	}

	xasprintf(&value, "%u,%zu,%u,%zu,%u,%zu", lines,
	    lines * sizeof *gl, cells, cells * sizeof *gl->celldata,
	    extended_cells, extended_cells * sizeof *gl->extddata);
	return (format_text(value));
}

/* Callback for pane_tabs. */
static struct format_text
format_cb_pane_tabs(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct evbuffer		*buffer;
	u_int			 i;
	int			 size;
	char			*value = NULL;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	for (i = 0; i < wp->base.grid->sx; i++) {
		if (!bit_test(wp->base.tabs, i))
			continue;

		if (EVBUFFER_LENGTH(buffer) > 0)
			evbuffer_add(buffer, ",", 1);
		evbuffer_add_printf(buffer, "%u", i);
	}
	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for pane_fg. */
static struct format_text
format_cb_pane_fg(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct grid_cell	 gc;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	tty_default_colours(&gc, wp);
	return (format_text(xstrdup(colour_tostring(gc.fg))));
}

/* Callback for pane_bg. */
static struct format_text
format_cb_pane_bg(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct grid_cell	 gc;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	tty_default_colours(&gc, wp);
	return (format_text(xstrdup(colour_tostring(gc.bg))));
}

/* Callback for session_group_list. */
static struct format_text
format_cb_session_group_list(struct format_tree *ft)
{
	struct session		*s = ft->s;
	struct session_group	*sg;
	struct session		*loop;
	struct evbuffer		*buffer;
	int			 size;
	char			*value = NULL;

	if (s == NULL)
		return (FORMAT_UNSET(text));
	sg = session_group_contains(s);
	if (sg == NULL)
		return (FORMAT_UNSET(text));

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(loop, &sg->sessions, gentry) {
		if (EVBUFFER_LENGTH(buffer) > 0)
			evbuffer_add(buffer, ",", 1);
		evbuffer_add_printf(buffer, "%s", loop->name);
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for session_group_attached_list. */
static struct format_text
format_cb_session_group_attached_list(struct format_tree *ft)
{
	struct session		*s = ft->s, *client_session, *session_loop;
	struct session_group	*sg;
	struct client		*loop;
	struct evbuffer		*buffer;
	int			 size;
	char			*value = NULL;

	if (s == NULL)
		return (FORMAT_UNSET(text));
	sg = session_group_contains(s);
	if (sg == NULL)
		return (FORMAT_UNSET(text));

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	TAILQ_FOREACH(loop, &clients, entry) {
		client_session = loop->session;
		if (client_session == NULL)
			continue;
		TAILQ_FOREACH(session_loop, &sg->sessions, gentry) {
			if (session_loop == client_session){
				if (EVBUFFER_LENGTH(buffer) > 0)
					evbuffer_add(buffer, ",", 1);
				evbuffer_add_printf(buffer, "%s", loop->name);
			}
		}
	}

	if ((size = EVBUFFER_LENGTH(buffer)) != 0)
		xasprintf(&value, "%.*s", size, EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	return (format_text(value));
}

/* Callback for pane_in_mode. */
static struct format_number
format_cb_pane_in_mode(struct format_tree *ft)
{
	struct window_pane		*wp = ft->wp;
	u_int				 n = 0;
	struct window_mode_entry	*wme;

	if (wp == NULL)
		return (FORMAT_UNSET(number));

	TAILQ_FOREACH(wme, &wp->modes, entry)
		n++;
	return (format_number(n));
}

/* Callback for pane_at_top. */
static struct format_flag
format_cb_pane_at_top(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct window		*w;
	int			 status, flag;

	if (wp == NULL)
		return (FORMAT_UNSET(flag));
	w = wp->window;

	status = options_get_number(w->options, "pane-border-status");
	if (status == PANE_STATUS_TOP)
		flag = (wp->yoff == 1);
	else
		flag = (wp->yoff == 0);
	return (format_flag(flag));
}

/* Callback for pane_at_bottom. */
static struct format_flag
format_cb_pane_at_bottom(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct window		*w;
	int			 status, flag;

	if (wp == NULL)
		return (FORMAT_UNSET(flag));
	w = wp->window;

	status = options_get_number(w->options, "pane-border-status");
	if (status == PANE_STATUS_BOTTOM)
		flag = (wp->yoff + wp->sy == w->sy - 1);
	else
		flag = (wp->yoff + wp->sy == w->sy);
	return (format_flag(flag));
}

/* Callback for cursor_character. */
static struct format_text
format_cb_cursor_character(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	struct grid_cell	 gc;
	char			*value = NULL;

	if (wp == NULL)
		return (FORMAT_UNSET(text));

	grid_view_get_cell(wp->base.grid, wp->base.cx, wp->base.cy, &gc);
	if (~gc.flags & GRID_FLAG_PADDING)
		xasprintf(&value, "%.*s", (int)gc.data.size, gc.data.data);
	return (format_text(value));
}

/* Callback for cursor_colour. */
static struct format_text
format_cb_cursor_colour(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp == NULL || wp->screen == NULL)
		return (FORMAT_UNSET(text));

	if (wp->screen->ccolour != -1)
		return (format_text(xstrdup(colour_tostring(wp->screen->ccolour))));
	return (format_text(xstrdup(colour_tostring(wp->screen->default_ccolour))));
}

/* Callback for mouse_word. */
static struct format_text
format_cb_mouse_word(struct format_tree *ft)
{
	struct window_pane	*wp;
	struct grid		*gd;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(text));
	wp = cmd_mouse_pane(&ft->m, NULL, NULL);
	if (wp == NULL)
		return (FORMAT_UNSET(text));
	if (cmd_mouse_at(wp, &ft->m, &x, &y, 0) != 0)
		return (FORMAT_UNSET(text));

	if (!TAILQ_EMPTY(&wp->modes)) {
		if (window_pane_mode(wp) != WINDOW_PANE_NO_MODE)
			return (format_text(window_copy_get_word(wp, x, y)));
		return (FORMAT_UNSET(text));
	}
	gd = wp->base.grid;
	return (format_text(format_grid_word(gd, x, gd->hsize + y)));
}

/* Callback for mouse_hyperlink. */
static struct format_text
format_cb_mouse_hyperlink(struct format_tree *ft)
{
	struct window_pane	*wp;
	struct grid		*gd;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(text));
	wp = cmd_mouse_pane(&ft->m, NULL, NULL);
	if (wp == NULL)
		return (FORMAT_UNSET(text));
	if (cmd_mouse_at(wp, &ft->m, &x, &y, 0) != 0)
		return (FORMAT_UNSET(text));

	if (!TAILQ_EMPTY(&wp->modes)) {
		if (window_pane_mode(wp) != WINDOW_PANE_NO_MODE)
			return (format_text(window_copy_get_hyperlink(wp, x, y)));
		return (FORMAT_UNSET(text));
	}
	gd = wp->base.grid;
	return (format_text(format_grid_hyperlink(gd, x, gd->hsize + y, wp->screen)));
}

/* Callback for mouse_line. */
static struct format_text
format_cb_mouse_line(struct format_tree *ft)
{
	struct window_pane	*wp;
	struct grid		*gd;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(text));
	wp = cmd_mouse_pane(&ft->m, NULL, NULL);
	if (wp == NULL)
		return (FORMAT_UNSET(text));
	if (cmd_mouse_at(wp, &ft->m, &x, &y, 0) != 0)
		return (FORMAT_UNSET(text));

	if (!TAILQ_EMPTY(&wp->modes)) {
		if (window_pane_mode(wp) != WINDOW_PANE_NO_MODE)
			return (format_text(window_copy_get_line(wp, y)));
		return (FORMAT_UNSET(text));
	}
	gd = wp->base.grid;
	return (format_text(format_grid_line(gd, gd->hsize + y)));
}

/* Callback for mouse_status_line. */
static struct format_number
format_cb_mouse_status_line(struct format_tree *ft)
{
	u_int	 y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(number));
	if (ft->c == NULL || (~ft->c->tty.flags & TTY_STARTED))
		return (FORMAT_UNSET(number));

	if (ft->m.statusat == 0 && ft->m.y < ft->m.statuslines) {
		y = ft->m.y;
	} else if (ft->m.statusat > 0 && ft->m.y >= (u_int)ft->m.statusat) {
		y = ft->m.y - ft->m.statusat;
	} else
		return (FORMAT_UNSET(number));
	return (format_number(y));
}

/* Callback for mouse_status_range. */
static struct format_text
format_cb_mouse_status_range(struct format_tree *ft)
{
	struct style_range	*sr;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(text));
	if (ft->c == NULL || (~ft->c->tty.flags & TTY_STARTED))
		return (FORMAT_UNSET(text));

	if (ft->m.statusat == 0 && ft->m.y < ft->m.statuslines) {
		x = ft->m.x;
		y = ft->m.y;
	} else if (ft->m.statusat > 0 && ft->m.y >= (u_int)ft->m.statusat) {
		x = ft->m.x;
		y = ft->m.y - ft->m.statusat;
	} else
		return (FORMAT_UNSET(text));

	sr = status_get_range(ft->c, x, y);
	if (sr == NULL)
		return (FORMAT_UNSET(text));
	switch (sr->type) {
	case STYLE_RANGE_NONE:
		return (FORMAT_UNSET(text));
	case STYLE_RANGE_LEFT:
		return (format_text(xstrdup("left")));
	case STYLE_RANGE_RIGHT:
		return (format_text(xstrdup("right")));
	case STYLE_RANGE_PANE:
		return (format_text(xstrdup("pane")));
	case STYLE_RANGE_WINDOW:
		return (format_text(xstrdup("window")));
	case STYLE_RANGE_SESSION:
		return (format_text(xstrdup("session")));
	case STYLE_RANGE_USER:
		return (format_text(xstrdup(sr->string)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for alternate_on. */
static struct format_flag
format_cb_alternate_on(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.saved_grid != NULL)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for alternate_saved_x. */
static struct format_number
format_cb_alternate_saved_x(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.saved_cx));
	return (FORMAT_UNSET(number));
}

/* Callback for alternate_saved_y. */
static struct format_number
format_cb_alternate_saved_y(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.saved_cy));
	return (FORMAT_UNSET(number));
}

/* Callback for buffer_name. */
static struct format_text
format_cb_buffer_name(struct format_tree *ft)
{
	if (ft->pb != NULL)
		return (format_text(xstrdup(paste_buffer_name(ft->pb))));
	return (FORMAT_UNSET(text));
}

/* Callback for buffer_sample. */
static struct format_text
format_cb_buffer_sample(struct format_tree *ft)
{
	if (ft->pb != NULL)
		return (format_text(paste_make_sample(ft->pb)));
	return (FORMAT_UNSET(text));
}

/* Callback for buffer_full. */
static struct format_text
format_cb_buffer_full(struct format_tree *ft)
{
	size_t		 size;
	const char	*s;

	if (ft->pb != NULL) {
		s = paste_buffer_data(ft->pb, &size);
		if (s != NULL)
			return (format_text(xstrndup(s, size)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for buffer_size. */
static struct format_number
format_cb_buffer_size(struct format_tree *ft)
{
	size_t	size;

	if (ft->pb != NULL) {
		paste_buffer_data(ft->pb, &size);
		return (format_number(size));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for client_cell_height. */
static struct format_number
format_cb_client_cell_height(struct format_tree *ft)
{
	if (ft->c != NULL && (ft->c->tty.flags & TTY_STARTED))
		return (format_number(ft->c->tty.ypixel));
	return (FORMAT_UNSET(number));
}

/* Callback for client_cell_width. */
static struct format_number
format_cb_client_cell_width(struct format_tree *ft)
{
	if (ft->c != NULL && (ft->c->tty.flags & TTY_STARTED))
		return (format_number(ft->c->tty.xpixel));
	return (FORMAT_UNSET(number));
}

/* Callback for client_control_mode. */
static struct format_flag
format_cb_client_control_mode(struct format_tree *ft)
{
	if (ft->c != NULL) {
		if (ft->c->flags & CLIENT_CONTROL)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for client_discarded. */
static struct format_number
format_cb_client_discarded(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_number(ft->c->discarded));
	return (FORMAT_UNSET(number));
}

/* Callback for client_flags. */
static struct format_text
format_cb_client_flags(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(server_client_get_flags(ft->c))));
	return (FORMAT_UNSET(text));
}

/* Callback for client_height. */
static struct format_number
format_cb_client_height(struct format_tree *ft)
{
	if (ft->c != NULL && (ft->c->tty.flags & TTY_STARTED))
		return (format_number(ft->c->tty.sy));
	return (FORMAT_UNSET(number));
}

/* Callback for client_key_table. */
static struct format_text
format_cb_client_key_table(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(ft->c->keytable->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_last_session. */
static struct format_text
format_cb_client_last_session(struct format_tree *ft)
{
	if (ft->c != NULL &&
	    ft->c->last_session != NULL &&
	    session_alive(ft->c->last_session))
		return (format_text(xstrdup(ft->c->last_session->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_name. */
static struct format_text
format_cb_client_name(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(ft->c->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_pid. */
static struct format_number
format_cb_client_pid(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_number((long)ft->c->pid));
	return (FORMAT_UNSET(number));
}

/* Callback for client_prefix. */
static struct format_flag
format_cb_client_prefix(struct format_tree *ft)
{
	const char	*name;

	if (ft->c != NULL) {
		name = server_client_get_key_table(ft->c);
		if (strcmp(ft->c->keytable->name, name) == 0)
			return (format_flag(0));
		return (format_flag(1));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for client_readonly. */
static struct format_flag
format_cb_client_readonly(struct format_tree *ft)
{
	if (ft->c != NULL) {
		if (ft->c->flags & CLIENT_READONLY)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for client_session. */
static struct format_text
format_cb_client_session(struct format_tree *ft)
{
	if (ft->c != NULL && ft->c->session != NULL)
		return (format_text(xstrdup(ft->c->session->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_termfeatures. */
static struct format_text
format_cb_client_termfeatures(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(tty_get_features(ft->c->term_features))));
	return (FORMAT_UNSET(text));
}

/* Callback for client_termname. */
static struct format_text
format_cb_client_termname(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(ft->c->term_name)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_termtype. */
static struct format_text
format_cb_client_termtype(struct format_tree *ft)
{
	if (ft->c != NULL) {
		if (ft->c->term_type == NULL)
			return (format_text(xstrdup("")));
		return (format_text(xstrdup(ft->c->term_type)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for client_tty. */
static struct format_text
format_cb_client_tty(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_text(xstrdup(ft->c->ttyname)));
	return (FORMAT_UNSET(text));
}

/* Callback for client_uid. */
static struct format_number
format_cb_client_uid(struct format_tree *ft)
{
	uid_t	uid;

	if (ft->c != NULL) {
		uid = proc_get_peer_uid(ft->c->peer);
		if (uid != (uid_t)-1)
			return (format_number((long)uid));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for client_user. */
static struct format_text
format_cb_client_user(struct format_tree *ft)
{
	uid_t		 uid;
	struct passwd	*pw;

	if (ft->c != NULL) {
		uid = proc_get_peer_uid(ft->c->peer);
		if (uid != (uid_t)-1 && (pw = getpwuid(uid)) != NULL)
			return (format_text(xstrdup(pw->pw_name)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for client_utf8. */
static struct format_flag
format_cb_client_utf8(struct format_tree *ft)
{
	if (ft->c != NULL) {
		if (ft->c->flags & CLIENT_UTF8)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for client_width. */
static struct format_number
format_cb_client_width(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_number(ft->c->tty.sx));
	return (FORMAT_UNSET(number));
}

/* Callback for client_written. */
static struct format_number
format_cb_client_written(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_number(ft->c->written));
	return (FORMAT_UNSET(number));
}

/* Callback for client_theme. */
static struct format_text
format_cb_client_theme(struct format_tree *ft)
{
	if (ft->c != NULL) {
		switch (ft->c->theme) {
		case THEME_DARK:
			return (format_text(xstrdup("dark")));
		case THEME_LIGHT:
			return (format_text(xstrdup("light")));
		case THEME_UNKNOWN:
			return (FORMAT_UNSET(text));
		}
	}
	return (FORMAT_UNSET(text));
}

/* Callback for config_files. */
static struct format_text
format_cb_config_files(__unused struct format_tree *ft)
{
	char	*s = NULL;
	size_t	 slen = 0;
	u_int	 i;
	size_t	 n;

	for (i = 0; i < cfg_nfiles; i++) {
		n = strlen(cfg_files[i]) + 1;
		s = xrealloc(s, slen + n + 1);
		slen += xsnprintf(s + slen, n + 1, "%s,", cfg_files[i]);
	}
	if (s == NULL)
		return (format_text(xstrdup("")));
	s[slen - 1] = '\0';
	return (format_text(s));
}

/* Callback for cursor_flag. */
static struct format_flag
format_cb_cursor_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_CURSOR)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for cursor_shape. */
static struct format_text
format_cb_cursor_shape(struct format_tree *ft)
{
	if (ft->wp != NULL && ft->wp->screen != NULL) {
		switch (ft->wp->screen->cstyle) {
		case SCREEN_CURSOR_BLOCK:
			return (format_text(xstrdup("block")));
		case SCREEN_CURSOR_UNDERLINE:
			return (format_text(xstrdup("underline")));
		case SCREEN_CURSOR_BAR:
			return (format_text(xstrdup("bar")));
		default:
			return (format_text(xstrdup("default")));
		}
	}
	return (FORMAT_UNSET(text));
}

/* Callback for cursor_very_visible. */
static struct format_flag
format_cb_cursor_very_visible(struct format_tree *ft)
{
	if (ft->wp != NULL && ft->wp->screen != NULL) {
		if (ft->wp->screen->mode & MODE_CURSOR_VERY_VISIBLE)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for cursor_x. */
static struct format_number
format_cb_cursor_x(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.cx));
	return (FORMAT_UNSET(number));
}

/* Callback for cursor_y. */
static struct format_number
format_cb_cursor_y(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.cy));
	return (FORMAT_UNSET(number));
}

/* Callback for cursor_blinking. */
static struct format_flag
format_cb_cursor_blinking(struct format_tree *ft)
{
	if (ft->wp != NULL && ft->wp->screen != NULL) {
		if (ft->wp->screen->mode & MODE_CURSOR_BLINKING)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for history_limit. */
static struct format_number
format_cb_history_limit(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.grid->hlimit));
	return (FORMAT_UNSET(number));
}

/* Callback for history_size. */
static struct format_number
format_cb_history_size(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.grid->hsize));
	return (FORMAT_UNSET(number));
}

/* Callback for insert_flag. */
static struct format_flag
format_cb_insert_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_INSERT)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for keypad_cursor_flag. */
static struct format_flag
format_cb_keypad_cursor_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_KCURSOR)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for keypad_flag. */
static struct format_flag
format_cb_keypad_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_KKEYPAD)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for loop_last_flag. */
static struct format_flag
format_cb_loop_last_flag(struct format_tree *ft)
{
	if (ft->flags & FORMAT_LAST)
		return (format_flag(1));
	return (format_flag(0));
}

/* Callback for mouse_all_flag. */
static struct format_flag
format_cb_mouse_all_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_MOUSE_ALL)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_any_flag. */
static struct format_flag
format_cb_mouse_any_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & ALL_MOUSE_MODES)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_button_flag. */
static struct format_flag
format_cb_mouse_button_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_MOUSE_BUTTON)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_pane. */
static struct format_pane
format_cb_mouse_pane(struct format_tree *ft)
{
	struct window_pane	*wp;

	if (ft->m.valid) {
		wp = cmd_mouse_pane(&ft->m, NULL, NULL);
		if (wp != NULL)
			return (format_pane(wp->id));
		return (FORMAT_UNSET(pane));
	}
	return (FORMAT_UNSET(pane));
}

/* Callback for mouse_sgr_flag. */
static struct format_flag
format_cb_mouse_sgr_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_MOUSE_SGR)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_standard_flag. */
static struct format_flag
format_cb_mouse_standard_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_MOUSE_STANDARD)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_utf8_flag. */
static struct format_flag
format_cb_mouse_utf8_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_MOUSE_UTF8)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for mouse_x. */
static struct format_number
format_cb_mouse_x(struct format_tree *ft)
{
	struct window_pane	*wp;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(number));
	wp = cmd_mouse_pane(&ft->m, NULL, NULL);
	if (wp != NULL && cmd_mouse_at(wp, &ft->m, &x, &y, 0) == 0)
		return (format_number(x));
	if (ft->c != NULL && (ft->c->tty.flags & TTY_STARTED)) {
		if (ft->m.statusat == 0 && ft->m.y < ft->m.statuslines)
			return (format_number(ft->m.x));
		if (ft->m.statusat > 0 && ft->m.y >= (u_int)ft->m.statusat)
			return (format_number(ft->m.x));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for mouse_y. */
static struct format_number
format_cb_mouse_y(struct format_tree *ft)
{
	struct window_pane	*wp;
	u_int			 x, y;

	if (!ft->m.valid)
		return (FORMAT_UNSET(number));
	wp = cmd_mouse_pane(&ft->m, NULL, NULL);
	if (wp != NULL && cmd_mouse_at(wp, &ft->m, &x, &y, 0) == 0)
		return (format_number(y));
	if (ft->c != NULL && (ft->c->tty.flags & TTY_STARTED)) {
		if (ft->m.statusat == 0 && ft->m.y < ft->m.statuslines)
			return (format_number(ft->m.y));
		if (ft->m.statusat > 0 && ft->m.y >= (u_int)ft->m.statusat)
			return (format_number(ft->m.y - ft->m.statusat));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for next_session_id. */
static struct format_session
format_cb_next_session_id(__unused struct format_tree *ft)
{
	return (format_session(next_session_id));
}

/* Callback for origin_flag. */
static struct format_flag
format_cb_origin_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_ORIGIN)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for synchronized_output_flag. */
static struct format_flag
format_cb_synchronized_output_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_SYNC)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_active. */
static struct format_flag
format_cb_pane_active(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp == ft->wp->window->active)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_at_left. */
static struct format_flag
format_cb_pane_at_left(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->xoff == 0)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_at_right. */
static struct format_flag
format_cb_pane_at_right(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->xoff + ft->wp->sx == ft->wp->window->sx)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_bottom. */
static struct format_number
format_cb_pane_bottom(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->yoff + ft->wp->sy - 1));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_closing. */
static struct format_flag
format_cb_pane_closing(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->flags & PANE_CLOSING)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_closing. */
static struct format_flag
format_cb_tab_closing(struct format_tree *ft)
{
	if (ft->w != NULL) {
		if (window_closing(ft->w))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_dead. */
static struct format_flag
format_cb_pane_dead(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp != NULL) {
		if (wp->fd == -1 && (wp->flags & PANE_STATUSREADY))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_dead_signal. */
static struct format_text
format_cb_pane_dead_signal(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;
	const char		*name;

	if (wp != NULL) {
		if ((wp->flags & PANE_STATUSREADY) && WIFSIGNALED(wp->status)) {
			name = sig2name(WTERMSIG(wp->status));
			return (format_text(format_printf("%s", name)));
		}
		return (FORMAT_UNSET(text));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for pane_dead_status. */
static struct format_number
format_cb_pane_dead_status(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp != NULL) {
		if ((wp->flags & PANE_STATUSREADY) && WIFEXITED(wp->status))
			return (format_number(WEXITSTATUS(wp->status)));
		return (FORMAT_UNSET(number));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for pane_dead_time. */
static struct format_time
format_cb_pane_dead_time(struct format_tree *ft)
{
	struct window_pane	*wp = ft->wp;

	if (wp != NULL) {
		if (wp->flags & PANE_STATUSDRAWN)
			return (format_time(&wp->dead_time));
		return (FORMAT_UNSET(time));
	}
	return (FORMAT_UNSET(time));
}

/* Callback for pane_format. */
static struct format_flag
format_cb_pane_format(struct format_tree *ft)
{
	if (ft->type == FORMAT_TYPE_PANE)
		return (format_flag(1));
	return (format_flag(0));
}

/* Callback for pane_height. */
static struct format_number
format_cb_pane_height(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->sy));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_id. */
static struct format_pane
format_cb_pane_id(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_pane(ft->wp->id));
	return (FORMAT_UNSET(pane));
}

/* Callback for pane_index. */
static struct format_number
format_cb_pane_index(struct format_tree *ft)
{
	u_int	idx;

	if (ft->wp != NULL && window_pane_index(ft->wp, &idx) == 0)
		return (format_number(idx));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_input_off. */
static struct format_flag
format_cb_pane_input_off(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->flags & PANE_INPUTOFF)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_unseen_changes. */
static struct format_flag
format_cb_pane_unseen_changes(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->flags & PANE_UNSEENCHANGES)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_key_mode. */
static struct format_text
format_cb_pane_key_mode(struct format_tree *ft)
{
	if (ft->wp != NULL && ft->wp->screen != NULL) {
		switch (ft->wp->screen->mode & EXTENDED_KEY_MODES) {
		case MODE_KEYS_EXTENDED:
			return (format_text(xstrdup("Ext 1")));
		case MODE_KEYS_EXTENDED_2:
			return (format_text(xstrdup("Ext 2")));
		default:
			return (format_text(xstrdup("VT10x")));
		}
	}
	return (FORMAT_UNSET(text));
}

/* Callback for pane_last. */
static struct format_flag
format_cb_pane_last(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp == TAILQ_FIRST(&ft->wp->window->last_panes))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_left. */
static struct format_number
format_cb_pane_left(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->xoff));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_marked. */
static struct format_flag
format_cb_pane_marked(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (server_check_marked() && marked_pane.wp == ft->wp)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_marked_set. */
static struct format_flag
format_cb_pane_marked_set(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (server_check_marked())
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_mode. */
static struct format_text
format_cb_pane_mode(struct format_tree *ft)
{
	struct window_mode_entry	*wme;

	if (ft->wp != NULL) {
		wme = TAILQ_FIRST(&ft->wp->modes);
		if (wme != NULL)
			return (format_text(xstrdup(wme->mode->name)));
		return (FORMAT_UNSET(text));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for pane_path. */
static struct format_text
format_cb_pane_path(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.path == NULL)
			return (format_text(xstrdup("")));
		return (format_text(xstrdup(ft->wp->base.path)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for pane_pid. */
static struct format_number
format_cb_pane_pid(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number((long)ft->wp->pid));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_pipe. */
static struct format_flag
format_cb_pane_pipe(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->pipe_fd != -1)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_right. */
static struct format_number
format_cb_pane_right(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->xoff + ft->wp->sx - 1));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_search_string. */
static struct format_text
format_cb_pane_search_string(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->searchstr == NULL)
			return (format_text(xstrdup("")));
		return (format_text(xstrdup(ft->wp->searchstr)));
	}
	return (FORMAT_UNSET(text));
}

/* Callback for pane_synchronized. */
static struct format_flag
format_cb_pane_synchronized(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (options_get_number(ft->wp->options, "synchronize-panes"))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for pane_title. */
static struct format_text
format_cb_pane_title(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_text(xstrdup(ft->wp->base.title)));
	return (FORMAT_UNSET(text));
}

/* Callback for pane_top. */
static struct format_number
format_cb_pane_top(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->yoff));
	return (FORMAT_UNSET(number));
}

/* Callback for pane_tty. */
static struct format_text
format_cb_pane_tty(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_text(xstrdup(ft->wp->tty)));
	return (FORMAT_UNSET(text));
}

/* Callback for pane_width. */
static struct format_number
format_cb_pane_width(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->sx));
	return (FORMAT_UNSET(number));
}

/* Callback for scroll_region_lower. */
static struct format_number
format_cb_scroll_region_lower(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.rlower));
	return (FORMAT_UNSET(number));
}

/* Callback for scroll_region_upper. */
static struct format_number
format_cb_scroll_region_upper(struct format_tree *ft)
{
	if (ft->wp != NULL)
		return (format_number(ft->wp->base.rupper));
	return (FORMAT_UNSET(number));
}

/* Callback for server_sessions. */
static struct format_number
format_cb_server_sessions(__unused struct format_tree *ft)
{
	struct session	*s;
	u_int		 n = 0;

	RB_FOREACH(s, sessions, &sessions)
		n++;
	return (format_number(n));
}

#ifdef HAVE_SERVER_UPGRADE
/* Callback for server_upgrade: the move registers it (ORD-23). */
static struct format_text
format_cb_server_upgrade(__unused struct format_tree *ft)
{
	format_field_cb		 cb;
	struct format_place	 place;
	char			*value;

	if ((cb = format_registered("server_upgrade")) == NULL)
		return (format_text(xstrdup("")));
	place.client = place.session = place.tab = place.pane = ORDOS_NONE;
	if ((value = cb(&place)) == NULL)
		return (format_text(xstrdup("")));
	return (format_text(value));
}
#endif

/* Callback for session_active. */
static struct format_flag
format_cb_session_active(struct format_tree *ft)
{
	if (ft->s == NULL || ft->c == NULL)
		return (FORMAT_UNSET(flag));

	if (ft->c->session == ft->s)
		return (format_flag(1));
	return (format_flag(0));
}

/* Callback for session_activity_flag. */
static struct format_flag
format_cb_session_activity_flag(struct format_tree *ft)
{
	struct winlink		*wl;

	if (ft->s != NULL) {
		RB_FOREACH(wl, winlinks, &ft->s->windows) {
			if (ft->wl->flags & WINLINK_ACTIVITY)
				return (format_flag(1));
			return (format_flag(0));
		}
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_bell_flag. */
static struct format_flag
format_cb_session_bell_flag(struct format_tree *ft)
{
	struct winlink		*wl;

	if (ft->s != NULL) {
		RB_FOREACH(wl, winlinks, &ft->s->windows) {
			if (wl->flags & WINLINK_BELL)
				return (format_flag(1));
			return (format_flag(0));
		}
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_silence_flag. */
static struct format_flag
format_cb_session_silence_flag(struct format_tree *ft)
{
	struct winlink		*wl;

	if (ft->s != NULL) {
		RB_FOREACH(wl, winlinks, &ft->s->windows) {
			if (ft->wl->flags & WINLINK_SILENCE)
				return (format_flag(1));
			return (format_flag(0));
		}
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_attached. */
static struct format_number
format_cb_session_attached(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_number(ft->s->attached));
	return (FORMAT_UNSET(number));
}

/* Callback for session_format. */
static struct format_flag
format_cb_session_format(struct format_tree *ft)
{
	if (ft->type == FORMAT_TYPE_SESSION)
		return (format_flag(1));
	return (format_flag(0));
}

/* Callback for session_group. */
static struct format_text
format_cb_session_group(struct format_tree *ft)
{
	struct session_group	*sg;

	if (ft->s != NULL && (sg = session_group_contains(ft->s)) != NULL)
		return (format_text(xstrdup(sg->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for session_group_attached. */
static struct format_number
format_cb_session_group_attached(struct format_tree *ft)
{
	struct session_group	*sg;

	if (ft->s != NULL && (sg = session_group_contains(ft->s)) != NULL)
		return (format_number(session_group_attached_count (sg)));
	return (FORMAT_UNSET(number));
}

/* Callback for session_group_many_attached. */
static struct format_flag
format_cb_session_group_many_attached(struct format_tree *ft)
{
	struct session_group	*sg;

	if (ft->s != NULL && (sg = session_group_contains(ft->s)) != NULL) {
		if (session_group_attached_count (sg) > 1)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_group_size. */
static struct format_number
format_cb_session_group_size(struct format_tree *ft)
{
	struct session_group	*sg;

	if (ft->s != NULL && (sg = session_group_contains(ft->s)) != NULL)
		return (format_number(session_group_count (sg)));
	return (FORMAT_UNSET(number));
}

/* Callback for session_grouped. */
static struct format_flag
format_cb_session_grouped(struct format_tree *ft)
{
	if (ft->s != NULL) {
		if (session_group_contains(ft->s) != NULL)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_hidden. */
static struct format_flag
format_cb_session_hidden(struct format_tree *ft)
{
	if (ft->s != NULL) {
		if (ft->s->flags & SESSION_HIDDEN)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_id. */
static struct format_session
format_cb_session_id(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_session(ft->s->id));
	return (FORMAT_UNSET(session));
}

/* Callback for session_many_attached. */
static struct format_flag
format_cb_session_many_attached(struct format_tree *ft)
{
	if (ft->s != NULL) {
		if (ft->s->attached > 1)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_marked. */
static struct format_flag
format_cb_session_marked(struct format_tree *ft)
{
	if (ft->s != NULL) {
		if (server_check_marked() && marked_pane.s == ft->s)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for session_name. */
static struct format_text
format_cb_session_name(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_text(xstrdup(ft->s->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for session_path. */
static struct format_text
format_cb_session_path(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_text(xstrdup(ft->s->cwd)));
	return (FORMAT_UNSET(text));
}

/* Callback for session_tabs. */
static struct format_number
format_cb_session_tabs(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_number(winlink_count(&ft->s->windows)));
	return (FORMAT_UNSET(number));
}

/* Callback for socket_path. */
static struct format_text
format_cb_socket_path(__unused struct format_tree *ft)
{
	return (format_text(xstrdup(socket_path)));
}

/* Callback for version. */
static struct format_text
format_cb_version(__unused struct format_tree *ft)
{
	return (format_text(xstrdup(getversion())));
}

/*
 * Callback for world_file: the file every role of the world runs as, so a
 * binding starts one as "#{world_file}" <role> ... (ordos.md 2.1). On Windows
 * its separators are '/', which CreateProcess and cmd take as they take '\', so
 * the path survives a tmux command's double quotes, where '\' is an escape.
 */
static struct format_text
format_cb_world_file(__unused struct format_tree *ft)
{
	char	path[4096];
#ifdef _WIN32
	char	*cp;
#endif

	if (platform_self_path(path, sizeof path) != 0)
		return (FORMAT_UNSET(text));
#ifdef _WIN32
	for (cp = path; *cp != '\0'; cp++) {
		if (*cp == '\\')
			*cp = '/';
	}
#endif
	return (format_text(xstrdup(path)));
}

/*
 * Callback for at_protocol_version: the at-protocol commit this build pinned.
 * Defined in every build, as format-fields.h lists the field in every build (one
 * made with --disable-at-protocol didn't compile); a build without at-protocol
 * has none, and the format is empty there, which every reader refuses. The
 * window link registers the value (format_register), so the core doesn't name
 * it.
 */
static struct format_text
format_cb_at_protocol_version(struct format_tree *ft)
{
	format_field_cb		 cb;
	struct format_place	 place;
	char			*value;

	/* The window link registers it (ORD-23): the core names no piece. */
	if ((cb = format_registered("at_protocol_version")) == NULL)
		return (FORMAT_UNSET(text));
	place.client = (ft->c == NULL ? ORDOS_NONE : ft->c->id);
	place.session = (ft->s == NULL ? ORDOS_NONE : ft->s->id);
	place.tab = (ft->w == NULL ? ORDOS_NONE : ft->w->id);
	place.pane = (ft->wp == NULL ? ORDOS_NONE : ft->wp->id);
	if ((value = cb(&place)) == NULL)
		return (FORMAT_UNSET(text));
	return (format_text(value));
}

/* Callback for sixel_support. */
static struct format_flag
format_cb_sixel_support(__unused struct format_tree *ft)
{
#ifdef ENABLE_SIXEL
	return (format_flag(1));
#else
	return (format_flag(0));
#endif
}

/* Callback for active_tab_index. */
static struct format_number
format_cb_active_tab_index(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_number(ft->s->curw->idx));
	return (FORMAT_UNSET(number));
}

/* Callback for last_tab_index. */
static struct format_number
format_cb_last_tab_index(struct format_tree *ft)
{
	struct winlink	*wl;

	if (ft->s != NULL) {
		wl = RB_MAX(winlinks, &ft->s->windows);
		return (format_number(wl->idx));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for tab_active. */
static struct format_flag
format_cb_tab_active(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl == ft->wl->session->curw)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_activity_flag. */
static struct format_flag
format_cb_tab_activity_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl->flags & WINLINK_ACTIVITY)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_bell_flag. */
static struct format_flag
format_cb_tab_bell_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl->flags & WINLINK_BELL)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_bigger. */
static struct format_flag
format_cb_tab_bigger(struct format_tree *ft)
{
	u_int	ox, oy, sx, sy;

	if (ft->c != NULL) {
		if (tty_window_offset(&ft->c->tty, &ox, &oy, &sx, &sy))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_cell_height. */
static struct format_number
format_cb_tab_cell_height(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_number(ft->w->ypixel));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_cell_width. */
static struct format_number
format_cb_tab_cell_width(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_number(ft->w->xpixel));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_end_flag. */
static struct format_flag
format_cb_tab_end_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl == RB_MAX(winlinks, &ft->wl->session->windows))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_flags. */
static struct format_text
format_cb_tab_flags(struct format_tree *ft)
{
	if (ft->wl != NULL)
		return (format_text(xstrdup(window_printable_flags(ft->wl, 1))));
	return (FORMAT_UNSET(text));
}

/* Callback for tab_format. */
static struct format_flag
format_cb_tab_format(struct format_tree *ft)
{
	if (ft->type == FORMAT_TYPE_WINDOW)
		return (format_flag(1));
	return (format_flag(0));
}

/* Callback for tab_height. */
static struct format_number
format_cb_tab_height(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_number(ft->w->sy));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_id. */
static struct format_tab
format_cb_tab_id(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_tab(ft->w->id));
	return (FORMAT_UNSET(tab));
}

/* Callback for tab_index. */
static struct format_number
format_cb_tab_index(struct format_tree *ft)
{
	if (ft->wl != NULL)
		return (format_number(ft->wl->idx));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_last_flag. */
static struct format_flag
format_cb_tab_last_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl == TAILQ_FIRST(&ft->wl->session->lastw))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_linked. */
static struct format_flag
format_cb_tab_linked(struct format_tree *ft)
{
	struct winlink	*wl;
	struct session	*s;
	int		 found = 0;

	if (ft->wl != NULL) {
		RB_FOREACH(s, sessions, &sessions) {
			RB_FOREACH(wl, winlinks, &s->windows) {
				if (wl->window == ft->wl->window) {
					if (found)
						return (format_flag(1));
					found = 1;
				}
			}
		}
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_linked_sessions. */
static struct format_number
format_cb_tab_linked_sessions(struct format_tree *ft)
{
	struct window		*w;
	struct session_group	*sg;
	struct session		*s;
	u_int			 n = 0;

	if (ft->wl == NULL)
		return (FORMAT_UNSET(number));
	w = ft->wl->window;

	RB_FOREACH(sg, session_groups, &session_groups) {
		s = TAILQ_FIRST(&sg->sessions);
		if (winlink_find_by_window(&s->windows, w) != NULL)
			n++;
	}
	RB_FOREACH(s, sessions, &sessions) {
		if (session_group_contains(s) != NULL)
			continue;
		if (winlink_find_by_window(&s->windows, w) != NULL)
			n++;
	}
	return (format_number(n));
}

/* Callback for tab_marked_flag. */
static struct format_flag
format_cb_tab_marked_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (server_check_marked() && marked_pane.wl == ft->wl)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_name. */
static struct format_text
format_cb_tab_name(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_text(format_printf("%s", ft->w->name)));
	return (FORMAT_UNSET(text));
}

/* Callback for tab_offset_x. */
static struct format_number
format_cb_tab_offset_x(struct format_tree *ft)
{
	u_int	ox, oy, sx, sy;

	if (ft->c != NULL) {
		if (tty_window_offset(&ft->c->tty, &ox, &oy, &sx, &sy))
			return (format_number(ox));
		return (FORMAT_UNSET(number));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for tab_offset_y. */
static struct format_number
format_cb_tab_offset_y(struct format_tree *ft)
{
	u_int	ox, oy, sx, sy;

	if (ft->c != NULL) {
		if (tty_window_offset(&ft->c->tty, &ox, &oy, &sx, &sy))
			return (format_number(oy));
		return (FORMAT_UNSET(number));
	}
	return (FORMAT_UNSET(number));
}

/* Callback for tab_panes. */
static struct format_number
format_cb_tab_panes(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_number(window_count_panes(ft->w)));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_raw_flags. */
static struct format_text
format_cb_tab_raw_flags(struct format_tree *ft)
{
	if (ft->wl != NULL)
		return (format_text(xstrdup(window_printable_flags(ft->wl, 0))));
	return (FORMAT_UNSET(text));
}

/* Callback for tab_silence_flag. */
static struct format_flag
format_cb_tab_silence_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl->flags & WINLINK_SILENCE)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_start_flag. */
static struct format_flag
format_cb_tab_start_flag(struct format_tree *ft)
{
	if (ft->wl != NULL) {
		if (ft->wl == RB_MIN(winlinks, &ft->wl->session->windows))
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for tab_width. */
static struct format_number
format_cb_tab_width(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_number(ft->w->sx));
	return (FORMAT_UNSET(number));
}

/* Callback for tab_zoomed_flag. */
static struct format_flag
format_cb_tab_zoomed_flag(struct format_tree *ft)
{
	if (ft->w != NULL) {
		if (ft->w->flags & WINDOW_ZOOMED)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for wrap_flag. */
static struct format_flag
format_cb_wrap_flag(struct format_tree *ft)
{
	if (ft->wp != NULL) {
		if (ft->wp->base.mode & MODE_WRAP)
			return (format_flag(1));
		return (format_flag(0));
	}
	return (FORMAT_UNSET(flag));
}

/* Callback for buffer_created. */
static struct format_time
format_cb_buffer_created(struct format_tree *ft)
{
	static struct timeval	 tv;

	if (ft->pb != NULL) {
		timerclear(&tv);
		tv.tv_sec = paste_buffer_created(ft->pb);
		return (format_time(&tv));
	}
	return (FORMAT_UNSET(time));
}

/* Callback for client_activity. */
static struct format_time
format_cb_client_activity(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_time(&ft->c->activity_time));
	return (FORMAT_UNSET(time));
}

/* Callback for client_created. */
static struct format_time
format_cb_client_created(struct format_tree *ft)
{
	if (ft->c != NULL)
		return (format_time(&ft->c->creation_time));
	return (FORMAT_UNSET(time));
}

/* Callback for session_activity. */
static struct format_time
format_cb_session_activity(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_time(&ft->s->activity_time));
	return (FORMAT_UNSET(time));
}

/* Callback for session_created. */
static struct format_time
format_cb_session_created(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_time(&ft->s->creation_time));
	return (FORMAT_UNSET(time));
}

/* Callback for session_last_attached. */
static struct format_time
format_cb_session_last_attached(struct format_tree *ft)
{
	if (ft->s != NULL)
		return (format_time(&ft->s->last_attached_time));
	return (FORMAT_UNSET(time));
}

/* Callback for start_time. */
static struct format_time
format_cb_start_time(__unused struct format_tree *ft)
{
	return (format_time(&start_time));
}

/* Callback for tab_activity. */
static struct format_time
format_cb_tab_activity(struct format_tree *ft)
{
	if (ft->w != NULL)
		return (format_time(&ft->w->activity_time));
	return (FORMAT_UNSET(time));
}

/* Callback for buffer_mode_format, */
static struct format_text
format_cb_buffer_mode_format(__unused struct format_tree *ft)
{
	return (format_text(xstrdup(window_buffer_mode.default_format)));
}

/* Callback for client_mode_format, */
static struct format_text
format_cb_client_mode_format(__unused struct format_tree *ft)
{
	return (format_text(xstrdup(window_client_mode.default_format)));
}

/* Callback for tree_mode_format, */
static struct format_text
format_cb_tree_mode_format(__unused struct format_tree *ft)
{
	return (format_text(xstrdup(window_tree_mode.default_format)));
}

/* Callback for uid. */
static struct format_number
format_cb_uid(__unused struct format_tree *ft)
{
	return (format_number((long)getuid()));
}

/* Callback for user. */
static struct format_text
format_cb_user(__unused struct format_tree *ft)
{
	struct passwd	*pw;

	if ((pw = getpwuid(getuid())) != NULL)
		return (format_text(xstrdup(pw->pw_name)));
	return (FORMAT_UNSET(text));
}

/*
 * Each format variable's typed value: its callback's return placed in a
 * format_value. The variables, their names and types are sessions' own list
 * (ordos/format-fields.h; the language's Field list is checked against it by
 * requests when building), so a field without its callback, or with a
 * callback of another type, does not compile.
 */
#define FORMAT_GET(f, t, T)						\
static void								\
format_get_##f(struct format_tree *ft, struct format_value *fv)	\
{									\
	fv->type = FORMAT_VALUE_##T;					\
	fv->u.t = format_cb_##f(ft);					\
}
FORMAT_FIELDS(FORMAT_GET)

/* Format table entry. */
struct format_table_entry {
	const char	*key;
	void		 (*get)(struct format_tree *, struct format_value *);
};

/*
 * Format table. Default format variables (that are almost always in the tree
 * and where the value is expanded by a callback in this file) are listed here,
 * sorted by name as format-fields.h is. Only variables which are added by the
 * caller go into the tree.
 */
#define FORMAT_ENTRY(f, t, T) { #f, format_get_##f },
static const struct format_table_entry format_table[] = {
	FORMAT_FIELDS(FORMAT_ENTRY)
};

/* Compare format table entries. */
static int
format_table_compare(const void *key0, const void *entry0)
{
	const char			*key = key0;
	const struct format_table_entry	*entry = entry0;

	return (strcmp(key, entry->key));
}

/* Get a format callback. */
static struct format_table_entry *
format_table_get(const char *key)
{
	return (bsearch(key, format_table, nitems(format_table),
	    sizeof *format_table, format_table_compare));
}

/* Merge one format tree into another. */
void
format_merge(struct format_tree *ft, struct format_tree *from)
{
	struct format_entry	*fe;

	RB_FOREACH(fe, format_entry_tree, &from->tree) {
		if (fe->value != NULL)
			format_add(ft, fe->key, "%s", fe->value);
	}
}

/* Get format pane. */
struct window_pane *
format_get_pane(struct format_tree *ft)
{
	return (ft->wp);
}

/* Add item bits to tree. */
static void
format_create_add_item(struct format_tree *ft, struct cmdq_item *item)
{
	struct key_event	*event = cmdq_get_event(item);
	struct mouse_event	*m = &event->m;

	cmdq_merge_formats(item, ft);
	memcpy(&ft->m, m, sizeof ft->m);
}

/* Create a new tree. */
struct format_tree *
format_create(struct client *c, struct cmdq_item *item, int tag, int flags)
{
	struct format_tree	*ft;

	ft = xcalloc(1, sizeof *ft);
	RB_INIT(&ft->tree);

	if (c != NULL) {
		ft->client = c;
		ft->client->references++;
	}
	ft->item = item;

	ft->tag = tag;
	ft->flags = flags;

	/* A client below the server's level runs nothing (server-low.c). */
	if ((item != NULL && (cmdq_get_flags(item) & CMDQ_STATE_LOWTRUST)) ||
	    (c != NULL && (c->flags & CLIENT_LOWTRUST)))
		ft->flags |= FORMAT_NOJOBS;

	if (item != NULL)
		format_create_add_item(ft, item);

	return (ft);
}

/* Free a tree. */
void
format_free(struct format_tree *ft)
{
	struct format_entry	*fe, *fe1;

	RB_FOREACH_SAFE(fe, format_entry_tree, &ft->tree, fe1) {
		RB_REMOVE(format_entry_tree, &ft->tree, fe);
		free(fe->value);
		free(fe->key);
		free(fe);
	}

	if (ft->client != NULL)
		server_client_unref(ft->client);
	free(ft);
}

/* Log each format. */
static void
format_log_debug_cb(const char *key, const char *value, void *arg)
{
	const char	*prefix = arg;

	log_debug("%s: %s=%s", prefix, key, value);
}

/* Log a format tree. */
void
format_log_debug(struct format_tree *ft, const char *prefix)
{
	format_each(ft, format_log_debug_cb, (void *)prefix);
}

/* Walk each format. */
void
format_each(struct format_tree *ft, void (*cb)(const char *, const char *,
    void *), void *arg)
{
	const struct format_table_entry	*fte;
	struct format_entry		*fe;
	struct format_value		 fv;
	u_int				 i;
	char				 s[64];
	char				*value;

	for (i = 0; i < nitems(format_table); i++) {
		fte = &format_table[i];

		fte->get(ft, &fv);
		value = format_value_text(&fv);
		if (value == NULL)
			continue;
		cb(fte->key, value, arg);
		free(value);
	}
	RB_FOREACH(fe, format_entry_tree, &ft->tree) {
		if (fe->time != 0) {
			xsnprintf(s, sizeof s, "%lld", (long long)fe->time);
			cb(fe->key, s, arg);
		} else {
			if (fe->value == NULL && fe->cb != NULL) {
				fe->value = fe->cb(ft);
				if (fe->value == NULL)
					fe->value = xstrdup("");
			}
			cb(fe->key, fe->value, arg);
		}
	}
}

/* Add a key-value pair. */
void
format_add(struct format_tree *ft, const char *key, const char *fmt, ...)
{
	struct format_entry	*fe;
	struct format_entry	*fe_now;
	va_list			 ap;

	fe = xmalloc(sizeof *fe);
	fe->key = xstrdup(key);

	fe_now = RB_INSERT(format_entry_tree, &ft->tree, fe);
	if (fe_now != NULL) {
		free(fe->key);
		free(fe);
		free(fe_now->value);
		fe = fe_now;
	}

	fe->cb = NULL;
	fe->time = 0;

	va_start(ap, fmt);
	xvasprintf(&fe->value, fmt, ap);
	va_end(ap);
}

/* Add a key and time. */
void
format_add_tv(struct format_tree *ft, const char *key, struct timeval *tv)
{
	struct format_entry	*fe, *fe_now;

	fe = xmalloc(sizeof *fe);
	fe->key = xstrdup(key);

	fe_now = RB_INSERT(format_entry_tree, &ft->tree, fe);
	if (fe_now != NULL) {
		free(fe->key);
		free(fe);
		free(fe_now->value);
		fe = fe_now;
	}

	fe->cb = NULL;
	fe->time = tv->tv_sec;

	fe->value = NULL;
}

/* Add a key and function. */
void
format_add_cb(struct format_tree *ft, const char *key, format_cb cb)
{
	struct format_entry	*fe;
	struct format_entry	*fe_now;

	fe = xmalloc(sizeof *fe);
	fe->key = xstrdup(key);

	fe_now = RB_INSERT(format_entry_tree, &ft->tree, fe);
	if (fe_now != NULL) {
		free(fe->key);
		free(fe);
		free(fe_now->value);
		fe = fe_now;
	}

	fe->cb = cb;
	fe->time = 0;

	fe->value = NULL;
}

/* Quote shell special characters in string. */
static char *
format_quote_shell(const char *s)
{
	const char	*cp;
	char		*out, *at;

	at = out = xmalloc(strlen(s) * 2 + 1);
	for (cp = s; *cp != '\0'; cp++) {
		if (strchr("|&;<>()$`\\\"'*?[# =%", *cp) != NULL)
			*at++ = '\\';
		*at++ = *cp;
	}
	*at = '\0';
	return (out);
}

/* Quote #s in string. */
static char *
format_quote_style(const char *s)
{
	const char	*cp;
	char		*out, *at;

	at = out = xmalloc(strlen(s) * 2 + 1);
	for (cp = s; *cp != '\0'; cp++) {
		if (*cp == '#')
			*at++ = '#';
		*at++ = *cp;
	}
	*at = '\0';
	return (out);
}

/* Make a prettier time. */
char *
format_pretty_time(time_t t, int seconds)
{
	struct tm	now_tm, tm;
	time_t		now, age;
	char		s[9];

	time(&now);
	if (now < t)
		now = t;
	age = now - t;

	localtime_r(&now, &now_tm);
	localtime_r(&t, &tm);

	/* Last 24 hours. */
	if (age < 24 * 3600) {
		if (seconds)
			strftime(s, sizeof s, "%H:%M:%S", &tm);
		else
			strftime(s, sizeof s, "%H:%M", &tm);
		return (xstrdup(s));
	}

	/* This month or last 28 days. */
	if ((tm.tm_year == now_tm.tm_year && tm.tm_mon == now_tm.tm_mon) ||
	    age < 28 * 24 * 3600) {
		strftime(s, sizeof s, "%a%d", &tm);
		return (xstrdup(s));
	}

	/* Last 12 months. */
	if ((tm.tm_year == now_tm.tm_year && tm.tm_mon < now_tm.tm_mon) ||
	    (tm.tm_year == now_tm.tm_year - 1 && tm.tm_mon > now_tm.tm_mon)) {
		strftime(s, sizeof s, "%d%b", &tm);
		return (xstrdup(s));
	}

	/* Older than that. */
	strftime(s, sizeof s, "%h%y", &tm);
	return (xstrdup(s));
}

/* Find a format entry. */
static char *
format_find_key(struct format_tree *ft, const char *key, int modifiers,
    const char *time_format);

/*
 * A format variable's old name as this build names it (ORD-23): an option or
 * hook renamed since (window-status-format, after-split-window), by the
 * table of old option names; or a variable whose words, split at _, have
 * window for tab (window_name, session_windows, hook_window), or NULL if it is
 * neither. A user option (@...) is its own name.
 */
static char *
format_old_variable(const char *word)
{
	const struct options_name_map	*map;
	char				*copy, *next, *part, *out = NULL, *old;
	const char			*use;
	int				 changed = 0;

	if (*word == '@')
		return (NULL);
	for (map = options_old_names; map->from != NULL; map++) {
		if (strcmp(map->from, word) == 0)
			return (xstrdup(map->to));
	}
	if (strchr(word, '_') == NULL)
		return (NULL);
	next = copy = xstrdup(word);
	while ((part = strsep(&next, "_")) != NULL) {
		use = part;
		if (strcmp(part, "window") == 0)
			use = "tab";
		else if (strcmp(part, "windows") == 0)
			use = "tabs";
		if (use != part)
			changed = 1;
		old = out;
		if (old == NULL)
			out = xstrdup(use);
		else {
			xasprintf(&out, "%s_%s", old, use);
			free(old);
		}
	}
	free(copy);
	if (!changed) {
		free(out);
		return (NULL);
	}
	return (out);
}

/*
 * Text an older build sent (the cutover's bridge, the v5 reader), with each
 * variable inside a #{...} named as this build names it: tmux's release
 * names a tab a window (#{window_index}, #{E:window-status-format}). Text
 * outside #{...} is left as it is. The caller frees.
 */
char *format_rename_old(const char *);

/* Whether text names a format variable or option the old way (ORD-23). */
int
format_names_old(const char *text)
{
	char	*renamed = format_rename_old(text);
	int	 changed = (strcmp(renamed, text) != 0);

	free(renamed);
	return (changed);
}

/*
 * The idx'th single-character alias's variable (#W is tab_name), or NULL past
 * the last; *letter is its letter, 0 for an unused one. For the check that no
 * alias names a variable the old way (defaults_all_read).
 */
const char *
format_alias_text(u_int idx, char *letter)
{
	static char	 text[64];
	const char	*name;

	if (idx < nitems(format_upper)) {
		*letter = 'A' + idx;
		name = format_upper[idx];
	} else if (idx - nitems(format_upper) < nitems(format_lower)) {
		idx -= nitems(format_upper);
		*letter = 'a' + idx;
		name = format_lower[idx];
	} else
		return (NULL);
	if (name == NULL) {
		*letter = 0;
		return ("");
	}
	xsnprintf(text, sizeof text, "#{%s}", name);
	return (text);
}

char *
format_rename_old(const char *text)
{
	char		*out, *word, *renamed;
	const char	*cp = text, *end;
	size_t		 len = strlen(text), size, used = 0, n;
	u_int		 depth = 0;

	size = len + 1;
	out = xmalloc(size);
	while (*cp != '\0') {
		if (cp[0] == '#' && cp[1] == '{') {
			depth++;
			n = 2;
		} else if (depth != 0 && *cp == '}') {
			depth--;
			n = 1;
		} else if (depth != 0 && (isalnum((u_char)*cp) ||
		    *cp == '_' || *cp == '-' || *cp == '@')) {
			end = cp;
			while (isalnum((u_char)*end) || *end == '_' ||
			    *end == '-' || *end == '@')
				end++;
			word = xstrndup(cp, end - cp);
			renamed = format_old_variable(word);
			free(word);
			if (renamed != NULL) {
				n = strlen(renamed);
				size += n;
				out = xrealloc(out, size);
				memcpy(out + used, renamed, n);
				used += n;
				free(renamed);
				cp = end;
				continue;
			}
			n = end - cp;
		} else
			n = 1;
		memcpy(out + used, cp, n);
		used += n;
		cp += n;
	}
	out[used] = '\0';
	return (out);
}

/* Find a format by its name, or by its other name (tab for window). */
static char *
format_find(struct format_tree *ft, const char *key, int modifiers,
    const char *time_format)
{
	/* The old names (window for tab) are gone (ORD-23): only its own. */
	return (format_find_key(ft, key, modifiers, time_format));
}

static char *
format_find_key(struct format_tree *ft, const char *key, int modifiers,
    const char *time_format)
{
	struct format_table_entry	*fte;
	struct format_value		 fv;
	struct format_entry		*fe, fe_find;
	struct environ_entry		*envent;
	struct options_entry		*o;
	format_field_cb			 registered;
	struct format_place		 place;
	int				 idx;
	char				*found = NULL, *saved, s[512];
	const char			*errstr;
	time_t				 t = 0;
	struct tm			 tm;

	o = options_parse_get(global_options, key, &idx, 0);
	if (o == NULL && ft->wp != NULL)
		o = options_parse_get(ft->wp->options, key, &idx, 0);
	if (o == NULL && ft->w != NULL)
		o = options_parse_get(ft->w->options, key, &idx, 0);
	if (o == NULL)
		o = options_parse_get(global_w_options, key, &idx, 0);
	if (o == NULL && ft->s != NULL)
		o = options_parse_get(ft->s->options, key, &idx, 0);
	if (o == NULL)
		o = options_parse_get(global_s_options, key, &idx, 0);
	if (o != NULL) {
		found = options_to_string(o, idx, 1);
		goto found;
	}

	fte = format_table_get(key);
	if (fte != NULL) {
		fte->get(ft, &fv);
		if (fv.type == FORMAT_VALUE_TIME) {
			if (fv.u.time.set)
				t = fv.u.time.tv.tv_sec;
		} else
			found = format_value_text(&fv);
		goto found;
	}
	registered = format_registered(key);
	if (registered != NULL) {
		place.client = (ft->c == NULL ? ORDOS_NONE : ft->c->id);
		place.session = (ft->s == NULL ? ORDOS_NONE : ft->s->id);
		place.tab = (ft->w == NULL ? ORDOS_NONE : ft->w->id);
		place.pane = (ft->wp == NULL ? ORDOS_NONE : ft->wp->id);
		found = registered(&place);
		goto found;
	}
	fe_find.key = (char *)key;
	fe = RB_FIND(format_entry_tree, &ft->tree, &fe_find);
	if (fe != NULL) {
		if (fe->time != 0) {
			t = fe->time;
			goto found;
		}
		if (fe->value == NULL && fe->cb != NULL) {
			fe->value = fe->cb(ft);
			if (fe->value == NULL)
				fe->value = xstrdup("");
		}
		found = xstrdup(fe->value);
		goto found;
	}

	if (~modifiers & FORMAT_TIMESTRING) {
		envent = NULL;
		if (ft->s != NULL)
			envent = environ_find(ft->s->environ, key);
		if (envent == NULL)
			envent = environ_find(global_environ, key);
		if (envent != NULL && envent->value != NULL) {
			found = xstrdup(envent->value);
			goto found;
		}
	}

	return (NULL);

found:
	if (modifiers & FORMAT_TIMESTRING) {
		if (t == 0 && found != NULL) {
			t = strtonum(found, 0, INT64_MAX, &errstr);
			if (errstr != NULL)
				t = 0;
			free(found);
		}
		if (t == 0)
			return (NULL);
		if (modifiers & FORMAT_PRETTY)
			found = format_pretty_time(t, 0);
		else {
			if (time_format != NULL) {
				localtime_r(&t, &tm);
				format_strftime(s, sizeof s, time_format, &tm);
			} else {
				ctime_r(&t, s);
				s[strcspn(s, "\n")] = '\0';
			}
			found = xstrdup(s);
		}
		return (found);
	}

	if (t != 0)
		xasprintf(&found, "%lld", (long long)t);
	else if (found == NULL)
		return (NULL);
	if (modifiers & FORMAT_BASENAME) {
		saved = found;
		found = xstrdup(basename(saved));
		free(saved);
	}
	if (modifiers & FORMAT_DIRNAME) {
		saved = found;
		found = xstrdup(dirname(saved));
		free(saved);
	}
	if (modifiers & FORMAT_QUOTE_SHELL) {
		saved = found;
		found = format_quote_shell(saved);
		free(saved);
	}
	if (modifiers & FORMAT_QUOTE_STYLE) {
		saved = found;
		found = format_quote_style(saved);
		free(saved);
	}
	return (found);
}

/* Unescape escaped characters. */
static char *
format_unescape(const char *s)
{
	char	*out, *cp;
	int	 brackets = 0;

	cp = out = xmalloc(strlen(s) + 1);
	for (; *s != '\0'; s++) {
		if (*s == '#' && s[1] == '{')
			brackets++;
		if (brackets == 0 &&
		    *s == '#' &&
		    strchr(",#{}:", s[1]) != NULL) {
			*cp++ = *++s;
			continue;
		}
		if (*s == '}')
			brackets--;
		*cp++ = *s;
	}
	*cp = '\0';
	return (out);
}

/* Remove escaped characters. */
static char *
format_strip(const char *s)
{
	char	*out, *cp;
	int	 brackets = 0;

	cp = out = xmalloc(strlen(s) + 1);
	for (; *s != '\0'; s++) {
		if (*s == '#' && s[1] == '{')
			brackets++;
		if (*s == '#' && strchr(",#{}:", s[1]) != NULL) {
			if (brackets != 0)
				*cp++ = *s;
			continue;
		}
		if (*s == '}')
			brackets--;
		*cp++ = *s;
	}
	*cp = '\0';
	return (out);
}

/* Skip until end. */
const char *
format_skip(const char *s, const char *end)
{
	int	brackets = 0;

	for (; *s != '\0'; s++) {
		if (*s == '#' && s[1] == '{')
			brackets++;
		if (*s == '#' &&
		    s[1] != '\0' &&
		    strchr(",#{}:", s[1]) != NULL) {
			s++;
			continue;
		}
		if (*s == '}')
			brackets--;
		if (strchr(end, *s) != NULL && brackets == 0)
			break;
	}
	if (*s == '\0')
		return (NULL);
	return (s);
}

/* Return left and right alternatives separated by commas. */
static int
format_choose(struct format_expand_state *es, const char *s, char **left,
    char **right, int expand)
{
	const char	*cp;
	char		*left0, *right0;

	cp = format_skip(s, ",");
	if (cp == NULL)
		return (-1);
	left0 = xstrndup(s, cp - s);
	right0 = xstrdup(cp + 1);

	if (expand) {
		*left = format_expand1(es, left0);
		free(left0);
		*right = format_expand1(es, right0);
		free(right0);
	} else {
		*left = left0;
		*right = right0;
	}
	return (0);
}

/* Is this true? */
int
format_true(const char *s)
{
	if (s != NULL && *s != '\0' && (s[0] != '0' || s[1] != '\0'))
		return (1);
	return (0);
}

/* Check if modifier end. */
static int
format_is_end(char c)
{
	return (c == ';' || c == ':');
}

/* Add to modifier list. */
static void
format_add_modifier(struct format_modifier **list, u_int *count,
    const char *c, size_t n, char **argv, int argc)
{
	struct format_modifier *fm;

	*list = xreallocarray(*list, (*count) + 1, sizeof **list);
	fm = &(*list)[(*count)++];

	memcpy(fm->modifier, c, n);
	fm->modifier[n] = '\0';
	fm->size = n;

	fm->argv = argv;
	fm->argc = argc;
}

/* Free modifier list. */
static void
format_free_modifiers(struct format_modifier *list, u_int count)
{
	u_int	i;

	for (i = 0; i < count; i++)
		cmd_free_argv(list[i].argc, list[i].argv);
	free(list);
}

/* Build modifier list. */
static struct format_modifier *
format_build_modifiers(struct format_expand_state *es, const char **s,
    u_int *count)
{
	const char		*cp = *s, *end;
	struct format_modifier	*list = NULL;
	char			 c, last[] = "X;:", **argv, *value;
	int			 argc;

	/*
	 * Modifiers are a ; separated list of the forms:
	 *	l,m,C,a,b,c,d,n,t,w,q,E,T,S,W,P,R,<,>
	 *	=a
	 *	=/a
	 *	=/a/
	 *	s/a/b/
	 *	s/a/b
	 *	||,&&,!=,==,<=,>=
	 */

	*count = 0;

	while (*cp != '\0' && *cp != ':') {
		/* Skip any separator character. */
		if (*cp == ';')
			cp++;

		/* Check single character modifiers with no arguments. */
		if (strchr("labcdnwETSWPL!<>", cp[0]) != NULL &&
		    format_is_end(cp[1])) {
			format_add_modifier(&list, count, cp, 1, NULL, 0);
			cp++;
			continue;
		}

		/* Then try double character with no arguments. */
		if ((memcmp("||", cp, 2) == 0 ||
		    memcmp("&&", cp, 2) == 0 ||
		    memcmp("!!", cp, 2) == 0 ||
		    memcmp("!=", cp, 2) == 0 ||
		    memcmp("==", cp, 2) == 0 ||
		    memcmp("<=", cp, 2) == 0 ||
		    memcmp(">=", cp, 2) == 0) &&
		    format_is_end(cp[2])) {
			format_add_modifier(&list, count, cp, 2, NULL, 0);
			cp += 2;
			continue;
		}

		/* Now try single character with arguments. */
		if (strchr("mCLNPSst=pReqW", cp[0]) == NULL)
			break;
		c = cp[0];

		/* No arguments provided. */
		if (format_is_end(cp[1])) {
			format_add_modifier(&list, count, cp, 1, NULL, 0);
			cp++;
			continue;
		}
		argv = NULL;
		argc = 0;

		/* Single argument with no wrapper character. */
		if (!ispunct((u_char)cp[1]) || cp[1] == '-') {
			end = format_skip(cp + 1, ":;");
			if (end == NULL)
				break;

			argv = xcalloc(1, sizeof *argv);
			value = xstrndup(cp + 1, end - (cp + 1));
			argv[0] = format_expand1(es, value);
			free(value);
			argc = 1;

			format_add_modifier(&list, count, &c, 1, argv, argc);
			cp = end;
			continue;
		}

		/* Multiple arguments with a wrapper character. */
		last[0] = cp[1];
		cp++;
		do {
			if (cp[0] == last[0] && format_is_end(cp[1])) {
				cp++;
				break;
			}
			end = format_skip(cp + 1, last);
			if (end == NULL)
				break;
			cp++;

			argv = xreallocarray(argv, argc + 1, sizeof *argv);
			value = xstrndup(cp, end - cp);
			argv[argc++] = format_expand1(es, value);
			free(value);

			cp = end;
		} while (!format_is_end(cp[0]));
		format_add_modifier(&list, count, &c, 1, argv, argc);
	}
	if (*cp != ':') {
		format_free_modifiers(list, *count);
		*count = 0;
		return (NULL);
	}
	*s = cp + 1;
	return (list);
}

/* Match against an fnmatch(3) pattern or regular expression. */
static char *
format_match(struct format_modifier *fm, const char *pattern, const char *text)
{
	const char	*s = "";
	regex_t		 r;
	int		 flags = 0;

	if (fm->argc >= 1)
		s = fm->argv[0];
	if (strchr(s, 'r') == NULL) {
		if (strchr(s, 'i') != NULL)
			flags |= FNM_CASEFOLD;
		if (fnmatch(pattern, text, flags) != 0)
			return (xstrdup("0"));
	} else {
		flags = REG_EXTENDED|REG_NOSUB;
		if (strchr(s, 'i') != NULL)
			flags |= REG_ICASE;
		if (regcomp(&r, pattern, flags) != 0)
			return (xstrdup("0"));
		if (regexec(&r, text, 0, NULL, 0) != 0) {
			regfree(&r);
			return (xstrdup("0"));
		}
		regfree(&r);
	}
	return (xstrdup("1"));
}

/* Perform substitution in string. */
static char *
format_sub(struct format_modifier *fm, const char *text, const char *pattern,
    const char *with)
{
	char	*value;
	int	 flags = REG_EXTENDED;

	if (fm->argc >= 3 && strchr(fm->argv[2], 'i') != NULL)
		flags |= REG_ICASE;
	value = regsub(pattern, with, text, flags);
	if (value == NULL)
		return (xstrdup(text));
	return (value);
}

/* Search inside pane. */
static char *
format_search(struct format_modifier *fm, struct window_pane *wp, const char *s)
{
	int	 ignore = 0, regex = 0;
	char	*value;

	if (fm->argc >= 1) {
		if (strchr(fm->argv[0], 'i') != NULL)
			ignore = 1;
		if (strchr(fm->argv[0], 'r') != NULL)
			regex = 1;
	}
	xasprintf(&value, "%u", window_pane_search(wp, s, regex, ignore));
	return (value);
}

/* Handle unary boolean operators, "!" and "!!". */
static char *
format_bool_op_1(struct format_expand_state *es, const char *fmt, int not)
{
	int	 result;
	char	*expanded;

	expanded = format_expand1(es, fmt);
	result = format_true(expanded);
	if (not)
		result = !result;
	free(expanded);

	return (xstrdup(result ? "1" : "0"));
}

/* Handle n-ary boolean operators, "&&" and "||". */
static char *
format_bool_op_n(struct format_expand_state *es, const char *fmt, int and)
{
	int		 result;
	const char	*cp1, *cp2;
	char		*raw, *expanded;

	result = and ? 1 : 0;
	cp1 = fmt;

	while (and ? result : !result) {
		cp2 = format_skip(cp1, ",");

		if (cp2 == NULL)
			raw = xstrdup(cp1);
		else
			raw = xstrndup(cp1, cp2 - cp1);
		expanded = format_expand1(es, raw);
		free(raw);
		format_log(es, "operator %s has operand: %s",
		    and ? "&&" : "||", expanded);

		if (and)
			result = result && format_true(expanded);
		else
			result = result || format_true(expanded);
		free(expanded);

		if (cp2 == NULL)
			break;
		else
			cp1 = cp2 + 1;
	}

	return (xstrdup(result ? "1" : "0"));
}

/* Does session name exist? */
static char *
format_session_name(struct format_expand_state *es, const char *fmt)
{
	char		*name;
	struct session	*s;

	name = format_expand1(es, fmt);
	RB_FOREACH(s, sessions, &sessions) {
		if (strcmp(s->name, name) == 0) {
			free(name);
			return (xstrdup("1"));
		}
	}
	free(name);
	return (xstrdup("0"));
}

/* Loop over sessions. */
static char *
format_loop_sessions(struct format_expand_state *es, const char *fmt)
{
	struct sort_criteria		 *sc = &sort_crit;
	struct format_tree		 *ft = es->ft;
	struct client			 *c = ft->client;
	struct cmdq_item		 *item = ft->item;
	struct format_tree		 *nft;
	struct format_expand_state	  next;
	char				 *all, *active, *use, *expanded, *value;
	size_t				  valuelen;
	struct session			 *s, **l, *shown = NULL;
	int				  i, n, final, last = 0;

	if (format_choose(es, fmt, &all, &active, 0) != 0) {
		all = xstrdup(fmt);
		active = NULL;
	}

	value = xcalloc(1, 1);
	valuelen = 1;

	/*
	 * Hidden sessions (new-session -H) are left out, and a client on one has
	 * the session it is grouped with as its own.
	 */
	if (ft->c != NULL)
		shown = session_shown(ft->c->session);
	l = sort_get_sessions(&n, sc);
	for (final = n - 1; final >= 0; final--) {
		if (~l[final]->flags & SESSION_HIDDEN)
			break;
	}
	for (i = 0; i <= final; i++) {
		s = l[i];
		if (s->flags & SESSION_HIDDEN)
			continue;
		format_log(es, "session loop: $%u", s->id);
		if (active != NULL && s == shown)
			use = active;
		else
			use = all;
		if (i == final)
			last = FORMAT_LAST;
		nft = format_create(c, item, FORMAT_NONE, ft->flags|last);
		format_defaults(nft, ft->c, s, NULL, NULL);
		format_copy_state(&next, es, 0);
		next.ft = nft;
		expanded = format_expand1(&next, use);
		format_free(next.ft);

		valuelen += strlen(expanded);
		value = xrealloc(value, valuelen);

		strlcat(value, expanded, valuelen);
		free(expanded);
	}

	return (value);
}

/* Does window name exist? */
static char *
format_window_name(struct format_expand_state *es, const char *fmt)
{
	struct format_tree	*ft = es->ft;
	char			*name;
	struct winlink		*wl;

	if (ft->s == NULL) {
		format_log(es, "window name but no session");
		return (NULL);
	}

	name = format_expand1(es, fmt);
	RB_FOREACH(wl, winlinks, &ft->s->windows) {
		if (strcmp(wl->window->name, name) == 0) {
			free(name);
			return (xstrdup("1"));
		}
	}
	free(name);
	return (xstrdup("0"));
}

/* Loop over windows. */
static char *
format_loop_windows(struct format_expand_state *es, const char *fmt)
{
	struct sort_criteria		 *sc = &sort_crit;
	struct format_tree		 *ft = es->ft;
	struct client			 *c = ft->client;
	struct cmdq_item		 *item = ft->item;
	struct format_tree		 *nft;
	struct format_expand_state	  next;
	char				 *all, *active, *use, *expanded, *value;
	size_t				  valuelen;
	struct winlink			 *wl, **l;
	struct window			 *w;
	int				  i, n, last = 0;

	if (ft->s == NULL) {
		format_log(es, "window loop but no session");
		return (NULL);
	}

	if (format_choose(es, fmt, &all, &active, 0) != 0) {
		all = xstrdup(fmt);
		active = NULL;
	}

	value = xcalloc(1, 1);
	valuelen = 1;

	l = sort_get_winlinks_session(ft->s, &n, sc);
	for (i = 0; i < n; i++) {
		wl = l[i];
		w = wl->window;
		format_log(es, "window loop: %u @%u", wl->idx, w->id);
		if (active != NULL && wl == ft->s->curw)
			use = active;
		else
			use = all;
		if (i == n - 1)
			last = FORMAT_LAST;
		nft = format_create(c, item, FORMAT_WINDOW|w->id,
		    ft->flags|last);
		format_defaults(nft, ft->c, ft->s, wl, NULL);
		format_copy_state(&next, es, 0);
		next.ft = nft;
		expanded = format_expand1(&next, use);
		format_free(nft);

		valuelen += strlen(expanded);
		value = xrealloc(value, valuelen);

		strlcat(value, expanded, valuelen);
		free(expanded);
	}

	free(active);
	free(all);

	return (value);
}

/* Loop over panes. */
static char *
format_loop_panes(struct format_expand_state *es, const char *fmt)
{
	struct sort_criteria		*sc = &sort_crit;
	struct format_tree		*ft = es->ft;
	struct client			*c = ft->client;
	struct cmdq_item		*item = ft->item;
	struct format_tree		*nft;
	struct format_expand_state	 next;
	char				*all, *active, *use, *expanded, *value;
	size_t				 valuelen;
	struct window_pane		*wp, **l;
	int				  i, n, last = 0;

	if (ft->w == NULL) {
		format_log(es, "pane loop but no window");
		return (NULL);
	}

	if (format_choose(es, fmt, &all, &active, 0) != 0) {
		all = xstrdup(fmt);
		active = NULL;
	}

	value = xcalloc(1, 1);
	valuelen = 1;

	l = sort_get_panes_window(ft->w, &n, sc);
	for (i = 0; i < n; i++) {
		wp = l[i];
		format_log(es, "pane loop: %%%u", wp->id);
		if (active != NULL && wp == ft->w->active)
			use = active;
		else
			use = all;
		if (i == n - 1)
			last = FORMAT_LAST;
		nft = format_create(c, item, FORMAT_PANE|wp->id,
		    ft->flags|last);
		format_defaults(nft, ft->c, ft->s, ft->wl, wp);
		format_copy_state(&next, es, 0);
		next.ft = nft;
		expanded = format_expand1(&next, use);
		format_free(nft);

		valuelen += strlen(expanded);
		value = xrealloc(value, valuelen);

		strlcat(value, expanded, valuelen);
		free(expanded);
	}

	free(active);
	free(all);

	return (value);
}

/* Loop over clients. */
static char *
format_loop_clients(struct format_expand_state *es, const char *fmt)
{
	struct sort_criteria		 *sc = &sort_crit;
	struct format_tree		 *ft = es->ft;
	struct client			 *c, **l;
	struct cmdq_item		 *item = ft->item;
	struct format_tree		 *nft;
	struct format_expand_state	  next;
	char				 *expanded, *value;
	size_t				  valuelen;
	int				  i, n, last = 0;

	value = xcalloc(1, 1);
	valuelen = 1;

	l = sort_get_clients(&n, sc);
	for (i = 0; i < n; i++) {
		c = l[i];
		format_log(es, "client loop: %s", c->name);
		if (i == n - 1)
			last = FORMAT_LAST;
		nft = format_create(c, item, 0, ft->flags|last);
		format_defaults(nft, c, ft->s, ft->wl, ft->wp);
		format_copy_state(&next, es, 0);
		next.ft = nft;
		expanded = format_expand1(&next, fmt);
		format_free(nft);

		valuelen += strlen(expanded);
		value = xrealloc(value, valuelen);

		strlcat(value, expanded, valuelen);
		free(expanded);
	}

	return (value);
}

static char *
format_replace_expression(struct format_modifier *mexp,
    struct format_expand_state *es, const char *copy)
{
	int			 argc = mexp->argc;
	const char		*errstr;
	char			*endch, *value, *left = NULL, *right = NULL;
	int			 use_fp = 0;
	u_int			 prec = 0;
	double			 mleft, mright, result;
	enum { ADD,
	       SUBTRACT,
	       MULTIPLY,
	       DIVIDE,
	       MODULUS,
	       EQUAL,
	       NOT_EQUAL,
	       GREATER_THAN,
	       GREATER_THAN_EQUAL,
	       LESS_THAN,
	       LESS_THAN_EQUAL } operator;

	if (strcmp(mexp->argv[0], "+") == 0)
		operator = ADD;
	else if (strcmp(mexp->argv[0], "-") == 0)
		operator = SUBTRACT;
	else if (strcmp(mexp->argv[0], "*") == 0)
		operator = MULTIPLY;
	else if (strcmp(mexp->argv[0], "/") == 0)
		operator = DIVIDE;
	else if (strcmp(mexp->argv[0], "%") == 0 ||
	    strcmp(mexp->argv[0], "m") == 0)
		operator = MODULUS;
	else if (strcmp(mexp->argv[0], "==") == 0)
		operator = EQUAL;
	else if (strcmp(mexp->argv[0], "!=") == 0)
		operator = NOT_EQUAL;
	else if (strcmp(mexp->argv[0], ">") == 0)
		operator = GREATER_THAN;
	else if (strcmp(mexp->argv[0], "<") == 0)
		operator = LESS_THAN;
	else if (strcmp(mexp->argv[0], ">=") == 0)
		operator = GREATER_THAN_EQUAL;
	else if (strcmp(mexp->argv[0], "<=") == 0)
		operator = LESS_THAN_EQUAL;
	else {
		format_log(es, "expression has no valid operator: '%s'",
		    mexp->argv[0]);
		goto fail;
	}

	/* The second argument may be flags. */
	if (argc >= 2 && strchr(mexp->argv[1], 'f') != NULL) {
		use_fp = 1;
		prec = 2;
	}

	/* The third argument may be precision. */
	if (argc >= 3) {
		prec = strtonum(mexp->argv[2], INT_MIN, INT_MAX, &errstr);
		if (errstr != NULL) {
			format_log(es, "expression precision %s: %s", errstr,
			    mexp->argv[2]);
			goto fail;
		}
	}

	if (format_choose(es, copy, &left, &right, 1) != 0) {
		format_log(es, "expression syntax error");
		goto fail;
	}

	mleft = strtod(left, &endch);
	if (*endch != '\0') {
		format_log(es, "expression left side is invalid: %s", left);
		goto fail;
	}

	mright = strtod(right, &endch);
	if (*endch != '\0') {
		format_log(es, "expression right side is invalid: %s", right);
		goto fail;
	}

	if (!use_fp) {
		mleft = (long long)mleft;
		mright = (long long)mright;
	}
	format_log(es, "expression left side is: %.*f", prec, mleft);
	format_log(es, "expression right side is: %.*f", prec, mright);

	switch (operator) {
	case ADD:
		result = mleft + mright;
		break;
	case SUBTRACT:
		result = mleft - mright;
		break;
	case MULTIPLY:
		result = mleft * mright;
		break;
	case DIVIDE:
		result = mleft / mright;
		break;
	case MODULUS:
		result = fmod(mleft, mright);
		break;
	case EQUAL:
		result = fabs(mleft - mright) < 1e-9;
		break;
	case NOT_EQUAL:
		result = fabs(mleft - mright) > 1e-9;
		break;
	case GREATER_THAN:
		result = (mleft > mright);
		break;
	case GREATER_THAN_EQUAL:
		result = (mleft >= mright);
		break;
	case LESS_THAN:
		result = (mleft < mright);
		break;
	case LESS_THAN_EQUAL:
		result = (mleft <= mright);
		break;
	}
	if (use_fp)
		xasprintf(&value, "%.*f", prec, result);
	else
		xasprintf(&value, "%.*f", prec, (double)(long long)result);
	format_log(es, "expression result is %s", value);

	free(right);
	free(left);
	return (value);

fail:
	free(right);
	free(left);
	return (NULL);
}

/* Replace a key. */
static int
format_replace(struct format_expand_state *es, const char *key, size_t keylen,
    char **buf, size_t *len, size_t *off)
{
	struct sort_criteria		 *sc = &sort_crit;
	struct format_tree		 *ft = es->ft;
	struct window_pane		 *wp = ft->wp;
	const char			 *errstr, *copy, *cp, *cp2;
	const char			 *marker = NULL;
	char				 *time_format = NULL;
	char				 *copy0, *condition, *found, *new;
	char				 *value, *left, *right;
	size_t				  valuelen;
	int				  modifiers = 0, limit = 0, width = 0;
	int				  j, c;
	struct format_modifier		 *list, *cmp = NULL, *search = NULL;
	struct format_modifier		**sub = NULL, *mexp = NULL, *fm;
	struct format_modifier		 *bool_op_n = NULL;
	u_int				  i, count, nsub = 0, nrep;
	struct format_expand_state	  next;

	/* Set sorting defaults. */
	sc->order = SORT_ORDER;
	sc->reversed = 0;

	/* Make a copy of the key. */
	copy = copy0 = xstrndup(key, keylen);

	/* Process modifier list. */
	list = format_build_modifiers(es, &copy, &count);
	for (i = 0; i < count; i++) {
		fm = &list[i];
		if (format_logging(ft)) {
			format_log(es, "modifier %u is %s", i, fm->modifier);
			for (j = 0; j < fm->argc; j++) {
				format_log(es, "modifier %u argument %d: %s", i,
				    j, fm->argv[j]);
			}
		}
		if (fm->size == 1) {
			switch (fm->modifier[0]) {
			case 'm':
			case '<':
			case '>':
				cmp = fm;
				break;
			case '!':
				modifiers |= FORMAT_NOT;
				break;
			case 'C':
				search = fm;
				break;
			case 's':
				if (fm->argc < 2)
					break;
				sub = xreallocarray(sub, nsub + 1, sizeof *sub);
				sub[nsub++] = fm;
				break;
			case '=':
				if (fm->argc < 1)
					break;
				limit = strtonum(fm->argv[0], INT_MIN, INT_MAX,
				    &errstr);
				if (errstr != NULL)
					limit = 0;
				if (fm->argc >= 2 && fm->argv[1] != NULL)
					marker = fm->argv[1];
				break;
			case 'p':
				if (fm->argc < 1)
					break;
				width = strtonum(fm->argv[0], INT_MIN, INT_MAX,
				    &errstr);
				if (errstr != NULL)
					width = 0;
				break;
			case 'w':
				modifiers |= FORMAT_WIDTH;
				break;
			case 'e':
				if (fm->argc < 1 || fm->argc > 3)
					break;
				mexp = fm;
				break;
			case 'l':
				modifiers |= FORMAT_LITERAL;
				break;
			case 'a':
				modifiers |= FORMAT_CHARACTER;
				break;
			case 'b':
				modifiers |= FORMAT_BASENAME;
				break;
			case 'c':
				modifiers |= FORMAT_COLOUR;
				break;
			case 'd':
				modifiers |= FORMAT_DIRNAME;
				break;
			case 'n':
				modifiers |= FORMAT_LENGTH;
				break;
			case 't':
				modifiers |= FORMAT_TIMESTRING;
				if (fm->argc < 1)
					break;
				if (strchr(fm->argv[0], 'p') != NULL)
					modifiers |= FORMAT_PRETTY;
				else if (fm->argc >= 2 &&
				    strchr(fm->argv[0], 'f') != NULL)
					time_format = format_strip(fm->argv[1]);
				break;
			case 'q':
				if (fm->argc < 1)
					modifiers |= FORMAT_QUOTE_SHELL;
				else if (strchr(fm->argv[0], 'e') != NULL ||
				    strchr(fm->argv[0], 'h') != NULL)
					modifiers |= FORMAT_QUOTE_STYLE;
				break;
			case 'E':
				modifiers |= FORMAT_EXPAND;
				break;
			case 'T':
				modifiers |= FORMAT_EXPANDTIME;
				break;
			case 'N':
				if (fm->argc < 1 ||
				    strchr(fm->argv[0], 'w') != NULL)
					modifiers |= FORMAT_WINDOW_NAME;
				else if (strchr(fm->argv[0], 's') != NULL)
					modifiers |= FORMAT_SESSION_NAME;
				break;
			case 'S':
				modifiers |= FORMAT_SESSIONS;
				if (fm->argc < 1) {
					sc->order= SORT_INDEX;
					sc->reversed = 0;
					break;
				}
				if (strchr(fm->argv[0], 'i') != NULL)
					sc->order = SORT_INDEX;
				else if (strchr(fm->argv[0], 'n') != NULL)
					sc->order = SORT_NAME;
				else if (strchr(fm->argv[0], 't') != NULL)
					sc->order = SORT_ACTIVITY;
				else
					sc->order = SORT_INDEX;
				if (strchr(fm->argv[0], 'r') != NULL)
					sc->reversed = 1;
				else
					sc->reversed = 0;
				break;
			case 'W':
				modifiers |= FORMAT_WINDOWS;
				if (fm->argc < 1) {
					sc->order = SORT_ORDER;
					sc->reversed = 0;
					break;
				}
				if (strchr(fm->argv[0], 'i') != NULL)
					sc->order = SORT_ORDER;
				else if (strchr(fm->argv[0], 'n') != NULL)
					sc->order = SORT_NAME;
				else if (strchr(fm->argv[0], 't') != NULL)
					sc->order = SORT_ACTIVITY;
				else
					sc->order = SORT_ORDER;
				if (strchr(fm->argv[0], 'r') != NULL)
					sc->reversed = 1;
				else
					sc->reversed = 0;
				break;
			case 'P':
				modifiers |= FORMAT_PANES;
				sc->order = SORT_CREATION;
				if (fm->argc < 1) {
					sc->reversed = 0;
					break;
				}
				if (strchr(fm->argv[0], 'r') != NULL)
					sc->reversed = 1;
				else
					sc->reversed = 0;
				break;
			case 'L':
				modifiers |= FORMAT_CLIENTS;
				if (fm->argc < 1) {
					sc->order = SORT_ORDER;
					sc->reversed = 0;
					break;
				}
				if (strchr(fm->argv[0], 'i') != NULL)
					sc->order = SORT_ORDER;
				else if (strchr(fm->argv[0], 'n') != NULL)
					sc->order = SORT_NAME;
				else if (strchr(fm->argv[0], 't') != NULL)
					sc->order = SORT_ACTIVITY;
				else
					sc->order = SORT_ORDER;
				if (strchr(fm->argv[0], 'r') != NULL)
					sc->reversed = 1;
				else
					sc->reversed = 0;
				break;
			case 'R':
				modifiers |= FORMAT_REPEAT;
				break;
			}
		} else if (fm->size == 2) {
			if (strcmp(fm->modifier, "||") == 0 ||
			    strcmp(fm->modifier, "&&") == 0)
				bool_op_n = fm;
			else if (strcmp(fm->modifier, "!!") == 0)
				modifiers |= FORMAT_NOT_NOT;
			else if (strcmp(fm->modifier, "==") == 0 ||
			    strcmp(fm->modifier, "!=") == 0 ||
			    strcmp(fm->modifier, ">=") == 0 ||
			    strcmp(fm->modifier, "<=") == 0)
				cmp = fm;
		}
	}

	/* Is this a literal string? */
	if (modifiers & FORMAT_LITERAL) {
		format_log(es, "literal string is '%s'", copy);
		value = format_unescape(copy);
		goto done;
	}

	/* Is this a character? */
	if (modifiers & FORMAT_CHARACTER) {
		new = format_expand1(es, copy);
		c = strtonum(new, 32, 126, &errstr);
		if (errstr != NULL)
			value = xstrdup("");
		else
			xasprintf(&value, "%c", c);
		free(new);
		goto done;
	}

	/* Is this a colour? */
	if (modifiers & FORMAT_COLOUR) {
		new = format_expand1(es, copy);
		c = colour_fromstring(new);
		if (c == -1 || (c = colour_force_rgb(c)) == -1)
			value = xstrdup("");
		else
			xasprintf(&value, "%06x", c & 0xffffff);
		free(new);
		goto done;
	}

	/* Is this a loop, operator, comparison or condition? */
	if (modifiers & FORMAT_SESSIONS) {
		value = format_loop_sessions(es, copy);
		if (value == NULL)
			goto fail;
	} else if (modifiers & FORMAT_WINDOWS) {
		value = format_loop_windows(es, copy);
		if (value == NULL)
			goto fail;
	} else if (modifiers & FORMAT_PANES) {
		value = format_loop_panes(es, copy);
		if (value == NULL)
			goto fail;
	} else if (modifiers & FORMAT_CLIENTS) {
		value = format_loop_clients(es, copy);
		if (value == NULL)
			goto fail;
	} else if (modifiers & FORMAT_WINDOW_NAME) {
		value = format_window_name(es, copy);
		if (value == NULL)
			goto fail;
	} else if (modifiers & FORMAT_SESSION_NAME) {
		value = format_session_name(es, copy);
		if (value == NULL)
			goto fail;
	} else if (search != NULL) {
		/* Search in pane. */
		new = format_expand1(es, copy);
		if (wp == NULL) {
			format_log(es, "search '%s' but no pane", new);
			value = xstrdup("0");
		} else {
			format_log(es, "search '%s' pane %%%u", new, wp->id);
			value = format_search(search, wp, new);
		}
		free(new);
    } else if (modifiers & FORMAT_REPEAT) {
		/* Repeat multiple times. */
		if (format_choose(es, copy, &left, &right, 1) != 0) {
			format_log(es, "repeat syntax error: %s", copy);
			goto fail;
		}
		nrep = strtonum(right, 1, 10000, &errstr);
		if (errstr != NULL)
			value = xstrdup("");
		else {
			value = xstrdup("");
			for (i = 0; i < nrep; i++) {
				xasprintf(&new, "%s%s", value, left);
				free(value);
				value = new;
			}
		}
		free(right);
		free(left);
    } else if (modifiers & FORMAT_NOT) {
		value = format_bool_op_1(es, copy, 1);
	} else if (modifiers & FORMAT_NOT_NOT) {
		value = format_bool_op_1(es, copy, 0);
	} else if (bool_op_n != NULL) {
		/* n-ary boolean operator. */
		if (strcmp(bool_op_n->modifier, "||") == 0)
			value = format_bool_op_n(es, copy, 0);
		else if (strcmp(bool_op_n->modifier, "&&") == 0)
			value = format_bool_op_n(es, copy, 1);
	} else if (cmp != NULL) {
		/* Comparison of left and right. */
		if (format_choose(es, copy, &left, &right, 1) != 0) {
			format_log(es, "compare %s syntax error: %s",
			    cmp->modifier, copy);
			goto fail;
		}
		format_log(es, "compare %s left is: %s", cmp->modifier, left);
		format_log(es, "compare %s right is: %s", cmp->modifier, right);

		if (strcmp(cmp->modifier, "==") == 0) {
			if (strcmp(left, right) == 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, "!=") == 0) {
			if (strcmp(left, right) != 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, "<") == 0) {
			if (strcmp(left, right) < 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, ">") == 0) {
			if (strcmp(left, right) > 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, "<=") == 0) {
			if (strcmp(left, right) <= 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, ">=") == 0) {
			if (strcmp(left, right) >= 0)
				value = xstrdup("1");
			else
				value = xstrdup("0");
		} else if (strcmp(cmp->modifier, "m") == 0)
			value = format_match(cmp, left, right);

		free(right);
		free(left);
	} else if (*copy == '?') {
		/*
		 * Conditional: For each pair of (condition, value), check the
		 * condition and return the value if true. If no condition
		 * matches, return the last unpaired arg if there is one, or the
		 * empty string if not.
		 */
		cp = copy + 1;
		while (1) {
			cp2 = format_skip(cp, ",");
			if (cp2 == NULL) {
				format_log(es,
				    "no condition matched in '%s'; using last "
				    "arg", copy + 1);
				value = format_expand1(es, cp);
				break;
			}

			condition = xstrndup(cp, cp2 - cp);
			format_log(es, "condition is: %s", condition);

			found = format_find(ft, condition, modifiers,
			    time_format);
			if (found == NULL) {
				/*
				 * If the condition not found, try to expand it.
				 * If the expansion doesn't have any effect,
				 * then assume false.
				 */
				found = format_expand1(es, condition);
				if (strcmp(found, condition) == 0) {
					free(found);
					found = xstrdup("");
					format_log(es,
					    "condition '%s' not found; "
					    "assuming false",
					    condition);
				}
			} else {
				format_log(es, "condition '%s' found: %s",
				    condition, found);
			}

			cp = cp2 + 1;
			cp2 = format_skip(cp, ",");
			if (format_true(found)) {
				format_log(es, "condition '%s' is true",
				    condition);
				if (cp2 == NULL)
					value = format_expand1(es, cp);
				else {
					right = xstrndup(cp, cp2 - cp);
					value = format_expand1(es, right);
					free(right);
				}
				free(condition);
				free(found);
				break;
			} else {
				format_log(es, "condition '%s' is false",
				    condition);
			}

			free(condition);
			free(found);

			if (cp2 == NULL) {
				format_log(es,
				    "no condition matched in '%s'; using empty "
				    "string", copy + 1);
				value = xstrdup("");
				break;
			}

			cp = cp2 + 1;
		}
	} else if (mexp != NULL) {
		value = format_replace_expression(mexp, es, copy);
		if (value == NULL)
			value = xstrdup("");
	} else {
		if (strstr(copy, "#{") != 0) {
			format_log(es, "expanding inner format '%s'", copy);
			value = format_expand1(es, copy);
		} else {
			value = format_find(ft, copy, modifiers, time_format);
			if (value == NULL) {
				format_log(es, "format '%s' not found", copy);
				value = xstrdup("");
			} else {
				format_log(es, "format '%s' found: %s", copy,
				    value);
			}
		}
	}

done:
	/* Expand again if required. */
	if (modifiers & FORMAT_EXPAND) {
		new = format_expand1(es, value);
		free(value);
		value = new;
	} else if (modifiers & FORMAT_EXPANDTIME) {
		format_copy_state(&next, es, FORMAT_EXPAND_TIME);
		new = format_expand1(&next, value);
		free(value);
		value = new;
	}

	/* Perform substitution if any. */
	for (i = 0; i < nsub; i++) {
		left = format_expand1(es, sub[i]->argv[0]);
		right = format_expand1(es, sub[i]->argv[1]);
		new = format_sub(sub[i], value, left, right);
		format_log(es, "substitute '%s' to '%s': %s", left, right, new);
		free(value);
		value = new;
		free(right);
		free(left);
	}

	/* Truncate the value if needed. */
	if (limit > 0) {
		new = format_trim_left(value, limit);
		if (marker != NULL && strcmp(new, value) != 0) {
			free(value);
			xasprintf(&value, "%s%s", new, marker);
		} else {
			free(value);
			value = new;
		}
		format_log(es, "applied length limit %d: %s", limit, value);
	} else if (limit < 0) {
		new = format_trim_right(value, -limit);
		if (marker != NULL && strcmp(new, value) != 0) {
			free(value);
			xasprintf(&value, "%s%s", marker, new);
		} else {
			free(value);
			value = new;
		}
		format_log(es, "applied length limit %d: %s", limit, value);
	}

	/* Pad the value if needed. */
	if (width > 0) {
		new = utf8_padcstr(value, width);
		free(value);
		value = new;
		format_log(es, "applied padding width %d: %s", width, value);
	} else if (width < 0) {
		new = utf8_rpadcstr(value, -width);
		free(value);
		value = new;
		format_log(es, "applied padding width %d: %s", width, value);
	}

	/* Replace with the length or width if needed. */
	if (modifiers & FORMAT_LENGTH) {
		xasprintf(&new, "%zu", strlen(value));
		free(value);
		value = new;
		format_log(es, "replacing with length: %s", new);
	}
	if (modifiers & FORMAT_WIDTH) {
		xasprintf(&new, "%u", format_width(value));
		free(value);
		value = new;
		format_log(es, "replacing with width: %s", new);
	}

	/* Expand the buffer and copy in the value. */
	valuelen = strlen(value);
	while (*len - *off < valuelen + 1) {
		*buf = xreallocarray(*buf, 2, *len);
		*len *= 2;
	}
	memcpy(*buf + *off, value, valuelen);
	*off += valuelen;

	format_log(es, "replaced '%s' with '%s'", copy0, value);
	free(value);

	free(sub);
	format_free_modifiers(list, count);
	free(copy0);
	free(time_format);
	return (0);

fail:
	format_log(es, "failed %s", copy0);

	free(sub);
	format_free_modifiers(list, count);
	free(copy0);
	free(time_format);
	return (-1);
}

/* Expand keys in a template. */
static char *
format_expand1(struct format_expand_state *es, const char *fmt)
{
	struct format_tree	*ft = es->ft;
	char			*buf, *out, *name;
	const char		*ptr, *s, *style_end = NULL;
	size_t			 off, len, n, outlen;
	int			 ch, brackets;

	if (es->loop == 0)
		event_raise_text(EVENT_FORMAT_EXPANDING, fmt);
	char			 expanded[8192];

	if (fmt == NULL || *fmt == '\0')
		return (xstrdup(""));

	if (es->loop == FORMAT_LOOP_LIMIT) {
		format_log(es, "reached loop limit (%u)", FORMAT_LOOP_LIMIT);
		return (xstrdup(""));
	}
	es->loop++;

	format_log(es, "expanding format: %s", fmt);

	if ((es->flags & FORMAT_EXPAND_TIME) && strchr(fmt, '%') != NULL) {
		if (es->time == 0) {
			es->time = time(NULL);
			localtime_r(&es->time, &es->tm);
		}
		if (format_strftime(expanded, sizeof expanded, fmt,
		    &es->tm) == 0) {
			format_log(es, "format is too long");
			return (xstrdup(""));
		}
		if (format_logging(ft) && strcmp(expanded, fmt) != 0)
			format_log(es, "after time expanded: %s", expanded);
		fmt = expanded;
	}

	len = 64;
	buf = xmalloc(len);
	off = 0;

	while (*fmt != '\0') {
		if (*fmt != '#') {
			while (len - off < 2) {
				buf = xreallocarray(buf, 2, len);
				len *= 2;
			}
			buf[off++] = *fmt++;
			continue;
		}
		if (*fmt++ == '\0')
			break;

		ch = (u_char)*fmt++;
		switch (ch) {
		case '(':
			brackets = 1;
			for (ptr = fmt; *ptr != '\0'; ptr++) {
				if (*ptr == '(')
					brackets++;
				if (*ptr == ')' && --brackets == 0)
					break;
			}
			if (*ptr != ')' || brackets != 0)
				break;
			n = ptr - fmt;

			name = xstrndup(fmt, n);
			format_log(es, "found #(): %s", name);

			if ((ft->flags & FORMAT_NOJOBS) ||
			    (es->flags & FORMAT_EXPAND_NOJOBS)) {
				out = xstrdup("");
				format_log(es, "#() is disabled");
			} else {
				out = format_job_get(es, name);
				format_log(es, "#() result: %s", out);
			}
			free(name);

			outlen = strlen(out);
			while (len - off < outlen + 1) {
				buf = xreallocarray(buf, 2, len);
				len *= 2;
			}
			memcpy(buf + off, out, outlen);
			off += outlen;

			free(out);

			fmt += n + 1;
			continue;
		case '{':
			ptr = format_skip((char *)fmt - 2, "}");
			if (ptr == NULL)
				break;
			n = ptr - fmt;

			format_log(es, "found #{}: %.*s", (int)n, fmt);
			if (format_replace(es, fmt, n, &buf, &len, &off) != 0)
				break;
			fmt += n + 1;
			continue;
		case '[':
		case '#':
			/*
			 * If ##[ (with two or more #s), then it is a style and
			 * can be left for format_draw to handle.
			 */
			ptr = fmt - (ch == '[');
			n = 2 - (ch == '[');
			while (*ptr == '#') {
				ptr++;
				n++;
			}
			if (*ptr == '[') {
				style_end = format_skip(fmt - 2, "]");
				format_log(es, "found #*%zu[", n);
				while (len - off < n + 2) {
					buf = xreallocarray(buf, 2, len);
					len *= 2;
				}
				memcpy(buf + off, fmt - 2, n + 1);
				off += n + 1;
				fmt = ptr + 1;
				continue;
			}
			/* FALLTHROUGH */
		case '}':
		case ',':
			format_log(es, "found #%c", ch);
			while (len - off < 2) {
				buf = xreallocarray(buf, 2, len);
				len *= 2;
			}
			buf[off++] = ch;
			continue;
		default:
			s = NULL;
			if (fmt > style_end) { /* skip inside #[] */
				if (ch >= 'A' && ch <= 'Z')
					s = format_upper[ch - 'A'];
				else if (ch >= 'a' && ch <= 'z')
					s = format_lower[ch - 'a'];
			}
			if (s == NULL) {
				while (len - off < 3) {
					buf = xreallocarray(buf, 2, len);
					len *= 2;
				}
				buf[off++] = '#';
				buf[off++] = ch;
				continue;
			}
			n = strlen(s);
			format_log(es, "found #%c: %s", ch, s);
			if (format_replace(es, s, n, &buf, &len, &off) != 0)
				break;
			continue;
		}

		break;
	}
	buf[off] = '\0';

	format_log(es, "result is: %s", buf);
	es->loop--;

	return (buf);
}

/* Expand keys in a template, passing through strftime first. */
char *
format_expand_time(struct format_tree *ft, const char *fmt)
{
	struct format_expand_state	es;

	memset(&es, 0, sizeof es);
	es.ft = ft;
	es.flags = FORMAT_EXPAND_TIME;
	return (format_expand1(&es, fmt));
}

/*
 * A field's value, typed as its callback gives it: a tool's Query and List
 * read their fields by this (server-tool.c). 0 if key is not in the table. A
 * text value is the caller's to free.
 */
int
format_field(struct format_tree *ft, const char *key, struct format_value *fv)
{
	const struct format_table_entry	*fte;

	fte = format_table_get(key);
	if (fte == NULL)
		return (0);
	fte->get(ft, fv);
	return (1);
}

/*
 * A variable's value as #{key} shows it, as text: a user option (@name, the
 * tree's pane's, window's or session's, or the global one), a variable added
 * to the tree (a hook's hook_pane) or a field. NULL if it has none.
 */
char *
format_lookup(struct format_tree *ft, const char *key)
{
	return (format_find(ft, key, 0, NULL));
}

/* Expand keys in a template. */
char *
format_expand(struct format_tree *ft, const char *fmt)
{
	struct format_expand_state	es;

	memset(&es, 0, sizeof es);
	es.ft = ft;
	es.flags = 0;
	return (format_expand1(&es, fmt));
}

/* Expand a single string. */
char *
format_single(struct cmdq_item *item, const char *fmt, struct client *c,
    struct session *s, struct winlink *wl, struct window_pane *wp)
{
	struct format_tree	*ft;
	char			*expanded;

	ft = format_create_defaults(item, c, s, wl, wp);
	expanded = format_expand(ft, fmt);
	format_free(ft);
	return (expanded);
}

/* Expand a single string using state. */
char *
format_single_from_state(struct cmdq_item *item, const char *fmt,
    struct client *c, struct cmd_find_state *fs)
{
	return (format_single(item, fmt, c, fs->s, fs->wl, fs->wp));
}

/* Expand a single string using target. */
char *
format_single_from_target(struct cmdq_item *item, const char *fmt)
{
	struct client	*tc = cmdq_get_target_client(item);

	return (format_single_from_state(item, fmt, tc, cmdq_get_target(item)));
}

/* Create and add defaults. */
struct format_tree *
format_create_defaults(struct cmdq_item *item, struct client *c,
    struct session *s, struct winlink *wl, struct window_pane *wp)
{
	struct format_tree	*ft;

	if (item != NULL)
		ft = format_create(cmdq_get_client(item), item, FORMAT_NONE, 0);
	else
		ft = format_create(NULL, item, FORMAT_NONE, 0);
	format_defaults(ft, c, s, wl, wp);
	return (ft);
}

/* Create and add defaults using state. */
struct format_tree *
format_create_from_state(struct cmdq_item *item, struct client *c,
    struct cmd_find_state *fs)
{
	return (format_create_defaults(item, c, fs->s, fs->wl, fs->wp));
}

/* Create and add defaults using target. */
struct format_tree *
format_create_from_target(struct cmdq_item *item)
{
	struct client	*tc = cmdq_get_target_client(item);

	return (format_create_from_state(item, tc, cmdq_get_target(item)));
}

/* Set defaults for any of arguments that are not NULL. */
void
format_defaults(struct format_tree *ft, struct client *c, struct session *s,
    struct winlink *wl, struct window_pane *wp)
{
	struct paste_buffer	*pb;

	if (c != NULL && c->name != NULL)
		log_debug("%s: c=%s", __func__, c->name);
	else
		log_debug("%s: c=none", __func__);
	if (s != NULL)
		log_debug("%s: s=$%u", __func__, s->id);
	else
		log_debug("%s: s=none", __func__);
	if (wl != NULL)
		log_debug("%s: wl=%u", __func__, wl->idx);
	else
		log_debug("%s: wl=none", __func__);
	if (wp != NULL)
		log_debug("%s: wp=%%%u", __func__, wp->id);
	else
		log_debug("%s: wp=none", __func__);

	if (c != NULL && s != NULL && c->session != s)
		log_debug("%s: session does not match", __func__);

	if (wp != NULL)
		ft->type = FORMAT_TYPE_PANE;
	else if (wl != NULL)
		ft->type = FORMAT_TYPE_WINDOW;
	else if (s != NULL)
		ft->type = FORMAT_TYPE_SESSION;
	else
		ft->type = FORMAT_TYPE_UNKNOWN;

	if (s == NULL && c != NULL)
		s = c->session;
	if (wl == NULL && s != NULL)
		wl = s->curw;
	if (wp == NULL && wl != NULL)
		wp = wl->window->active;

	if (c != NULL)
		format_defaults_client(ft, c);
	if (s != NULL)
		format_defaults_session(ft, s);
	if (wl != NULL)
		format_defaults_winlink(ft, wl);
	if (wp != NULL)
		format_defaults_pane(ft, wp);

	pb = paste_get_top(NULL);
	if (pb != NULL)
		format_defaults_paste_buffer(ft, pb);
}

/* Set default format keys for a session. */
static void
format_defaults_session(struct format_tree *ft, struct session *s)
{
	ft->s = s;
}

/* Set default format keys for a client. */
static void
format_defaults_client(struct format_tree *ft, struct client *c)
{
	if (ft->s == NULL)
		ft->s = c->session;
	ft->c = c;
}

/* Set default format keys for a window. */
void
format_defaults_window(struct format_tree *ft, struct window *w)
{
	ft->w = w;
}

/* Set default format keys for a winlink. */
static void
format_defaults_winlink(struct format_tree *ft, struct winlink *wl)
{
	if (ft->w == NULL)
		format_defaults_window(ft, wl->window);
	ft->wl = wl;
}

/* Set default format keys for a window pane. */
void
format_defaults_pane(struct format_tree *ft, struct window_pane *wp)
{
	struct window_mode_entry	*wme;

	if (ft->w == NULL)
		format_defaults_window(ft, wp->window);
	ft->wp = wp;

	wme = TAILQ_FIRST(&wp->modes);
	if (wme != NULL && wme->mode->formats != NULL)
		wme->mode->formats(wme, ft);
}

/* Set default format keys for paste buffer. */
void
format_defaults_paste_buffer(struct format_tree *ft, struct paste_buffer *pb)
{
	ft->pb = pb;
}

static int
format_is_word_separator(const char *ws, const struct grid_cell *gc)
{
	if (utf8_cstrhas(ws, &gc->data))
		return (1);
	if (gc->flags & GRID_FLAG_TAB)
		return (1);
	return gc->data.size == 1 && *gc->data.data == ' ';
}

/* Return word at given coordinates. Caller frees. */
char *
format_grid_word(struct grid *gd, u_int x, u_int y)
{
	const struct grid_line	*gl;
	struct grid_cell	 gc;
	const char		*ws;
	struct utf8_data	*ud = NULL;
	u_int			 end;
	size_t			 size = 0;
	int			 found = 0;
	char			*s = NULL;

	ws = options_get_string(global_s_options, "word-separators");

	for (;;) {
		grid_get_cell(gd, x, y, &gc);
		if ((~gc.flags & GRID_FLAG_PADDING) &&
		    format_is_word_separator(ws, &gc)) {
			found = 1;
			break;
		}

		if (x == 0) {
			if (y == 0)
				break;
			gl = grid_peek_line(gd, y - 1);
			if (~gl->flags & GRID_LINE_WRAPPED)
				break;
			y--;
			x = grid_line_length(gd, y);
			if (x == 0)
				break;
		}
		x--;
	}
	for (;;) {
		if (found) {
			end = grid_line_length(gd, y);
			if (end == 0 || x == end - 1) {
				if (y == gd->hsize + gd->sy - 1)
					break;
				gl = grid_peek_line(gd, y);
				if (~gl->flags & GRID_LINE_WRAPPED)
					break;
				y++;
				x = 0;
			} else
				x++;
		}
		found = 1;

		grid_get_cell(gd, x, y, &gc);
		if (gc.flags & GRID_FLAG_PADDING)
			continue;
		if (format_is_word_separator(ws, &gc))
			break;

		ud = xreallocarray(ud, size + 2, sizeof *ud);
		memcpy(&ud[size++], &gc.data, sizeof *ud);
	}
	if (size != 0) {
		ud[size].size = 0;
		s = utf8_tocstr(ud);
		free(ud);
	}
	return (s);
}

/* Return line at given coordinates. Caller frees. */
char *
format_grid_line(struct grid *gd, u_int y)
{
	struct grid_cell	 gc;
	struct utf8_data	*ud = NULL;
	u_int			 x;
	size_t			 size = 0;
	char			*s = NULL;

	for (x = 0; x < grid_line_length(gd, y); x++) {
		grid_get_cell(gd, x, y, &gc);
		if (gc.flags & GRID_FLAG_PADDING)
			continue;

		ud = xreallocarray(ud, size + 2, sizeof *ud);
		if (gc.flags & GRID_FLAG_TAB)
			utf8_set(&ud[size++], '\t');
		else
			memcpy(&ud[size++], &gc.data, sizeof *ud);
	}
	if (size != 0) {
		ud[size].size = 0;
		s = utf8_tocstr(ud);
		free(ud);
	}
	return (s);
}

/* Return hyperlink at given coordinates. Caller frees. */
char *
format_grid_hyperlink(struct grid *gd, u_int x, u_int y, struct screen* s)
{
	const char		*uri;
	struct grid_cell	 gc;

	for (;;) {
		grid_get_cell(gd, x, y, &gc);
		if (~gc.flags & GRID_FLAG_PADDING)
			break;
		if (x == 0)
			return (NULL);
		x--;
	}
	if (s->hyperlinks == NULL || gc.link == 0)
		return (NULL);
	if (!hyperlinks_get(s->hyperlinks, gc.link, &uri, NULL, NULL))
		return (NULL);
	return (xstrdup(uri));
}
