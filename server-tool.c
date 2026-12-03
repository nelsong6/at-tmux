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
 * Later (not here): Wait as a waiter that doesn't hold the queue, Subscribe,
 * events and hooks with typed actions (section 2, steps 5-7); the command
 * role's half of the glue (at_glue_extra_from_*, section 5).
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>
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
};

/* A request from a tool, until its commands have run. */
struct tool_request {
	struct client		*c;
	uint32_t		 id;
	At__ToSessions		*message;	/* holds the request */
	struct cmdq_answer	*answers;	/* one per request a Batch holds */
	u_int			 nanswers;
};

/*
 * Set when the caller's facts named no pane while the glue built a request's
 * commands: its failure is then a target not found, not an invalid field. The
 * glue reports a failure only by its text, which nothing branches on.
 */
static int	server_tool_caller_missed;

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
SERVER_TOOL_SETTER(output, At__Output, output, AT__ANSWER__ANSWER_OUTPUT)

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
		text = format_option(ft, name);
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

/* ---------------------------------------------- the glue's own parts */

/*
 * The pane the caller is in: the panes are the sessions role's own (it made
 * every ConPTY and pty), so the caller's process, the processes on its
 * console (Windows) or its terminal (Unix) name one. No environment variable
 * is read.
 */
int
at_glue_caller_pane(const At__CallerFacts *caller, u_int *pane)
{
	struct window		*w;
	struct window_pane	*wp;
	size_t			 i;

	RB_FOREACH(w, windows, &windows) {
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->fd == -1 || (wp->flags & PANE_EXITED))
				continue;
			if (wp->pid > 0 && (pid_t)caller->pid == wp->pid)
				goto found;
			for (i = 0; i < caller->n_console_pids; i++) {
				if (wp->pid > 0 &&
				    (pid_t)caller->console_pids[i] == wp->pid)
					goto found;
			}
#ifndef _WIN32
			if (*caller->tty != '\0' && *wp->tty != '\0' &&
			    strcmp(caller->tty, wp->tty) == 0)
				goto found;
#endif
		}
	}
	server_tool_caller_missed = 1;
	return (-1);

found:
	*pane = wp->id;
	return (0);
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
	n = at_glue_request_to_cmds(r, caller, &list, &cause);
	if (n == 1) {
		/* Subscribe, Unsubscribe, Notify and Move: later tasks. */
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
	u_int	i;

	for (i = 0; i < tr->nanswers; i++) {
		server_tool_free_answer(tr->answers[i].answer);
		if (tr->answers[i].output != NULL) {
			protobuf_c_message_free_unpacked(
			    &tr->answers[i].output->base, NULL);
		}
	}
	free(tr->answers);
	at__to_sessions__free_unpacked(tr->message, NULL);
	server_client_unref(tr->c);
	free(tr);
}

/* Every command of a request has run: send its answer. */
static enum cmd_retval
server_tool_answer(__unused struct cmdq_item *item, void *data)
{
	struct tool_request	*tr = data;
	struct client		*c = tr->c;
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	At__Answer		*a;
	u_int			 next = 0;
	uint8_t			*buf;
	size_t			 len;

	a = server_tool_assemble(tr, tr->message->request, &next);
	if (~c->flags & CLIENT_DEAD) {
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
	server_tool_free_answer(a);
	server_tool_free_request(tr);
	return (CMD_RETURN_NORMAL);
}

/* The connection's first request makes it a tool's. */
static void
server_tool_identify(struct client *c, const At__CallerFacts *caller)
{
	c->flags |= CLIENT_TOOL|CLIENT_UTF8;
	c->pid = (caller != NULL) ? (pid_t)caller->pid : -1;
	c->ttyname = xstrdup(""); /* a tool has no terminal */
	xasprintf((char **)&c->name, "tool-%ld", (long)c->pid);
	log_debug("client %p is a tool (%s)", c, c->name);
}

/* One request from a tool. */
void
server_tool_dispatch(struct client *c, struct imsg *imsg)
{
	At__ToSessions		*ts;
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

	/* Programs it starts start where it is, as from tmux's command line. */
	cwd = (ts->caller != NULL) ? ts->caller->working_directory : "";
	if (*cwd != '\0' && access(cwd, X_OK) == 0) {
		free((void *)c->cwd);
		c->cwd = xstrdup(cwd);
	} else if (c->cwd == NULL)
		c->cwd = xstrdup(find_home() != NULL ? find_home() : "/");

	tr = xcalloc(1, sizeof *tr);
	tr->c = c;
	c->references++;
	tr->id = ts->id;
	tr->message = ts;
	tr->nanswers = server_tool_count(ts->request);
	tr->answers = xcalloc(tr->nanswers ? tr->nanswers : 1,
	    sizeof *tr->answers);
	server_tool_queue(tr, ts->request, &next);
	cmdq_append(c, cmdq_get_callback(server_tool_answer, tr));
	return;

bad:
	proc_kill_peer(c->peer);
}
