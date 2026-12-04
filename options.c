/* $OpenBSD$ */

/*
 * Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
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

#include <ctype.h>
#ifndef _WIN32
#include <fnmatch.h>
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Option handling; each option has a name, type and value and is stored in
 * a red-black tree.
 */

/*
 * Changes made while a set is open (set-option) are reported to tools once,
 * when it closes, with the value they end with; others as they happen.
 */
struct options_change {
	struct options			*oo;
	char				*name;
	TAILQ_ENTRY(options_change)	 entry;
};
static TAILQ_HEAD(, options_change) options_changes =
    TAILQ_HEAD_INITIALIZER(options_changes);
static u_int	options_changing;

/*
 * Where options are (options.h): their scope and, unless global, their owner.
 * 0, or -1 if they are no session's, tab's or pane's.
 */
int
option_where(const void *options, int *scope, u_int *session, u_int *tab,
    u_int *pane)
{
	const struct options	*oo = options;
	struct session		*s;
	struct window		*w;
	struct window_pane	*wp;

	*session = *tab = *pane = ORDOS_NONE;
	if (oo == global_options) {
		*scope = OPTION_SERVER;
		return (0);
	}
	if (oo == global_s_options) {
		*scope = OPTION_SESSION;
		return (0);
	}
	if (oo == global_w_options) {
		*scope = OPTION_TAB;
		return (0);
	}
	RB_FOREACH(s, sessions, &sessions) {
		if (s->options == oo) {
			*scope = OPTION_SESSION;
			*session = s->id;
			return (0);
		}
	}
	RB_FOREACH(w, windows, &windows) {
		if (w->options == oo) {
			*scope = OPTION_TAB;
			*tab = w->id;
			return (0);
		}
		TAILQ_FOREACH(wp, &w->panes, entry) {
			if (wp->options == oo) {
				*scope = OPTION_PANE;
				*pane = wp->id;
				return (0);
			}
		}
	}
	return (-1);
}

/*
 * An option's value in these options, typed as the options table says: 1, or
 * 0 when it has none of its own.
 */
int
option_typed(const void *options, const char *name, struct format_typed *typed)
{
	struct options				*oo = (struct options *)options;
	const struct options_table_entry	*oe;
	struct options_entry			*o;

	memset(typed, 0, sizeof *typed);
	if ((o = options_get_only(oo, name)) == NULL)
		return (0);
	oe = options_table_entry(o);
	typed->set = 1;
	if (oe != NULL && oe->type == OPTIONS_TABLE_NUMBER) {
		typed->type = FORMAT_TYPED_NUMBER;
		typed->number = options_get_number(oo, name);
	} else if (oe != NULL && oe->type == OPTIONS_TABLE_FLAG) {
		typed->type = FORMAT_TYPED_FLAG;
		typed->flag = options_get_number(oo, name) != 0;
	} else {
		typed->type = FORMAT_TYPED_TEXT;
		typed->text = options_to_string(o, -1, 0);
	}
	return (1);
}

/*
 * Tell the pieces an option is set or unset, whatever set it: set-option, a
 * command such as rename-window or toggle-status-bars, the sessions role
 * itself. The options it is in go as the event's data, which a listener asks
 * about only if it wants to.
 */
static void
options_tell_changed(struct options *oo, const char *name)
{
	struct event_facts	ef;

	event_facts_init(&ef, EVENT_OPTION_CHANGED);
	ef.name = name;
	ef.data = oo;
	event_raise(&ef);
}

static void
options_changed(struct options *oo, const char *name)
{
	struct options_change	*oc;

	if (options_changing == 0) {
		options_tell_changed(oo, name);
		return;
	}
	TAILQ_FOREACH(oc, &options_changes, entry) {
		if (oc->oo == oo && strcmp(oc->name, name) == 0)
			return;
	}
	oc = xcalloc(1, sizeof *oc);
	oc->oo = oo;
	oc->name = xstrdup(name);
	TAILQ_INSERT_TAIL(&options_changes, oc, entry);
}

/* Open a set: its changes are reported when the last one open closes. */
void
options_change_begin(void)
{
	options_changing++;
}

void
options_change_end(void)
{
	struct options_change	*oc;

	if (options_changing == 0 || --options_changing != 0)
		return;
	while ((oc = TAILQ_FIRST(&options_changes)) != NULL) {
		TAILQ_REMOVE(&options_changes, oc, entry);
		options_tell_changed(oc->oo, oc->name);
		free(oc->name);
		free(oc);
	}
}

struct options_array_item {
	u_int				 index;
	union options_value		 value;
	RB_ENTRY(options_array_item)	 entry;
};
static int
options_array_cmp(struct options_array_item *a1, struct options_array_item *a2)
{
	if (a1->index < a2->index)
		return (-1);
	if (a1->index > a2->index)
		return (1);
	return (0);
}
RB_GENERATE_STATIC(options_array, options_array_item, entry, options_array_cmp);

struct options_entry {
	struct options				*owner;

	const char				*name;
	const struct options_table_entry	*tableentry;
	union options_value			 value;

	int					 cached;
	struct style				 style;

	RB_ENTRY(options_entry)			 entry;
};

struct options {
	RB_HEAD(options_tree, options_entry)	 tree;
	struct options				*parent;
};

static struct options_entry	*options_add(struct options *, const char *);
static void			 options_remove(struct options_entry *);

#define OPTIONS_IS_STRING(o)						\
	((o)->tableentry == NULL ||					\
	    (o)->tableentry->type == OPTIONS_TABLE_STRING)
#define OPTIONS_IS_NUMBER(o) \
	((o)->tableentry != NULL &&					\
	    ((o)->tableentry->type == OPTIONS_TABLE_NUMBER ||		\
	    (o)->tableentry->type == OPTIONS_TABLE_KEY ||		\
	    (o)->tableentry->type == OPTIONS_TABLE_COLOUR ||		\
	    (o)->tableentry->type == OPTIONS_TABLE_FLAG ||		\
	    (o)->tableentry->type == OPTIONS_TABLE_CHOICE))
#define OPTIONS_IS_COMMAND(o) \
	((o)->tableentry != NULL &&					\
	    (o)->tableentry->type == OPTIONS_TABLE_COMMAND)

#define OPTIONS_IS_ARRAY(o)						\
	((o)->tableentry != NULL &&					\
	    ((o)->tableentry->flags & OPTIONS_TABLE_IS_ARRAY))

static int	options_cmp(struct options_entry *, struct options_entry *);
RB_GENERATE_STATIC(options_tree, options_entry, entry, options_cmp);

static int
options_cmp(struct options_entry *lhs, struct options_entry *rhs)
{
	return (strcmp(lhs->name, rhs->name));
}

static const char *
options_map_name(const char *name)
{
	const struct options_name_map	*map;

	for (map = options_other_names; map->from != NULL; map++) {
		if (strcmp(map->from, name) == 0)
			return (map->to);
	}
	return (name);
}

/* An older build's option name (the upgrade stream): today's, or name. */
static const char *
options_map_old_name(const char *name)
{
	const struct options_name_map	*map;

	for (map = options_old_names; map->from != NULL; map++) {
		if (strcmp(map->from, name) == 0)
			return (map->to);
	}
	return (options_map_name(name));
}

static const struct options_table_entry *
options_parent_table_entry(struct options *oo, const char *s)
{
	struct options_entry	*o;

	if (oo->parent == NULL)
		fatalx("no parent options for %s", s);
	o = options_get(oo->parent, s);
	if (o == NULL)
		fatalx("%s not in parent options", s);
	return (o->tableentry);
}

static void
options_value_free(struct options_entry *o, union options_value *ov)
{
	if (OPTIONS_IS_STRING(o))
		free(ov->string);
	if (OPTIONS_IS_COMMAND(o) && ov->cmdlist != NULL)
		cmd_list_free(ov->cmdlist);
}

static char *
options_value_to_string(struct options_entry *o, union options_value *ov,
    int numeric)
{
	char	*s;

	if (OPTIONS_IS_COMMAND(o))
		return (cmd_list_print(ov->cmdlist, 0));
	if (OPTIONS_IS_NUMBER(o)) {
		switch (o->tableentry->type) {
		case OPTIONS_TABLE_NUMBER:
			xasprintf(&s, "%lld", ov->number);
			break;
		case OPTIONS_TABLE_KEY:
			s = xstrdup(key_string_lookup_key(ov->number, 0));
			break;
		case OPTIONS_TABLE_COLOUR:
			s = xstrdup(colour_tostring(ov->number));
			break;
		case OPTIONS_TABLE_FLAG:
			if (numeric)
				xasprintf(&s, "%lld", ov->number);
			else
				s = xstrdup(ov->number ? "on" : "off");
			break;
		case OPTIONS_TABLE_CHOICE:
			s = xstrdup(o->tableentry->choices[ov->number]);
			break;
		default:
			fatalx("not a number option type");
		}
		return (s);
	}
	if (OPTIONS_IS_STRING(o))
		return (xstrdup(ov->string));
	return (xstrdup(""));
}

struct options *
options_create(struct options *parent)
{
	struct options	*oo;

	oo = xcalloc(1, sizeof *oo);
	RB_INIT(&oo->tree);
	oo->parent = parent;
	return (oo);
}

void
options_free(struct options *oo)
{
	struct options_entry	*o, *tmp;

	RB_FOREACH_SAFE(o, options_tree, &oo->tree, tmp)
		options_remove(o);
	free(oo);
}

struct options *
options_get_parent(struct options *oo)
{
	return (oo->parent);
}

void
options_set_parent(struct options *oo, struct options *parent)
{
	oo->parent = parent;
}

struct options_entry *
options_first(struct options *oo)
{
	return (RB_MIN(options_tree, &oo->tree));
}

struct options_entry *
options_next(struct options_entry *o)
{
	return (RB_NEXT(options_tree, &oo->tree, o));
}

struct options_entry *
options_get_only(struct options *oo, const char *name)
{
	struct options_entry	o = { .name = name }, *found;

	found = RB_FIND(options_tree, &oo->tree, &o);
	if (found == NULL) {
		o.name = options_map_name(name);
		return (RB_FIND(options_tree, &oo->tree, &o));
	}
	return (found);
}

struct options_entry *
options_get(struct options *oo, const char *name)
{
	struct options_entry	*o;

	o = options_get_only(oo, name);
	while (o == NULL) {
		oo = oo->parent;
		if (oo == NULL)
			break;
		o = options_get_only(oo, name);
	}
	return (o);
}

struct options_entry *
options_empty(struct options *oo, const struct options_table_entry *oe)
{
	struct options_entry	*o;

	o = options_add(oo, oe->name);
	o->tableentry = oe;

	if (oe->flags & OPTIONS_TABLE_IS_ARRAY)
		RB_INIT(&o->value.array);

	return (o);
}

struct options_entry *
options_default(struct options *oo, const struct options_table_entry *oe)
{
	struct event_facts	 ef;
	struct options_entry	*o;
	union options_value	*ov;
	u_int			 i;
	struct cmd_parse_result	*pr;

	o = options_empty(oo, oe);
	ov = &o->value;

	if (oe->flags & OPTIONS_TABLE_IS_ARRAY) {
		if (oe->default_arr == NULL)
			options_array_assign(o, oe->default_str, NULL);
		else {
			for (i = 0; oe->default_arr[i] != NULL; i++)
				options_array_set(o, i, oe->default_arr[i], 0,
				    NULL);
		}
		goto out;
	}

	switch (oe->type) {
	case OPTIONS_TABLE_STRING:
		ov->string = xstrdup(oe->default_str);
		break;
	case OPTIONS_TABLE_COMMAND:
		pr = cmd_parse_from_string(oe->default_str, NULL);
		switch (pr->status) {
		case CMD_PARSE_ERROR:
			free(pr->error);
			break;
		case CMD_PARSE_SUCCESS:
			ov->cmdlist = pr->cmdlist;
			break;
		}
		break;
	default:
		ov->number = oe->default_num;
		break;
	}
out:
	event_facts_init(&ef, EVENT_OPTION_DEFAULT);
	ef.name = options_name(o);
	ef.data = o;
	event_raise(&ef);
	return (o);
}

char *
options_default_to_string(const struct options_table_entry *oe)
{
	char	*s;

	switch (oe->type) {
	case OPTIONS_TABLE_STRING:
	case OPTIONS_TABLE_COMMAND:
		s = xstrdup(oe->default_str);
		break;
	case OPTIONS_TABLE_NUMBER:
		xasprintf(&s, "%lld", oe->default_num);
		break;
	case OPTIONS_TABLE_KEY:
		s = xstrdup(key_string_lookup_key(oe->default_num, 0));
		break;
	case OPTIONS_TABLE_COLOUR:
		s = xstrdup(colour_tostring(oe->default_num));
		break;
	case OPTIONS_TABLE_FLAG:
		s = xstrdup(oe->default_num ? "on" : "off");
		break;
	case OPTIONS_TABLE_CHOICE:
		s = xstrdup(oe->choices[oe->default_num]);
		break;
	default:
		fatalx("unknown option type");
	}
	return (s);
}

static struct options_entry *
options_add(struct options *oo, const char *name)
{
	struct options_entry	*o;

	o = options_get_only(oo, name);
	if (o != NULL)
		options_remove(o);

	o = xcalloc(1, sizeof *o);
	o->owner = oo;
	o->name = xstrdup(name);

	RB_INSERT(options_tree, &oo->tree, o);
	return (o);
}

static void
options_remove(struct options_entry *o)
{
	struct options	*oo = o->owner;

	if (OPTIONS_IS_ARRAY(o))
		options_array_clear(o);
	else
		options_value_free(o, &o->value);
	RB_REMOVE(options_tree, &oo->tree, o);
	free((void *)o->name);
	free(o);
}

const char *
options_name(struct options_entry *o)
{
	return (o->name);
}

struct options *
options_owner(struct options_entry *o)
{
	return (o->owner);
}

const struct options_table_entry *
options_table_entry(struct options_entry *o)
{
	return (o->tableentry);
}

static struct options_array_item *
options_array_item(struct options_entry *o, u_int idx)
{
	struct options_array_item	a;

	a.index = idx;
	return (RB_FIND(options_array, &o->value.array, &a));
}

static struct options_array_item *
options_array_new(struct options_entry *o, u_int idx)
{
	struct options_array_item	*a;

	a = xcalloc(1, sizeof *a);
	a->index = idx;
	RB_INSERT(options_array, &o->value.array, a);
	return (a);
}

static void
options_array_free(struct options_entry *o, struct options_array_item *a)
{
	options_value_free(o, &a->value);
	RB_REMOVE(options_array, &o->value.array, a);
	free(a);
}

void
options_array_clear(struct options_entry *o)
{
	struct options_array_item	*a, *a1;

	if (!OPTIONS_IS_ARRAY(o))
		return;

	RB_FOREACH_SAFE(a, options_array, &o->value.array, a1)
		options_array_free(o, a);
	options_changed(o->owner, o->name);
}

union options_value *
options_array_get(struct options_entry *o, u_int idx)
{
	struct options_array_item	*a;

	if (!OPTIONS_IS_ARRAY(o))
		return (NULL);
	a = options_array_item(o, idx);
	if (a == NULL)
		return (NULL);
	return (&a->value);
}

int
options_array_set(struct options_entry *o, u_int idx, const char *value,
    int append, char **cause)
{
	struct options_array_item	*a;
	char				*new;
	struct cmd_parse_result		*pr;
	long long		 	 number;

	if (!OPTIONS_IS_ARRAY(o)) {
		if (cause != NULL)
			*cause = xstrdup("not an array");
		return (-1);
	}

	if (value == NULL) {
		a = options_array_item(o, idx);
		if (a != NULL)
			options_array_free(o, a);
		options_changed(o->owner, o->name);
		return (0);
	}

	if (OPTIONS_IS_COMMAND(o)) {
		pr = cmd_parse_from_string(value, NULL);
		switch (pr->status) {
		case CMD_PARSE_ERROR:
			if (cause != NULL)
				*cause = pr->error;
			else
				free(pr->error);
			return (-1);
		case CMD_PARSE_SUCCESS:
			break;
		}

		a = options_array_item(o, idx);
		if (a == NULL)
			a = options_array_new(o, idx);
		else
			options_value_free(o, &a->value);
		a->value.cmdlist = pr->cmdlist;
		options_changed(o->owner, o->name);
		return (0);
	}

	if (OPTIONS_IS_STRING(o)) {
		a = options_array_item(o, idx);
		if (a != NULL && append)
			xasprintf(&new, "%s%s", a->value.string, value);
		else
			new = xstrdup(value);
		if (a == NULL)
			a = options_array_new(o, idx);
		else
			options_value_free(o, &a->value);
		a->value.string = new;
		options_changed(o->owner, o->name);
		return (0);
	}

	if (o->tableentry->type == OPTIONS_TABLE_COLOUR) {
		if ((number = colour_fromstring(value)) == -1) {
			xasprintf(cause, "bad colour: %s", value);
			return (-1);
		}
		a = options_array_item(o, idx);
		if (a == NULL)
			a = options_array_new(o, idx);
		else
			options_value_free(o, &a->value);
		a->value.number = number;
		options_changed(o->owner, o->name);
		return (0);
	}

	if (cause != NULL)
		*cause = xstrdup("wrong array type");
	return (-1);
}

/*
 * Set a command array's item to a command list as it is (a hook's typed
 * actions), at an index or, with -1, at the first free one.
 */
int
options_array_add_commands(struct options_entry *o, int idx,
    struct cmd_list *cmdlist, char **cause)
{
	struct options_array_item	*a;
	u_int				 i;

	if (!OPTIONS_IS_ARRAY(o) || !OPTIONS_IS_COMMAND(o)) {
		*cause = xstrdup("not a list of commands");
		return (-1);
	}
	if (idx >= 0)
		i = idx;
	else {
		for (i = 0; i < UINT_MAX; i++) {
			if (options_array_item(o, i) == NULL)
				break;
		}
	}
	a = options_array_item(o, i);
	if (a == NULL)
		a = options_array_new(o, i);
	else
		options_value_free(o, &a->value);
	a->value.cmdlist = cmdlist;
	cmdlist->references++;
	options_changed(o->owner, o->name);
	return (0);
}

int
options_array_assign(struct options_entry *o, const char *s, char **cause)
{
	const char	*separator;
	char		*copy, *next, *string;
	u_int		 i;

	separator = o->tableentry->separator;
	if (separator == NULL)
		separator = " ,";
	if (*separator == '\0') {
		if (*s == '\0')
			return (0);
		for (i = 0; i < UINT_MAX; i++) {
			if (options_array_item(o, i) == NULL)
				break;
		}
		return (options_array_set(o, i, s, 0, cause));
	}

	if (*s == '\0')
		return (0);
	copy = string = xstrdup(s);
	while ((next = strsep(&string, separator)) != NULL) {
		if (*next == '\0')
			continue;
		for (i = 0; i < UINT_MAX; i++) {
			if (options_array_item(o, i) == NULL)
				break;
		}
		if (i == UINT_MAX)
			break;
		if (options_array_set(o, i, next, 0, cause) != 0) {
			free(copy);
			return (-1);
		}
	}
	free(copy);
	return (0);
}

struct options_array_item *
options_array_first(struct options_entry *o)
{
	if (!OPTIONS_IS_ARRAY(o))
		return (NULL);
	return (RB_MIN(options_array, &o->value.array));
}

struct options_array_item *
options_array_next(struct options_array_item *a)
{
	return (RB_NEXT(options_array, &o->value.array, a));
}

u_int
options_array_item_index(struct options_array_item *a)
{
	return (a->index);
}

union options_value *
options_array_item_value(struct options_array_item *a)
{
	return (&a->value);
}

int
options_is_array(struct options_entry *o)
{
	return (OPTIONS_IS_ARRAY(o));
}

int
options_is_string(struct options_entry *o)
{
	return (OPTIONS_IS_STRING(o));
}

char *
options_to_string(struct options_entry *o, int idx, int numeric)
{
	struct options_array_item	*a;
	char				*result = NULL;
	char				*last = NULL;
	char				*next;

	if (OPTIONS_IS_ARRAY(o)) {
		if (idx == -1) {
			RB_FOREACH(a, options_array, &o->value.array) {
				next = options_value_to_string(o, &a->value,
				    numeric);
				if (last == NULL)
					result = next;
				else {
					xasprintf(&result, "%s %s", last, next);
					free(last);
					free(next);
				}
				last = result;
			}
			if (result == NULL)
				return (xstrdup(""));
			return (result);
		}
		a = options_array_item(o, idx);
		if (a == NULL)
			return (xstrdup(""));
		return (options_value_to_string(o, &a->value, numeric));
	}
	return (options_value_to_string(o, &o->value, numeric));
}

char *
options_parse(const char *name, int *idx)
{
	char	*copy, *cp, *end;

	if (*name == '\0')
		return (NULL);
	copy = xstrdup(name);
	if ((cp = strchr(copy, '[')) == NULL) {
		*idx = -1;
		return (copy);
	}
	end = strchr(cp + 1, ']');
	if (end == NULL || end[1] != '\0' || !isdigit((u_char)end[-1])) {
		free(copy);
		return (NULL);
	}
	if (sscanf(cp, "[%d]", idx) != 1 || *idx < 0) {
		free(copy);
		return (NULL);
	}
	*cp = '\0';
	return (copy);
}

struct options_entry *
options_parse_get(struct options *oo, const char *s, int *idx, int only)
{
	struct options_entry	*o;
	char			*name;

	name = options_parse(s, idx);
	if (name == NULL)
		return (NULL);
	if (only)
		o = options_get_only(oo, name);
	else
		o = options_get(oo, name);
	free(name);
	return (o);
}

char *
options_match(const char *s, int *idx, int *ambiguous)
{
	const struct options_table_entry	*oe, *found;
	char					*parsed;
	const char				*name;
	size_t					 namelen;

	parsed = options_parse(s, idx);
	if (parsed == NULL)
		return (NULL);
	if (*parsed == '@') {
		*ambiguous = 0;
		return (parsed);
	}

	name = options_map_name(parsed);
	namelen = strlen(name);

	found = NULL;
	for (oe = options_table; oe->name != NULL; oe++) {
		if (strcmp(oe->name, name) == 0) {
			found = oe;
			break;
		}
		if (strncmp(oe->name, name, namelen) == 0) {
			if (found != NULL) {
				*ambiguous = 1;
				free(parsed);
				return (NULL);
			}
			found = oe;
		}
	}
	free(parsed);
	if (found == NULL) {
		*ambiguous = 0;
		return (NULL);
	}
	return (xstrdup(found->name));
}

struct options_entry *
options_match_get(struct options *oo, const char *s, int *idx, int only,
    int *ambiguous)
{
	char			*name;
	struct options_entry	*o;

	name = options_match(s, idx, ambiguous);
	if (name == NULL)
		return (NULL);
	*ambiguous = 0;
	if (only)
		o = options_get_only(oo, name);
	else
		o = options_get(oo, name);
	free(name);
	return (o);
}

const char *
options_get_string(struct options *oo, const char *name)
{
	struct options_entry	*o;

	o = options_get(oo, name);
	if (o == NULL)
		fatalx("missing option %s", name);
	if (!OPTIONS_IS_STRING(o))
		fatalx("option %s is not a string", name);
	return (o->value.string);
}

long long
options_get_number(struct options *oo, const char *name)
{
	struct options_entry	*o;

	o = options_get(oo, name);
	if (o == NULL)
		fatalx("missing option %s", name);
	if (!OPTIONS_IS_NUMBER(o))
		fatalx("option %s is not a number", name);
	return (o->value.number);
}

struct cmd_list *
options_get_command(struct options *oo, const char *name)
{
	struct options_entry	*o;

	o = options_get(oo, name);
	if (o == NULL)
		fatalx("missing option %s", name);
	if (!OPTIONS_IS_COMMAND(o))
		fatalx("option %s is not a command", name);
	return (o->value.cmdlist);
}

struct options_entry *
options_set_string(struct options *oo, const char *name, int append,
    const char *fmt, ...)
{
	struct options_entry	*o;
	va_list			 ap;
	const char		*separator = "";
	char			*s, *value;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);

	o = options_get_only(oo, name);
	if (o != NULL && append && OPTIONS_IS_STRING(o)) {
		if (*name != '@') {
			separator = o->tableentry->separator;
			if (separator == NULL)
				separator = "";
		}
		xasprintf(&value, "%s%s%s", o->value.string, separator, s);
		free(s);
	} else
		value = s;
	if (o == NULL && *name == '@')
		o = options_add(oo, name);
	else if (o == NULL) {
		o = options_default(oo, options_parent_table_entry(oo, name));
		if (o == NULL)
			return (NULL);
	}

	if (!OPTIONS_IS_STRING(o))
		fatalx("option %s is not a string", name);
	free(o->value.string);
	o->value.string = value;
	o->cached = 0;
	options_changed(oo, name);
	return (o);
}

struct options_entry *
options_set_number(struct options *oo, const char *name, long long value)
{
	struct options_entry	*o;

	if (*name == '@')
		fatalx("user option %s must be a string", name);

	o = options_get_only(oo, name);
	if (o == NULL) {
		o = options_default(oo, options_parent_table_entry(oo, name));
		if (o == NULL)
			return (NULL);
	}

	if (!OPTIONS_IS_NUMBER(o))
		fatalx("option %s is not a number", name);
	o->value.number = value;
	options_changed(oo, name);
	return (o);
}

struct options_entry *
options_set_command(struct options *oo, const char *name,
    struct cmd_list *value)
{
	struct options_entry	*o;

	if (*name == '@')
		fatalx("user option %s must be a string", name);

	o = options_get_only(oo, name);
	if (o == NULL) {
		o = options_default(oo, options_parent_table_entry(oo, name));
		if (o == NULL)
			return (NULL);
	}

	if (!OPTIONS_IS_COMMAND(o))
		fatalx("option %s is not a command", name);
	if (o->value.cmdlist != NULL)
		cmd_list_free(o->value.cmdlist);
	o->value.cmdlist = value;
	options_changed(oo, name);
	return (o);
}

int
options_scope_from_name(struct args *args, int window,
    const char *name, struct cmd_find_state *fs, struct options **oo,
    char **cause)
{
	struct session				*s = fs->s;
	struct winlink				*wl = fs->wl;
	struct window_pane			*wp = fs->wp;
	const char				*target = args_get(args, 't');
	const struct options_table_entry	*oe;
	int					 scope = OPTIONS_TABLE_NONE;

	if (*name == '@')
		return (options_scope_from_flags(args, window, fs, oo, cause));

	for (oe = options_table; oe->name != NULL; oe++) {
		if (strcmp(oe->name, name) == 0)
			break;
	}
	if (oe->name == NULL) {
		xasprintf(cause, "unknown option: %s", name);
		return (OPTIONS_TABLE_NONE);
	}
	switch (oe->scope) {
	case OPTIONS_TABLE_SERVER:
		*oo = global_options;
		scope = OPTIONS_TABLE_SERVER;
		break;
	case OPTIONS_TABLE_SESSION:
		if (args_has(args, 'g')) {
			*oo = global_s_options;
			scope = OPTIONS_TABLE_SESSION;
		} else if (s == NULL && target != NULL)
			xasprintf(cause, "no such session: %s", target);
		else if (s == NULL)
			xasprintf(cause, "no current session");
		else {
			*oo = s->options;
			scope = OPTIONS_TABLE_SESSION;
		}
		break;
	case OPTIONS_TABLE_WINDOW|OPTIONS_TABLE_PANE:
		if (args_has(args, 'p')) {
			if (wp == NULL && target != NULL)
				xasprintf(cause, "no such pane: %s", target);
			else if (wp == NULL)
				xasprintf(cause, "no current pane");
			else {
				*oo = wp->options;
				scope = OPTIONS_TABLE_PANE;
			}
			break;
		}
		/* FALLTHROUGH */
	case OPTIONS_TABLE_WINDOW:
		if (args_has(args, 'g')) {
			*oo = global_w_options;
			scope = OPTIONS_TABLE_WINDOW;
		} else if (wl == NULL && target != NULL)
			xasprintf(cause, "no such window: %s", target);
		else if (wl == NULL)
			xasprintf(cause, "no current window");
		else {
			*oo = wl->window->options;
			scope = OPTIONS_TABLE_WINDOW;
		}
		break;
	}
	return (scope);
}

int
options_scope_from_flags(struct args *args, int window,
    struct cmd_find_state *fs, struct options **oo, char **cause)
{
	struct session		*s = fs->s;
	struct winlink		*wl = fs->wl;
	struct window_pane	*wp = fs->wp;
	const char		*target = args_get(args, 't');

	if (args_has(args, 's')) {
		*oo = global_options;
		return (OPTIONS_TABLE_SERVER);
	}

	if (args_has(args, 'p')) {
		if (wp == NULL) {
			if (target != NULL)
				xasprintf(cause, "no such pane: %s", target);
			else
				xasprintf(cause, "no current pane");
			return (OPTIONS_TABLE_NONE);
		}
		*oo = wp->options;
		return (OPTIONS_TABLE_PANE);
	} else if (window || args_has(args, 'w')) {
		if (args_has(args, 'g')) {
			*oo = global_w_options;
			return (OPTIONS_TABLE_WINDOW);
		}
		if (wl == NULL) {
			if (target != NULL)
				xasprintf(cause, "no such window: %s", target);
			else
				xasprintf(cause, "no current window");
			return (OPTIONS_TABLE_NONE);
		}
		*oo = wl->window->options;
		return (OPTIONS_TABLE_WINDOW);
	} else {
		if (args_has(args, 'g')) {
			*oo = global_s_options;
			return (OPTIONS_TABLE_SESSION);
		}
		if (s == NULL) {
			if (target != NULL)
				xasprintf(cause, "no such session: %s", target);
			else
				xasprintf(cause, "no current session");
			return (OPTIONS_TABLE_NONE);
		}
		*oo = s->options;
		return (OPTIONS_TABLE_SESSION);
	}
}

struct style *
options_string_to_style(struct options *oo, const char *name,
    struct format_tree *ft)
{
	struct options_entry	*o;
	const char		*s;
	char			*expanded;

	o = options_get(oo, name);
	if (o == NULL || !OPTIONS_IS_STRING(o))
		return (NULL);

	if (o->cached)
		return (&o->style);
	s = o->value.string;
	log_debug("%s: %s is '%s'", __func__, name, s);

	style_set(&o->style, &grid_default_cell);
	o->cached = (strstr(s, "#{") == NULL);

	if (ft != NULL && !o->cached) {
		expanded = format_expand(ft, s);
		if (style_parse(&o->style, &grid_default_cell, expanded) != 0) {
			free(expanded);
			return (NULL);
		}
		free(expanded);
	} else {
		if (style_parse(&o->style, &grid_default_cell, s) != 0)
			return (NULL);
	}
	return (&o->style);
}

static int
options_from_string_check(const struct options_table_entry *oe,
    const char *value, char **cause)
{
	struct style	sy;

	if (oe == NULL)
		return (0);
	if (strcmp(oe->name, "default-shell") == 0 && !checkshell(value)) {
		xasprintf(cause, "not a suitable shell: %s", value);
		return (-1);
	}
	if (oe->pattern != NULL && fnmatch(oe->pattern, value, 0) != 0) {
		xasprintf(cause, "value is invalid: %s", value);
		return (-1);
	}
	if ((oe->flags & OPTIONS_TABLE_IS_STYLE) &&
	    strstr(value, "#{") == NULL &&
	    style_parse(&sy, &grid_default_cell, value) != 0) {
		xasprintf(cause, "invalid style: %s", value);
		return (-1);
	}
	return (0);
}

static int
options_from_string_flag(struct options *oo, const char *name,
    const char *value, char **cause)
{
	int	flag;

	if (value == NULL || *value == '\0')
		flag = !options_get_number(oo, name);
	else if (strcmp(value, "1") == 0 ||
	    strcasecmp(value, "on") == 0 ||
	    strcasecmp(value, "yes") == 0)
		flag = 1;
	else if (strcmp(value, "0") == 0 ||
	    strcasecmp(value, "off") == 0 ||
	    strcasecmp(value, "no") == 0)
		flag = 0;
	else {
		xasprintf(cause, "bad value: %s", value);
		return (-1);
	}
	options_set_number(oo, name, flag);
	return (0);
}

int
options_find_choice(const struct options_table_entry *oe, const char *value,
    char **cause)
{
	const char	**cp;
	int		  n = 0, choice = -1;

	for (cp = oe->choices; *cp != NULL; cp++) {
		if (strcmp(*cp, value) == 0)
			choice = n;
		n++;
	}
	if (choice == -1) {
		xasprintf(cause, "unknown value: %s", value);
		return (-1);
	}
	return (choice);
}

static int
options_from_string_choice(const struct options_table_entry *oe,
    struct options *oo, const char *name, const char *value, char **cause)
{
	int	choice = -1;

	if (value == NULL) {
		choice = options_get_number(oo, name);
		if (choice < 2)
			choice = !choice;
	} else {
		choice = options_find_choice(oe, value, cause);
		if (choice < 0)
			return (-1);
	}
	options_set_number(oo, name, choice);
	return (0);
}

int
options_from_string(struct options *oo, const struct options_table_entry *oe,
    const char *name, const char *value, int append, char **cause)
{
	enum options_table_type	 type;
	long long		 number;
	const char		*errstr, *new;
	char			*old;
	key_code		 key;
	struct cmd_parse_result	*pr;

	if (oe != NULL) {
		if (value == NULL &&
		    oe->type != OPTIONS_TABLE_FLAG &&
		    oe->type != OPTIONS_TABLE_CHOICE) {
			xasprintf(cause, "empty value");
			return (-1);
		}
		type = oe->type;
	} else {
		if (*name != '@') {
			xasprintf(cause, "bad option name");
			return (-1);
		}
		type = OPTIONS_TABLE_STRING;
	}

	switch (type) {
	case OPTIONS_TABLE_STRING:
		old = xstrdup(options_get_string(oo, name));
		options_set_string(oo, name, append, "%s", value);

		new = options_get_string(oo, name);
		if (options_from_string_check(oe, new, cause) != 0) {
			options_set_string(oo, name, 0, "%s", old);
			free(old);
			return (-1);
		}
		free(old);
		return (0);
	case OPTIONS_TABLE_NUMBER:
		number = strtonum(value, oe->minimum, oe->maximum, &errstr);
		if (errstr != NULL) {
			xasprintf(cause, "value is %s: %s", errstr, value);
			return (-1);
		}
		options_set_number(oo, name, number);
		return (0);
	case OPTIONS_TABLE_KEY:
		key = key_string_lookup_string(value);
		if (key == KEYC_UNKNOWN) {
			xasprintf(cause, "bad key: %s", value);
			return (-1);
		}
		options_set_number(oo, name, key);
		return (0);
	case OPTIONS_TABLE_COLOUR:
		if ((number = colour_fromstring(value)) == -1) {
			xasprintf(cause, "bad colour: %s", value);
			return (-1);
		}
		options_set_number(oo, name, number);
		return (0);
	case OPTIONS_TABLE_FLAG:
		return (options_from_string_flag(oo, name, value, cause));
	case OPTIONS_TABLE_CHOICE:
		return (options_from_string_choice(oe, oo, name, value, cause));
	case OPTIONS_TABLE_COMMAND:
		pr = cmd_parse_from_string(value, NULL);
		switch (pr->status) {
		case CMD_PARSE_ERROR:
			*cause = pr->error;
			return (-1);
		case CMD_PARSE_SUCCESS:
			options_set_command(oo, name, pr->cmdlist);
			return (0);
		}
		break;
	}
	return (-1);
}

/* Is a string option a format, so its value follows what the format reads? */
int
options_is_format(struct options *oo, const char *name)
{
	return (strstr(options_get_string(oo, name), "#{") != NULL);
}

/*
 * Options that only the status line, pane borders and their status lines
 * and the terminal title read, directly or through formats:
 * user options and these. Panes read them only through window-style and
 * window-active-style, and in a mode.
 */
static const char *options_outside_panes_names[] = {
	"pane-active-border-style",
	"pane-border-format",
	"pane-border-style",
	"set-titles-string",
	"status-format",
	"status-justify",
	"status-left",
	"status-left-length",
	"status-left-style",
	"status-right",
	"status-right-length",
	"status-right-style",
	"status-single-tab",
	"status-style",
	"tab-status-activity-style",
	"tab-status-bell-style",
	"tab-status-current-format",
	"tab-status-current-style",
	"tab-status-format",
	"tab-status-last-style",
	"tab-status-separator",
	"tab-status-style",
};

static int
options_outside_panes(const char *name)
{
	u_int	i;

	if (*name == '@')
		return (1);
	for (i = 0; i < nitems(options_outside_panes_names); i++) {
		if (strcmp(name, options_outside_panes_names[i]) == 0)
			return (1);
	}
	return (0);
}

/*
 * Redraw what can show an option outside panes. A full redraw clears every
 * pane row and sends every image again, so pane contents are redrawn only
 * where window-style or window-active-style now gives other colours, and a
 * mode is told its styles may have changed.
 */
static void
options_redraw_outside_panes(const char *name)
{
	struct client			*loop;
	struct window_pane		*wp;
	struct options			*wo;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (tty_window_pane_styles_changed(wp))
			wp->flags |= PANE_REDRAW;
		if (!TAILQ_EMPTY(&wp->modes))
			wp->flags |= PANE_STYLECHANGED;
	}

	/*
	 * The status line and border status lines are drawn again
	 * where their text or style changed. Borders are drawn again only for
	 * a border option, or when their styles are formats.
	 */
	TAILQ_FOREACH(loop, &clients, entry) {
		if (loop->session == NULL)
			continue;
		loop->flags |= CLIENT_REDRAWSTATUS;
		wo = loop->session->curw->window->options;
		if (strncmp(name, "pane-", 5) == 0 ||
		    options_is_format(wo, "pane-border-style") ||
		    options_is_format(wo, "pane-active-border-style"))
			loop->flags |= CLIENT_REDRAWBORDERS;
	}
}

void
options_push_changes(const char *name)
{
	struct client		*loop;
	struct session		*s;
	struct window		*w;
	struct window_pane	*wp;

	log_debug("%s: %s", __func__, name);

	if (strcmp(name, "@claude") == 0)
		window_status_seen();
	/*
	 * A window's automatic name is worked out again only when its active
	 * pane has changed, which output does. A user option can be what the
	 * format reads, set after its program has drawn and gone quiet (as
	 * @claude-title was until TMUX-232), so setting one, or the format
	 * itself, has every automatic name checked again (TMUX-231).
	 */
	if (*name == '@' ||
	    strcmp(name, "automatic-rename") == 0 ||
	    strcmp(name, "automatic-rename-format") == 0) {
		RB_FOREACH(w, windows, &windows) {
			if (w->active == NULL)
				continue;
			if (options_get_number(w->options, "automatic-rename"))
				w->active->flags |= PANE_CHANGED;
		}
	}
	if (strcmp(name, "cursor-colour") == 0) {
		RB_FOREACH(wp, window_pane_tree, &all_window_panes)
			window_pane_default_cursor(wp);
	}
	if (strcmp(name, "cursor-style") == 0) {
		RB_FOREACH(wp, window_pane_tree, &all_window_panes)
			window_pane_default_cursor(wp);
	}
	event_raise_name(EVENT_OPTION_APPLIED, name);
	if (strcmp(name, "fill-character") == 0) {
		RB_FOREACH(w, windows, &windows)
			window_set_fill_character(w);
	}
	if (strcmp(name, "key-table") == 0) {
		TAILQ_FOREACH(loop, &clients, entry)
			server_client_set_key_table(loop, NULL);
	}
	if (strcmp(name, "terminal-features") == 0 ||
	    strcmp(name, "terminal-overrides") == 0) {
		TAILQ_FOREACH(loop, &clients, entry) {
			if (loop->tty.flags & TTY_OPENED)
				tty_update_term(&loop->tty);
		}
	}
	if (strcmp(name, "extended-keys") == 0) {
		TAILQ_FOREACH(loop, &clients, entry) {
			if (loop->tty.flags & TTY_OPENED)
				tty_update_extended_keys(&loop->tty);
		}
	}
	if (strcmp(name, "user-keys") == 0) {
		TAILQ_FOREACH(loop, &clients, entry) {
			if (loop->tty.flags & TTY_OPENED)
				tty_keys_build(&loop->tty);
		}
	}
	if (strcmp(name, "status") == 0 ||
	    strcmp(name, "status-interval") == 0)
		status_timer_start_all();
	if (strcmp(name, "monitor-silence") == 0)
		alerts_reset_all();
	if (strcmp(name, "tab-style") == 0 ||
	    strcmp(name, "tab-active-style") == 0) {
		RB_FOREACH(wp, window_pane_tree, &all_window_panes)
			wp->flags |= (PANE_STYLECHANGED|PANE_THEMECHANGED);
	}
	if (strcmp(name, "pane-colours") == 0) {
		RB_FOREACH(wp, window_pane_tree, &all_window_panes)
			colour_palette_from_option(&wp->palette, wp->options);
	}
	if (strcmp(name, "pane-border-status") == 0 ||
	    strcmp(name, "pane-scrollbars") == 0 ||
	    strcmp(name, "pane-scrollbars-position") == 0) {
		RB_FOREACH(w, windows, &windows)
			layout_fix_panes(w, NULL);
	}
	if (strcmp(name, "pane-scrollbars-style") == 0) {
		RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
			style_set_scrollbar_style_from_option(
			    &wp->scrollbar_style, wp->options);
		}
		RB_FOREACH(w, windows, &windows)
			layout_fix_panes(w, NULL);
	}
	if (strcmp(name, "codepoint-widths") == 0)
		utf8_update_width_cache();
	if (strcmp(name, "input-buffer-size") == 0)
		input_set_buffer_size(options_get_number(global_options, name));
	if (strcmp(name, "history-limit") == 0) {
		RB_FOREACH(s, sessions, &sessions)
			session_update_history(s);
	}
	RB_FOREACH(s, sessions, &sessions)
		status_update_cache(s);

	if (options_outside_panes(name)) {
		options_redraw_outside_panes(name);
		return;
	}
	recalculate_sizes();
	TAILQ_FOREACH(loop, &clients, entry) {
		if (loop->session != NULL)
			server_redraw_client(loop);
	}
}

int
options_remove_or_default(struct options_entry *o, int idx, char **cause)
{
	struct options	*oo = o->owner;
	char		*name;
	int		 error = 0;

	if (idx == -1) {
		/* A default array is set item by item: one change. */
		options_change_begin();
		name = xstrdup(o->name);
		if (o->tableentry != NULL &&
		    (oo == global_options ||
		    oo == global_s_options ||
		    oo == global_w_options))
			options_default(oo, o->tableentry);
		else
			options_remove(o);
		options_changed(oo, name);
		free(name);
		options_change_end();
	} else if (options_array_set(o, idx, NULL, 0, cause) != 0)
		error = -1;
	return (error);
}

#ifdef HAVE_SERVER_UPGRADE
/*
 * The global options as this build started, its built-in settings applied and
 * before any configuration. The global trees hold every option, so one still at
 * its starting value is left out of an upgrade and takes the new build's own.
 * User options the build sets are kept by name; one removed by hand comes back
 * with the next build.
 */
static char	**options_upgrade_start[3];
static struct options_upgrade_user {
	char	*name;
	char	*value;
}		*options_upgrade_users[3];
static u_int	 options_upgrade_nusers[3];

static int
options_upgrade_tree(struct options *oo)
{
	if (oo == global_options)
		return (0);
	if (oo == global_s_options)
		return (1);
	if (oo == global_w_options)
		return (2);
	return (-1);
}

void
options_upgrade_baseline(void)
{
	struct options		*trees[] = {
		global_options, global_s_options, global_w_options
	};
	struct options_entry		*oe;
	struct options_upgrade_user	*u;
	u_int				 i, n = 0;

	while (options_table[n].name != NULL)
		n++;
	for (i = 0; i < nitems(trees); i++) {
		options_upgrade_start[i] = xcalloc(n, sizeof (char *));
		RB_FOREACH(oe, options_tree, &trees[i]->tree) {
			if (oe->tableentry != NULL) {
				options_upgrade_start[i][oe->tableentry -
				    options_table] = options_to_string(oe, -1, 0);
				continue;
			}
			u = xreallocarray(options_upgrade_users[i],
			    options_upgrade_nusers[i] + 1, sizeof *u);
			options_upgrade_users[i] = u;
			u += options_upgrade_nusers[i]++;
			u->name = xstrdup(oe->name);
			u->value = options_to_string(oe, -1, 0);
		}
	}
}

static int
options_upgrade_unchanged(struct options *oo, struct options_entry *oe)
{
	char	*start = NULL, *value;
	int	 tree, same;
	u_int	 i;

	tree = options_upgrade_tree(oo);
	if (tree == -1 || options_upgrade_start[tree] == NULL)
		return (0);
	if (oe->tableentry != NULL)
		start = options_upgrade_start[tree][oe->tableentry -
		    options_table];
	else {
		for (i = 0; i < options_upgrade_nusers[tree]; i++) {
			if (strcmp(options_upgrade_users[tree][i].name,
			    oe->name) == 0)
				start = options_upgrade_users[tree][i].value;
		}
	}
	if (start == NULL)
		return (0);
	value = options_to_string(oe, -1, 0);
	same = (strcmp(value, start) == 0);
	free(value);
	return (same);
}

/*
 * Save the options set at this level (not inherited ones) for the server's
 * replacement, less global ones still as this build started. Numbers go as
 * numbers; strings, array items and commands go as text, which is how they
 * are set.
 */
void
options_upgrade_save(struct evbuffer *evb, struct options *oo)
{
	struct evbuffer			*o = evbuffer_new();
	struct options_entry		*oe;
	struct options_array_item	*a;
	char				*s;
	u_int				 n = 0;

	RB_FOREACH(oe, options_tree, &oo->tree) {
		if (!options_upgrade_unchanged(oo, oe))
			n++;
	}
	upw_u32(o, n);
	RB_FOREACH(oe, options_tree, &oo->tree) {
		if (options_upgrade_unchanged(oo, oe))
			continue;
		upw_str(o, oe->name);
		if (OPTIONS_IS_ARRAY(oe)) {
			upw_u32(o, 3);
			n = 0;
			RB_FOREACH(a, options_array, &oe->value.array)
				n++;
			upw_u32(o, n);
			RB_FOREACH(a, options_array, &oe->value.array) {
				upw_u32(o, a->index);
				s = options_value_to_string(oe, &a->value, 0);
				upw_str(o, s);
				free(s);
			}
		} else if (OPTIONS_IS_COMMAND(oe)) {
			upw_u32(o, 2);
			s = cmd_list_print(oe->value.cmdlist, 0);
			upw_str(o, s);
			free(s);
		} else if (oe->tableentry != NULL &&
		    oe->tableentry->type == OPTIONS_TABLE_KEY) {
			upw_u32(o, 4);
			upw_key(o, (key_code)oe->value.number);
		} else if (OPTIONS_IS_NUMBER(oe)) {
			upw_u32(o, 1);
			upw_u64(o, (uint64_t)oe->value.number);
		} else {
			upw_u32(o, 0);
			upw_str(o, oe->value.string);
		}
	}
	upw_obj(evb, o);
	evbuffer_free(o);
}

static const struct options_table_entry *
options_upgrade_table_entry(const char *name)
{
	const struct options_table_entry	*oe;

	for (oe = options_table; oe->name != NULL; oe++) {
		if (strcmp(oe->name, name) == 0)
			return (oe);
	}
	return (NULL);
}

/*
 * The user options an older build's built-in settings set for the conversation
 * strip's row, which at-tmux no longer draws (AGT-49): an upgrade leaves them
 * out, so nothing is left of the strip's formats.
 */
static const char *options_upgrade_removed[] = {
	"@strip-session", "@strip-agent", "@strip-menu", "@w-who", "@wide", "@w-fu",
	"@w-ag", "@w-us", "@w-ci", "@w-rest0", "@n-pr", "@w-tmin", "@w-tfull",
	"@us-on", "@w-rest1", "@ci-on", "@w-rest", "@w-pr0", "@w-pr", "@w-plan",
	"@w-prtext", "@w-t1", "@w-ticket", "@w-small", "@c-who", "@c-plan",
	"@c-prtext", "@c-pr", "@c-ticket", "@c-small", "@r-small", "@on-copy-pr",
	"@r-copy-pr", "@on-copy-t", "@r-copy-t", "@r-big"
};

static int
options_upgrade_is_removed(const char *name)
{
	u_int	i;

	for (i = 0; i < nitems(options_upgrade_removed); i++) {
		if (strcmp(name, options_upgrade_removed[i]) == 0)
			return (1);
	}
	return (0);
}

/*
 * The cutover's bridge (ORD-23): what tmux's release carries is in its own
 * spelling, the old names. Every setting is read as this build names it, and
 * nothing is left behind in silence: what can't be read is kept as it was where
 * it can be (an alias's text, a user option's) and said in the world's log as
 * an error, which the world keeps for whoever looks after the hand-over (the
 * kept errors, ErrorLogged).
 */

/* Name an option and its index for the log. */
static char *
options_upgrade_where(const char *name, int idx)
{
	char	*where;

	if (idx < 0)
		return (xstrdup(name));
	xasprintf(&where, "%s[%d]", name, idx);
	return (where);
}

/* Say what a translation kept as it was. */
static void
options_upgrade_kept(const char *name, int idx)
{
	char	*kept, *where;

	if ((kept = cmd_old_kept_take()) == NULL)
		return;
	where = options_upgrade_where(name, idx);
	log_message("part of a setting carried over from tmux's release names a "
	    "command the old way and was kept as it was, so it fails when it "
	    "runs: set it again", "option", where, "kept", kept, NULL);
	free(where);
	free(kept);
}

/*
 * Command text tmux's release carried, translated, or NULL (said in the log,
 * as what is lost if keep is 0 or kept as it was if 1).
 */
static char *
options_upgrade_commands(const char *name, int idx, const char *text, int keep)
{
	char	*formats, *s, *cause, *where;

	formats = format_rename_old(text);
	s = cmd_translate_old(formats, &cause);
	free(formats);
	options_upgrade_kept(name, idx);
	if (s != NULL)
		return (s);
	where = options_upgrade_where(name, idx);
	if (keep) {
		log_message("a setting carried over from tmux's release isn't "
		    "a command this build reads, so it was kept as it was and "
		    "fails when it runs: set it again", "option", where,
		    "command", text, "error", cause, NULL);
	} else {
		log_message("a setting carried over from tmux's release isn't "
		    "a command this build reads, so it no longer runs: set it "
		    "again", "option", where, "command", text, "error", cause,
		    NULL);
	}
	free(where);
	free(cause);
	return (NULL);
}

/*
 * A string tmux's release carried, as this build names what it holds: the
 * variables in its formats, and for a command alias (name=commands) and a user
 * option whose text starts with an old command's name (the at menu's
 * @at-menu), its commands. The caller frees.
 */
static char *
options_upgrade_string(const char *name, int idx, const char *text)
{
	const struct cmd_entry	*entry;
	char			*formats, *s, *first, *alias;
	const char		*equals;
	size_t			 n;

	if (strcmp(name, "command-alias") == 0 &&
	    (equals = strchr(text, '=')) != NULL) {
		if ((s = options_upgrade_commands(name, idx, equals + 1,
		    1)) == NULL)
			return (format_rename_old(text));
		alias = xstrndup(text, equals - text);
		xasprintf(&formats, "%s=%s", alias, s);
		free(alias);
		free(s);
		return (formats);
	}
	if (*name == '@') {
		n = strcspn(text, " \t");
		first = xstrndup(text, n);
		entry = cmd_find_exact(first);
		free(first);
		if (entry != NULL && entry->noun != NULL &&
		    strncmp(entry->name, text, n) == 0 &&
		    entry->name[n] == '\0') {
			s = options_upgrade_commands(name, idx, text, 1);
			if (s != NULL)
				return (s);
		}
	}
	return (format_rename_old(text));
}

/*
 * Restore options saved by options_upgrade_save. One the new build no longer
 * has, or no longer of the same kind, is left out and logged. old is set for
 * a stream from tmux's release (the cutover's bridge), read in its old names.
 */
void
options_upgrade_restore(struct upgrade_reader *r, struct options *oo, int old)
{
	struct upgrade_reader			 o;
	const struct options_table_entry	*te;
	struct options_entry			*oe;
	struct cmd_parse_result			*pr;
	char					*name, *s, *cause, *mapped, *t;
	u_int					 n, i, kind, items, j, idx;
	uint64_t				 number;

	upr_obj(r, &o);
	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		name = upr_str(&o);
		kind = upr_u32(&o);
		te = NULL;
		/* An older build's name for an option renamed since. */
		if (name != NULL && *name != '@' &&
		    options_map_old_name(name) != name) {
			mapped = xstrdup(options_map_old_name(name));
			free(name);
			name = mapped;
		}
		if (name != NULL && *name != '@')
			te = options_upgrade_table_entry(name);
		if (name == NULL || (*name != '@' && te == NULL) ||
		    options_upgrade_is_removed(name)) {
			log_debug("%s: dropping %s", __func__, name);
			if (old && name != NULL &&
			    !options_upgrade_is_removed(name)) {
				log_message("an option carried over from "
				    "tmux's release is not one this build has, "
				    "so it was left behind", "option", name,
				    NULL);
			}
			te = NULL;
			free(name);
			name = NULL;
		}
		switch (kind) {
		case 3:
			items = upr_u32(&o);
			oe = NULL;
			if (te != NULL && (te->flags & OPTIONS_TABLE_IS_ARRAY)) {
				oe = options_get_only(oo, name);
				if (oe == NULL)
					oe = options_empty(oo, te);
				else
					options_array_clear(oe);
			}
			for (j = 0; j < items && !o.error; j++) {
				idx = upr_u32(&o);
				s = upr_str(&o);
				if (old && oe != NULL && s != NULL) {
					if (OPTIONS_IS_COMMAND(oe)) {
						t = options_upgrade_commands(
						    name, idx, s, 0);
					} else {
						t = options_upgrade_string(
						    name, idx, s);
					}
					free(s);
					s = t;
				}
				if (oe != NULL && s != NULL &&
				    options_array_set(oe, idx, s, 0,
				    &cause) != 0) {
					log_debug("%s: %s[%u]: %s", __func__,
					    name, idx, cause);
					free(cause);
				}
				free(s);
			}
			break;
		case 2:
			s = upr_str(&o);
			if (old && te != NULL &&
			    te->type == OPTIONS_TABLE_COMMAND &&
			    (~te->flags & OPTIONS_TABLE_IS_ARRAY) && s != NULL) {
				t = options_upgrade_commands(name, -1, s, 0);
				free(s);
				s = t;
			}
			if (te != NULL && te->type == OPTIONS_TABLE_COMMAND &&
			    (~te->flags & OPTIONS_TABLE_IS_ARRAY) && s != NULL) {
				pr = cmd_parse_from_string(s, NULL);
				if (pr->status == CMD_PARSE_SUCCESS)
					options_set_command(oo, name, pr->cmdlist);
				else
					free(pr->error);
			}
			free(s);
			break;
		case 1:
			number = upr_u64(&o);
			if (te != NULL && te->type != OPTIONS_TABLE_STRING &&
			    te->type != OPTIONS_TABLE_COMMAND &&
			    (~te->flags & OPTIONS_TABLE_IS_ARRAY))
				options_set_number(oo, name, (long long)number);
			break;
		case 4:
			number = upr_key(&o);
			if (te != NULL && te->type == OPTIONS_TABLE_KEY &&
			    (number & KEYC_MASK_KEY) != KEYC_UNKNOWN)
				options_set_number(oo, name, (long long)number);
			break;
		default:
			s = upr_str(&o);
			if (s != NULL && name != NULL && (*name == '@' ||
			    (te != NULL &&
			    te->type == OPTIONS_TABLE_STRING &&
			    (~te->flags & OPTIONS_TABLE_IS_ARRAY)))) {
				if (old) {
					t = options_upgrade_string(name, -1, s);
					free(s);
					s = t;
				}
				options_set_string(oo, name, 0, "%s", s);
			}
			free(s);
			break;
		}
		free(name);
	}
	if (o.error)
		r->error = 1;
}
#endif

/*
 * This build's option defaults that hold text, for the check that every
 * default reads with the old names gone (ORD-23, the at-tmux test
 * defaults_all_read): the idx'th string, command or array item, *name its
 * option (an array's with its index) and *kind 'c' for a command option's,
 * 'o' for the rest. NULL past the last.
 */
const char *
options_default_text(u_int idx, const char **name, int *kind)
{
	static char				 buf[256];
	const struct options_table_entry	*oe;
	u_int					 i;

	for (oe = options_table; oe->name != NULL; oe++) {
		if (oe->default_arr != NULL) {
			for (i = 0; oe->default_arr[i] != NULL; i++) {
				if (idx-- != 0)
					continue;
				xsnprintf(buf, sizeof buf, "%s[%u]", oe->name, i);
				*name = buf;
				*kind = 'o';
				return (oe->default_arr[i]);
			}
			continue;
		}
		if (oe->default_str == NULL ||
		    (oe->type != OPTIONS_TABLE_STRING &&
		    oe->type != OPTIONS_TABLE_COMMAND))
			continue;
		if (idx-- != 0)
			continue;
		*name = oe->name;
		*kind = (oe->type == OPTIONS_TABLE_COMMAND) ? 'c' : 'o';
		return (oe->default_str);
	}
	return (NULL);
}
