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
 * Typed answers, records and queues as the pieces see them (answer.h,
 * format.h, command.h): the core's commands call answer_* where they print,
 * and each goes to the sink of the item's queue state, if a piece set one
 * (ORD-23, docs/split/interfaces.md 3.6).
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

#define CI(item) ((struct command_item *)(item))

/* The core's commands: each 1 (or done) only when a sink takes it. */
void
answer_not_found(struct cmdq_item *item)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink != NULL && sink->not_found != NULL)
		sink->not_found(CI(item));
}

int
answer_new_pane(struct cmdq_item *item, struct window_pane *wp)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->new_pane == NULL)
		return (0);
	return (sink->new_pane(CI(item), wp->id));
}

/* The window new-window or break-pane made (or found). */
int
answer_new_window(struct cmdq_item *item, struct winlink *wl,
    struct window_pane *wp)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->new_tab == NULL)
		return (0);
	if (wp == NULL)
		wp = wl->window->active;
	return (sink->new_tab(CI(item), wl->window->id, wl->idx,
	    wp == NULL ? ORDOS_NONE : wp->id));
}

/* The session new-session made, or found with -A. */
int
answer_new_session(struct cmdq_item *item, struct session *s)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);
	struct winlink			*wl = s->curw;
	u_int				 tab = ORDOS_NONE, pane = ORDOS_NONE;

	if (sink == NULL || sink->new_session == NULL)
		return (0);
	if (wl != NULL) {
		tab = wl->window->id;
		if (wl->window->active != NULL)
			pane = wl->window->active->id;
	}
	return (sink->new_session(CI(item), s->id, tab, pane));
}

int
answer_query(struct cmdq_item *item, struct format_tree *ft)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->query == NULL)
		return (0);
	return (sink->query(CI(item), (struct format_record *)ft));
}

void
answer_list(struct cmdq_item *item)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink != NULL && sink->list != NULL)
		sink->list(CI(item));
}

void
answer_add_record(struct cmdq_item *item, struct format_tree *ft)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink != NULL && sink->add_record != NULL)
		sink->add_record(CI(item), (struct format_record *)ft);
}

int
answer_options(struct cmdq_item *item)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->options == NULL)
		return (0);
	return (sink->options(CI(item)));
}

/* One option of show-options: a number or flag option as such, else text. */
int
answer_add_option(struct cmdq_item *item, struct options_entry *o,
    const char *name, int idx, int parent)
{
	const struct answer_sink		*sink = cmdq_get_sink(item);
	const struct options_table_entry	*oe = options_table_entry(o);
	struct format_typed			 typed;

	if (sink == NULL || sink->add_option == NULL)
		return (0);
	memset(&typed, 0, sizeof typed);
	typed.set = 1;
	if (oe != NULL && oe->type == OPTIONS_TABLE_NUMBER &&
	    !options_is_array(o)) {
		typed.type = FORMAT_TYPED_NUMBER;
		typed.number = options_get_number(options_owner(o),
		    options_name(o));
	} else if (oe != NULL && oe->type == OPTIONS_TABLE_FLAG &&
	    !options_is_array(o)) {
		typed.type = FORMAT_TYPED_FLAG;
		typed.flag = (options_get_number(options_owner(o),
		    options_name(o)) != 0);
	} else {
		typed.type = FORMAT_TYPED_TEXT;
		typed.text = options_to_string(o, idx, 1);
	}
	return (sink->add_option(CI(item), name, &typed, parent));
}

int
answer_environment(struct cmdq_item *item)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->environment == NULL)
		return (0);
	return (sink->environment(CI(item)));
}

int
answer_add_variable(struct cmdq_item *item, struct environ_entry *envent)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->add_variable == NULL)
		return (0);
	return (sink->add_variable(CI(item), envent->name, envent->value,
	    !!(envent->flags & ENVIRON_HIDDEN)));
}

int
answer_captured(struct cmdq_item *item, const char *buf, size_t len)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink == NULL || sink->captured == NULL)
		return (0);
	return (sink->captured(CI(item), buf, len));
}

void
answer_popup_closed(struct cmdq_item *item, int status)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink != NULL && sink->popup_closed != NULL)
		sink->popup_closed(CI(item), status);
}

/* A Picker's rows for the picker program, or NULL if the item has none. */
struct evbuffer *
answer_picker_rows(struct cmdq_item *item)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);
	struct evbuffer			*evb;
	char				*rows;
	size_t				 size;

	if (sink == NULL || sink->picker_rows == NULL)
		return (NULL);
	if ((rows = sink->picker_rows(CI(item), &size)) == NULL)
		return (NULL);
	if ((evb = evbuffer_new()) == NULL)
		fatalx("out of memory");
	evbuffer_add(evb, rows, size);
	free(rows);
	return (evb);
}

void
answer_picked(struct cmdq_item *item, int status, struct evbuffer *out)
{
	const struct answer_sink	*sink = cmdq_get_sink(item);

	if (sink != NULL && sink->picked != NULL) {
		sink->picked(CI(item), status, (const char *)EVBUFFER_DATA(out),
		    EVBUFFER_LENGTH(out));
	}
}

/* Records (format.h). */
struct format_record *
format_record_new(struct command_item *item)
{
	return ((struct format_record *)format_create(NULL,
	    (struct cmdq_item *)item, FORMAT_NONE, 0));
}

void
format_record_free(struct format_record *fr)
{
	format_free((struct format_tree *)fr);
}

char *
format_record_lookup(struct format_record *fr, const char *key)
{
	return (format_lookup((struct format_tree *)fr, key));
}

/* A typed value as the pieces read it, from the core's. Takes the text. */
void
format_typed_from_value(struct format_typed *ft, struct format_value *fv)
{
	memset(ft, 0, sizeof *ft);
	switch (fv->type) {
	case FORMAT_VALUE_TEXT:
		ft->type = FORMAT_TYPED_TEXT;
		ft->set = (fv->u.text.s != NULL);
		ft->text = fv->u.text.s;
		break;
	case FORMAT_VALUE_NUMBER:
		ft->type = FORMAT_TYPED_NUMBER;
		ft->set = fv->u.number.set;
		ft->number = fv->u.number.n;
		break;
	case FORMAT_VALUE_FLAG:
		ft->type = FORMAT_TYPED_FLAG;
		ft->set = fv->u.flag.set;
		ft->flag = fv->u.flag.on;
		break;
	case FORMAT_VALUE_TIME:
		ft->type = FORMAT_TYPED_TIME;
		/* A time tmux never set (zero) is no moment, as #{} shows it. */
		ft->set = fv->u.time.set && timerisset(&fv->u.time.tv);
		ft->time = (long long)fv->u.time.tv.tv_sec * 1000 +
		    fv->u.time.tv.tv_usec / 1000;
		break;
	case FORMAT_VALUE_PANE:
		ft->type = FORMAT_TYPED_PANE;
		ft->set = fv->u.pane.set;
		ft->id = fv->u.pane.id;
		break;
	case FORMAT_VALUE_TAB:
		ft->type = FORMAT_TYPED_TAB;
		ft->set = fv->u.tab.set;
		ft->id = fv->u.tab.id;
		break;
	case FORMAT_VALUE_SESSION:
		ft->type = FORMAT_TYPED_SESSION;
		ft->set = fv->u.session.set;
		ft->id = fv->u.session.id;
		break;
	}
}

int
format_record_field(struct format_record *fr, const char *key,
    struct format_typed *typed)
{
	struct format_value	fv;

	if (!format_field((struct format_tree *)fr, key, &fv))
		return (0);
	format_typed_from_value(typed, &fv);
	return (1);
}

/* Queues (command.h). */
struct command_state *
command_state_new(void)
{
	return ((struct command_state *)cmdq_new_state(NULL, NULL, 0));
}

void
command_state_free(struct command_state *state)
{
	cmdq_free_state((struct cmdq_state *)state);
}

void
command_queue_list(u_int client, struct command_list *list,
    struct command_state *state)
{
	struct client	*c = client_by_id(client);

	cmdq_append(c, cmdq_get_command((struct cmd_list *)list,
	    (struct cmdq_state *)state));
}

void
command_list_free(struct command_list *list)
{
	cmd_list_free((struct cmd_list *)list);
}

void
command_queue_callback(u_int client, const char *name, command_callback cb,
    void *data)
{
	struct client	*c = client_by_id(client);

	cmdq_append(c, cmdq_get_callback1(name, (cmdq_cb)cb, data));
}

int
command_queue_drop(u_int client)
{
	return (cmdq_drop_commands(client_by_id(client)));
}

int
command_queue_empty(u_int client)
{
	return (cmdq_empty(client_by_id(client)));
}

u_int
command_queue_next(u_int client)
{
	return (cmdq_next(client_by_id(client)));
}

int
channel_wait(const char *channel, int lock, void (*cb)(void *, int),
    void *data)
{
	return (cmd_wait_for_tool(channel, lock, cb, data));
}

void
channel_wait_cancel(void *data)
{
	cmd_wait_for_cancel(data);
}

/* Waits on a move (handover.h), answered by the piece that conducts it. */
static const struct move_waits	*answer_move_waits;

void
move_waits_register(const struct move_waits *mw)
{
	answer_move_waits = mw;
}

int
move_wait(uint64_t move, move_wait_cb cb, void *data, void **answer,
    char **cause)
{
	if (answer_move_waits == NULL || answer_move_waits->wait == NULL) {
		*cause = xstrdup("no move is known");
		return (-1);
	}
	return (answer_move_waits->wait(move, cb, data, answer, cause));
}

void
move_wait_cancel(void *data)
{
	if (answer_move_waits != NULL && answer_move_waits->cancel != NULL)
		answer_move_waits->cancel(data);
}

void
move_wait_carried(uint64_t move, move_wait_cb cb, void *data)
{
	if (answer_move_waits != NULL && answer_move_waits->carried != NULL)
		answer_move_waits->carried(move, cb, data);
}

/* Waits on a role instance (handover.h), answered by the roles piece. */
static const struct role_waits	*answer_role_waits;

void
role_waits_register(const struct role_waits *rw)
{
	answer_role_waits = rw;
}

int
role_wait(uint64_t instance, int whole, role_wait_cb cb, void *data,
    void **answer, char **cause)
{
	if (answer_role_waits == NULL || answer_role_waits->wait == NULL) {
		*cause = xstrdup("no role is known");
		return (-1);
	}
	return (answer_role_waits->wait(instance, whole, cb, data, answer,
	    cause));
}

void
role_wait_cancel(void *data)
{
	if (answer_role_waits != NULL && answer_role_waits->cancel != NULL)
		answer_role_waits->cancel(data);
}

void
role_wait_carried(uint64_t instance, int whole, role_wait_cb cb, void *data)
{
	if (answer_role_waits != NULL && answer_role_waits->carried != NULL)
		answer_role_waits->carried(instance, whole, cb, data);
}

/* Held waits on what a window shows (answer.h), answered by the window piece. */
static const struct shown_waits	*answer_shown_waits;

void
shown_waits_register(const struct shown_waits *sw)
{
	answer_shown_waits = sw;
}

void
shown_wait_carried(unsigned int window, int shown, held_answer_cb cb,
    void *data)
{
	if (answer_shown_waits != NULL && answer_shown_waits->carried != NULL)
		answer_shown_waits->carried(window, shown, cb, data);
	else
		cb(data, 0, NULL, "no window is known");
}

void
shown_wait_cancel(void *data)
{
	if (answer_shown_waits != NULL && answer_shown_waits->cancel != NULL)
		answer_shown_waits->cancel(data);
}

/* Server options by name (options.h). */
const char *
option_server_get(const char *name)
{
	if (global_options == NULL ||
	    options_get_only(global_options, name) == NULL)
		return (NULL);
	return (options_get_string(global_options, name));
}

void
option_server_set(const char *name, const char *value)
{
	options_set_string(global_options, name, 0, "%s", value);
}

void
option_server_remove(const char *name)
{
	struct options_entry	*o;

	if (global_options == NULL)
		return;
	if ((o = options_get_only(global_options, name)) != NULL)
		options_remove_or_default(o, -1, NULL);
}

/* ---------------------------------------- a command's arguments and queue */

void
command_error(struct command_item *item, const char *fmt, ...)
{
	va_list	 ap;
	char	*s;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);
	cmdq_error((struct cmdq_item *)item, "%s", s);
	free(s);
}

const char *
command_args_get(struct command *cmd, u_char flag)
{
	return (args_get(cmd_get_args((struct cmd *)cmd), flag));
}

int
command_args_has(struct command *cmd, u_char flag)
{
	return (args_has(cmd_get_args((struct cmd *)cmd), flag));
}

const char *
command_args_string(struct command *cmd, u_int idx)
{
	return (args_string(cmd_get_args((struct cmd *)cmd), idx));
}

u_int
command_args_count(struct command *cmd)
{
	return (args_count(cmd_get_args((struct cmd *)cmd)));
}

long long
command_args_strtonum(struct command *cmd, u_char flag, long long minval,
    long long maxval, char **cause)
{
	return (args_strtonum(cmd_get_args((struct cmd *)cmd), flag, minval,
	    maxval, cause));
}

void
command_args_vector(struct command *cmd, int *argc, char ***argv)
{
	args_to_vector(cmd_get_args((struct cmd *)cmd), argc, argv);
}

struct command_value *
command_args_first_value(struct command *cmd, u_char flag)
{
	return ((struct command_value *)args_first_value(
	    cmd_get_args((struct cmd *)cmd), flag));
}

struct command_value *
command_args_next_value(struct command_value *value)
{
	return ((struct command_value *)args_next_value(
	    (struct args_value *)value));
}

const char *
command_value_string(struct command_value *value)
{
	struct args_value	*av = (struct args_value *)value;

	if (av->type != ARGS_STRING)
		return (NULL);
	return (av->string);
}

/* A command's words as they are built (the language's glue). */
struct command_values {
	struct args_value	*values;
	u_int			 count;
};

struct command_values *
command_values_new(void)
{
	return (xcalloc(1, sizeof (struct command_values)));
}

static struct args_value *
command_values_next(struct command_values *cv)
{
	struct args_value	*av;

	cv->values = xreallocarray(cv->values, cv->count + 1,
	    sizeof *cv->values);
	av = &cv->values[cv->count++];
	memset(av, 0, sizeof *av);
	return (av);
}

void
command_values_add(struct command_values *cv, const char *s)
{
	struct args_value	*av = command_values_next(cv);

	av->type = ARGS_STRING;
	av->string = xstrdup(s);
}

void
command_values_add_commands(struct command_values *cv,
    struct command_list *list)
{
	struct args_value	*av = command_values_next(cv);

	av->type = ARGS_COMMANDS;
	av->cmdlist = (struct cmd_list *)list;
}

void
command_values_free(struct command_values *cv)
{
	if (cv == NULL)
		return;
	args_free_values(cv->values, cv->count);
	free(cv->values);
	free(cv);
}

struct command *
command_parse_values(struct command_values *cv, char **cause)
{
	return ((struct command *)cmd_parse(cv->values, cv->count, NULL, 0, 0,
	    cause));
}

void
command_add_event_arg(struct command *cmd, u_int position, const char *field)
{
	cmd_add_event_arg((struct cmd *)cmd, position, field);
}

const char *
command_spoken(struct command *cmd)
{
	return (cmd_entry_spoken(cmd_get_entry((struct cmd *)cmd)));
}

struct command_list *
command_list_new(void)
{
	return ((struct command_list *)cmd_list_new());
}

void
command_list_append(struct command_list *list, struct command *cmd)
{
	cmd_list_append((struct cmd_list *)list, (struct cmd *)cmd);
}

u_int
command_item_client(struct command_item *item)
{
	struct client	*c = cmdq_get_client((struct cmdq_item *)item);

	return (c == NULL ? ORDOS_NONE : c->id);
}

unsigned int
command_target_session(struct command_item *item)
{
	struct cmd_find_state	*target = cmdq_get_target((struct cmdq_item *)item);

	return (target->s == NULL ? ORDOS_NONE : target->s->id);
}

void
command_continue(struct command_item *item)
{
	cmdq_continue((struct cmdq_item *)item);
}

struct command_list *
command_parse(const char *line, char **cause)
{
	struct cmd_parse_result	*pr;

	pr = cmd_parse_from_string(line, NULL);
	if (pr->status != CMD_PARSE_SUCCESS) {
		*cause = pr->error;
		return (NULL);
	}
	return ((struct command_list *)pr->cmdlist);
}

struct command_list *
command_parse_words(int argc, char **argv, char **cause)
{
	struct cmd_parse_result	*pr;
	struct args_value	*values;

	values = args_from_vector(argc, argv);
	pr = cmd_parse_from_arguments(values, argc, NULL);
	args_free_values(values, argc);
	free(values);
	if (pr->status == CMD_PARSE_ERROR) {
		*cause = pr->error;
		return (NULL);
	}
	return ((struct command_list *)pr->cmdlist);
}

void
command_queue_error(u_int client, const char *error)
{
	cmdq_append(client_by_id(client), cmdq_get_error(error));
}

struct command_state *
command_state_new_low_trust(void)
{
	return ((struct command_state *)cmdq_new_state(NULL, NULL,
	    CMDQ_STATE_LOWTRUST));
}

void
command_insert_after(struct command_item *after, struct command_list *list)
{
	struct cmdq_item	*item = (struct cmdq_item *)after;
	struct cmdq_state	*state;

	state = cmdq_new_state(cmdq_get_current(item), NULL, 0);
	cmdq_insert_after(item, cmdq_get_command((struct cmd_list *)list,
	    state));
	cmdq_free_state(state);
}

char *
command_alias(const char *name)
{
	return (cmd_get_alias(name));
}

/* ---------------------------------------- options and the environment */

const char *
option_server_array_get(const char *name, u_int idx)
{
	struct options_entry	*o;
	union options_value	*ov;

	if ((o = options_get_only(global_options, name)) == NULL ||
	    (ov = options_array_get(o, idx)) == NULL)
		return (NULL);
	return (ov->string);
}

int
option_server_array_set(const char *name, u_int idx, const char *value,
    char **cause)
{
	struct options_entry	*o;

	if ((o = options_get(global_options, name)) == NULL)
		return (1);
	return (options_array_set(o, idx, value, 0, cause) != 0 ? -1 : 0);
}

const char *
option_session_get(const char *name)
{
	if (global_s_options == NULL ||
	    options_get_only(global_s_options, name) == NULL)
		return (NULL);
	return (options_get_string(global_s_options, name));
}

void
option_session_set(const char *name, const char *value)
{
	options_set_string(global_s_options, name, 0, "%s", value);
}

void
option_session_remove(const char *name)
{
	struct options_entry	*o;

	if (global_s_options == NULL)
		return;
	if ((o = options_get_only(global_s_options, name)) != NULL)
		options_remove_or_default(o, -1, NULL);
}

const char *
option_entry_name(const void *o)
{
	return (options_name((struct options_entry *)o));
}

int
option_entry_set(const void *ov, const char *value, char **cause)
{
	struct options_entry	*o = (struct options_entry *)ov;

	return (options_from_string(options_owner(o), options_table_entry(o),
	    options_name(o), value, 0, cause) != 0 ? -1 : 0);
}

int
option_entry_array_set(const void *ov, u_int idx, const char *value,
    char **cause)
{
	struct options_entry	*o = (struct options_entry *)ov;

	return (options_array_set(o, idx, value, 0, cause) != 0 ? -1 : 0);
}

struct environment *
environment_for_session(u_int id)
{
	struct session	*s = NULL;

	if (id != ORDOS_NONE)
		s = session_find_by_id(id);
	return ((struct environment *)environ_for_session(s, 0));
}

void
environment_put(struct environment *env, const char *var)
{
	environ_put((struct environ *)env, var, 0);
}

void
environment_set(struct environment *env, const char *name, const char *value)
{
	environ_set((struct environ *)env, name, 0, "%s", value);
}

void
environment_push(struct environment *env)
{
	environ_push((struct environ *)env);
}

void
environment_free(struct environment *env)
{
	environ_free((struct environ *)env);
}

char *
environment_block(struct environment *env)
{
#ifdef _WIN32
	return (environ_to_win32_block((struct environ *)env));
#else
	(void)env;
	return (NULL);
#endif
}
