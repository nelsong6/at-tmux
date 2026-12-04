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
 * Tools' typed requests (ATT-55, language-and-tools.md section 2). A tool's
 * connection is a client flagged CLIENT_TOOL: no tty, no session, never drawn,
 * never listed, never a target. Each REQUEST (500) carries one Request and the
 * caller's facts; the glue (at-protocol gen/c) makes it the commands it runs,
 * which go through the client's queue unchanged, hooks included. The commands
 * fill the request's answer (struct cmdq_answer, on their cmdq_state) where
 * they print today, and a callback queued after them sends one ANSWER (501)
 * for the request's id. A Batch's requests each get their own answer, in
 * order, sent together as one Answers.
 *
 * This file also writes the parts of the glue it declares for the sessions
 * role: the caller's pane, the fields the definition's options don't place,
 * and the answer setters. A Query's or List's fields are the values format.c's
 * callbacks return, typed at the source (step 4, format_field).
 *
 * A Wait or LockChannel waits on its channel without holding the queue
 * (cmd-wait-for.c's tool waiters) and is answered when it is signalled or the
 * lock is taken. A Subscribe gets every event of its kinds, each with its id;
 * the events are built here, where notify.c, window.c, set-option and
 * wait-for report a change. A hook's typed action can take a program's
 * argument from the event it runs for (cmd.c's event arguments, filled from
 * server_tool_event_formats).
 *
 * A tool that goes has its waits and subscriptions ended and its commands not
 * yet run dropped; what already runs finishes and its answers go nowhere. An
 * idle tool is carried by upgrade-server with its subscriptions and Waits; a
 * running request is finished first.
 *
 * Later (not here): the command role's half of the glue (at_glue_extra_from_*,
 * section 5); Notify and Move.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"
#include "at-glue.h"

struct tool_request;

/* One request's answer, as its commands give it. */
struct cmdq_answer {
	struct tool_request	*tr;
	const At__Request	*request;	/* the request, never a Batch */
	At__Answer		*answer;	/* NULL: done, or what it printed */
	At__Output		*output;	/* what it printed, for a person */
	int			 no_pane;	/* its caller is in no pane */
};

/* A request from a tool, until its commands have run or its wait ends. */
struct tool_request {
	struct client		*c;
	uint32_t		 id;
	At__ToSessions		*message;	/* holds the request */
	struct cmdq_answer	*answers;	/* one per request a Batch holds */
	u_int			 nanswers;

	char			*channel;	/* a Wait's or LockChannel's */
	int			 lock;
	uint64_t		 move;		/* a WaitMove's */
	int			 held;		/* a held WaitShown or WindowPicture */
#define TOOL_HELD_SHOWN 1
#define TOOL_HELD_PICTURE 2
	char			*window;	/* the window it waits on, by name */
	int			 queued;	/* its turn on the queue has passed */
	TAILQ_ENTRY(tool_request) entry;	/* waiting on its channel, move or window */
};
static TAILQ_HEAD(, tool_request) server_tool_waits =
    TAILQ_HEAD_INITIALIZER(server_tool_waits);
/* WaitMoves held until their move is done (server_move_wait). */
static TAILQ_HEAD(, tool_request) server_tool_move_waits =
    TAILQ_HEAD_INITIALIZER(server_tool_move_waits);
/* WaitShowns and WindowPictures held until their window answers. */
static TAILQ_HEAD(, tool_request) server_tool_held =
    TAILQ_HEAD_INITIALIZER(server_tool_held);

/* A tool's subscription, by the id of the request that made it. */
struct tool_sub {
	struct client		*c;
	uint32_t		 id;
	uint32_t		 kinds;		/* 1 << At__EventKind */
	TAILQ_ENTRY(tool_sub)	 entry;
};
static TAILQ_HEAD(, tool_sub) server_tool_subs =
    TAILQ_HEAD_INITIALIZER(server_tool_subs);

/* A tool that has gone, its queue run until what already runs is done. */
struct tool_gone {
	struct client		*c;
	TAILQ_ENTRY(tool_gone)	 entry;
};
static TAILQ_HEAD(, tool_gone) server_tool_gone =
    TAILQ_HEAD_INITIALIZER(server_tool_gone);

/*
 * Set when the caller's facts named no pane while the glue built a request's
 * commands: its failure is then a target not found, not an invalid field. The
 * glue reports a failure only by its text, which nothing branches on.
 */
static int	server_tool_caller_missed;
/* Set when the caller is in this world but in no pane (which-world). */
static int	server_tool_caller_nopane;

static At__Answer *
server_tool_new_answer(At__Answer__AnswerCase answer_case)
{
	At__Answer	*a;

	a = xcalloc(1, sizeof *a);
	at__answer__init(a);
	a->answer_case = answer_case;
	return (a);
}

static void
server_tool_free_answer(At__Answer *a)
{
	if (a != NULL)
		protobuf_c_message_free_unpacked(&a->base, NULL);
}

/* An Error, with tmux's message for a person to read. */
static At__Answer *
server_tool_new_error(At__ErrorKind kind, const char *message)
{
	At__Answer	*a;

	a = server_tool_new_answer(AT__ANSWER__ANSWER_ERROR);
	a->error = xcalloc(1, sizeof *a->error);
	at__error__init(a->error);
	a->error->kind = kind;
	a->error->message = xstrdup(message);
	return (a);
}

/* A request done, with nothing to give back. */
static At__Answer *
server_tool_new_done(void)
{
	At__Answer	*a;

	a = server_tool_new_answer(AT__ANSWER__ANSWER_DONE);
	a->done = xcalloc(1, sizeof *a->done);
	at__done__init(a->done);
	return (a);
}

/*
 * Give an answer its result. An error stays: a request one of whose commands
 * failed is answered with that failure.
 */
static void
server_tool_put(struct cmdq_answer *ca, At__Answer *a)
{
	if (ca == NULL) {
		server_tool_free_answer(a);
		return;
	}
	if (ca->answer != NULL &&
	    ca->answer->answer_case == AT__ANSWER__ANSWER_ERROR &&
	    a->answer_case != AT__ANSWER__ANSWER_ERROR) {
		server_tool_free_answer(a);
		return;
	}
	server_tool_free_answer(ca->answer);
	ca->answer = a;
}

/* What a command printed (cmdq_print): lines for a person. */
void
server_tool_print(struct cmdq_answer *ca, struct evbuffer *evb)
{
	At__Output	*o;
	const char	*data = (const char *)EVBUFFER_DATA(evb);
	size_t		 len = EVBUFFER_LENGTH(evb);

	if (ca->output == NULL) {
		ca->output = xcalloc(1, sizeof *ca->output);
		at__output__init(ca->output);
	}
	o = ca->output;
	o->lines = xreallocarray(o->lines, o->n_lines + 1, sizeof *o->lines);
	o->lines[o->n_lines++] = xstrndup(data, len);
}

/* A command failed (cmdq_error). */
void
server_tool_error(struct cmdq_answer *ca, const char *msg)
{
	server_tool_put(ca, server_tool_new_error(AT__ERROR_KIND__ERROR_FAILED,
	    msg));
}

/* The failure just given was a target that does not exist (cmd-find). */
void
server_tool_not_found(struct cmdq_answer *ca)
{
	if (ca->answer != NULL &&
	    ca->answer->answer_case == AT__ANSWER__ANSWER_ERROR)
		ca->answer->error->kind = AT__ERROR_KIND__ERROR_NOT_FOUND;
}

/* The request an item's commands answer, or NULL. */
const struct At__Request *
server_tool_request(struct cmdq_item *item)
{
	struct cmdq_answer	*ca = cmdq_get_answer(item);

	if (ca == NULL)
		return (NULL);
	return (ca->request);
}

/* --------------------------------------------------- the answer setters */

#define SERVER_TOOL_SETTER(name, type, member, answer_case)		\
void									\
at_glue_answer_##name(struct cmdq_item *item, type *m)		\
{									\
	At__Answer	*a;						\
									\
	a = server_tool_new_answer(answer_case);			\
	a->member = m;							\
	server_tool_put(cmdq_get_answer(item), a);			\
}
SERVER_TOOL_SETTER(done, At__Done, done, AT__ANSWER__ANSWER_DONE)
SERVER_TOOL_SETTER(error, At__Error, error, AT__ANSWER__ANSWER_ERROR)
SERVER_TOOL_SETTER(record, At__Record, record, AT__ANSWER__ANSWER_RECORD)
SERVER_TOOL_SETTER(records, At__Records, records, AT__ANSWER__ANSWER_RECORDS)
SERVER_TOOL_SETTER(options, At__Options, options, AT__ANSWER__ANSWER_OPTIONS)
SERVER_TOOL_SETTER(environment, At__Environment, environment,
    AT__ANSWER__ANSWER_ENVIRONMENT)
SERVER_TOOL_SETTER(new_window, At__NewWindowAnswer, new_window,
    AT__ANSWER__ANSWER_NEW_WINDOW)
SERVER_TOOL_SETTER(new_pane, At__NewPaneAnswer, new_pane,
    AT__ANSWER__ANSWER_NEW_PANE)
SERVER_TOOL_SETTER(new_session, At__NewSessionAnswer, new_session,
    AT__ANSWER__ANSWER_NEW_SESSION)
SERVER_TOOL_SETTER(popup, At__PopupAnswer, popup, AT__ANSWER__ANSWER_POPUP)
SERVER_TOOL_SETTER(picker, At__PickerAnswer, picker, AT__ANSWER__ANSWER_PICKER)
SERVER_TOOL_SETTER(captured, At__Captured, captured,
    AT__ANSWER__ANSWER_CAPTURED)
SERVER_TOOL_SETTER(answers, At__Answers, answers, AT__ANSWER__ANSWER_ANSWERS)
SERVER_TOOL_SETTER(config_errors, At__ConfigErrors, config_errors,
    AT__ANSWER__ANSWER_CONFIG_ERRORS)
SERVER_TOOL_SETTER(bindings, At__Bindings, bindings,
    AT__ANSWER__ANSWER_BINDINGS)
SERVER_TOOL_SETTER(move, At__MoveAnswer, move, AT__ANSWER__ANSWER_MOVE)
SERVER_TOOL_SETTER(roles, At__RunningRoles, roles, AT__ANSWER__ANSWER_ROLES)
SERVER_TOOL_SETTER(output, At__Output, output, AT__ANSWER__ANSWER_OUTPUT)
SERVER_TOOL_SETTER(started, At__RoleInstance, started,
    AT__ANSWER__ANSWER_STARTED)
SERVER_TOOL_SETTER(role_state, At__RoleState, role_state,
    AT__ANSWER__ANSWER_ROLE_STATE)
SERVER_TOOL_SETTER(processes, At__Processes, processes,
    AT__ANSWER__ANSWER_PROCESSES)
SERVER_TOOL_SETTER(usages, At__Usages, usages, AT__ANSWER__ANSWER_USAGES)
SERVER_TOOL_SETTER(window, At__WindowShown, window, AT__ANSWER__ANSWER_WINDOW)
SERVER_TOOL_SETTER(shown, At__Shown, shown, AT__ANSWER__ANSWER_SHOWN)
SERVER_TOOL_SETTER(picture, At__PictureTaken, picture,
    AT__ANSWER__ANSWER_PICTURE)

/* ------------------------------------------- answers in tmux's own terms */

static At__PaneId *
server_tool_pane_id(u_int id)
{
	At__PaneId	*p;

	p = xcalloc(1, sizeof *p);
	at__pane_id__init(p);
	p->id = id;
	return (p);
}

static At__WindowId *
server_tool_window_id(u_int id)
{
	At__WindowId	*w;

	w = xcalloc(1, sizeof *w);
	at__window_id__init(w);
	w->id = id;
	return (w);
}

static At__SessionId *
server_tool_session_id(u_int id)
{
	At__SessionId	*s;

	s = xcalloc(1, sizeof *s);
	at__session_id__init(s);
	s->id = id;
	return (s);
}

/* The pane split-window made. 1 if a tool is answered. */
int
server_tool_new_pane(struct cmdq_item *item, struct window_pane *wp)
{
	At__NewPaneAnswer	*m;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__new_pane_answer__init(m);
	m->pane = server_tool_pane_id(wp->id);
	at_glue_answer_new_pane(item, m);
	return (1);
}

/* The role start-program started. 1 if a tool is answered. */
int
server_tool_started(struct cmdq_item *item, uint64_t id, const char *role,
    pid_t pid)
{
	At__RoleInstance	*m;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__role_instance__init(m);
	m->id = id;
	m->role = xstrdup(role);
	m->pid = (uint32_t)pid;
	at_glue_answer_started(item, m);
	return (1);
}

/* A role start's state, as wait-role answers it. 1 if a tool is answered. */
int
server_tool_role_state(struct cmdq_item *item, uint64_t id, const char *role,
    pid_t pid, int ready, int ended, long long exit, const char *how,
    const char *output)
{
	At__RoleState	*m;
	At__RoleInstance *ri;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	ri = xcalloc(1, sizeof *ri);
	at__role_instance__init(ri);
	ri->id = id;
	ri->role = xstrdup(role);
	ri->pid = (uint32_t)pid;
	m = xcalloc(1, sizeof *m);
	at__role_state__init(m);
	m->instance = ri;
	m->ready = ready;
	m->ended = ended;
	m->exit = exit;
	m->how = xstrdup(how == NULL ? "" : how);
	m->output = xstrdup(output == NULL ? "" : output);
	at_glue_answer_role_state(item, m);
	return (1);
}

/* The window new-window or break-pane made (or found). */
int
server_tool_new_window(struct cmdq_item *item, struct winlink *wl,
    struct window_pane *wp)
{
	At__NewWindowAnswer	*m;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__new_window_answer__init(m);
	m->window = server_tool_window_id(wl->window->id);
	if (wp == NULL)
		wp = wl->window->active;
	if (wp != NULL)
		m->pane = server_tool_pane_id(wp->id);
	m->index = wl->idx;
	at_glue_answer_new_window(item, m);
	return (1);
}

/* The session new-session made, or found with -A. */
int
server_tool_new_session(struct cmdq_item *item, struct session *s)
{
	At__NewSessionAnswer	*m;
	struct winlink		*wl = s->curw;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__new_session_answer__init(m);
	m->session = server_tool_session_id(s->id);
	if (wl != NULL) {
		m->window = server_tool_window_id(wl->window->id);
		if (wl->window->active != NULL)
			m->pane = server_tool_pane_id(wl->window->active->id);
	}
	at_glue_answer_new_session(item, m);
	return (1);
}

/* A value that is not set here. */
static At__Value *
server_tool_unset(void)
{
	At__Value	*v;

	v = xcalloc(1, sizeof *v);
	at__value__init(v);
	v->value_case = AT__VALUE__VALUE_UNSET;
	v->unset = xcalloc(1, sizeof *v->unset);
	at__unset__init(v->unset);
	return (v);
}

/*
 * A field's value as its format callback types it. Takes the text. A time
 * tmux never set (zero) is no moment, as #{...} shows it.
 */
static At__Value *
server_tool_value(struct format_value *fv)
{
	At__Value	*v;
	struct timeval	*tv;

	switch (fv->type) {
	case FORMAT_VALUE_TEXT:
		if (fv->u.text.s == NULL)
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_NUMBER:
		if (!fv->u.number.set)
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_FLAG:
		if (!fv->u.flag.set)
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_TIME:
		if (!fv->u.time.set || !timerisset(&fv->u.time.tv))
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_PANE:
		if (!fv->u.pane.set)
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_WINDOW:
		if (!fv->u.window.set)
			return (server_tool_unset());
		break;
	case FORMAT_VALUE_SESSION:
		if (!fv->u.session.set)
			return (server_tool_unset());
		break;
	}

	v = xcalloc(1, sizeof *v);
	at__value__init(v);
	switch (fv->type) {
	case FORMAT_VALUE_TEXT:
		v->value_case = AT__VALUE__VALUE_TEXT;
		v->text = fv->u.text.s;
		break;
	case FORMAT_VALUE_NUMBER:
		v->value_case = AT__VALUE__VALUE_NUMBER;
		v->number = fv->u.number.n;
		break;
	case FORMAT_VALUE_FLAG:
		v->value_case = AT__VALUE__VALUE_FLAG;
		v->flag = fv->u.flag.on;
		break;
	case FORMAT_VALUE_TIME:
		tv = &fv->u.time.tv;
		v->value_case = AT__VALUE__VALUE_TIME;
		v->time = (int64_t)tv->tv_sec * 1000 + tv->tv_usec / 1000;
		break;
	case FORMAT_VALUE_PANE:
		v->value_case = AT__VALUE__VALUE_PANE;
		v->pane = server_tool_pane_id(fv->u.pane.id);
		break;
	case FORMAT_VALUE_WINDOW:
		v->value_case = AT__VALUE__VALUE_WINDOW;
		v->window = server_tool_window_id(fv->u.window.id);
		break;
	case FORMAT_VALUE_SESSION:
		v->value_case = AT__VALUE__VALUE_SESSION;
		v->session = server_tool_session_id(fv->u.session.id);
		break;
	}
	return (v);
}

/* Add one field's value to a record; with no value, only if asked for. */
static void
server_tool_add_field(At__Record *r, struct format_tree *ft,
    const At__FieldRef *ref, int asked)
{
	const struct at_glue_field	*f = NULL;
	At__FieldValue			*fv;
	At__Value			*value;
	struct format_value		 typed;
	char				*name, *text;

	if (ref->field_case == AT__FIELD_REF__FIELD_KNOWN) {
		f = at_glue_field_by_id(ref->known);
		if (f == NULL || !format_field(ft, f->name, &typed))
			return;
		value = server_tool_value(&typed);
	} else if (ref->field_case == AT__FIELD_REF__FIELD_USER_OPTION) {
		xasprintf(&name, "@%s", ref->user_option);
		text = format_lookup(ft, name);
		free(name);
		if (text == NULL)
			value = server_tool_unset();
		else {
			value = xcalloc(1, sizeof *value);
			at__value__init(value);
			value->value_case = AT__VALUE__VALUE_TEXT;
			value->text = text;
		}
	} else
		return;
	if (value->value_case == AT__VALUE__VALUE_UNSET && !asked) {
		protobuf_c_message_free_unpacked(&value->base, NULL);
		return;
	}

	fv = xcalloc(1, sizeof *fv);
	at__field_value__init(fv);
	fv->field = xcalloc(1, sizeof *fv->field);
	at__field_ref__init(fv->field);
	fv->field->field_case = ref->field_case;
	if (f != NULL)
		fv->field->known = f->field;
	else
		fv->field->user_option = xstrdup(ref->user_option);
	fv->value = value;

	r->values = xreallocarray(r->values, r->n_values + 1,
	    sizeof *r->values);
	r->values[r->n_values++] = fv;
}

/* The record of one object: the fields asked for, or every field. */
static At__Record *
server_tool_record(struct cmdq_item *item, struct format_tree *ft)
{
	const At__Request	*r = server_tool_request(item);
	At__FieldRef		**fields = NULL, ref;
	At__Record		*record;
	size_t			 n = 0, i;

	if (r->request_case == AT__REQUEST__REQUEST_QUERY) {
		fields = r->query->fields;
		n = r->query->n_fields;
	} else if (r->request_case == AT__REQUEST__REQUEST_LIST) {
		fields = r->list->fields;
		n = r->list->n_fields;
	}

	record = xcalloc(1, sizeof *record);
	at__record__init(record);
	if (n != 0) {
		for (i = 0; i < n; i++)
			server_tool_add_field(record, ft, fields[i], 1);
		return (record);
	}
	at__field_ref__init(&ref);
	ref.field_case = AT__FIELD_REF__FIELD_KNOWN;
	for (i = 0; i < at_glue_nfields; i++) {
		ref.known = at_glue_fields[i].field;
		server_tool_add_field(record, ft, &ref, 0);
	}
	return (record);
}

/* A Query's answer: the target's record (display-message -p). */
int
server_tool_query(struct cmdq_item *item, struct format_tree *ft)
{
	const At__Request	*r = server_tool_request(item);

	if (r == NULL || r->request_case != AT__REQUEST__REQUEST_QUERY)
		return (0);
	struct cmdq_answer	*ca = cmdq_get_answer(item);
	struct format_tree	*bare;

	/* A caller in this world but in no pane: its record has no pane. */
	if (ca != NULL && ca->no_pane) {
		bare = format_create(NULL, item, FORMAT_NONE, 0);
		at_glue_answer_record(item, server_tool_record(item, bare));
		format_free(bare);
		return (1);
	}
	at_glue_answer_record(item, server_tool_record(item, ft));
	return (1);
}

/* A List is answered: no objects yet. */
void
server_tool_list(struct cmdq_item *item)
{
	At__Records	*m;

	if (cmdq_get_answer(item) == NULL)
		return;
	m = xcalloc(1, sizeof *m);
	at__records__init(m);
	at_glue_answer_records(item, m);
}

/* One more object of a List (the list-* loops). */
void
server_tool_add_record(struct cmdq_item *item, struct format_tree *ft)
{
	struct cmdq_answer	*ca = cmdq_get_answer(item);
	At__Records		*m;

	if (ca == NULL || ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_RECORDS)
		return;
	m = ca->answer->records;
	m->records = xreallocarray(m->records, m->n_records + 1,
	    sizeof *m->records);
	m->records[m->n_records++] = server_tool_record(item, ft);
}

/* show-options is answered: no options yet. */
int
server_tool_options(struct cmdq_item *item)
{
	At__Options	*m;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__options__init(m);
	at_glue_answer_options(item, m);
	return (1);
}

/* One option of show-options, by its type in the options table. */
int
server_tool_add_option(struct cmdq_item *item, struct options_entry *o,
    const char *name, int idx, int parent)
{
	struct cmdq_answer			*ca = cmdq_get_answer(item);
	const struct options_table_entry	*oe = options_table_entry(o);
	At__Options				*m;
	At__OptionValue				*ov;
	At__Value				*v;

	if (ca == NULL)
		return (0);
	if (ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_OPTIONS)
		return (1);
	m = ca->answer->options;

	/* A number or flag option is its number; any other, its text. */
	v = xcalloc(1, sizeof *v);
	at__value__init(v);
	if (oe != NULL && oe->type == OPTIONS_TABLE_NUMBER &&
	    !options_is_array(o)) {
		v->value_case = AT__VALUE__VALUE_NUMBER;
		v->number = options_get_number(options_owner(o),
		    options_name(o));
	} else if (oe != NULL && oe->type == OPTIONS_TABLE_FLAG &&
	    !options_is_array(o)) {
		v->value_case = AT__VALUE__VALUE_FLAG;
		v->flag = (options_get_number(options_owner(o),
		    options_name(o)) != 0);
	} else {
		v->value_case = AT__VALUE__VALUE_TEXT;
		v->text = options_to_string(o, idx, 1);
	}

	ov = xcalloc(1, sizeof *ov);
	at__option_value__init(ov);
	ov->name = xstrdup(name);
	ov->value = v;
	ov->inherited = parent;
	m->options = xreallocarray(m->options, m->n_options + 1,
	    sizeof *m->options);
	m->options[m->n_options++] = ov;
	return (1);
}

/* show-environment is answered: no variables yet. */
int
server_tool_environment(struct cmdq_item *item)
{
	At__Environment	*m;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__environment__init(m);
	at_glue_answer_environment(item, m);
	return (1);
}

/* One variable of show-environment. */
int
server_tool_add_variable(struct cmdq_item *item, struct environ_entry *envent)
{
	struct cmdq_answer		*ca = cmdq_get_answer(item);
	At__Environment			*m;
	At__EnvironmentVariable		*ev;

	if (ca == NULL)
		return (0);
	if (ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_ENVIRONMENT)
		return (1);
	m = ca->answer->environment;

	ev = xcalloc(1, sizeof *ev);
	at__environment_variable__init(ev);
	ev->name = xstrdup(envent->name);
	if (envent->value != NULL) {
		ev->_value_case = AT__ENVIRONMENT_VARIABLE___VALUE_VALUE;
		ev->value = xstrdup(envent->value);
	}
	ev->hidden = !!(envent->flags & ENVIRON_HIDDEN);
	m->variables = xreallocarray(m->variables, m->n_variables + 1,
	    sizeof *m->variables);
	m->variables[m->n_variables++] = ev;
	return (1);
}

/* capture-pane's lines, unless they go to a buffer. */
int
server_tool_captured(struct cmdq_item *item, const char *buf, size_t len)
{
	At__Captured	*m;
	At__CapturedLine *line;
	const char	*end, *next;

	if (cmdq_get_answer(item) == NULL)
		return (0);
	m = xcalloc(1, sizeof *m);
	at__captured__init(m);
	if (len > 0 && buf[len - 1] == '\n')
		len--;
	end = buf + len;
	while (len != 0 && buf <= end) {
		next = memchr(buf, '\n', end - buf);
		if (next == NULL)
			next = end;
		line = xcalloc(1, sizeof *line);
		at__captured_line__init(line);
		line->text = xstrndup(buf, next - buf);
		m->lines = xreallocarray(m->lines, m->n_lines + 1,
		    sizeof *m->lines);
		m->lines[m->n_lines++] = line;
		buf = next + 1;
	}
	at_glue_answer_captured(item, m);
	return (1);
}

/* A popup a tool showed has closed. */
void
server_tool_popup_closed(struct cmdq_item *item, int status)
{
	const At__Request	*r = server_tool_request(item);
	At__PopupAnswer		*m;

	/* A Picker's popup is answered with the pick, not this. */
	if (r == NULL || r->request_case != AT__REQUEST__REQUEST_POPUP)
		return;
	m = xcalloc(1, sizeof *m);
	at__popup_answer__init(m);
	m->exit = status;
	at_glue_answer_popup(item, m);
}

/*
 * A Picker's rows, as the picker program reads them today: depth, name,
 * description, hint, id and tags (space separated), tab separated, a row a
 * line (cmd-display-palette.c). The rows reach the resident program as typed
 * rows when resident.c speaks resident.proto (a later task). NULL if the item
 * answers no Picker.
 */
struct evbuffer *
server_tool_picker_rows(struct cmdq_item *item)
{
	const At__Request	*r = server_tool_request(item);
	const At__Row		*row;
	struct evbuffer		*evb;
	size_t			 i, j;

	if (r == NULL || r->request_case != AT__REQUEST__REQUEST_PICKER)
		return (NULL);
	if ((evb = evbuffer_new()) == NULL)
		fatalx("out of memory");
	for (i = 0; i < r->picker->n_rows; i++) {
		row = r->picker->rows[i];
		evbuffer_add_printf(evb, "%u\t%s\t%s\t%s\t%u\t", row->depth,
		    row->name, row->description, row->hint, row->id);
		for (j = 0; j < row->n_tags; j++) {
			evbuffer_add_printf(evb, "%s%s", j == 0 ? "" : " ",
			    row->tags[j]);
		}
		evbuffer_add(evb, "\n", 1);
	}
	return (evb);
}

/*
 * A Picker's pick: the picker program prints the picked row's id, then a tab
 * and the text for a row that asks for text; nothing, or a failure, is a
 * cancel.
 */
void
server_tool_picked(struct cmdq_item *item, int status, struct evbuffer *out)
{
	At__PickerAnswer	*m;
	char			*text, *tab, *end;
	unsigned long		 id;

	if (cmdq_get_answer(item) == NULL)
		return;
	m = xcalloc(1, sizeof *m);
	at__picker_answer__init(m);
	text = xstrndup((const char *)EVBUFFER_DATA(out), EVBUFFER_LENGTH(out));
	text[strcspn(text, "\r\n")] = '\0';
	if ((tab = strchr(text, '\t')) != NULL)
		*tab++ = '\0';
	id = strtoul(text, &end, 10);
	if (status != 0 || *text == '\0' || *end != '\0') {
		m->result_case = AT__PICKER_ANSWER__RESULT_CANCELLED;
		m->cancelled = xcalloc(1, sizeof *m->cancelled);
		at__done__init(m->cancelled);
	} else {
		m->result_case = AT__PICKER_ANSWER__RESULT_ROW;
		m->row = id;
		if (tab != NULL)
			m->text = xstrdup(tab);
	}
	free(text);
	at_glue_answer_picker(item, m);
}

/* ------------------------------------------------------ subscriptions */

/*
 * Events the sessions role keeps, numbered, so a subscriber that comes later
 * (a view started after the world, one resubscribing after a respawn, a role
 * that asks from the environment it started with) is sent what it missed
 * before the live ones (the house's rule that a reconnect replays from its
 * cursor). Two kinds are kept: the errors it logged (ErrorLogged,
 * Subscribe.errors_after) and the changes to the world's environments
 * (EnvironmentChanged, Subscribe.environment_after). Each is numbered from 1
 * in its own count and kept packed. The bound is 256 of each: an error line or
 * a variable is a few hundred bytes (a PATH a few thousand), so at most about
 * a megabyte, carried across upgrade-server as one option each; a burst
 * longer than that is the same line over and over, and its latest 256 say
 * what is wrong.
 */
#define SERVER_TOOL_KEPT 256
struct kept_event {
	uint64_t	 number;
	uint8_t		*buf;
	size_t		 len;
};
struct kept_events {
	const char		*option;	/* carried across upgrade-server */
	At__EventKind		 kind;
	struct kept_event	 ring[SERVER_TOOL_KEPT];
	u_int			 first;
	u_int			 n;
	uint64_t		 next;
};
static struct kept_events	 server_tool_errors = {
	.option = "@ordos-errors",
	.kind = AT__EVENT_KIND__EVENT_ERROR_LOGGED,
	.next = 1
};
static struct kept_events	 server_tool_env_changes = {
	.option = "@ordos-environment",
	.kind = AT__EVENT_KIND__EVENT_ENVIRONMENT_CHANGED,
	.next = 1
};

/* Keep an event, packed; the oldest goes once SERVER_TOOL_KEPT are. */
static void
server_tool_keep(struct kept_events *k, uint64_t number, uint8_t *buf,
    size_t len)
{
	struct kept_event	*ke;
	u_int			 slot;

	if (k->n == SERVER_TOOL_KEPT) {
		ke = &k->ring[k->first];
		free(ke->buf);
		k->first = (k->first + 1) % SERVER_TOOL_KEPT;
		k->n--;
	}
	slot = (k->first + k->n) % SERVER_TOOL_KEPT;
	ke = &k->ring[slot];
	ke->number = number;
	ke->buf = buf;
	ke->len = len;
	k->n++;
	if (number >= k->next)
		k->next = number + 1;
}

/* One event to one subscription. */
static void
server_tool_send_event(struct tool_sub *sub, At__Event *ev)
{
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	uint8_t			*buf;
	size_t			 len;

	if (sub->c->flags & CLIENT_DEAD)
		return;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_EVENT;
	fs.event = ev;
	fs.id = sub->id;
	len = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(len);
	at__from_sessions__pack(&fs, buf);
	if (proc_send(sub->c->peer, MSG_LANGUAGE_EVENT, -1, buf, len) != 0)
		log_debug("%s: event not sent", sub->c->name);
	free(buf);
}

/*
 * The kept events of one kind numbered after the number a subscription gives
 * (all of them if it gives none), to it.
 */
static void
server_tool_replay_kept(struct tool_sub *sub, struct kept_events *k,
    int has_after, uint64_t after)
{
	struct kept_event	*ke;
	At__Event		 ev = AT__EVENT__INIT;
	ProtobufCMessage	*m;
	u_int			 i;

	if (~sub->kinds & (1U << k->kind))
		return;
	for (i = 0; i < k->n; i++) {
		ke = &k->ring[(k->first + i) % SERVER_TOOL_KEPT];
		if (has_after && ke->number <= after)
			continue;
		if (k->kind == AT__EVENT_KIND__EVENT_ERROR_LOGGED) {
			m = protobuf_c_message_unpack(
			    &at__error_logged__descriptor, NULL, ke->len,
			    ke->buf);
			ev.event_case = AT__EVENT__EVENT_ERROR_LOGGED;
			ev.error_logged = (At__ErrorLogged *)m;
		} else {
			m = protobuf_c_message_unpack(
			    &at__environment_changed__descriptor, NULL,
			    ke->len, ke->buf);
			ev.event_case = AT__EVENT__EVENT_ENVIRONMENT_CHANGED;
			ev.environment_changed = (At__EnvironmentChanged *)m;
		}
		if (m == NULL)
			continue;
		server_tool_send_event(sub, &ev);
		protobuf_c_message_free_unpacked(m, NULL);
	}
}

/*
 * A new subscription is first sent the kept errors and environment changes
 * numbered after the numbers it gives (or all of them); the server's one
 * thread means no live one comes between these and the next, so none is
 * missed or sent twice.
 */
static void
server_tool_replay(struct tool_sub *sub, const At__Subscribe *m)
{
	server_tool_replay_kept(sub, &server_tool_errors,
	    m->_errors_after_case == AT__SUBSCRIBE___ERRORS_AFTER_ERRORS_AFTER,
	    m->errors_after);
	server_tool_replay_kept(sub, &server_tool_env_changes,
	    m->_environment_after_case ==
	    AT__SUBSCRIBE___ENVIRONMENT_AFTER_ENVIRONMENT_AFTER,
	    m->environment_after);
}

/*
 * upgrade-server: one kind's kept events and its next number, as one option
 * the new build reads (server_tool_kept_import): the next number, then each
 * event's number and packed bytes in hex, oldest first.
 */
static void
server_tool_export_kept(struct kept_events *k)
{
	struct evbuffer		*evb;
	struct kept_event	*ke;
	u_int			 i;
	size_t			 j;

	evb = evbuffer_new();
	evbuffer_add_printf(evb, "%llu", (unsigned long long)k->next);
	for (i = 0; i < k->n; i++) {
		ke = &k->ring[(k->first + i) % SERVER_TOOL_KEPT];
		evbuffer_add_printf(evb, ";%llu:", (unsigned long long)ke->number);
		for (j = 0; j < ke->len; j++)
			evbuffer_add_printf(evb, "%02x", ke->buf[j]);
	}
	options_set_string(global_options, k->option, 0, "%.*s",
	    (int)EVBUFFER_LENGTH(evb), (const char *)EVBUFFER_DATA(evb));
	evbuffer_free(evb);
}

/* The kept errors and environment changes, for the new build. */
void
server_tool_kept_export(void)
{
	server_tool_export_kept(&server_tool_errors);
	server_tool_export_kept(&server_tool_env_changes);
}

/* Saved for the new build: this one carries on keeping them itself. */
void
server_tool_kept_exported(void)
{
	struct kept_events	*kinds[] = {
		&server_tool_errors, &server_tool_env_changes
	};
	struct options_entry	*o;
	u_int			 i;

	for (i = 0; i < nitems(kinds); i++) {
		o = options_get_only(global_options, kinds[i]->option);
		if (o != NULL)
			options_remove_or_default(o, -1, NULL);
	}
}

/* One kind's kept events, if an older build handed them over. */
static void
server_tool_import_kept(struct kept_events *k)
{
	struct options_entry	*o;
	char			*copy, *next, *item, *colon;
	uint8_t			*buf;
	size_t			 len, j;
	uint64_t		 number;
	u_int			 byte;

	o = options_get_only(global_options, k->option);
	if (o == NULL)
		return;
	copy = xstrdup(options_get_string(global_options, k->option));
	options_remove_or_default(o, -1, NULL);
	next = copy;
	item = strsep(&next, ";");
	number = strtoull(item, NULL, 10);
	while ((item = strsep(&next, ";")) != NULL) {
		if ((colon = strchr(item, ':')) == NULL)
			continue;
		*colon++ = '\0';
		len = strlen(colon) / 2;
		buf = xmalloc(len == 0 ? 1 : len);
		for (j = 0; j < len; j++) {
			if (sscanf(colon + 2 * j, "%2x", &byte) != 1)
				break;
			buf[j] = (uint8_t)byte;
		}
		if (j != len) {
			free(buf);
			continue;
		}
		server_tool_keep(k, strtoull(item, NULL, 10), buf, len);
	}
	if (number > k->next)
		k->next = number;
	free(copy);
}

/* The errors and environment changes an older build kept. */
void
server_tool_kept_import(void)
{
	server_tool_import_kept(&server_tool_errors);
	server_tool_import_kept(&server_tool_env_changes);
}

/*
 * The number of the world's last environment change (0 before any), which
 * every program the world starts is given as ORDOS_ENVIRONMENT, so it can
 * subscribe from exactly the environment it started with.
 */
uint64_t
server_tool_environment_number(void)
{
	return (server_tool_env_changes.next - 1);
}

static struct tool_sub *
server_tool_subscribe(struct client *c, uint32_t id, const At__Subscribe *m)
{
	struct tool_sub	*sub;
	size_t		 i;

	sub = xcalloc(1, sizeof *sub);
	sub->c = c;
	sub->id = id;
	for (i = 0; i < m->n_events; i++) {
		if ((u_int)m->events[i] < 32)
			sub->kinds |= (1U << m->events[i]);
	}
	if (m->n_events == 0)
		sub->kinds = ~0U;	/* no kinds asks for every kind */
	TAILQ_INSERT_TAIL(&server_tool_subs, sub, entry);
	log_debug("%s: subscription %u (%#x)", c->name, id, sub->kinds);
	return (sub);
}

static int
server_tool_unsubscribe(struct client *c, uint32_t id)
{
	struct tool_sub	*sub;

	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if (sub->c == c && sub->id == id) {
			TAILQ_REMOVE(&server_tool_subs, sub, entry);
			free(sub);
			return (0);
		}
	}
	return (-1);
}

/* Whether any tool wants this kind of event. */
static int
server_tool_wants(At__EventKind kind)
{
	struct tool_sub	*sub;

	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if (sub->kinds & (1U << kind))
			return (1);
	}
	return (0);
}

/* An event to every subscription of its kind, each with its id. */
static void
server_tool_emit(At__EventKind kind, At__Event *ev)
{
	struct tool_sub		*sub;
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	uint8_t			*buf;
	size_t			 len;

	fs.message_case = AT__FROM_SESSIONS__MESSAGE_EVENT;
	fs.event = ev;
	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if ((~sub->kinds & (1U << kind)) ||
		    (sub->c->flags & CLIENT_DEAD))
			continue;
		fs.id = sub->id;
		len = at__from_sessions__get_packed_size(&fs);
		buf = xmalloc(len);
		at__from_sessions__pack(&fs, buf);
		if (proc_send(sub->c->peer, MSG_LANGUAGE_EVENT, -1, buf,
		    len) != 0)
			log_debug("%s: event not sent", sub->c->name);
		free(buf);
	}
}

/* The emitters: each sends its event and frees it. */
#define SERVER_TOOL_EMITTER(name, type, member, ecase, kind)		\
void									\
at_glue_emit_##name(type *m)						\
{									\
	At__Event	ev = AT__EVENT__INIT;				\
									\
	ev.event_case = ecase;						\
	ev.member = m;							\
	server_tool_emit(kind, &ev);					\
	protobuf_c_message_free_unpacked(&m->base, NULL);		\
}
SERVER_TOOL_EMITTER(pane_exited, At__PaneExited, pane_exited,
    AT__EVENT__EVENT_PANE_EXITED, AT__EVENT_KIND__EVENT_PANE_EXITED)
SERVER_TOOL_EMITTER(pane_closed, At__PaneClosed, pane_closed,
    AT__EVENT__EVENT_PANE_CLOSED, AT__EVENT_KIND__EVENT_PANE_CLOSED)
SERVER_TOOL_EMITTER(window_added, At__WindowAdded, window_added,
    AT__EVENT__EVENT_WINDOW_ADDED, AT__EVENT_KIND__EVENT_WINDOW_ADDED)
SERVER_TOOL_EMITTER(window_closed, At__WindowClosed, window_closed,
    AT__EVENT__EVENT_WINDOW_CLOSED, AT__EVENT_KIND__EVENT_WINDOW_CLOSED)
SERVER_TOOL_EMITTER(window_renamed, At__WindowRenamed, window_renamed,
    AT__EVENT__EVENT_WINDOW_RENAMED, AT__EVENT_KIND__EVENT_WINDOW_RENAMED)
SERVER_TOOL_EMITTER(session_added, At__SessionAdded, session_added,
    AT__EVENT__EVENT_SESSION_ADDED, AT__EVENT_KIND__EVENT_SESSION_ADDED)
SERVER_TOOL_EMITTER(session_closed, At__SessionClosed, session_closed,
    AT__EVENT__EVENT_SESSION_CLOSED, AT__EVENT_KIND__EVENT_SESSION_CLOSED)
SERVER_TOOL_EMITTER(client_attached, At__ClientAttached, client_attached,
    AT__EVENT__EVENT_CLIENT_ATTACHED, AT__EVENT_KIND__EVENT_CLIENT_ATTACHED)
SERVER_TOOL_EMITTER(client_detached, At__ClientDetached, client_detached,
    AT__EVENT__EVENT_CLIENT_DETACHED, AT__EVENT_KIND__EVENT_CLIENT_DETACHED)
SERVER_TOOL_EMITTER(option_changed, At__OptionChanged, option_changed,
    AT__EVENT__EVENT_OPTION_CHANGED, AT__EVENT_KIND__EVENT_OPTION_CHANGED)
SERVER_TOOL_EMITTER(channel_signalled, At__ChannelSignalled,
    channel_signalled, AT__EVENT__EVENT_CHANNEL_SIGNALLED,
    AT__EVENT_KIND__EVENT_CHANNEL_SIGNALLED)
SERVER_TOOL_EMITTER(moved, At__Moved, moved, AT__EVENT__EVENT_MOVED,
    AT__EVENT_KIND__EVENT_MOVED)
SERVER_TOOL_EMITTER(error_logged, At__ErrorLogged, error_logged,
    AT__EVENT__EVENT_ERROR_LOGGED, AT__EVENT_KIND__EVENT_ERROR_LOGGED)
SERVER_TOOL_EMITTER(environment_changed, At__EnvironmentChanged,
    environment_changed, AT__EVENT__EVENT_ENVIRONMENT_CHANGED,
    AT__EVENT_KIND__EVENT_ENVIRONMENT_CHANGED)

/* --------------------------------------------------------- the events */

static At__ClientId *
server_tool_client_id(struct client *c)
{
	At__ClientId	*m;

	m = xcalloc(1, sizeof *m);
	at__client_id__init(m);
	m->name = xstrdup(c->name != NULL ? c->name : "");
	return (m);
}

/* A pane's program has exited (pane-died or pane-exited). */
static void
server_tool_pane_exited(struct window_pane *wp)
{
	At__PaneExited	*m;

	m = xcalloc(1, sizeof *m);
	at__pane_exited__init(m);
	m->pane = server_tool_pane_id(wp->id);
	if (wp->flags & PANE_STATUSREADY) {
		if (WIFEXITED(wp->status))
			m->status = WEXITSTATUS(wp->status);
		else if (WIFSIGNALED(wp->status))
			m->signal = xstrdup(sig2name(WTERMSIG(wp->status)));
	}
	at_glue_emit_pane_exited(m);
}

/* A change notify.c reports, as the event its subscribers get. */
void
server_tool_notify(const char *name, struct client *c, struct session *s,
    struct window *w, struct window_pane *wp)
{
	At__WindowAdded		*wa;
	At__WindowRenamed	*wr;
	At__SessionAdded	*sa;
	At__SessionClosed	*sc;
	At__ClientAttached	*ca;
	At__ClientDetached	*cd;

	if (TAILQ_EMPTY(&server_tool_subs))
		return;
	if ((strcmp(name, "pane-died") == 0 ||
	    strcmp(name, "pane-exited") == 0) && wp != NULL) {
		if (server_tool_wants(AT__EVENT_KIND__EVENT_PANE_EXITED))
			server_tool_pane_exited(wp);
	} else if (strcmp(name, "window-linked") == 0 && s != NULL &&
	    w != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_ADDED))
			return;
		wa = xcalloc(1, sizeof *wa);
		at__window_added__init(wa);
		wa->window = server_tool_window_id(w->id);
		wa->session = server_tool_session_id(s->id);
		at_glue_emit_window_added(wa);
	} else if (strcmp(name, "window-renamed") == 0 && w != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_RENAMED))
			return;
		wr = xcalloc(1, sizeof *wr);
		at__window_renamed__init(wr);
		wr->window = server_tool_window_id(w->id);
		wr->name = xstrdup(w->name);
		at_glue_emit_window_renamed(wr);
	} else if (strcmp(name, "session-created") == 0 && s != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_SESSION_ADDED))
			return;
		sa = xcalloc(1, sizeof *sa);
		at__session_added__init(sa);
		sa->session = server_tool_session_id(s->id);
		at_glue_emit_session_added(sa);
	} else if (strcmp(name, "session-closed") == 0 && s != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_SESSION_CLOSED))
			return;
		sc = xcalloc(1, sizeof *sc);
		at__session_closed__init(sc);
		sc->session = server_tool_session_id(s->id);
		at_glue_emit_session_closed(sc);
	} else if (strcmp(name, "client-attached") == 0 && c != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_CLIENT_ATTACHED))
			return;
		ca = xcalloc(1, sizeof *ca);
		at__client_attached__init(ca);
		ca->client = server_tool_client_id(c);
		if (c->session != NULL)
			ca->session = server_tool_session_id(c->session->id);
		at_glue_emit_client_attached(ca);
	} else if (strcmp(name, "client-detached") == 0 && c != NULL) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_CLIENT_DETACHED))
			return;
		cd = xcalloc(1, sizeof *cd);
		at__client_detached__init(cd);
		cd->client = server_tool_client_id(c);
		at_glue_emit_client_detached(cd);
	}
}

/* Whether a change now is the world's own (a server taking over). */
static int
server_tool_quiet(void)
{
#ifdef HAVE_SERVER_UPGRADE
	return (server_upgrading);
#else
	return (0);
#endif
}

/* A pane is destroyed. */
void
server_tool_pane_closed(struct window_pane *wp)
{
	At__PaneClosed	*m;

	if (server_tool_quiet() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_PANE_CLOSED))
		return;
	m = xcalloc(1, sizeof *m);
	at__pane_closed__init(m);
	m->pane = server_tool_pane_id(wp->id);
	at_glue_emit_pane_closed(m);
}

/* A window is destroyed. */
void
server_tool_window_closed(struct window *w)
{
	At__WindowClosed	*m;

	if (server_tool_quiet() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_CLOSED))
		return;
	m = xcalloc(1, sizeof *m);
	at__window_closed__init(m);
	m->window = server_tool_window_id(w->id);
	at_glue_emit_window_closed(m);
}

/* A wait-for channel is signalled. */
void
server_tool_channel_signalled(const char *channel)
{
	At__ChannelSignalled	*m;

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_CHANNEL_SIGNALLED))
		return;
	m = xcalloc(1, sizeof *m);
	at__channel_signalled__init(m);
	m->channel = xstrdup(channel);
	at_glue_emit_channel_signalled(m);
}

/*
 * The sessions role wrote an error line to its log (log.c): message and its
 * fields as the line has them, masked, the world's socket last.
 */
void
server_tool_error_logged(const char *message, const char **keys,
    const char **values, size_t n)
{
	At__ErrorLogged	*m;
	At__LogField	*f;
	size_t		 i, len;
	uint8_t		*buf;

	/* Every error is numbered and kept, wanted now or not. */
	m = xcalloc(1, sizeof *m);
	at__error_logged__init(m);
	m->message = xstrdup(message);
	m->time = (int64_t)time(NULL);
	m->number = server_tool_errors.next++;
	m->fields = xcalloc(n + 1, sizeof *m->fields);
	for (i = 0; i < n; i++) {
		f = xcalloc(1, sizeof *f);
		at__log_field__init(f);
		f->key = xstrdup(keys[i]);
		f->value = xstrdup(values[i] != NULL ? values[i] : "");
		m->fields[m->n_fields++] = f;
	}
	len = at__error_logged__get_packed_size(m);
	buf = xmalloc(len == 0 ? 1 : len);
	at__error_logged__pack(m, buf);
	server_tool_keep(&server_tool_errors, m->number, buf, len);
	if (!server_tool_wants(AT__EVENT_KIND__EVENT_ERROR_LOGGED)) {
		protobuf_c_message_free_unpacked(&m->base, NULL);
		return;
	}
	at_glue_emit_error_logged(m);
}

/*
 * What a program starts with changed in the global environment (s NULL) or a
 * session's (environ.c's environ_changed): value is the new one, or NULL for
 * none. Every change is numbered, kept and logged, wanted now or not; each
 * role decides for itself what it means (kb ordos-environment-changed-event).
 */
void
server_tool_environment_changed(struct session *s, const char *name,
    const char *value)
{
	At__EnvironmentChanged	*m;
	uint8_t			*buf;
	size_t			 len;
	char			 number[32], session[16];

	m = xcalloc(1, sizeof *m);
	at__environment_changed__init(m);
	m->name = xstrdup(name);
	if (value != NULL) {
		m->_value_case = AT__ENVIRONMENT_CHANGED___VALUE_VALUE;
		m->value = xstrdup(value);
	}
	if (s != NULL)
		m->session = server_tool_session_id(s->id);
	m->time = (int64_t)time(NULL);
	m->number = server_tool_env_changes.next++;
	len = at__environment_changed__get_packed_size(m);
	buf = xmalloc(len == 0 ? 1 : len);
	at__environment_changed__pack(m, buf);
	server_tool_keep(&server_tool_env_changes, m->number, buf, len);

	xsnprintf(number, sizeof number, "%llu",
	    (unsigned long long)m->number);
	if (s != NULL)
		xsnprintf(session, sizeof session, "$%u", s->id);
	log_event("environment changed", "name", name, "session",
	    s != NULL ? session : NULL, "removed", value == NULL ? "yes" : NULL,
	    "number", number, (char *)NULL);

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_ENVIRONMENT_CHANGED)) {
		protobuf_c_message_free_unpacked(&m->base, NULL);
		return;
	}
	at_glue_emit_environment_changed(m);
}

/* Where options are: their scope and, unless global, their owner. */
static int
server_tool_option_owner(struct options *oo, At__OptionChanged *m)
{
	struct session		*s;
	struct window		*w;
	struct window_pane	*wp;
	At__Target		*t;

	if (oo == global_options) {
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_SERVER;
		return (0);
	}
	if (oo == global_s_options) {
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_SESSION;
		return (0);
	}
	if (oo == global_w_options) {
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_WINDOW;
		return (0);
	}
	t = xcalloc(1, sizeof *t);
	at__target__init(t);
	m->target = t;
	RB_FOREACH(s, sessions, &sessions) {
		if (s->options == oo) {
			m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_SESSION;
			t->target_case = AT__TARGET__TARGET_SESSION;
			t->session = server_tool_session_id(s->id);
			return (0);
		}
	}
	RB_FOREACH(w, windows, &windows) {
		if (w->options == oo) {
			m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_WINDOW;
			t->target_case = AT__TARGET__TARGET_WINDOW;
			t->window = server_tool_window_id(w->id);
			return (0);
		}
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->options == oo) {
				m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_PANE;
				t->target_case = AT__TARGET__TARGET_PANE;
				t->pane = server_tool_pane_id(wp->id);
				return (0);
			}
		}
	}
	return (-1);
}

/*
 * An option is set or unset (from options.c, whatever set it: set-option, a
 * command such as rename-window or toggle-status-bars, the sessions role
 * itself): its scope and owner found from the options it is in, and its value
 * now, typed as the options table says (unset when it has none of its own).
 */
void
server_tool_option_changed(struct options *oo, const char *name)
{
	const struct options_table_entry	*oe;
	struct options_entry			*o;
	At__OptionChanged			*m;
	struct format_value			 typed;

	if (server_tool_quiet() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_OPTION_CHANGED))
		return;
	m = xcalloc(1, sizeof *m);
	at__option_changed__init(m);
	if (server_tool_option_owner(oo, m) != 0) {
		protobuf_c_message_free_unpacked(&m->base, NULL);
		return;
	}
	m->name = xstrdup(name);
	if ((o = options_get_only(oo, name)) == NULL) {
		m->value = xcalloc(1, sizeof *m->value);
		at__value__init(m->value);
		m->value->value_case = AT__VALUE__VALUE_UNSET;
		m->value->unset = xcalloc(1, sizeof *m->value->unset);
		at__unset__init(m->value->unset);
	} else {
		/* Typed at the source, as a Query's fields are. */
		oe = options_table_entry(o);
		memset(&typed, 0, sizeof typed);
		if (oe != NULL && oe->type == OPTIONS_TABLE_NUMBER) {
			typed.type = FORMAT_VALUE_NUMBER;
			typed.u.number.set = 1;
			typed.u.number.n = options_get_number(oo, name);
		} else if (oe != NULL && oe->type == OPTIONS_TABLE_FLAG) {
			typed.type = FORMAT_VALUE_FLAG;
			typed.u.flag.set = 1;
			typed.u.flag.on = options_get_number(oo, name) != 0;
		} else {
			typed.type = FORMAT_VALUE_TEXT;
			typed.u.text.s = options_to_string(o, -1, 0);
		}
		m->value = server_tool_value(&typed);
	}
	at_glue_emit_option_changed(m);
}

/* This server took over from another build (upgrade-server). */
void
server_tool_moved(void)
{
	At__Moved	*m;

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_MOVED))
		return;
	m = xcalloc(1, sizeof *m);
	at__moved__init(m);
	m->role = AT__ROLE__ROLE_SESSIONS;
	m->version = xstrdup(getversion());
	at_glue_emit_moved(m);
}

/* This server's move onto another build failed; it carries on (the move's answer). */
void
server_tool_move_failed(const char *cause)
{
	At__Moved	*m;

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_MOVED))
		return;
	m = xcalloc(1, sizeof *m);
	at__moved__init(m);
	m->role = AT__ROLE__ROLE_SESSIONS;
	m->version = xstrdup(getversion());
	m->failed = xstrdup(cause);
	at_glue_emit_moved(m);
}

/*
 * Moving, to the subscriptions of the connections of one process only: the role
 * it is for (move-world). How many got it comes back.
 */
u_int
server_tool_send_moving(pid_t pid, void *data)
{
	At__Moving		*moving = data;
	struct tool_sub		*sub;
	At__Event		 ev = AT__EVENT__INIT;
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	uint8_t			*buf;
	size_t			 len;
	u_int			 sent = 0;

	ev.event_case = AT__EVENT__EVENT_MOVING;
	ev.moving = moving;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_EVENT;
	fs.event = &ev;
	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if ((~sub->kinds & (1U << AT__EVENT_KIND__EVENT_MOVING)) ||
		    (sub->c->flags & CLIENT_DEAD) || sub->c->pid != pid)
			continue;
		fs.id = sub->id;
		len = at__from_sessions__get_packed_size(&fs);
		buf = xmalloc(len);
		at__from_sessions__pack(&fs, buf);
		if (proc_send(sub->c->peer, MSG_LANGUAGE_EVENT, -1, buf,
		    len) == 0)
			sent++;
		free(buf);
	}
	return (sent);
}

/* ------------------------------------------------ a hook's typed actions */

/*
 * The formats a hook's event gives its actions: the hook's own (hook_pane
 * and the rest, as notify.c captured them) and its subject's, the pane,
 * window or session the event is about, while it still exists.
 */
struct format_tree *
server_tool_event_formats(struct cmdq_item *item)
{
	struct format_tree	*ft;
	struct cmd_find_state	 fs, *current = cmdq_get_current(item);
	struct window_pane	*wp = NULL;
	struct window		*w = NULL;
	struct session		*s = NULL;
	char			*id;
	int			 hooked = 0, found = -1;

	ft = format_create(NULL, item, FORMAT_NONE, 0);
	if ((id = format_lookup(ft, "hook_pane")) != NULL) {
		wp = window_pane_find_by_id_str(id);
		free(id);
		hooked = 1;
	}
	if ((id = format_lookup(ft, "hook_window")) != NULL) {
		w = window_find_by_id_str(id);
		free(id);
		hooked = 1;
	}
	if ((id = format_lookup(ft, "hook_session")) != NULL) {
		s = session_find_by_id_str(id);
		free(id);
		hooked = 1;
	}
	if (wp != NULL)
		found = cmd_find_from_pane(&fs, wp, 0);
	else if (!hooked && cmd_find_valid_state(current)) {
		cmd_find_copy_state(&fs, current);
		found = 0;
	} else if (w != NULL && s != NULL)
		found = cmd_find_from_session_window(&fs, s, w, 0);
	else if (w != NULL)
		found = cmd_find_from_window(&fs, w, 0);
	else if (s != NULL) {
		cmd_find_from_session(&fs, s, 0);
		found = 0;
	}
	if (found == 0)
		format_defaults(ft, NULL, fs.s, fs.wl, fs.wp);
	return (ft);
}

/*
 * A field's value for a hook's action. The subject's ids and names are the
 * ones the event captured, so a pane gone by then (pane-exited) still names
 * itself.
 */
char *
server_tool_event_value(struct format_tree *ft, const char *field)
{
	static const char	*captured[][2] = {
		{ "pane_id", "hook_pane" },
		{ "window_id", "hook_window" },
		{ "window_name", "hook_window_name" },
		{ "session_id", "hook_session" },
		{ "session_name", "hook_session_name" },
		{ "client_name", "hook_client" },
	};
	char			*value;
	u_int			 i;

	for (i = 0; i < nitems(captured); i++) {
		if (strcmp(field, captured[i][0]) != 0)
			continue;
		if ((value = format_lookup(ft, captured[i][1])) != NULL)
			return (value);
	}
	return (format_lookup(ft, field));
}

/* ---------------------------------------------- the glue's own parts */

/*
 * The pane the caller is in: the panes are the sessions role's own (it made
 * every ConPTY and pty, and on Windows holds a job for each), so the job the
 * caller's process is in (Windows), or its terminal and ancestors (Unix), name
 * one. No environment variable is read, and no process table.
 */
int
at_glue_caller_pane(const At__CallerFacts *caller, u_int *pane)
{
	struct window		*w;
	struct window_pane	*wp;
	size_t			 i;
	u_int			*pids, over;
	size_t			 n;
#ifdef _WIN32
	pid_t			 holder;
	u_int			 held;

	/*
	 * Every process the world starts runs in a job the sessions role holds,
	 * and what it starts joins it: the job holding the caller names its pane,
	 * or the job or role it belongs to (kb ordos-container-is-lifetime).
	 */
	(void)i;
	(void)pids;
	(void)n;
	if ((holder = win32_job_holder((pid_t)caller->pid)) != 0) {
		RB_FOREACH(w, windows, &windows) {
			TAILQ_FOREACH(wp, &w->panes, entry) {
				if (wp->fd != -1 && (~wp->flags & PANE_EXITED) &&
				    wp->pid == holder)
					goto found;
			}
		}
		held = (u_int)holder;
		if (job_has_pid(&held, 1, &over) ||
		    started_has_pid(&held, 1, &over)) {
			if (over != 0 &&
			    window_pane_find_by_id(over - 1) != NULL) {
				*pane = over - 1;
				return (0);
			}
			server_tool_caller_nopane = 1;
			return (1);
		}
	}
	server_tool_caller_missed = 1;
	return (-1);
#else

	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->fd == -1 || (wp->flags & PANE_EXITED))
				continue;
			if (wp->pid > 0 && (pid_t)caller->pid == wp->pid)
				goto found;
			/* A program a pane's program started, on any terminal. */
			for (i = 0; i < caller->n_parent_pids; i++) {
				if (wp->pid > 0 &&
				    (pid_t)caller->parent_pids[i] == wp->pid)
					goto found;
			}
			if (*caller->tty != '\0' && *wp->tty != '\0' &&
			    strcmp(caller->tty, wp->tty) == 0)
				goto found;
		}
	}

	/*
	 * A program this world started outside any pane (a job: run-shell, a
	 * hook's, a status #(), a resident; a popup's, which answers as the pane
	 * it is over; start-program's), or one started under it.
	 */
	n = 1 + caller->n_parent_pids;
	pids = xreallocarray(NULL, n, sizeof *pids);
	pids[0] = caller->pid;
	memcpy(pids + 1, caller->parent_pids,
	    caller->n_parent_pids * sizeof *pids);
	if (job_has_pid(pids, n, &over)) {
		free(pids);
		if (over != 0 && window_pane_find_by_id(over - 1) != NULL) {
			*pane = over - 1;
			return (0);
		}
		server_tool_caller_nopane = 1;
		return (1);
	}
	if (started_has_pid(pids, n, &over)) {
		free(pids);
		if (over != 0 && window_pane_find_by_id(over - 1) != NULL) {
			*pane = over - 1;
			return (0);
		}
		server_tool_caller_nopane = 1;
		return (1);
	}
	free(pids);
	server_tool_caller_missed = 1;
	return (-1);
#endif

found:
	*pane = wp->id;
	return (0);
}

/*
 * One argument of a tool's program (gap a): Windows joins a pane's words into
 * one command line as given, so each is quoted as CreateProcess and the C
 * runtime read it back; elsewhere the words are the argv itself.
 */
char *
at_glue_program_word(const char *word)
{
#ifdef _WIN32
	char	*w = (char *)word;

	return (win32_argv_to_cmdline(1, &w));
#else
	return (xstrdup(word));
#endif
}

/* A Query's fields are read from the request when it is answered. */
int
at_glue_extra_to_query(__unused struct at_glue_argv *v,
    __unused const At__Query *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A List's fields are read from the request when it is answered. */
int
at_glue_extra_to_list(__unused struct at_glue_argv *v,
    __unused const At__List *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A Picker's rows are read from the request by display-picker. */
int
at_glue_extra_to_picker(__unused struct at_glue_argv *v,
    __unused const At__Picker *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A Capture is lines of text; cells come with the window's cell type. */
int
at_glue_extra_to_capture(__unused struct at_glue_argv *v,
    const At__Capture *m, __unused const At__CallerFacts *caller,
    char **cause)
{
	if (m->form == AT__CAPTURE_FORM__CAPTURE_CELLS) {
		*cause = xstrdup("a capture as cells is not built yet");
		return (-1);
	}
	return (0);
}

/*
 * The command role's half: a person's command as the fields the options
 * don't place. The command role is a later task (section 5).
 */
int
at_glue_extra_from_query(__unused struct args *args, __unused At__Query *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_list(__unused struct args *args, __unused At__List *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_picker(__unused struct args *args, __unused At__Picker *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_capture(__unused struct args *args,
    __unused At__Capture *m, char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_set_hook(__unused struct args *args,
    __unused At__SetHook *m, char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

/* ------------------------------------------------- running a request */

/* The number of answers a request has: a Batch's, or one. */
static u_int
server_tool_count(const At__Request *r)
{
	u_int	n = 0;
	size_t	i;

	if (r->request_case != AT__REQUEST__REQUEST_BATCH)
		return (1);
	for (i = 0; i < r->batch->n_requests; i++)
		n += server_tool_count(r->batch->requests[i]);
	return (n);
}

/* Queue one request's commands, its answer theirs; a Batch's in order. */
static void
server_tool_queue(struct tool_request *tr, const At__Request *r, u_int *next)
{
	struct client		*c = tr->c;
	const At__CallerFacts	*caller = tr->message->caller;
	struct cmdq_answer	*ca;
	struct cmdq_state	*state;
	struct cmd_list		*list = NULL;
	char			*cause = NULL;
	size_t			 i;
	int			 n;

	if (r->request_case == AT__REQUEST__REQUEST_BATCH) {
		for (i = 0; i < r->batch->n_requests; i++)
			server_tool_queue(tr, r->batch->requests[i], next);
		return;
	}
	ca = &tr->answers[(*next)++];
	ca->tr = tr;
	ca->request = r;

	if (r->request_case == AT__REQUEST__REQUEST__NOT_SET) {
		ca->answer = server_tool_new_error(
		    AT__ERROR_KIND__ERROR_UNKNOWN_REQUEST,
		    "a request the sessions role does not know");
		return;
	}

	server_tool_caller_missed = 0;
	server_tool_caller_nopane = 0;
	n = at_glue_request_to_cmds(r, caller, &list, &cause);
	ca->no_pane = server_tool_caller_nopane;
	if (n == 1 && r->request_case == AT__REQUEST__REQUEST_SUBSCRIBE) {
		/* In a Batch: its events come with the Batch's id. */
		server_tool_replay(server_tool_subscribe(c, tr->id,
		    r->subscribe), r->subscribe);
		ca->answer = server_tool_new_done();
		return;
	}
	if (n == 1 && r->request_case == AT__REQUEST__REQUEST_UNSUBSCRIBE) {
		if (server_tool_unsubscribe(c, r->unsubscribe->id) == 0)
			ca->answer = server_tool_new_done();
		else {
			ca->answer = server_tool_new_error(
			    AT__ERROR_KIND__ERROR_NOT_FOUND,
			    "no such subscription");
		}
		return;
	}
	if (n == 1) {
		/* Notify and Move: later tasks. */
		ca->answer = server_tool_new_error(
		    AT__ERROR_KIND__ERROR_UNKNOWN_REQUEST,
		    "the sessions role does not run this request yet");
		return;
	}
	if (n != 0) {
		ca->answer = server_tool_new_error(server_tool_caller_missed ?
		    AT__ERROR_KIND__ERROR_NOT_FOUND :
		    AT__ERROR_KIND__ERROR_INVALID,
		    cause != NULL ? cause : "the request is not allowed");
		free(cause);
		return;
	}

	state = cmdq_new_state(NULL, NULL, 0);
	cmdq_set_answer(state, ca);
	cmdq_append(c, cmdq_get_command(list, state));
	cmdq_free_state(state);
	cmd_list_free(list);
}

/* A request's answer, a Batch's built from its requests' in order. */
static At__Answer *
server_tool_assemble(struct tool_request *tr, const At__Request *r,
    u_int *next)
{
	struct cmdq_answer	*ca;
	At__Answer		*a;
	At__Answers		*m;
	size_t			 i;

	if (r->request_case == AT__REQUEST__REQUEST_BATCH) {
		m = xcalloc(1, sizeof *m);
		at__answers__init(m);
		m->n_answers = r->batch->n_requests;
		m->answers = xcalloc(m->n_answers, sizeof *m->answers);
		for (i = 0; i < m->n_answers; i++) {
			m->answers[i] = server_tool_assemble(tr,
			    r->batch->requests[i], next);
		}
		a = server_tool_new_answer(AT__ANSWER__ANSWER_ANSWERS);
		a->answers = m;
		return (a);
	}

	ca = &tr->answers[(*next)++];
	if ((a = ca->answer) != NULL) {
		ca->answer = NULL;
		return (a);
	}
	if (ca->output != NULL) {
		a = server_tool_new_answer(AT__ANSWER__ANSWER_OUTPUT);
		a->output = ca->output;
		ca->output = NULL;
		return (a);
	}
	a = server_tool_new_answer(AT__ANSWER__ANSWER_DONE);
	a->done = xcalloc(1, sizeof *a->done);
	at__done__init(a->done);
	return (a);
}

static void
server_tool_free_request(struct tool_request *tr)
{
	free(tr->window);
	u_int	i;

	free(tr->channel);
	for (i = 0; i < tr->nanswers; i++) {
		server_tool_free_answer(tr->answers[i].answer);
		if (tr->answers[i].output != NULL) {
			protobuf_c_message_free_unpacked(
			    &tr->answers[i].output->base, NULL);
		}
	}
	free(tr->answers);
	if (tr->message != NULL)
		at__to_sessions__free_unpacked(tr->message, NULL);
	server_client_unref(tr->c);
	free(tr);
}

/* Send a request's answer, unless its tool has gone. */
static void
server_tool_send(struct tool_request *tr, At__Answer *a)
{
	struct client		*c = tr->c;
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	uint8_t			*buf;
	size_t			 len;

	if (c->flags & CLIENT_DEAD)
		return;
	fs.id = tr->id;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_ANSWER;
	fs.answer = a;
	len = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(len);
	at__from_sessions__pack(&fs, buf);
	if (proc_send(c->peer, MSG_LANGUAGE_ANSWER, -1, buf, len) != 0)
		log_debug("%s: answer %u not sent", c->name, tr->id);
	free(buf);
}

/* Every command of a request has run: send its answer. */
static enum cmd_retval
server_tool_answer(__unused struct cmdq_item *item, void *data)
{
	struct tool_request	*tr = data;
	At__Answer		*a;
	u_int			 next = 0;

	/* Held off the queue: its window answers it (server_tool_held_answered). */
	if (tr->held != 0) {
		tr->queued = 1;
		return (CMD_RETURN_NORMAL);
	}
	a = server_tool_assemble(tr, tr->message->request, &next);
	server_tool_send(tr, a);
	server_tool_free_answer(a);
	server_tool_free_request(tr);
	return (CMD_RETURN_NORMAL);
}

/* Answer a request at once and free it. */
static void
server_tool_finish(struct tool_request *tr, At__Answer *a)
{
	server_tool_send(tr, a);
	server_tool_free_answer(a);
	server_tool_free_request(tr);
}

/* ------------------------------------------------ waits on a window */

/*
 * A held WaitShown or WindowPicture is answered by its window, or told why
 * not. Answered before its turn on the queue has passed, the answer waits for
 * that turn (server_tool_answer sends it).
 */
static void
server_tool_held_answered(void *data, int answer_case, void *m,
    const char *why)
{
	struct tool_request	*tr = data;
	At__Answer		*a = NULL;

	TAILQ_REMOVE(&server_tool_held, tr, entry);
	tr->held = 0;
	if (m != NULL && answer_case == AT__ANSWER__ANSWER_SHOWN) {
		a = server_tool_new_answer(AT__ANSWER__ANSWER_SHOWN);
		a->shown = m;
	} else if (m != NULL && answer_case == AT__ANSWER__ANSWER_PICTURE) {
		a = server_tool_new_answer(AT__ANSWER__ANSWER_PICTURE);
		a->picture = m;
	} else if (m != NULL)
		protobuf_c_message_free_unpacked(m, NULL);
	if (a == NULL) {
		a = server_tool_new_error(AT__ERROR_KIND__ERROR_FAILED,
		    why != NULL ? why : "the window gave no answer");
	}
	if (!tr->queued) {
		server_tool_put(&tr->answers[0], a);
		return;
	}
	server_tool_finish(tr, a);
}

/*
 * A wait-shown or window-picture asks to answer later: a tool's request of
 * its own is held off the tool's queue, as a WaitMove is, so a move never
 * waits for it (it only waits for an event). In a Batch, or from a tmux
 * client, it waits on the queue as before.
 */
int
server_tool_hold(struct cmdq_item *item, struct client *window, int shown,
    held_answer_cb *cb, void **data)
{
	struct cmdq_answer	*ca = cmdq_get_answer(item);
	struct tool_request	*tr;

	if (ca == NULL)
		return (0);
	tr = ca->tr;
	if (tr->nanswers != 1 || tr->held != 0 ||
	    tr->message->request->request_case == AT__REQUEST__REQUEST_BATCH)
		return (0);
	tr->held = shown ? TOOL_HELD_SHOWN : TOOL_HELD_PICTURE;
	tr->window = xstrdup(window->name);
	TAILQ_INSERT_TAIL(&server_tool_held, tr, entry);
	*cb = server_tool_held_answered;
	*data = tr;
	return (1);
}

/* ------------------------------------------------ waits on a channel */

/* A Wait's channel was signalled, or a LockChannel has its lock. */
static void
server_tool_woken(void *data, int done)
{
	struct tool_request	*tr = data;

	TAILQ_REMOVE(&server_tool_waits, tr, entry);
	if (done)
		server_tool_finish(tr, server_tool_new_done());
	else {
		server_tool_finish(tr, server_tool_new_error(
		    AT__ERROR_KIND__ERROR_FAILED, "the server is ending"));
	}
}

/* Start waiting on the channel, or answer now if there is no need. */
static void
server_tool_wait_on(struct tool_request *tr)
{
	if (cmd_wait_for_tool(tr->channel, tr->lock, server_tool_woken, tr))
		server_tool_finish(tr, server_tool_new_done());
	else
		TAILQ_INSERT_TAIL(&server_tool_waits, tr, entry);
}

/* A Wait's turn on the tool's queue: it waits, but the queue goes on. */
static enum cmd_retval
server_tool_wait(__unused struct cmdq_item *item, void *data)
{
	struct tool_request	*tr = data;

	if (tr->c->flags & CLIENT_DEAD)
		server_tool_free_request(tr);
	else
		server_tool_wait_on(tr);
	return (CMD_RETURN_NORMAL);
}

/* ------------------------------------------------ waits on a move */

/* A held WaitMove's move is done: its whole answer, or why there is none. */
static void
server_tool_move_answered(void *data, At__MoveAnswer *m, const char *why)
{
	struct tool_request	*tr = data;
	At__Answer		*a;

	TAILQ_REMOVE(&server_tool_move_waits, tr, entry);
	if (m == NULL)
		a = server_tool_new_error(AT__ERROR_KIND__ERROR_FAILED, why);
	else {
		a = server_tool_new_answer(AT__ANSWER__ANSWER_MOVE);
		a->move = m;
	}
	server_tool_finish(tr, a);
}

/*
 * A WaitMove's turn on the tool's queue: answered now if its move is done or
 * unknown, else held off the queue, so upgrade-server can carry it while the
 * sessions role's own move is what it waits for.
 */
static enum cmd_retval
server_tool_wait_move(__unused struct cmdq_item *item, void *data)
{
	struct tool_request	*tr = data;
	At__MoveAnswer		*m = NULL;
	At__Answer		*a;
	char			*cause = NULL;

	if (tr->c->flags & CLIENT_DEAD) {
		server_tool_free_request(tr);
		return (CMD_RETURN_NORMAL);
	}
	switch (server_move_wait(tr->move, server_tool_move_answered, tr, &m,
	    &cause)) {
	case -1:
		server_tool_finish(tr, server_tool_new_error(
		    AT__ERROR_KIND__ERROR_FAILED, cause));
		free(cause);
		break;
	case 1:
		a = server_tool_new_answer(AT__ANSWER__ANSWER_MOVE);
		a->move = m;
		server_tool_finish(tr, a);
		break;
	default:
		TAILQ_INSERT_TAIL(&server_tool_move_waits, tr, entry);
		break;
	}
	return (CMD_RETURN_NORMAL);
}

/* ---------------------------------------------- a tool that goes, a move */

/*
 * A tool's connection has gone: its subscriptions and waits end, and its
 * commands not run yet are dropped. What already runs (a popup open, say)
 * finishes, and the answers queued behind it are freed as they come.
 */
void
server_tool_lost(struct client *c)
{
	if (c->caller != NULL) {
		at__caller_facts__free_unpacked(c->caller, NULL);
		c->caller = NULL;
	}
	struct tool_sub		*sub, *sub1;
	struct tool_request	*tr, *tr1;
	struct tool_gone	*g;

	TAILQ_FOREACH_SAFE(sub, &server_tool_subs, entry, sub1) {
		if (sub->c == c) {
			TAILQ_REMOVE(&server_tool_subs, sub, entry);
			free(sub);
		}
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_move_waits, entry, tr1) {
		if (tr->c == c) {
			TAILQ_REMOVE(&server_tool_move_waits, tr, entry);
			server_move_wait_cancel(tr);
			server_tool_free_request(tr);
		}
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_held, entry, tr1) {
		if (tr->c != c)
			continue;
		TAILQ_REMOVE(&server_tool_held, tr, entry);
		server_window_held_cancel(tr);
		tr->held = 0;
		/* Else its turn on the queue frees it. */
		if (tr->queued)
			server_tool_free_request(tr);
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_waits, entry, tr1) {
		if (tr->c == c) {
			TAILQ_REMOVE(&server_tool_waits, tr, entry);
			cmd_wait_for_cancel(tr);
			server_tool_free_request(tr);
		}
	}
	if (cmdq_drop_commands(c)) {
		g = xcalloc(1, sizeof *g);
		g->c = c;
		c->references++;
		TAILQ_INSERT_TAIL(&server_tool_gone, g, entry);
	}
}

/* Run the queues of tools that have gone until they are empty. */
u_int
server_tool_loop(void)
{
	struct tool_gone	*g, *g1;
	u_int			 items = 0;

	TAILQ_FOREACH_SAFE(g, &server_tool_gone, entry, g1) {
		items += cmdq_next(g->c);
		if (cmdq_empty(g->c)) {
			TAILQ_REMOVE(&server_tool_gone, g, entry);
			server_client_unref(g->c);
			free(g);
		}
	}
	return (items);
}

/*
 * Why upgrade-server must wait for a tool (c), or for tools that have gone
 * (NULL): a request still running. An idle tool, its subscriptions, its
 * Waits and its WaitMoves are carried; a LockChannel waiting is not, since a
 * channel's lock is not.
 */
char *
server_tool_busy(struct client *c)
{
	struct tool_request	*tr;
	char			*reason;

	if (c == NULL) {
		if (TAILQ_EMPTY(&server_tool_gone))
			return (NULL);
		return (xstrdup("a request from a tool that has gone is "
		    "running"));
	}
	if (!cmdq_empty(c)) {
		xasprintf(&reason, "tool %s has a request running", c->name);
		return (reason);
	}
	TAILQ_FOREACH(tr, &server_tool_waits, entry) {
		if (tr->c == c && tr->lock) {
			xasprintf(&reason, "tool %s is waiting for a lock",
			    c->name);
			return (reason);
		}
	}
	return (NULL);
}

/*
 * A tool's subscriptions, Waits and WaitMoves, then (none here) WaitRoles, then
 * its held WaitShowns and WindowPictures, carried to the new build. A held
 * one's window goes by name; the set's ordos-names branch writes its number.
 */
void
server_tool_upgrade_save(struct evbuffer *o, struct client *c)
{
	struct tool_sub		*sub;
	struct tool_request	*tr;
	u_int			 n;

	n = 0;
	TAILQ_FOREACH(sub, &server_tool_subs, entry)
		n += (sub->c == c);
	upw_u32(o, n);
	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if (sub->c != c)
			continue;
		upw_u32(o, sub->id);
		upw_u32(o, sub->kinds);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_waits, entry)
		n += (tr->c == c && !tr->lock);
	upw_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_waits, entry) {
		if (tr->c != c || tr->lock)
			continue;
		upw_u32(o, tr->id);
		upw_str(o, tr->channel);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_move_waits, entry)
		n += (tr->c == c);
	upw_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_move_waits, entry) {
		if (tr->c != c)
			continue;
		upw_u32(o, tr->id);
		upw_u64(o, tr->move);
	}
	upw_u32(o, 0);	/* WaitRoles and WaitRoleEnds, which this build holds on the queue */
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_held, entry)
		n += (tr->c == c && tr->queued);
	upw_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_held, entry) {
		if (tr->c != c || !tr->queued)
			continue;
		upw_u32(o, tr->id);
		upw_u32(o, tr->held);
		upw_str(o, tr->window);
	}
}

/*
 * A tool carried from the old build: its name, subscriptions, Waits and
 * WaitMoves.
 */
int
server_tool_upgrade_restore(struct upgrade_reader *o, struct client *c)
{
	struct tool_sub		*sub;
	struct tool_request	*tr;
	u_int			 i, n;

	free((void *)c->name);
	xasprintf((char **)&c->name, "tool-%ld", (long)c->pid);
	if (c->ttyname == NULL)
		c->ttyname = xstrdup("");

	n = upr_u32(o);
	if (o->error || n > o->left)
		return (-1);
	for (i = 0; i < n; i++) {
		sub = xcalloc(1, sizeof *sub);
		sub->c = c;
		sub->id = upr_u32(o);
		sub->kinds = upr_u32(o);
		TAILQ_INSERT_TAIL(&server_tool_subs, sub, entry);
	}
	n = upr_u32(o);
	if (o->error || n > o->left)
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		c->references++;
		tr->id = upr_u32(o);
		tr->channel = upr_str(o);
		if (tr->channel == NULL)
			tr->channel = xstrdup("");
		server_tool_wait_on(tr);
	}
	/* WaitMoves, which a build before them didn't write. */
	if (o->left == 0)
		return (o->error ? -1 : 0);
	n = upr_u32(o);
	if (o->error || n > o->left)
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		c->references++;
		tr->id = upr_u32(o);
		tr->move = upr_u64(o);
		TAILQ_INSERT_TAIL(&server_tool_move_waits, tr, entry);
		server_move_wait_carried(tr->move, server_tool_move_answered,
		    tr);
	}
	/* WaitRoles, which this build doesn't carry: a build with them wrote none. */
	if (o->left == 0)
		return (o->error ? -1 : 0);
	if (upr_u32(o) != 0)
		return (-1);
	/*
	 * Held WaitShowns and WindowPictures, which a build before them didn't
	 * write: the window answers each once this build draws.
	 */
	if (o->left == 0)
		return (o->error ? -1 : 0);
	n = upr_u32(o);
	if (o->error || n > o->left)
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		c->references++;
		tr->id = upr_u32(o);
		tr->held = (upr_u32(o) == TOOL_HELD_SHOWN) ? TOOL_HELD_SHOWN :
		    TOOL_HELD_PICTURE;
		tr->window = upr_str(o);
		if (tr->window == NULL)
			tr->window = xstrdup("");
		tr->queued = 1;
		TAILQ_INSERT_TAIL(&server_tool_held, tr, entry);
		server_window_held_carried(tr->window,
		    tr->held == TOOL_HELD_SHOWN, server_tool_held_answered, tr);
	}
	return (o->error ? -1 : 0);
}

/*
 * Keep a tool's caller facts, so what it starts can be placed where it is
 * (start-program), unless it has them.
 */
static void
server_tool_keep_caller(struct client *c, const At__CallerFacts *caller)
{
	uint8_t	*packed;
	size_t	 size;

	if (caller == NULL || c->caller != NULL)
		return;
	size = at__caller_facts__get_packed_size(caller);
	packed = xmalloc(size + 1);
	at__caller_facts__pack(caller, packed);
	c->caller = at__caller_facts__unpack(NULL, size, packed);
	free(packed);
}

/* The connection's first request makes it a tool's. */
static void
server_tool_identify(struct client *c, const At__CallerFacts *caller)
{
	c->flags |= CLIENT_TOOL|CLIENT_UTF8;
	c->pid = (caller != NULL) ? (pid_t)caller->pid : -1;
	server_tool_keep_caller(c, caller);
	c->ttyname = xstrdup(""); /* a tool has no terminal */
	/* A role ready once it connects is up now. */
	if (c->pid > 0)
		started_connected(c->pid);
	xasprintf((char **)&c->name, "tool-%ld", (long)c->pid);
	log_debug("client %p is a tool (%s)", c, c->name);
}

/*
 * The pane tool client c is in (Target caller's answer): 0 with it, 1 for one
 * in this world in no pane, -1 for one not in it or not a tool.
 */
int
server_tool_caller_pane(struct client *c, u_int *pane)
{
	if (c == NULL || c->caller == NULL)
		return (-1);
	return (at_glue_caller_pane(c->caller, pane));
}

/* One request from a tool. */
void
server_tool_dispatch(struct client *c, struct imsg *imsg)
{
	At__ToSessions		*ts;
	const At__Request	*r;
	struct tool_request	*tr;
	const char		*cwd;
	size_t			 len = imsg->hdr.len - IMSG_HEADER_SIZE;
	u_int			 next = 0;

	if (c->flags & (CLIENT_CELLS|CLIENT_IDENTIFIED)) {
		log_debug("client %p: a request on a window's or tmux "
		    "client's connection", c);
		goto bad;
	}
	ts = at__to_sessions__unpack(NULL, len, imsg->data);
	if (ts == NULL || ts->message_case != AT__TO_SESSIONS__MESSAGE_REQUEST) {
		log_debug("client %p: not a request", c);
		if (ts != NULL)
			at__to_sessions__free_unpacked(ts, NULL);
		goto bad;
	}
	if (~c->flags & CLIENT_TOOL)
		server_tool_identify(c, ts->caller);
	else {
		/*
		 * One upgrade-server carried has its subscriptions, Waits and
		 * WaitMoves but no caller facts: its next request's are kept.
		 */
		server_tool_keep_caller(c, ts->caller);
	}

	/* Programs it starts start where it is, as from tmux's command line. */
	cwd = (ts->caller != NULL) ? ts->caller->working_directory : "";
	if (*cwd != '\0' && access(cwd, X_OK) == 0) {
		free((void *)c->cwd);
		c->cwd = xstrdup(cwd);
	} else if (c->cwd == NULL)
		c->cwd = xstrdup(find_home() != NULL ? find_home() : "/");

	r = ts->request;
	if (r == NULL) {
		log_debug("client %p: a request with nothing in it", c);
		at__to_sessions__free_unpacked(ts, NULL);
		goto bad;
	}

	/* Events come from now on, each with this request's id. */
	if (r->request_case == AT__REQUEST__REQUEST_SUBSCRIBE) {
		struct tool_request	 taken = { .c = c, .id = ts->id };
		struct tool_sub		*sub;
		At__Answer		*done;

		sub = server_tool_subscribe(c, ts->id, r->subscribe);
		/* Answered once taken: nothing after the call can be missed. */
		done = server_tool_new_done();
		server_tool_send(&taken, done);
		at__answer__free_unpacked(done, NULL);
		/* Then the errors and changes it missed, before any live one. */
		server_tool_replay(sub, r->subscribe);
		at__to_sessions__free_unpacked(ts, NULL);
		return;
	}

	tr = xcalloc(1, sizeof *tr);
	tr->c = c;
	c->references++;
	tr->id = ts->id;
	tr->message = ts;

	/*
	 * A Wait or LockChannel takes its turn on the queue but doesn't hold
	 * it: the answer goes when the channel is signalled or the lock is
	 * free, and the tool's other requests run meanwhile. In a Batch they
	 * are wait-for, which holds the Batch's queue as tmux's commands do.
	 */
	if (r->request_case == AT__REQUEST__REQUEST_WAIT ||
	    r->request_case == AT__REQUEST__REQUEST_LOCK_CHANNEL) {
		if (r->request_case == AT__REQUEST__REQUEST_WAIT)
			tr->channel = xstrdup(r->wait->channel);
		else {
			tr->channel = xstrdup(r->lock_channel->channel);
			tr->lock = 1;
		}
		cmdq_append(c, cmdq_get_callback(server_tool_wait, tr));
		return;
	}
	/* A WaitMove likewise: in a Batch it is wait-move, holding it. */
	if (r->request_case == AT__REQUEST__REQUEST_WAIT_MOVE) {
		tr->move = r->wait_move->move;
		cmdq_append(c, cmdq_get_callback(server_tool_wait_move, tr));
		return;
	}

	tr->nanswers = server_tool_count(r);
	tr->answers = xcalloc(tr->nanswers ? tr->nanswers : 1,
	    sizeof *tr->answers);
	server_tool_queue(tr, ts->request, &next);
	cmdq_append(c, cmdq_get_callback(server_tool_answer, tr));
	return;

bad:
	proc_kill_peer(c->peer);
}
