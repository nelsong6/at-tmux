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
 * fill the request's answer (struct tool_answer, on their cmdq_state) where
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

#include "requests.h"

struct tool_request;

/* One request's answer, as its commands give it (the sink's data). */
struct tool_answer {
	struct tool_request	*tr;
	const At__Request	*request;	/* the request, never a Batch */
	At__Answer		*answer;	/* NULL: done, or what it printed */
	At__Output		*output;	/* what it printed, for a person */
	int			 no_pane;	/* its caller is in no pane */
};

/* A request from a tool, until its commands have run or its wait ends. */
struct tool_request {
	u_int			 c;		/* its client */
	uint32_t		 id;
	At__ToSessions		*message;	/* holds the request */
	struct tool_answer	*answers;	/* one per request a Batch holds */
	u_int			 nanswers;

	char			*channel;	/* a Wait's or LockChannel's */
	int			 lock;
	uint64_t		 move;		/* a WaitMove's */
	uint64_t		 instance;	/* a WaitRole's or WaitRoleEnded's */
	int			 whole;		/* a WaitRoleEnded */
	int			 held;		/* a held WaitShown or WindowPicture */
#define TOOL_HELD_SHOWN 1
#define TOOL_HELD_PICTURE 2
	u_int			 window;	/* the window it waits on */
	int			 queued;	/* its turn on the queue has passed */
	TAILQ_ENTRY(tool_request) entry;	/* waiting on its channel, move, role or window */
};
static TAILQ_HEAD(, tool_request) server_tool_waits =
    TAILQ_HEAD_INITIALIZER(server_tool_waits);
/* WaitMoves held until their move is done (server_move_wait). */
static TAILQ_HEAD(, tool_request) server_tool_move_waits =
    TAILQ_HEAD_INITIALIZER(server_tool_move_waits);
/* WaitRoles and WaitRoleEnds held until their instance answers (role_wait). */
static TAILQ_HEAD(, tool_request) server_tool_role_waits =
    TAILQ_HEAD_INITIALIZER(server_tool_role_waits);
/* WaitShowns and WindowPictures held until their window answers (answer_hold). */
static TAILQ_HEAD(, tool_request) server_tool_held =
    TAILQ_HEAD_INITIALIZER(server_tool_held);

/* A tool's subscription, by the id of the request that made it. */
struct tool_sub {
	u_int			 c;
	uint32_t		 id;
	uint32_t		 kinds;		/* 1 << At__EventKind */
	TAILQ_ENTRY(tool_sub)	 entry;
};
static TAILQ_HEAD(, tool_sub) server_tool_subs =
    TAILQ_HEAD_INITIALIZER(server_tool_subs);

/* A tool that has gone, its queue run until what already runs is done. */
struct tool_gone {
	u_int			 c;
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
server_tool_put(struct tool_answer *ca, At__Answer *a)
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

/* The answer an item's commands fill, or NULL when they answer no tool. */
static struct tool_answer *
server_tool_data(struct command_item *item)
{
	if (!answer_wanted(item))
		return (NULL);
	return (answer_data(item));
}

/* What a command printed (cmdq_print): lines for a person. */
static void
server_tool_print(struct command_item *item, const char *data, size_t len)
{
	struct tool_answer	*ca = server_tool_data(item);
	At__Output		*o;

	if (ca->output == NULL) {
		ca->output = xcalloc(1, sizeof *ca->output);
		at__output__init(ca->output);
	}
	o = ca->output;
	o->lines = xreallocarray(o->lines, o->n_lines + 1, sizeof *o->lines);
	o->lines[o->n_lines++] = xstrndup(data, len);
}

/* A command failed (cmdq_error). */
static void
server_tool_error(struct command_item *item, const char *msg)
{
	server_tool_put(server_tool_data(item),
	    server_tool_new_error(AT__ERROR_KIND__ERROR_FAILED, msg));
}

/* The failure just given was a target that does not exist (cmd-find). */
static void
server_tool_not_found(struct command_item *item)
{
	struct tool_answer	*ca = server_tool_data(item);

	if (ca->answer != NULL &&
	    ca->answer->answer_case == AT__ANSWER__ANSWER_ERROR)
		ca->answer->error->kind = AT__ERROR_KIND__ERROR_NOT_FOUND;
}

/* The request an item's commands answer, or NULL. */
static const struct At__Request *
server_tool_request(struct command_item *item)
{
	struct tool_answer	*ca = server_tool_data(item);

	if (ca == NULL)
		return (NULL);
	return (ca->request);
}

/* An answer a command gives in the language's own terms (requests.h). */
At__Answer *
requests_new_answer(At__Answer__AnswerCase answer_case)
{
	return (server_tool_new_answer(answer_case));
}

void
requests_put(struct command_item *item, At__Answer *a)
{
	server_tool_put(server_tool_data(item), a);
}

/* Give an item's request this answer, as one of its members. */
#define SERVER_TOOL_ANSWER(item, member, answer_case, m) do {		\
	At__Answer	*a_;						\
									\
	a_ = server_tool_new_answer(answer_case);			\
	a_->member = (m);						\
	server_tool_put(server_tool_data(item), a_);			\
} while (0)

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
static int
server_tool_new_pane(struct command_item *item, u_int pane)
{
	At__NewPaneAnswer	*m;

	m = xcalloc(1, sizeof *m);
	at__new_pane_answer__init(m);
	m->pane = server_tool_pane_id(pane);
	SERVER_TOOL_ANSWER(item, new_pane, AT__ANSWER__ANSWER_NEW_PANE, m);
	return (1);
}

/* The window new-window or break-pane made (or found). */
static int
server_tool_new_window(struct command_item *item, u_int tab, u_int index,
    u_int pane)
{
	At__NewWindowAnswer	*m;

	m = xcalloc(1, sizeof *m);
	at__new_window_answer__init(m);
	m->window = server_tool_window_id(tab);
	if (pane != ORDOS_NONE)
		m->pane = server_tool_pane_id(pane);
	m->index = index;
	SERVER_TOOL_ANSWER(item, new_window, AT__ANSWER__ANSWER_NEW_WINDOW, m);
	return (1);
}

/* The session new-session made, or found with -A. */
static int
server_tool_new_session(struct command_item *item, u_int session, u_int tab,
    u_int pane)
{
	At__NewSessionAnswer	*m;

	m = xcalloc(1, sizeof *m);
	at__new_session_answer__init(m);
	m->session = server_tool_session_id(session);
	if (tab != ORDOS_NONE) {
		m->window = server_tool_window_id(tab);
		if (pane != ORDOS_NONE)
			m->pane = server_tool_pane_id(pane);
	}
	SERVER_TOOL_ANSWER(item, new_session, AT__ANSWER__ANSWER_NEW_SESSION,
	    m);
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
server_tool_value(struct format_typed *fv)
{
	At__Value	*v;

	if (!fv->set) {
		free(fv->text);
		return (server_tool_unset());
	}
	v = xcalloc(1, sizeof *v);
	at__value__init(v);
	switch (fv->type) {
	case FORMAT_TYPED_TEXT:
		v->value_case = AT__VALUE__VALUE_TEXT;
		v->text = fv->text;
		break;
	case FORMAT_TYPED_NUMBER:
		v->value_case = AT__VALUE__VALUE_NUMBER;
		v->number = fv->number;
		break;
	case FORMAT_TYPED_FLAG:
		v->value_case = AT__VALUE__VALUE_FLAG;
		v->flag = fv->flag;
		break;
	case FORMAT_TYPED_TIME:
		v->value_case = AT__VALUE__VALUE_TIME;
		v->time = fv->time;
		break;
	case FORMAT_TYPED_PANE:
		v->value_case = AT__VALUE__VALUE_PANE;
		v->pane = server_tool_pane_id(fv->id);
		break;
	case FORMAT_TYPED_TAB:
		v->value_case = AT__VALUE__VALUE_WINDOW;
		v->window = server_tool_window_id(fv->id);
		break;
	case FORMAT_TYPED_SESSION:
		v->value_case = AT__VALUE__VALUE_SESSION;
		v->session = server_tool_session_id(fv->id);
		break;
	}
	return (v);
}

/* Add one field's value to a record; with no value, only if asked for. */
static void
server_tool_add_field(At__Record *r, struct format_record *ft,
    const At__FieldRef *ref, int asked)
{
	const char			*known = NULL;
	At__FieldValue			*fv;
	At__Value			*value;
	struct format_typed		 typed;
	char				*name, *text;

	if (ref->field_case == AT__FIELD_REF__FIELD_KNOWN) {
		known = requests_field_name(ref->known);
		if (known == NULL || !format_record_field(ft, known, &typed))
			return;
		value = server_tool_value(&typed);
	} else if (ref->field_case == AT__FIELD_REF__FIELD_USER_OPTION) {
		xasprintf(&name, "@%s", ref->user_option);
		text = format_record_lookup(ft, name);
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
	if (known != NULL)
		fv->field->known = ref->known;
	else
		fv->field->user_option = xstrdup(ref->user_option);
	fv->value = value;

	r->values = xreallocarray(r->values, r->n_values + 1,
	    sizeof *r->values);
	r->values[r->n_values++] = fv;
}

/* The record of one object: the fields asked for, or every field. */
static At__Record *
server_tool_record(struct command_item *item, struct format_record *ft)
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
	for (i = 0; i < requests_nfields(); i++) {
		ref.known = requests_field_at(i);
		server_tool_add_field(record, ft, &ref, 0);
	}
	return (record);
}

/* A Query's answer: the target's record (display-message -p). */
static int
server_tool_query(struct command_item *item, struct format_record *ft)
{
	const At__Request	*r = server_tool_request(item);
	struct tool_answer	*ca = server_tool_data(item);
	struct format_record	*bare;

	if (r == NULL || r->request_case != AT__REQUEST__REQUEST_QUERY)
		return (0);
	/* A caller in this world but in no pane: its record has no pane. */
	if (ca->no_pane) {
		bare = format_record_new(item);
		SERVER_TOOL_ANSWER(item, record, AT__ANSWER__ANSWER_RECORD,
		    server_tool_record(item, bare));
		format_record_free(bare);
		return (1);
	}
	SERVER_TOOL_ANSWER(item, record, AT__ANSWER__ANSWER_RECORD,
	    server_tool_record(item, ft));
	return (1);
}

/* A List is answered: no objects yet. */
static void
server_tool_list(struct command_item *item)
{
	At__Records	*m;

	m = xcalloc(1, sizeof *m);
	at__records__init(m);
	SERVER_TOOL_ANSWER(item, records, AT__ANSWER__ANSWER_RECORDS, m);
}

/* One more object of a List (the list-* loops). */
static void
server_tool_add_record(struct command_item *item, struct format_record *ft)
{
	struct tool_answer	*ca = server_tool_data(item);
	At__Records		*m;

	if (ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_RECORDS)
		return;
	m = ca->answer->records;
	m->records = xreallocarray(m->records, m->n_records + 1,
	    sizeof *m->records);
	m->records[m->n_records++] = server_tool_record(item, ft);
}

/* show-options is answered: no options yet. */
static int
server_tool_options(struct command_item *item)
{
	At__Options	*m;

	m = xcalloc(1, sizeof *m);
	at__options__init(m);
	SERVER_TOOL_ANSWER(item, options, AT__ANSWER__ANSWER_OPTIONS, m);
	return (1);
}

/* One option of show-options, typed by the core as the table says. */
static int
server_tool_add_option(struct command_item *item, const char *name,
    struct format_typed *typed, int parent)
{
	struct tool_answer	*ca = server_tool_data(item);
	At__Options		*m;
	At__OptionValue		*ov;
	At__Value		*v;

	if (ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_OPTIONS) {
		free(typed->text);
		return (1);
	}
	m = ca->answer->options;

	/* A number or flag option is its number; any other, its text. */
	v = xcalloc(1, sizeof *v);
	at__value__init(v);
	if (typed->type == FORMAT_TYPED_NUMBER) {
		v->value_case = AT__VALUE__VALUE_NUMBER;
		v->number = typed->number;
	} else if (typed->type == FORMAT_TYPED_FLAG) {
		v->value_case = AT__VALUE__VALUE_FLAG;
		v->flag = typed->flag;
	} else {
		v->value_case = AT__VALUE__VALUE_TEXT;
		v->text = typed->text;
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
static int
server_tool_environment(struct command_item *item)
{
	At__Environment	*m;

	m = xcalloc(1, sizeof *m);
	at__environment__init(m);
	SERVER_TOOL_ANSWER(item, environment, AT__ANSWER__ANSWER_ENVIRONMENT,
	    m);
	return (1);
}

/* One variable of show-environment. */
static int
server_tool_add_variable(struct command_item *item, const char *name,
    const char *value, int hidden)
{
	struct tool_answer		*ca = server_tool_data(item);
	At__Environment			*m;
	At__EnvironmentVariable		*ev;

	if (ca->answer == NULL ||
	    ca->answer->answer_case != AT__ANSWER__ANSWER_ENVIRONMENT)
		return (1);
	m = ca->answer->environment;

	ev = xcalloc(1, sizeof *ev);
	at__environment_variable__init(ev);
	ev->name = xstrdup(name);
	if (value != NULL) {
		ev->_value_case = AT__ENVIRONMENT_VARIABLE___VALUE_VALUE;
		ev->value = xstrdup(value);
	}
	ev->hidden = hidden;
	m->variables = xreallocarray(m->variables, m->n_variables + 1,
	    sizeof *m->variables);
	m->variables[m->n_variables++] = ev;
	return (1);
}

/* capture-pane's lines, unless they go to a buffer. */
static int
server_tool_captured(struct command_item *item, const char *buf, size_t len)
{
	At__Captured	*m;
	At__CapturedLine *line;
	const char	*end, *next;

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
	SERVER_TOOL_ANSWER(item, captured, AT__ANSWER__ANSWER_CAPTURED, m);
	return (1);
}

/* A popup a tool showed has closed. */
static void
server_tool_popup_closed(struct command_item *item, int status)
{
	const At__Request	*r = server_tool_request(item);
	At__PopupAnswer		*m;

	/* A Picker's popup is answered with the pick, not this. */
	if (r == NULL || r->request_case != AT__REQUEST__REQUEST_POPUP)
		return;
	m = xcalloc(1, sizeof *m);
	at__popup_answer__init(m);
	m->exit = status;
	SERVER_TOOL_ANSWER(item, popup, AT__ANSWER__ANSWER_POPUP, m);
}

/*
 * A Picker's rows, as the picker program reads them today: depth, name,
 * description, hint, id and tags (space separated), tab separated, a row a
 * line (cmd-display-palette.c). The rows reach the resident program as typed
 * rows when resident.c speaks resident.proto (a later task). NULL if the item
 * answers no Picker.
 */
static char *
server_tool_picker_rows(struct command_item *item, size_t *size)
{
	const At__Request	*r = server_tool_request(item);
	const At__Row		*row;
	struct evbuffer		*evb;
	char			*rows;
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
	*size = EVBUFFER_LENGTH(evb);
	rows = xmalloc(*size + 1);
	memcpy(rows, EVBUFFER_DATA(evb), *size);
	evbuffer_free(evb);
	return (rows);
}

/*
 * A Picker's pick: the picker program prints the picked row's id, then a tab
 * and the text for a row that asks for text; nothing, or a failure, is a
 * cancel.
 */
static void
server_tool_picked(struct command_item *item, int status, const char *out,
    size_t outlen)
{
	At__PickerAnswer	*m;
	char			*text, *tab, *end;
	unsigned long		 id;

	m = xcalloc(1, sizeof *m);
	at__picker_answer__init(m);
	text = xstrndup(out, outlen);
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
	SERVER_TOOL_ANSWER(item, picker, AT__ANSWER__ANSWER_PICKER, m);
}

/* The core's commands answer a tool through these (answer.h). */
/*
 * A piece's own answer, one of the language's messages (answer_message): it
 * becomes the Answer member its case names.
 */
static At__Answer *
server_tool_message_answer(int answer_case, void *m)
{
	const ProtobufCFieldDescriptor	*f;
	At__Answer			*a;

	f = protobuf_c_message_descriptor_get_field(&at__answer__descriptor,
	    (unsigned)answer_case);
	if (f == NULL) {
		protobuf_c_message_free_unpacked(m, NULL);
		return (NULL);
	}
	a = server_tool_new_answer((At__Answer__AnswerCase)answer_case);
	*(void **)((char *)a + f->offset) = m;
	return (a);
}

static void
server_tool_message(struct command_item *item, int answer_case, void *m)
{
	At__Answer	*a;

	if ((a = server_tool_message_answer(answer_case, m)) != NULL)
		server_tool_put(server_tool_data(item), a);
}

static void	server_tool_held_answered(void *, int, void *, const char *);

/*
 * A wait-shown or window-picture asks to answer later (answer_hold): a tool's
 * request of its own is held off the tool's queue, as a WaitMove is, so a move
 * never waits for it (it only waits for an event). In a Batch it holds the
 * Batch's queue as before.
 */
static int
server_tool_hold(struct command_item *item, u_int window, int shown,
    held_answer_cb *cb, void **data)
{
	struct tool_answer	*ca = server_tool_data(item);
	struct tool_request	*tr;

	if (ca == NULL)
		return (0);
	tr = ca->tr;
	if (tr->nanswers != 1 || tr->held != 0 ||
	    tr->message->request->request_case == AT__REQUEST__REQUEST_BATCH)
		return (0);
	tr->held = shown ? TOOL_HELD_SHOWN : TOOL_HELD_PICTURE;
	tr->window = window;
	TAILQ_INSERT_TAIL(&server_tool_held, tr, entry);
	*cb = server_tool_held_answered;
	*data = tr;
	return (1);
}

static const struct answer_sink server_tool_sink = {
	.print = server_tool_print,
	.error = server_tool_error,
	.not_found = server_tool_not_found,
	.new_pane = server_tool_new_pane,
	.new_tab = server_tool_new_window,
	.new_session = server_tool_new_session,
	.query = server_tool_query,
	.list = server_tool_list,
	.add_record = server_tool_add_record,
	.options = server_tool_options,
	.add_option = server_tool_add_option,
	.environment = server_tool_environment,
	.add_variable = server_tool_add_variable,
	.captured = server_tool_captured,
	.popup_closed = server_tool_popup_closed,
	.picker_rows = server_tool_picker_rows,
	.picked = server_tool_picked,
	.message = server_tool_message,
	.hold = server_tool_hold
};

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

	if (client_is_dead(sub->c))
		return;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_EVENT;
	fs.event = ev;
	fs.id = sub->id;
	len = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(len);
	at__from_sessions__pack(&fs, buf);
	if (connection_send(sub->c, CONNECTION_LANGUAGE_EVENT, -1, buf, len) != 0)
		log_debug("%s: event not sent", client_name(sub->c));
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

#ifdef HAVE_SERVER_UPGRADE
/* One kind's kept events, if an older build handed them over. */
static void
server_tool_import_kept(struct kept_events *k)
{
	const char		*text;
	char			*copy, *next, *item, *colon;
	uint8_t			*buf;
	size_t			 len, j;
	uint64_t		 number;
	u_int			 byte;

	if ((text = option_server_get(k->option)) == NULL)
		return;
	copy = xstrdup(text);
	option_server_remove(k->option);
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

/* The errors and environment changes an older build kept (the v5 bridge). */
static void
server_tool_kept_import(void)
{
	server_tool_import_kept(&server_tool_errors);
	server_tool_import_kept(&server_tool_env_changes);
}
#endif

/*
 * The number of the world's last environment change (0 before any), which
 * every program the world starts is given as ORDOS_ENVIRONMENT, so it can
 * subscribe from exactly the environment it started with.
 */
static uint64_t
server_tool_environment_number(void)
{
	return (server_tool_env_changes.next - 1);
}

static struct tool_sub *
server_tool_subscribe(u_int c, uint32_t id, const At__Subscribe *m)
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
	log_debug("%s: subscription %u (%#x)", client_name(c), id, sub->kinds);
	return (sub);
}

static int
server_tool_unsubscribe(u_int c, uint32_t id)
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
		    client_is_dead(sub->c))
			continue;
		fs.id = sub->id;
		len = at__from_sessions__get_packed_size(&fs);
		buf = xmalloc(len);
		at__from_sessions__pack(&fs, buf);
		if (connection_send(sub->c, CONNECTION_LANGUAGE_EVENT, -1, buf,
		    len) != 0)
			log_debug("%s: event not sent", client_name(sub->c));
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

/* A client by the name the notification carries (a detached one has left the list). */
static At__ClientId *
server_tool_client_id(const char *name)
{
	At__ClientId	*m;

	m = xcalloc(1, sizeof *m);
	at__client_id__init(m);
	m->name = xstrdup(name != NULL ? name : "");
	return (m);
}

/* A pane's program has exited (pane-died or pane-exited). */
static void
server_tool_pane_exited(u_int pane)
{
	At__PaneExited	*m;
	int		 status;
	const char	*signal;

	m = xcalloc(1, sizeof *m);
	at__pane_exited__init(m);
	m->pane = server_tool_pane_id(pane);
	if (pane_exit(pane, &status, &signal)) {
		if (signal != NULL)
			m->signal = xstrdup(signal);
		else
			m->status = status;
	}
	at_glue_emit_pane_exited(m);
}

/* A change notify.c reports, as the event its subscribers get. */
static void
server_tool_notify(struct event_facts *ef, __unused void *data)
{
	const char		*name = ef->name;
	u_int			 c = ef->client, s = ef->session;
	u_int			 w = ef->tab, wp = ef->pane, session;
	const char		*text;
	At__WindowAdded		*wa;
	At__WindowRenamed	*wr;
	At__SessionAdded	*sa;
	At__SessionClosed	*sc;
	At__ClientAttached	*ca;
	At__ClientDetached	*cd;

	if (TAILQ_EMPTY(&server_tool_subs))
		return;
	if ((strcmp(name, "pane-died") == 0 ||
	    strcmp(name, "pane-exited") == 0) && wp != ORDOS_NONE) {
		if (server_tool_wants(AT__EVENT_KIND__EVENT_PANE_EXITED))
			server_tool_pane_exited(wp);
	} else if (strcmp(name, "window-linked") == 0 && s != ORDOS_NONE &&
	    w != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_ADDED))
			return;
		wa = xcalloc(1, sizeof *wa);
		at__window_added__init(wa);
		wa->window = server_tool_window_id(w);
		wa->session = server_tool_session_id(s);
		at_glue_emit_window_added(wa);
	} else if (strcmp(name, "window-renamed") == 0 && w != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_RENAMED))
			return;
		wr = xcalloc(1, sizeof *wr);
		at__window_renamed__init(wr);
		wr->window = server_tool_window_id(w);
		text = tab_name(w);
		wr->name = xstrdup(text != NULL ? text : "");
		at_glue_emit_window_renamed(wr);
	} else if (strcmp(name, "session-created") == 0 && s != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_SESSION_ADDED))
			return;
		sa = xcalloc(1, sizeof *sa);
		at__session_added__init(sa);
		sa->session = server_tool_session_id(s);
		at_glue_emit_session_added(sa);
	} else if (strcmp(name, "session-closed") == 0 && s != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_SESSION_CLOSED))
			return;
		sc = xcalloc(1, sizeof *sc);
		at__session_closed__init(sc);
		sc->session = server_tool_session_id(s);
		at_glue_emit_session_closed(sc);
	} else if (strcmp(name, "client-attached") == 0 && c != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_CLIENT_ATTACHED))
			return;
		ca = xcalloc(1, sizeof *ca);
		at__client_attached__init(ca);
		ca->client = server_tool_client_id(ef->text);
		if ((session = client_session(c)) != ORDOS_NONE)
			ca->session = server_tool_session_id(session);
		at_glue_emit_client_attached(ca);
	} else if (strcmp(name, "client-detached") == 0 && c != ORDOS_NONE) {
		if (!server_tool_wants(AT__EVENT_KIND__EVENT_CLIENT_DETACHED))
			return;
		cd = xcalloc(1, sizeof *cd);
		at__client_detached__init(cd);
		cd->client = server_tool_client_id(ef->text);
		at_glue_emit_client_detached(cd);
	}
}

/* A pane is destroyed. */
static void
server_tool_pane_closed(struct event_facts *ef, __unused void *data)
{
	At__PaneClosed	*m;

	if (world_handing_over() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_PANE_CLOSED))
		return;
	m = xcalloc(1, sizeof *m);
	at__pane_closed__init(m);
	m->pane = server_tool_pane_id(ef->pane);
	at_glue_emit_pane_closed(m);
}

/* A window is destroyed. */
static void
server_tool_window_closed(struct event_facts *ef, __unused void *data)
{
	At__WindowClosed	*m;

	if (world_handing_over() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_WINDOW_CLOSED))
		return;
	m = xcalloc(1, sizeof *m);
	at__window_closed__init(m);
	m->window = server_tool_window_id(ef->tab);
	at_glue_emit_window_closed(m);
}

/* A wait-for channel is signalled. */
static void
server_tool_channel_signalled(struct event_facts *ef, __unused void *data)
{
	At__ChannelSignalled	*m;

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_CHANNEL_SIGNALLED))
		return;
	m = xcalloc(1, sizeof *m);
	at__channel_signalled__init(m);
	m->channel = xstrdup(ef->name);
	at_glue_emit_channel_signalled(m);
}

/*
 * The sessions role wrote an error line to its log (log.c): message and its
 * fields as the line has them, masked, the world's socket last.
 */
static void
server_tool_error_logged(struct event_facts *ef, __unused void *data)
{
	const struct log_fields	*lf = ef->data;
	At__ErrorLogged		*m;
	At__LogField		*f;
	size_t			 i, len;
	uint8_t			*buf;

	/* Every error is numbered and kept, wanted now or not. */
	m = xcalloc(1, sizeof *m);
	at__error_logged__init(m);
	m->message = xstrdup(ef->text);
	m->time = (int64_t)time(NULL);
	m->number = server_tool_errors.next++;
	m->fields = xcalloc(lf->n + 1, sizeof *m->fields);
	for (i = 0; i < lf->n; i++) {
		f = xcalloc(1, sizeof *f);
		at__log_field__init(f);
		f->key = xstrdup(lf->keys[i]);
		f->value = xstrdup(lf->values[i] != NULL ? lf->values[i] : "");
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
 * What a program starts with changed in the global environment (no session)
 * or a session's (EVENT_ENVIRONMENT_CHANGED, raised by environ_change): text is
 * the new value, or NULL for none. Every change is numbered, kept and logged,
 * wanted now or not; each role decides for itself what it means (kb
 * ordos-environment-changed-event).
 */
static void
server_tool_environment_changed(struct event_facts *ef, __unused void *data)
{
	At__EnvironmentChanged	*m;
	const char		*name = ef->name, *value = ef->text;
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
	if (ef->session != ORDOS_NONE)
		m->session = server_tool_session_id(ef->session);
	m->time = (int64_t)time(NULL);
	m->number = server_tool_env_changes.next++;
	len = at__environment_changed__get_packed_size(m);
	buf = xmalloc(len == 0 ? 1 : len);
	at__environment_changed__pack(m, buf);
	server_tool_keep(&server_tool_env_changes, m->number, buf, len);

	xsnprintf(number, sizeof number, "%llu",
	    (unsigned long long)m->number);
	if (ef->session != ORDOS_NONE)
		xsnprintf(session, sizeof session, "$%u", ef->session);
	log_event("environment changed", "name", name, "session",
	    ef->session != ORDOS_NONE ? session : NULL, "removed", value == NULL ? "yes" : NULL,
	    "number", number, (char *)NULL);

	if (!server_tool_wants(AT__EVENT_KIND__EVENT_ENVIRONMENT_CHANGED)) {
		protobuf_c_message_free_unpacked(&m->base, NULL);
		return;
	}
	at_glue_emit_environment_changed(m);
}

/*
 * An option is set or unset (options.c): its scope and owner found from the
 * options it is in, and its value now, typed as the options table says (unset
 * when it has none of its own).
 */
static void
server_tool_option_changed(struct event_facts *ef, __unused void *data)
{
	At__OptionChanged	*m;
	At__Target		*t;
	struct format_typed	 typed;
	int			 scope;
	u_int			 session, tab, pane;

	if (world_handing_over() ||
	    !server_tool_wants(AT__EVENT_KIND__EVENT_OPTION_CHANGED))
		return;
	if (option_where(ef->data, &scope, &session, &tab, &pane) != 0)
		return;
	m = xcalloc(1, sizeof *m);
	at__option_changed__init(m);
	switch (scope) {
	case OPTION_SERVER:
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_SERVER;
		break;
	case OPTION_SESSION:
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_SESSION;
		break;
	case OPTION_TAB:
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_WINDOW;
		break;
	case OPTION_PANE:
		m->scope = AT__OPTION_SCOPE__OPTION_SCOPE_PANE;
		break;
	}
	if (session != ORDOS_NONE || tab != ORDOS_NONE || pane != ORDOS_NONE) {
		t = xcalloc(1, sizeof *t);
		at__target__init(t);
		m->target = t;
		if (session != ORDOS_NONE) {
			t->target_case = AT__TARGET__TARGET_SESSION;
			t->session = server_tool_session_id(session);
		} else if (tab != ORDOS_NONE) {
			t->target_case = AT__TARGET__TARGET_WINDOW;
			t->window = server_tool_window_id(tab);
		} else {
			t->target_case = AT__TARGET__TARGET_PANE;
			t->pane = server_tool_pane_id(pane);
		}
	}
	m->name = xstrdup(ef->name);
	if (!option_typed(ef->data, ef->name, &typed)) {
		m->value = xcalloc(1, sizeof *m->value);
		at__value__init(m->value);
		m->value->value_case = AT__VALUE__VALUE_UNSET;
		m->value->unset = xcalloc(1, sizeof *m->value->unset);
		at__unset__init(m->value->unset);
	} else {
		/* Typed at the source, as a Query's fields are. */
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
requests_tell_moving(long pid, void *data)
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
		    client_is_dead(sub->c) || client_pid(sub->c) != pid)
			continue;
		fs.id = sub->id;
		len = at__from_sessions__get_packed_size(&fs);
		buf = xmalloc(len);
		at__from_sessions__pack(&fs, buf);
		if (connection_send(sub->c, CONNECTION_LANGUAGE_EVENT, -1, buf,
		    len) == 0)
			sent++;
		free(buf);
	}
	return (sent);
}

/* ------------------------------------------------- the caller's pane */

/*
 * The pane the caller is in: the panes are the sessions role's own (it made
 * every ConPTY and pty, and on Windows holds a job for each), so the job the
 * caller's process is in (Windows), or its terminal and ancestors (Unix), name
 * one. No environment variable is read, and no process table. The glue's
 * at_glue_caller_pane (glue.c) is this.
 */
int
requests_caller_pane(const At__CallerFacts *caller, u_int *pane)
{
	u_int	 over, found;
#ifdef _WIN32
	pid_t	 holder;
	u_int	 held;

	/*
	 * Every process the world starts runs in a job the sessions role holds,
	 * and what it starts joins it: the job holding the caller names its pane,
	 * or the job or role it belongs to (kb ordos-container-is-lifetime).
	 */
	if ((holder = win32_job_holder((pid_t)caller->pid)) != 0) {
		found = pane_of_process((long)holder, NULL, 0, NULL);
		if (found != ORDOS_NONE) {
			*pane = found;
			return (0);
		}
		held = (u_int)holder;
		if (process_owner(&held, 1, &over)) {
			if (over != 0 && pane_exists(over - 1)) {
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
	long	*parents;
	u_int	*pids;
	size_t	 i, n;

	parents = xreallocarray(NULL, caller->n_parent_pids + 1,
	    sizeof *parents);
	for (i = 0; i < caller->n_parent_pids; i++)
		parents[i] = (long)caller->parent_pids[i];
	found = pane_of_process((long)caller->pid, parents,
	    caller->n_parent_pids, caller->tty);
	free(parents);
	if (found != ORDOS_NONE) {
		*pane = found;
		return (0);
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
	if (process_owner(pids, n, &over)) {
		free(pids);
		if (over != 0 && pane_exists(over - 1)) {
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
	u_int			 c = tr->c;
	const At__CallerFacts	*caller = tr->message->caller;
	struct tool_answer	*ca;
	struct command_state	*state;
	struct command_list	*list = NULL;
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
	n = requests_commands(r, caller, &list, &cause);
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

	state = command_state_new();
	command_state_set_sink(state, &server_tool_sink, ca);
	command_queue_list(c, list, state);
	command_state_free(state);
	command_list_free(list);
}

/* A request's answer, a Batch's built from its requests' in order. */
static At__Answer *
server_tool_assemble(struct tool_request *tr, const At__Request *r,
    u_int *next)
{
	struct tool_answer	*ca;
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
	client_release(tr->c);
	free(tr);
}

/* Send a request's answer, unless its tool has gone. */
static void
server_tool_send(struct tool_request *tr, At__Answer *a)
{
	u_int			 c = tr->c;
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	uint8_t			*buf;
	size_t			 len;

	if (client_is_dead(c))
		return;
	fs.id = tr->id;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_ANSWER;
	fs.answer = a;
	len = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(len);
	at__from_sessions__pack(&fs, buf);
	if (connection_send(c, CONNECTION_LANGUAGE_ANSWER, -1, buf, len) != 0)
		log_debug("%s: answer %u not sent", client_name(c), tr->id);
	free(buf);
}

/* Every command of a request has run: send its answer. */
static enum command_result
server_tool_answer(__unused struct command_item *item, void *data)
{
	struct tool_request	*tr = data;
	At__Answer		*a;
	u_int			 next = 0;

	/* Held off the queue: its window answers it (server_tool_held_answered). */
	if (tr->held != 0) {
		tr->queued = 1;
		return (COMMAND_NORMAL);
	}

	a = server_tool_assemble(tr, tr->message->request, &next);
	server_tool_send(tr, a);
	server_tool_free_answer(a);
	server_tool_free_request(tr);
	return (COMMAND_NORMAL);
}

/* Answer a request at once and free it. */
static void
server_tool_finish(struct tool_request *tr, At__Answer *a)
{
	server_tool_send(tr, a);
	server_tool_free_answer(a);
	server_tool_free_request(tr);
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
	if (channel_wait(tr->channel, tr->lock, server_tool_woken, tr))
		server_tool_finish(tr, server_tool_new_done());
	else
		TAILQ_INSERT_TAIL(&server_tool_waits, tr, entry);
}

/* A Wait's turn on the tool's queue: it waits, but the queue goes on. */
static enum command_result
server_tool_wait(__unused struct command_item *item, void *data)
{
	struct tool_request	*tr = data;

	if (client_is_dead(tr->c))
		server_tool_free_request(tr);
	else
		server_tool_wait_on(tr);
	return (COMMAND_NORMAL);
}

/* ------------------------------------------------ waits on a move */

/* A held WaitMove's move is done: its whole answer, or why there is none. */
static void
server_tool_move_answered(void *data, void *answer, const char *why)
{
	struct tool_request	*tr = data;
	At__MoveAnswer		*m = answer;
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
static enum command_result
server_tool_wait_move(__unused struct command_item *item, void *data)
{
	struct tool_request	*tr = data;
	void			*m = NULL;
	At__Answer		*a;
	char			*cause = NULL;

	if (client_is_dead(tr->c)) {
		server_tool_free_request(tr);
		return (COMMAND_NORMAL);
	}
	switch (move_wait(tr->move, server_tool_move_answered, tr, &m,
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
	return (COMMAND_NORMAL);
}

/*
 * Who asked what, one line per request at -v: `client <name>: <request> from
 * pid <pid>` (on Windows then `parent <pid>`), the request by the language's name for it (a Batch's as batch)
 * and the pid the connection's process, else the one its caller facts give.
 * A proof reads from it which processes reached this world (TMT-5).
 */
static void
server_tool_log_request(u_int c, const At__ToSessions *ts)
{
	const ProtobufCFieldDescriptor	*f;
	long				 pid;

	if (log_get_level() == 0)
		return;
	f = protobuf_c_message_descriptor_get_field(&at__request__descriptor,
	    (unsigned)ts->request->request_case);
	pid = client_pid(c);
	if (pid <= 0 && ts->caller != NULL)
		pid = (long)ts->caller->pid;
#ifdef _WIN32
	/*
	 * And its parent's, read while the asker runs: most askers are gone by
	 * the time a proof looks (each `replicant run` asks once and exits),
	 * and the parent tells whose call it was.
	 */
	if (pid > 0) {
		log_debug("client %s: %s from pid %ld parent %ld", client_name(c),
		    f != NULL ? f->name : "unknown", pid,
		    (long)win32_pid_parent((pid_t)pid));
		return;
	}
#endif
	log_debug("client %s: %s from pid %ld", client_name(c),
	    f != NULL ? f->name : "unknown", pid);
}

/* ------------------------------------------------ waits on a role */

/* A held WaitRole's instance is ready or has ended: its RoleState, or why not. */
static void
server_tool_role_answered(void *data, void *answer, const char *why)
{
	struct tool_request	*tr = data;
	At__Answer		*a;

	TAILQ_REMOVE(&server_tool_role_waits, tr, entry);
	if (answer == NULL)
		a = server_tool_new_error(AT__ERROR_KIND__ERROR_FAILED, why);
	else {
		a = server_tool_new_answer(AT__ANSWER__ANSWER_ROLE_STATE);
		a->role_state = answer;
	}
	server_tool_finish(tr, a);
}

/*
 * A WaitRole's or WaitRoleEnded's turn on the tool's queue: answered now if
 * its instance is ready (or has ended) or unknown, else held off the queue. It
 * only waits for an event, so upgrade-server carries it rather than wait for
 * it: a role inside a world that asks the world to move (ordos -L <world>
 * move, which waits on the move role's end) is answered by the new build.
 */
static enum command_result
server_tool_wait_role(__unused struct command_item *item, void *data)
{
	struct tool_request	*tr = data;
	void			*m = NULL;
	At__Answer		*a;
	char			*cause = NULL;

	if (client_is_dead(tr->c)) {
		server_tool_free_request(tr);
		return (COMMAND_NORMAL);
	}
	switch (role_wait(tr->instance, tr->whole, server_tool_role_answered,
	    tr, &m, &cause)) {
	case -1:
		server_tool_finish(tr, server_tool_new_error(
		    AT__ERROR_KIND__ERROR_FAILED, cause));
		free(cause);
		break;
	case 1:
		a = server_tool_new_answer(AT__ANSWER__ANSWER_ROLE_STATE);
		a->role_state = m;
		server_tool_finish(tr, a);
		break;
	default:
		TAILQ_INSERT_TAIL(&server_tool_role_waits, tr, entry);
		break;
	}
	return (COMMAND_NORMAL);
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
	if (m != NULL)
		a = server_tool_message_answer(answer_case, m);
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

/* ---------------------------------------------- a tool that goes, a move */

/* A tool's caller facts, kept by its number. */
struct tool_caller {
	u_int			 c;
	At__CallerFacts		*facts;
	TAILQ_ENTRY(tool_caller) entry;
};
static TAILQ_HEAD(, tool_caller) server_tool_callers =
    TAILQ_HEAD_INITIALIZER(server_tool_callers);

static struct tool_caller *
server_tool_find_caller(u_int c)
{
	struct tool_caller	*tc;

	TAILQ_FOREACH(tc, &server_tool_callers, entry) {
		if (tc->c == c)
			return (tc);
	}
	return (NULL);
}

/*
 * A tool's connection has gone: its subscriptions and waits end, and its
 * commands not run yet are dropped. What already runs (a popup open, say)
 * finishes, and the answers queued behind it are freed as they come.
 */
static void
server_tool_lost(struct event_facts *ef, __unused void *data)
{
	u_int			 c = ef->client;
	struct tool_caller	*tc;
	struct tool_sub		*sub, *sub1;
	struct tool_request	*tr, *tr1;
	struct tool_gone	*g;

	if (!client_is_tool(c))
		return;
	if ((tc = server_tool_find_caller(c)) != NULL) {
		TAILQ_REMOVE(&server_tool_callers, tc, entry);
		at__caller_facts__free_unpacked(tc->facts, NULL);
		free(tc);
	}
	TAILQ_FOREACH_SAFE(sub, &server_tool_subs, entry, sub1) {
		if (sub->c == c) {
			TAILQ_REMOVE(&server_tool_subs, sub, entry);
			free(sub);
		}
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_move_waits, entry, tr1) {
		if (tr->c == c) {
			TAILQ_REMOVE(&server_tool_move_waits, tr, entry);
			move_wait_cancel(tr);
			server_tool_free_request(tr);
		}
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_role_waits, entry, tr1) {
		if (tr->c == c) {
			TAILQ_REMOVE(&server_tool_role_waits, tr, entry);
			role_wait_cancel(tr);
			server_tool_free_request(tr);
		}
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_held, entry, tr1) {
		if (tr->c != c)
			continue;
		TAILQ_REMOVE(&server_tool_held, tr, entry);
		shown_wait_cancel(tr);
		tr->held = 0;
		/* Else its turn on the queue frees it. */
		if (tr->queued)
			server_tool_free_request(tr);
	}
	TAILQ_FOREACH_SAFE(tr, &server_tool_waits, entry, tr1) {
		if (tr->c == c) {
			TAILQ_REMOVE(&server_tool_waits, tr, entry);
			channel_wait_cancel(tr);
			server_tool_free_request(tr);
		}
	}
	if (command_queue_drop(c)) {
		g = xcalloc(1, sizeof *g);
		g->c = c;
		client_hold(c);
		TAILQ_INSERT_TAIL(&server_tool_gone, g, entry);
	}
}

/* Run the queues of tools that have gone until they are empty. */
static void
server_tool_loop(struct event_facts *ef, __unused void *data)
{
	struct tool_gone	*g, *g1;
	u_int			 items = 0;

	TAILQ_FOREACH_SAFE(g, &server_tool_gone, entry, g1) {
		items += command_queue_next(g->c);
		if (command_queue_empty(g->c)) {
			TAILQ_REMOVE(&server_tool_gone, g, entry);
			client_release(g->c);
			free(g);
		}
	}
	ef->answer += items;
}

/*
 * Why upgrade-server must wait for a tool (c), or for tools that have gone
 * (ORDOS_NONE): a request still running. An idle tool, its subscriptions,
 * its Waits, WaitMoves, WaitRoles, WaitRoleEnds, WaitShowns and
 * WindowPictures are carried, each only waiting for an event (a WindowPicture
 * to be told on the new build that ordos moved); a LockChannel waiting is
 * not, since a channel's lock is not.
 */
char *
server_tool_busy(u_int c)
{
	struct tool_request	*tr;
	char			*reason;

	if (c == ORDOS_NONE) {
		if (TAILQ_EMPTY(&server_tool_gone))
			return (NULL);
		return (xstrdup("a request from a tool that has gone is "
		    "running"));
	}
	if (!command_queue_empty(c)) {
		xasprintf(&reason, "tool %s has a request running",
		    client_name(c));
		return (reason);
	}
	TAILQ_FOREACH(tr, &server_tool_waits, entry) {
		if (tr->c == c && tr->lock) {
			xasprintf(&reason, "tool %s is waiting for a lock",
			    client_name(c));
			return (reason);
		}
	}
	return (NULL);
}

/*
 * A tool's subscriptions, Waits, WaitMoves, then WaitRoles and WaitRoleEnds,
 * then its held WaitShowns and WindowPictures, carried to the new build.
 */
void
server_tool_upgrade_save(struct handover_writer *o, u_int c)
{
	struct tool_sub		*sub;
	struct tool_request	*tr;
	u_int			 n;

	n = 0;
	TAILQ_FOREACH(sub, &server_tool_subs, entry)
		n += (sub->c == c);
	handover_put_u32(o, n);
	TAILQ_FOREACH(sub, &server_tool_subs, entry) {
		if (sub->c != c)
			continue;
		handover_put_u32(o, sub->id);
		handover_put_u32(o, sub->kinds);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_waits, entry)
		n += (tr->c == c && !tr->lock);
	handover_put_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_waits, entry) {
		if (tr->c != c || tr->lock)
			continue;
		handover_put_u32(o, tr->id);
		handover_put_str(o, tr->channel);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_move_waits, entry)
		n += (tr->c == c);
	handover_put_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_move_waits, entry) {
		if (tr->c != c)
			continue;
		handover_put_u32(o, tr->id);
		handover_put_u64(o, tr->move);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_role_waits, entry)
		n += (tr->c == c);
	handover_put_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_role_waits, entry) {
		if (tr->c != c)
			continue;
		handover_put_u32(o, tr->id);
		handover_put_u64(o, tr->instance);
		handover_put_u32(o, tr->whole);
	}
	n = 0;
	TAILQ_FOREACH(tr, &server_tool_held, entry)
		n += (tr->c == c && tr->queued);
	handover_put_u32(o, n);
	TAILQ_FOREACH(tr, &server_tool_held, entry) {
		if (tr->c != c || !tr->queued)
			continue;
		handover_put_u32(o, tr->id);
		handover_put_u32(o, tr->held);
		handover_put_u32(o, tr->window);
	}
}

/*
 * A tool carried from the old build: its name, subscriptions, Waits and
 * WaitMoves.
 */
int
server_tool_upgrade_restore(struct handover_reader *o, u_int c)
{
	struct tool_sub		*sub;
	struct tool_request	*tr;
	u_int			 i, n;

	client_rename_tool(c);

	n = handover_get_u32(o);
	if (handover_failed(o) || n > handover_left(o))
		return (-1);
	for (i = 0; i < n; i++) {
		sub = xcalloc(1, sizeof *sub);
		sub->c = c;
		sub->id = handover_get_u32(o);
		sub->kinds = handover_get_u32(o);
		TAILQ_INSERT_TAIL(&server_tool_subs, sub, entry);
	}
	n = handover_get_u32(o);
	if (handover_failed(o) || n > handover_left(o))
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		client_hold(c);
		tr->id = handover_get_u32(o);
		tr->channel = handover_get_str(o);
		if (tr->channel == NULL)
			tr->channel = xstrdup("");
		server_tool_wait_on(tr);
	}
	/* WaitMoves, which a build before them didn't write. */
	if (handover_left(o) == 0)
		return (handover_failed(o) ? -1 : 0);
	n = handover_get_u32(o);
	if (handover_failed(o) || n > handover_left(o))
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		client_hold(c);
		tr->id = handover_get_u32(o);
		tr->move = handover_get_u64(o);
		TAILQ_INSERT_TAIL(&server_tool_move_waits, tr, entry);
		move_wait_carried(tr->move, server_tool_move_answered, tr);
	}
	/* WaitRoles and WaitRoleEnds, which a build before them didn't write. */
	if (handover_left(o) == 0)
		return (handover_failed(o) ? -1 : 0);
	n = handover_get_u32(o);
	if (handover_failed(o) || n > handover_left(o))
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		client_hold(c);
		tr->id = handover_get_u32(o);
		tr->instance = handover_get_u64(o);
		tr->whole = (handover_get_u32(o) != 0);
		TAILQ_INSERT_TAIL(&server_tool_role_waits, tr, entry);
		role_wait_carried(tr->instance, tr->whole,
		    server_tool_role_answered, tr);
	}
	/*
	 * Held WaitShowns and WindowPictures, which a build before them didn't
	 * write: the window piece answers each once this build draws.
	 */
	if (handover_left(o) == 0)
		return (handover_failed(o) ? -1 : 0);
	n = handover_get_u32(o);
	if (handover_failed(o) || n > handover_left(o))
		return (-1);
	for (i = 0; i < n; i++) {
		tr = xcalloc(1, sizeof *tr);
		tr->c = c;
		client_hold(c);
		tr->id = handover_get_u32(o);
		tr->held = (handover_get_u32(o) == TOOL_HELD_SHOWN) ?
		    TOOL_HELD_SHOWN : TOOL_HELD_PICTURE;
		tr->window = handover_get_u32(o);
		tr->queued = 1;
		TAILQ_INSERT_TAIL(&server_tool_held, tr, entry);
		shown_wait_carried(tr->window, tr->held == TOOL_HELD_SHOWN,
		    server_tool_held_answered, tr);
	}
	return (handover_failed(o) ? -1 : 0);
}

/*
 * Keep a tool's caller facts, so what it starts can be placed where it is
 * (start-program), unless it has them.
 */
static void
server_tool_keep_caller(u_int c, const At__CallerFacts *caller)
{
	struct tool_caller	*tc;
	uint8_t			*packed;
	size_t			 size;

	if (caller == NULL || server_tool_find_caller(c) != NULL)
		return;
	size = at__caller_facts__get_packed_size(caller);
	packed = xmalloc(size + 1);
	at__caller_facts__pack(caller, packed);
	tc = xcalloc(1, sizeof *tc);
	tc->c = c;
	tc->facts = at__caller_facts__unpack(NULL, size, packed);
	free(packed);
	if (tc->facts == NULL) {
		free(tc);
		return;
	}
	TAILQ_INSERT_TAIL(&server_tool_callers, tc, entry);
}

/* The connection's first request makes it a tool's. */
static void
server_tool_identify(u_int c, const At__CallerFacts *caller)
{
	struct event_facts	ef;
	long			pid;

	pid = (caller != NULL) ? (long)caller->pid : -1;
	client_become_tool(c, pid);
	server_tool_keep_caller(c, caller);
	/* A role ready once it connects is up now. */
	if (pid > 0) {
		event_facts_init(&ef, EVENT_TOOL_CONNECTED);
		ef.client = c;
		ef.pid = pid;
		event_raise(&ef);
	}
}

/*
 * The pane tool client c is in (Target caller's answer): 0 with it, 1 for one
 * in this world in no pane, -1 for one not in it or not a tool.
 */
static int
server_tool_caller_pane(u_int c, u_int *pane)
{
	struct tool_caller	*tc;

	if (c == ORDOS_NONE || (tc = server_tool_find_caller(c)) == NULL)
		return (-1);
	return (requests_caller_pane(tc->facts, pane));
}

/* One request from a tool. */
static void
server_tool_dispatch(u_int c, const struct connection_message *imsg)
{
	At__ToSessions		*ts;
	const At__Request	*r;
	struct tool_request	*tr;
	const char		*cwd;
	u_int			 next = 0;

	if (client_is_identified(c)) {
		log_debug("client %u: a request on a window's or tmux "
		    "client's connection", c);
		goto bad;
	}
	ts = at__to_sessions__unpack(NULL, imsg->size, imsg->data);
	if (ts == NULL || ts->message_case != AT__TO_SESSIONS__MESSAGE_REQUEST) {
		log_debug("client %u: not a request", c);
		if (ts != NULL)
			at__to_sessions__free_unpacked(ts, NULL);
		goto bad;
	}
	if (!client_is_tool(c))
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
	if (*cwd != '\0' && access(cwd, X_OK) == 0)
		client_set_cwd(c, cwd);
	else if (!client_has_cwd(c))
		client_set_cwd(c, home_folder() != NULL ? home_folder() : "/");

	r = ts->request;
	if (r == NULL) {
		log_debug("client %u: a request with nothing in it", c);
		at__to_sessions__free_unpacked(ts, NULL);
		goto bad;
	}
	server_tool_log_request(c, ts);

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
	client_hold(c);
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
		command_queue_callback(c, "server_tool_wait", server_tool_wait,
		    tr);
		return;
	}
	/* A WaitMove likewise: in a Batch it is wait-move, holding it. */
	if (r->request_case == AT__REQUEST__REQUEST_WAIT_MOVE) {
		tr->move = r->wait_move->move;
		command_queue_callback(c, "server_tool_wait_move",
		    server_tool_wait_move, tr);
		return;
	}
	/*
	 * A WaitRole or WaitRoleEnded likewise (in a Batch it is wait-role). A
	 * tool at Low takes the queue, whose gate refuses wait-role as before.
	 */
	if ((r->request_case == AT__REQUEST__REQUEST_WAIT_ROLE ||
	    r->request_case == AT__REQUEST__REQUEST_WAIT_ROLE_ENDED) &&
	    !client_is_low_trust(c)) {
		if (r->request_case == AT__REQUEST__REQUEST_WAIT_ROLE)
			tr->instance = r->wait_role->instance;
		else {
			tr->instance = r->wait_role_ended->instance;
			tr->whole = 1;
		}
		command_queue_callback(c, "server_tool_wait_role",
		    server_tool_wait_role, tr);
		return;
	}

	tr->nanswers = server_tool_count(r);
	tr->answers = xcalloc(tr->nanswers ? tr->nanswers : 1,
	    sizeof *tr->answers);
	server_tool_queue(tr, ts->request, &next);
	command_queue_callback(c, "server_tool_answer", server_tool_answer, tr);
	return;

bad:
	connection_end(c);
}

/* requests' registrations with the core (ORD-23): called before it starts. */
#ifdef HAVE_SERVER_UPGRADE
/*
 * requests' part of the move (docs/split/interfaces.md 4.2): the kept errors
 * and their next number, the kept environment changes and theirs, then each
 * tool client by number with its subscriptions, Waits and WaitMoves. Every tool is listed, one with nothing
 * carried too: the new build names it as a tool (client_rename_tool).
 */
static char *
requests_part_busy(void)
{
	unsigned int	*ids, n, i;
	char		*reason;

	if ((reason = server_tool_busy(ORDOS_NONE)) != NULL)
		return (reason);
	n = client_list(&ids);
	for (i = 0; i < n && reason == NULL; i++) {
		if (client_is_tool(ids[i]))
			reason = server_tool_busy(ids[i]);
	}
	free(ids);
	return (reason);
}

/* One kind's kept events: its next number, then each one's number and bytes. */
static void
requests_part_save_kept(struct handover_writer *w, struct kept_events *k)
{
	struct kept_event	*ke;
	u_int			 i;

	handover_put_u64(w, k->next);
	handover_put_u32(w, k->n);
	for (i = 0; i < k->n; i++) {
		ke = &k->ring[(k->first + i) % SERVER_TOOL_KEPT];
		handover_put_u64(w, ke->number);
		handover_put_data(w, ke->buf, ke->len);
	}
}

static int
requests_part_restore_kept(struct handover_reader *r, struct kept_events *k)
{
	const void	*data;
	uint8_t		*buf;
	uint64_t	 next, number;
	size_t		 size;
	unsigned int	 n, i;

	next = handover_get_u64(r);
	n = handover_get_u32(r);
	if (handover_failed(r) || n > handover_left(r))
		return (-1);
	for (i = 0; i < n; i++) {
		number = handover_get_u64(r);
		data = handover_get_data(r, &size);
		if (handover_failed(r))
			return (-1);
		buf = xmalloc(size == 0 ? 1 : size);
		memcpy(buf, data, size);
		server_tool_keep(k, number, buf, size);
	}
	if (next > k->next)
		k->next = next;
	return (0);
}

static int
requests_part_save(struct handover_writer *w,
    __unused const struct handover_child *child, __unused char **cause)
{
	struct handover_writer	*o;
	unsigned int		*ids, n, i, tools;

	requests_part_save_kept(w, &server_tool_errors);
	requests_part_save_kept(w, &server_tool_env_changes);

	n = client_list(&ids);
	tools = 0;
	for (i = 0; i < n; i++)
		tools += (client_is_tool(ids[i]) != 0);
	handover_put_u32(w, tools);
	for (i = 0; i < n; i++) {
		if (!client_is_tool(ids[i]))
			continue;
		handover_put_u32(w, ids[i]);
		o = handover_object_new();
		server_tool_upgrade_save(o, ids[i]);
		handover_put_object(w, o);
		handover_object_free(o);
	}
	free(ids);
	return (0);
}

/*
 * The bridge: the kept errors and environment changes in @ordos-errors and
 * @ordos-environment, each tool's bytes kept.
 */
static int
requests_part_restore_old(char **cause)
{
	struct handover_reader	*o;
	unsigned int		*ids, n, i;
	const void		*data;
	size_t			 size;
	int			 failed = 0;

	server_tool_kept_import();
	n = client_list(&ids);
	for (i = 0; i < n && !failed; i++) {
		if (!client_is_tool(ids[i]))
			continue;
		if ((data = handover_old_client(ids[i], &size)) == NULL)
			data = "";
		o = handover_reader_new(data, size);
		failed = (server_tool_upgrade_restore(o, ids[i]) != 0);
		handover_done(o);
	}
	free(ids);
	if (failed) {
		*cause = xstrdup("can't take over the clients");
		return (-1);
	}
	return (0);
}

static int
requests_part_restore(struct handover_reader *r, uint32_t version,
    char **cause)
{
	struct handover_reader	*o;
	unsigned int		 n, i, c;

	if (HANDOVER_IS_OLD(version))
		return (requests_part_restore_old(cause));

	if (requests_part_restore_kept(r, &server_tool_errors) != 0 ||
	    requests_part_restore_kept(r, &server_tool_env_changes) != 0)
		goto fail;

	n = handover_get_u32(r);
	if (handover_failed(r) || n > handover_left(r))
		goto fail;
	for (i = 0; i < n; i++) {
		c = handover_get_u32(r);
		o = handover_get_object(r);
		if (handover_failed(r) || !client_is_tool(c) ||
		    server_tool_upgrade_restore(o, c) != 0) {
			handover_done(o);
			goto fail;
		}
		handover_done(o);
	}
	return (0);

fail:
	*cause = xstrdup("can't take over the tools");
	return (-1);
}

static const struct handover_part requests_part = {
	.name = "requests",
	.version = 1,
	.oldest = 1,
	.may_start_empty = 0,

	.busy = requests_part_busy,
	.save = requests_part_save,
	.failed = server_tool_move_failed,

	.restore = requests_part_restore,
	.moved = server_tool_moved,
};
#endif

void
requests_register(void)
{
#ifdef HAVE_SERVER_UPGRADE
	handover_part_register(&requests_part);
#endif
	client_caller_register(server_tool_caller_pane);
	connection_handle(CONNECTION_LANGUAGE_REQUEST,
	    CONNECTION_LANGUAGE_REQUEST, server_tool_dispatch);
	event_listen(EVENT_NOTIFICATION, server_tool_notify, NULL);
	event_listen(EVENT_PANE_GONE, server_tool_pane_closed, NULL);
	event_listen(EVENT_TAB_CLOSED, server_tool_window_closed, NULL);
	event_listen(EVENT_CHANNEL_SIGNALLED, server_tool_channel_signalled,
	    NULL);
	event_listen(EVENT_ERROR_LOGGED, server_tool_error_logged, NULL);
	event_listen(EVENT_ENVIRONMENT_CHANGED, server_tool_environment_changed,
	    NULL);
	environment_number_register(server_tool_environment_number);
	event_listen(EVENT_OPTION_CHANGED, server_tool_option_changed, NULL);
	event_listen(EVENT_CLIENT_LOST, server_tool_lost, NULL);
	event_listen(EVENT_QUEUE_PASS, server_tool_loop, NULL);
}
