/*
 * The programs at keeps running, as each app declares its own (AHT-231).
 *
 * home-sync declared them all and composed programs.conf from them: the
 * system-session alias and @at-programs-start (AHT-193). Each app now declares
 * its own in its ordos.toml ([[role.start]], ordos.md 1.3), and the world's
 * build compiles them into its one file as the program table, which the world
 * hands this library before it runs (at_tmux_set_programs): a line of JSON for
 * each program, every field present, the entry the world's own file and the
 * arguments led by the role,
 *
 *	{"name":"alerts","entry":"C:\\...\\ordos.exe","args":["feed","alerts",
 *	 "view"],"place":"system-window","whole":true,"keep":false,"order":2,
 *	 "serves":[],"restart":[],"readiness":"connected"}
 *
 * and this composes from the table what home-sync composed (at-home-tools
 * programs_windows.go, programsConf): system-session from the whole
 * system-window programs, by order then name, the first as new-session, each
 * window marked @<name>-window and relaunched on Enter; and
 * @at-programs-start, a start-program -R for each at-background program (run
 * directly in a job of its own, started.c). The table
 * is the build's: no file of declarations is read, and a change to it is a new
 * build, which the world's move brings.
 *
 * While home-sync still writes programs.conf both are read, and a program
 * in the table replaces programs.conf's of the same name. A window
 * of programs.conf's keeps its place there as its order. programs.conf's
 * starts carry no names, so one is the same program when it runs the same file
 * with the same first argument, which is how home-sync tells a running copy.
 * @session-set-ready-file is programs.conf's alone. With nothing declared in
 * the table, what programs.conf set is left as it is.
 *
 * It runs whenever a programs.conf has been sourced, there or not: as the
 * server starts, on each home-sync run, and when at-update asks with
 * source-file -q. What the last one set goes before it is read, so each
 * composition starts from what programs.conf sets now. Once the at server has
 * run its starts
 * (@at-programs-started), a keep program that isn't running is started then.
 */

#include <sys/types.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "roles.h"


#define AT_PROGRAMS_ALIAS 112
#define AT_PROGRAMS_SOCKET "{socket}"

/*
 * What home-sync writes around system-session's windows. Written by noun and
 * verb (ORD-23); programs.conf is read in either spelling, since home-sync
 * writes the old one until its own step of the names moves it.
 */
#define AT_ALIAS_HEAD \
	"system-session=shell if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { "
#define AT_ALIAS_TAIL " ; option set -t system bell-action none }"
#define AT_ALIAS_FIRST "session new -d -s system -n "
#define AT_ALIAS_NEXT "tab new -d -M "
#define AT_ALIAS_NEXT_OPTIONS " -t system: -o remain-on-exit=relaunch "
static const char *const at_alias_heads[] = { AT_ALIAS_HEAD,
	"system-session=if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { ",
	NULL };
static const char *const at_alias_tails[] = { AT_ALIAS_TAIL,
	" ; set -t system bell-action none }", NULL };
static const char *const at_alias_firsts[] = { AT_ALIAS_FIRST,
	"new-session -d -s system -n ", NULL };
static const char *const at_alias_nexts[] = { AT_ALIAS_NEXT,
	"new-window -d -M ", NULL };
/* How programs.conf (home-sync's) starts a background program. */
static const char *const at_start_heads[] = { "shell run -b 'call ",
	"run-shell -b 'call ", NULL };

/* The length of the first of forms that s starts with, or 0. */
static size_t
at_starts(const char *s, const char *const *forms)
{
	for (; *forms != NULL; forms++) {
		if (strncmp(s, *forms, strlen(*forms)) == 0)
			return (strlen(*forms));
	}
	return (0);
}

/* The length of the first of forms that s of len bytes ends with, or 0. */
static size_t
at_ends(const char *s, size_t len, const char *const *forms)
{
	size_t	n;

	for (; *forms != NULL; forms++) {
		n = strlen(*forms);
		if (len >= n && strcmp(s + len - n, *forms) == 0)
			return (n);
	}
	return (0);
}

struct at_program {
	char		 *name;
	char		 *entry;
	char		**args;
	u_int		  nargs;
	char		**serves;
	u_int		  nserves;
	char		**restart;
	u_int		  nrestart;
	int		  window;	/* a system-window, else at-background */
	int		  whole;
	int		  keep;
	long long	  order;
	/*
	 * When a copy counts as up (ordos.toml's readiness): a background
	 * program's start says so, a system window's pane is marked with it
	 * (@ordos-readiness), so the move judges each copy by its own start.
	 */
	enum started_readiness readiness;

	/* A window of programs.conf's: its words as home-sync wrote them. */
	char		 *words;
};

struct at_programs {
	struct at_program	**list;
	u_int			  n;
};

static void printflike(2, 3)
at_cat(char **s, const char *fmt, ...)
{
	va_list	 ap;
	char	*add, *out;

	va_start(ap, fmt);
	xvasprintf(&add, fmt, ap);
	va_end(ap);
	if (*s == NULL) {
		*s = add;
		return;
	}
	xasprintf(&out, "%s%s", *s, add);
	free(*s);
	free(add);
	*s = out;
}

static void
at_strings_free(char **list, u_int n)
{
	u_int	i;

	for (i = 0; i < n; i++)
		free(list[i]);
	free(list);
}

static void
at_program_free(struct at_program *p)
{
	if (p == NULL)
		return;
	free(p->name);
	free(p->entry);
	at_strings_free(p->args, p->nargs);
	at_strings_free(p->serves, p->nserves);
	at_strings_free(p->restart, p->nrestart);
	free(p->words);
	free(p);
}

static void
at_programs_add(struct at_programs *ps, struct at_program *p)
{
	ps->list = xreallocarray(ps->list, ps->n + 1, sizeof *ps->list);
	ps->list[ps->n++] = p;
}

static void
at_programs_free(struct at_programs *ps)
{
	u_int	i;

	for (i = 0; i < ps->n; i++)
		at_program_free(ps->list[i]);
	free(ps->list);
	ps->list = NULL;
	ps->n = 0;
}

static struct at_program *
at_programs_find(struct at_programs *ps, const char *name)
{
	u_int	i;

	for (i = 0; i < ps->n; i++) {
		if (strcmp(ps->list[i]->name, name) == 0)
			return (ps->list[i]);
	}
	return (NULL);
}

/*
 * JSON, as much as a declaration holds: strings, lists of strings, true and
 * false, whole numbers. Each reader moves *pp past what it read.
 */

static void
at_json_space(const char **pp)
{
	while (**pp == ' ' || **pp == '\t' || **pp == '\r' || **pp == '\n')
		(*pp)++;
}

static int
at_json_hex(const char *p, u_int *out)
{
	u_int	i;

	*out = 0;
	for (i = 0; i < 4; i++) {
		if (!isxdigit((u_char)p[i]))
			return (-1);
		*out = *out * 16 + (isdigit((u_char)p[i]) ? p[i] - '0' :
		    tolower((u_char)p[i]) - 'a' + 10);
	}
	return (0);
}

static char *
at_json_string(const char **pp)
{
	const char	*p = *pp;
	char		*out;
	size_t		 n = 0;
	u_int		 u, low;

	if (*p++ != '"')
		return (NULL);
	out = xmalloc(strlen(p) + 1);	/* an escape is never shorter decoded */
	while (*p != '"') {
		if ((u_char)*p < 0x20)
			goto bad;
		if (*p != '\\') {
			out[n++] = *p++;
			continue;
		}
		p++;
		switch (*p++) {
		case '"':
			out[n++] = '"';
			break;
		case '\\':
			out[n++] = '\\';
			break;
		case '/':
			out[n++] = '/';
			break;
		case 'b':
			out[n++] = '\b';
			break;
		case 'f':
			out[n++] = '\f';
			break;
		case 'n':
			out[n++] = '\n';
			break;
		case 'r':
			out[n++] = '\r';
			break;
		case 't':
			out[n++] = '\t';
			break;
		case 'u':
			if (at_json_hex(p, &u) != 0)
				goto bad;
			p += 4;
			if (u >= 0xd800 && u < 0xdc00) {
				if (p[0] != '\\' || p[1] != 'u' ||
				    at_json_hex(p + 2, &low) != 0 ||
				    low < 0xdc00 || low > 0xdfff)
					goto bad;
				p += 6;
				u = 0x10000 + ((u - 0xd800) << 10) +
				    (low - 0xdc00);
			} else if (u == 0 || (u >= 0xdc00 && u < 0xe000))
				goto bad;
			if (u < 0x80)
				out[n++] = u;
			else if (u < 0x800) {
				out[n++] = 0xc0 | (u >> 6);
				out[n++] = 0x80 | (u & 0x3f);
			} else if (u < 0x10000) {
				out[n++] = 0xe0 | (u >> 12);
				out[n++] = 0x80 | ((u >> 6) & 0x3f);
				out[n++] = 0x80 | (u & 0x3f);
			} else {
				out[n++] = 0xf0 | (u >> 18);
				out[n++] = 0x80 | ((u >> 12) & 0x3f);
				out[n++] = 0x80 | ((u >> 6) & 0x3f);
				out[n++] = 0x80 | (u & 0x3f);
			}
			break;
		default:
			goto bad;
		}
	}
	out[n] = '\0';
	*pp = p + 1;
	return (out);

bad:
	free(out);
	return (NULL);
}

static int
at_json_strings(const char **pp, char ***list, u_int *n)
{
	const char	*p = *pp;
	char		*s;

	*list = NULL;
	*n = 0;
	if (*p++ != '[')
		return (-1);
	at_json_space(&p);
	if (*p == ']') {
		*pp = p + 1;
		return (0);
	}
	for (;;) {
		at_json_space(&p);
		if ((s = at_json_string(&p)) == NULL)
			break;
		*list = xreallocarray(*list, *n + 1, sizeof **list);
		(*list)[(*n)++] = s;
		at_json_space(&p);
		if (*p == ']') {
			*pp = p + 1;
			return (0);
		}
		if (*p++ != ',')
			break;
	}
	at_strings_free(*list, *n);
	*list = NULL;
	*n = 0;
	return (-1);
}

static int
at_json_bool(const char **pp, int *out)
{
	if (strncmp(*pp, "true", 4) == 0) {
		*out = 1;
		*pp += 4;
		return (0);
	}
	if (strncmp(*pp, "false", 5) == 0) {
		*out = 0;
		*pp += 5;
		return (0);
	}
	return (-1);
}

static int
at_json_whole(const char **pp, long long *out)
{
	const char	*p = *pp;
	char		*end;

	if (*p == '-')
		p++;
	if (!isdigit((u_char)*p))
		return (-1);
	*out = strtoll(*pp, &end, 10);
	if (*end == '.' || *end == 'e' || *end == 'E')
		return (-1);
	*pp = end;
	return (0);
}

/* Pass any value: a field this build doesn't know. */
static int
at_json_skip(const char **pp, u_int depth)
{
	const char	*p = *pp;
	char		*s, close;

	if (depth > 16)
		return (-1);
	if (*p == '"') {
		if ((s = at_json_string(&p)) == NULL)
			return (-1);
		free(s);
	} else if (*p == '[' || *p == '{') {
		close = (*p == '[') ? ']' : '}';
		p++;
		at_json_space(&p);
		while (*p != close) {
			if (close == '}') {
				if ((s = at_json_string(&p)) == NULL)
					return (-1);
				free(s);
				at_json_space(&p);
				if (*p++ != ':')
					return (-1);
				at_json_space(&p);
			}
			if (at_json_skip(&p, depth + 1) != 0)
				return (-1);
			at_json_space(&p);
			if (*p == ',') {
				p++;
				at_json_space(&p);
				if (*p == close)
					return (-1);
			} else if (*p != close)
				return (-1);
		}
		p++;
	} else {
		if (strchr("-0123456789tfn", *p) == NULL || *p == '\0')
			return (-1);
		while (*p != '\0' && strchr(",]} \t\r\n", *p) == NULL)
			p++;
	}
	*pp = p;
	return (0);
}

/* Is any of these words one tmux can't hold in single quotes? */
static int
at_words_unsafe(char **list, u_int n)
{
	u_int	i;

	for (i = 0; i < n; i++) {
		if (strpbrk(list[i], "'\r\n") != NULL)
			return (1);
	}
	return (0);
}

static const char *const at_fields[] = {
	"name", "entry", "args", "place", "whole", "keep", "order", "serves",
	"restart", "readiness"
};

/* One line of the program table as a program, or NULL and why not. */
static struct at_program *
at_program_parse(const char *line, char **why)
{
	struct at_program	 *p = xcalloc(1, sizeof *p);
	const char		 *cp = line;
	char			 *key = NULL, *place = NULL, **list;
	u_int			  seen = 0, i, n;
	int			  bad;

	*why = NULL;
	at_json_space(&cp);
	if (*cp++ != '{')
		goto syntax;
	at_json_space(&cp);
	while (*cp != '}') {
		if ((key = at_json_string(&cp)) == NULL)
			goto syntax;
		at_json_space(&cp);
		if (*cp++ != ':')
			goto syntax;
		at_json_space(&cp);
		for (i = 0; i < nitems(at_fields); i++) {
			if (strcmp(key, at_fields[i]) == 0)
				break;
		}
		bad = 0;
		switch (i) {
		case 0:
			free(p->name);
			bad = (p->name = at_json_string(&cp)) == NULL;
			break;
		case 1:
			free(p->entry);
			bad = (p->entry = at_json_string(&cp)) == NULL;
			break;
		case 9: {
			char	*ready = at_json_string(&cp);

			bad = (ready == NULL);
			if (!bad && strcmp(ready, "told") == 0)
				p->readiness = STARTED_READY_TOLD;
			else if (!bad && strcmp(ready, "connected") == 0)
				p->readiness = STARTED_READY_CONNECTED;
			else if (!bad && strcmp(ready, "started") != 0)
				bad = 1;
			free(ready);
			break;
		}
		case 3:
			free(place);
			bad = (place = at_json_string(&cp)) == NULL;
			break;
		case 2:
		case 7:
		case 8:
			bad = at_json_strings(&cp, &list, &n) != 0;
			if (bad)
				break;
			if (i == 2) {
				at_strings_free(p->args, p->nargs);
				p->args = list;
				p->nargs = n;
			} else if (i == 7) {
				at_strings_free(p->serves, p->nserves);
				p->serves = list;
				p->nserves = n;
			} else {
				at_strings_free(p->restart, p->nrestart);
				p->restart = list;
				p->nrestart = n;
			}
			break;
		case 4:
			bad = at_json_bool(&cp, &p->whole) != 0;
			break;
		case 5:
			bad = at_json_bool(&cp, &p->keep) != 0;
			break;
		case 6:
			bad = at_json_whole(&cp, &p->order) != 0;
			break;
		default:
			if (at_json_skip(&cp, 0) != 0)
				goto syntax;
			break;
		}
		if (bad) {
			xasprintf(why, "its %s can't be read", key);
			goto fail;
		}
		if (i < nitems(at_fields))
			seen |= 1U << i;
		free(key);
		key = NULL;
		at_json_space(&cp);
		if (*cp == ',') {
			cp++;
			at_json_space(&cp);
			if (*cp == '}')
				goto syntax;
		} else if (*cp != '}')
			goto syntax;
	}
	cp++;
	at_json_space(&cp);
	if (*cp != '\0')
		goto syntax;

	for (i = 0; i < nitems(at_fields); i++) {
		if (~seen & (1U << i)) {
			xasprintf(why, "it has no %s", at_fields[i]);
			goto fail;
		}
	}
	if (strcmp(place, "system-window") == 0)
		p->window = 1;
	else if (strcmp(place, "at-background") != 0) {
		xasprintf(why, "its place is %s, not system-window or "
		    "at-background", place);
		goto fail;
	}
	if (*p->name == '\0' || *p->entry == '\0') {
		xasprintf(why, "its name or entry is empty");
		goto fail;
	}
	if (p->window &&
	    p->name[strspn(p->name, "abcdefghijklmnopqrstuvwxyz0123456789-")] !=
	    '\0') {
		xasprintf(why, "a window's name is one word of lower-case "
		    "letters, digits and -: %s", p->name);
		goto fail;
	}
	if (strpbrk(p->entry, "'\r\n") != NULL ||
	    at_words_unsafe(p->args, p->nargs) ||
	    at_words_unsafe(p->serves, p->nserves) ||
	    at_words_unsafe(p->restart, p->nrestart)) {
		xasprintf(why, "%s's entry or arguments hold a single quote or "
		    "a line break", p->name);
		goto fail;
	}
	free(place);
	return (p);

syntax:
	xasprintf(why, "it isn't one JSON object");
fail:
	free(key);
	free(place);
	at_program_free(p);
	return (NULL);
}

/*
 * The program table the world's build compiled in, set by the program this
 * library is built into before it runs (ordos's main; this repo's own tmux for
 * its tests), or NULL: a world that starts nothing of its own.
 */
static char	*at_programs_table;

void
at_tmux_set_programs(const char *table)
{
	free(at_programs_table);
	at_programs_table = (table == NULL ? NULL : xstrdup(table));
}

/*
 * Every program in the table. A line that can't be taken is passed over and
 * said in the server's messages: one declaration's mistake costs only its own
 * program. (The world's build checks the table, so none is expected.)
 */
static void
at_programs_read(struct at_programs *ps)
{
	struct at_program	 *p;
	char			 *buf, *line, *next, *why;
	u_int			  number = 0;

	if (at_programs_table == NULL)
		return;
	buf = xstrdup(at_programs_table);
	for (line = buf; line != NULL; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		number++;
		if (line[strspn(line, " \t\r")] == '\0')
			continue;
		if ((p = at_program_parse(line, &why)) == NULL) {
			message_add("programs: line %u skipped: %s",
			    number, why);
			free(why);
			continue;
		}
		if (at_programs_find(ps, p->name) != NULL) {
			message_add("programs: line %u skipped: %s is "
			    "already declared", number, p->name);
			at_program_free(p);
			continue;
		}
		at_programs_add(ps, p);
	}
	free(buf);
}

/*
 * One argument of a Windows command line, as Go's EscapeArg writes it and
 * home-sync wrote programs.conf: quoted if it holds a space or tab, a quote
 * escaped, and backslashes doubled only before a quote.
 */
static void
at_escape_arg(char **line, const char *s)
{
	const char	*cp;
	u_int		 slashes = 0;
	int		 escape = 0, space = 0;

	if (*s == '\0') {
		at_cat(line, "\"\"");
		return;
	}
	for (cp = s; *cp != '\0'; cp++) {
		if (*cp == '"' || *cp == '\\')
			escape = 1;
		else if (*cp == ' ' || *cp == '\t')
			space = 1;
	}
	if (!escape && !space) {
		at_cat(line, "%s", s);
		return;
	}
	if (space)
		at_cat(line, "\"");
	for (cp = s; *cp != '\0'; cp++) {
		if (*cp == '\\')
			slashes++;
		else if (*cp == '"') {
			for (; slashes > 0; slashes--)
				at_cat(line, "\\");
			at_cat(line, "\\");
		} else
			slashes = 0;
		at_cat(line, "%c", *cp);
	}
	if (space) {
		for (; slashes > 0; slashes--)
			at_cat(line, "\\");
		at_cat(line, "\"");
	}
}

/* word with every {socket} in it replaced. */
static char *
at_fill_socket(const char *word, const char *socket)
{
	const char	*cp = word, *found;
	char		*out = xstrdup("");

	while ((found = strstr(cp, AT_PROGRAMS_SOCKET)) != NULL) {
		at_cat(&out, "%.*s%s", (int)(found - cp), cp, socket);
		cp = found + strlen(AT_PROGRAMS_SOCKET);
	}
	at_cat(&out, "%s", cp);
	return (out);
}

/* The one command line a program starts with; socket fills in {socket}. */
static char *
at_program_line(struct at_program *p, const char *socket)
{
	char	*line = NULL, *word;
	u_int	 i;

	at_escape_arg(&line, p->entry);
	for (i = 0; i < p->nargs; i++) {
		word = at_fill_socket(p->args[i], socket);
		at_cat(&line, " ");
		at_escape_arg(&line, word);
		free(word);
	}
	return (line);
}

/* One word for tmux's command parser: single-quoted, a quote as '\''. */
static void
at_tmux_word(char **line, const char *s)
{
	const char	*cp;

	at_cat(line, "'");
	for (cp = s; *cp != '\0'; cp++) {
		if (*cp == '\'')
			at_cat(line, "'\\''");
		else
			at_cat(line, "%c", *cp);
	}
	at_cat(line, "'");
}

/*
 * A background program's start: start-program -R, so the world starts its
 * role directly as its own file, in a job of its own with its output in its
 * log (started.c), never through a shell. Its args are led by the role. For
 * @at-programs-start, which run-shell -C expands as a format before running,
 * each # is doubled and {socket} is #{socket_path}; run at once, the socket is
 * filled in here.
 */
/* A readiness as ordos.toml spells it. */
static const char *
at_readiness_name(enum started_readiness readiness)
{
	switch (readiness) {
	case STARTED_READY_TOLD:
		return ("told");
	case STARTED_READY_CONNECTED:
		return ("connected");
	default:
		return ("started");
	}
}

static char *
at_program_start_for(struct at_program *p, int format)
{
	char	*start = xstrdup("role start -R"), *word, *cp, *doubled;
	u_int	 i;

	/* Up as its role declares: told (-r) or connected (-w). */
	if (p->readiness == STARTED_READY_TOLD)
		at_cat(&start, " -r");
	else if (p->readiness == STARTED_READY_CONNECTED)
		at_cat(&start, " -w");
	/* Its words are its own: one starting with - is no flag of start-program's. */
	at_cat(&start, " --");

	for (i = 0; i < p->nargs; i++) {
		doubled = xstrdup("");
		for (cp = p->args[i]; *cp != '\0'; cp++) {
			if (format && *cp == '#')
				at_cat(&doubled, "##");
			else
				at_cat(&doubled, "%c", *cp);
		}
		word = at_fill_socket(doubled,
		    format ? "#{socket_path}" : world_socket_path());
		free(doubled);
		at_cat(&start, " ");
		at_tmux_word(&start, word);
		free(word);
	}
	return (start);
}

static char *
at_program_start(struct at_program *p)
{
	return (at_program_start_for(p, 1));
}

/*
 * The pieces of s between " ; ", outside single quotes: home-sync's commands,
 * whose words are single-quoted and hold no single quote.
 */
static char **
at_split(const char *s, u_int *n)
{
	char		**list = NULL;
	const char	 *start = s, *cp;
	int		  quoted = 0;

	*n = 0;
	for (cp = s; ; cp++) {
		if (*cp == '\'')
			quoted = !quoted;
		if (*cp != '\0' && (quoted || strncmp(cp, " ; ", 3) != 0))
			continue;
		list = xreallocarray(list, *n + 1, sizeof *list);
		list[(*n)++] = xstrndup(start, cp - start);
		if (*cp == '\0')
			break;
		cp += 2;
		start = cp + 1;
	}
	return (list);
}

/* Queue a command line on the server's own queue: 0, or -1 with *cause set. */
static int
at_queue(const char *line, char **cause)
{
	struct command_list	*list;

	if ((list = command_parse(line, cause)) == NULL)
		return (-1);
	command_queue_list(ORDOS_NONE, list, NULL);
	command_list_free(list);
	return (0);
}

static const char *
at_option_index(const char *name, u_int idx)
{
	return (option_server_array_get(name, idx));
}

static void
at_option_set_index(const char *name, u_int idx, const char *value)
{
	char	*cause = NULL;

	if (option_server_array_set(name, idx, value, &cause) == -1) {
		message_add("programs: %s[%u]: %s", name, idx, cause);
		free(cause);
	}
}

/*
 * The windows of programs.conf's system-session that the table doesn't
 * declare, each with its place there as its order. An alias that isn't in
 * home-sync's form has none to give.
 */
static void
at_programs_conf_windows(const char *alias, struct at_programs *declared,
    struct at_programs *ps)
{
	struct at_program	 *p;
	const char		 *cp, *end;
	char			 *body, **parts;
	size_t			  head, tail, len, n;
	u_int			  nparts, i, place = 0;

	if (alias == NULL)
		return;
	len = strlen(alias);
	head = at_starts(alias, at_alias_heads);
	tail = at_ends(alias, len, at_alias_tails);
	if (head == 0 || tail == 0 || len < head + tail) {
		message_add("programs: programs.conf's system-session "
		    "isn't in home-sync's form, so its windows are left out");
		return;
	}
	body = xstrndup(alias + head, len - head - tail);
	parts = at_split(body, &nparts);
	for (i = 0; i < nparts; i++) {
		cp = parts[i];
		if ((n = at_starts(cp, at_alias_firsts)) != 0) {
			cp += n;
			if ((end = strchr(cp, ' ')) == NULL)
				continue;
			p = xcalloc(1, sizeof *p);
			p->name = xstrndup(cp, end - cp);
			p->words = xstrdup(end + 1);
		} else if ((n = at_starts(cp, at_alias_nexts)) != 0) {
			cp += n;
			if ((end = strstr(cp, AT_ALIAS_NEXT_OPTIONS)) == NULL)
				continue;
			p = xcalloc(1, sizeof *p);
			p->name = xstrndup(cp, end - cp);
			p->words = xstrdup(end + strlen(AT_ALIAS_NEXT_OPTIONS));
		} else
			continue;
		p->window = p->whole = 1;
		p->order = ++place;
		if (at_programs_find(declared, p->name) != NULL ||
		    at_programs_find(ps, p->name) != NULL)
			at_program_free(p);
		else
			at_programs_add(ps, p);
	}
	at_strings_free(parts, nparts);
	free(body);
}

/* The file's name in a path, without its folders. */
static const char *
at_base(const char *path)
{
	const char	*base = path, *cp;

	for (cp = path; *cp != '\0'; cp++) {
		if (*cp == '/' || *cp == '\\')
			base = cp + 1;
	}
	return (base);
}

/* The first word of a command line and what follows it. */
static char *
at_line_word(const char **pp)
{
	const char	*cp = *pp, *start;
	char		*word;

	cp += strspn(cp, " \t");
	if (*cp == '"') {
		start = ++cp;
		while (*cp != '\0' && *cp != '"')
			cp++;
		word = xstrndup(start, cp - start);
		if (*cp == '"')
			cp++;
	} else {
		start = cp;
		cp += strcspn(cp, " \t");
		word = xstrndup(start, cp - start);
	}
	*pp = cp;
	return (word);
}

/* Is this start of programs.conf's a program the table declares? */
static int
at_programs_conf_start_declared(struct at_programs *declared, const char *start)
{
	struct at_program	*p;
	const char		*cp = start;
	char			*file, *first;
	size_t			 n;
	u_int			 i;
	int			 found = 0;

	if ((n = at_starts(cp, at_start_heads)) == 0)
		return (0);
	cp += n;
	file = at_line_word(&cp);
	first = at_line_word(&cp);
	/* The quote that closes run-shell's word ends the last one. */
	if (*first != '\0' && first[strlen(first) - 1] == '\'')
		first[strlen(first) - 1] = '\0';
	else if (*first == '\0' && *file != '\0' &&
	    file[strlen(file) - 1] == '\'')
		file[strlen(file) - 1] = '\0';
	for (i = 0; i < declared->n && !found; i++) {
		p = declared->list[i];
		if (p->window)
			continue;
		found = strcasecmp(at_base(file), at_base(p->entry)) == 0 &&
		    strcmp(first, p->nargs == 0 ? "" : p->args[0]) == 0;
	}
	free(file);
	free(first);
	return (found);
}

static int
at_order_cmp(const void *a, const void *b)
{
	const struct at_program	*pa = *(struct at_program *const *)a;
	const struct at_program	*pb = *(struct at_program *const *)b;

	if (pa->order != pb->order)
		return (pa->order < pb->order ? -1 : 1);
	return (strcmp(pa->name, pb->name));
}

static const char *const at_alias_options[] = {
	"command-alias", "command-alias-note", "command-alias-tags"
};

static void
at_alias_values(char **values)
{
	u_int	i;

	for (i = 0; i < nitems(at_alias_options); i++) {
		at_option_set_index(at_alias_options[i], AT_PROGRAMS_ALIAS,
		    values[i]);
	}
}

/*
 * Set system-session, its note and its tags from the windows, in order; with
 * no window, there is none.
 */
static void
at_programs_set_alias(struct at_programs *windows)
{
	struct at_program	*p;
	const char		*socket = world_socket_path();
	char			*values[nitems(at_alias_options)] = { NULL };
	char			*line, *words;
	u_int			 i;

	if (windows->n == 0) {
		at_alias_values(values);
		return;
	}
	/* The alias is commands, not a format: the socket is written in. */
	if (socket == NULL || strpbrk(socket, "'\r\n") != NULL)
		socket = "";

	qsort(windows->list, windows->n, sizeof *windows->list, at_order_cmp);
	at_cat(&values[0], "%s", AT_ALIAS_HEAD);
	at_cat(&values[1], "system-session=Make the system session whole: ");
	at_cat(&values[2], "system-session=system session");
	for (i = 0; i < windows->n; i++) {
		p = windows->list[i];
		if (p->words != NULL)
			words = xstrdup(p->words);
		else {
			/*
			 * Two words: tmux joins them into the command line as
			 * they are, where one would go to the shell.
			 */
			line = at_program_line(p, socket);
			xasprintf(&words, "'%s' ''", line);
			free(line);
		}
		if (i == 0) {
			at_cat(&values[0], AT_ALIAS_FIRST "%s %s ; option set -w -t "
			    "system:%s @%s-window 1 ; option set -w -t system:%s "
			    "remain-on-exit relaunch", p->name, words, p->name,
			    p->name, p->name);
		} else {
			at_cat(&values[0], " ; " AT_ALIAS_NEXT "%s"
			    AT_ALIAS_NEXT_OPTIONS "%s", p->name, words);
		}
		/* A table program's pane carries its start's readiness. */
		if (p->words == NULL) {
			at_cat(&values[0], " ; option set -p -t system:%s "
			    "@ordos-readiness %s", p->name,
			    at_readiness_name(p->readiness));
		}
		free(words);
		if (i != 0) {
			at_cat(&values[1], "%s",
			    i == windows->n - 1 ? " and " : ", ");
		}
		at_cat(&values[1], "%s", p->name);
		at_cat(&values[2], " %s", p->name);
	}
	at_cat(&values[0], "%s", AT_ALIAS_TAIL);
	at_alias_values(values);
	for (i = 0; i < nitems(values); i++)
		free(values[i]);
}

/*
 * Is a copy of this background program running for this server? One the world
 * started and still holds (started.c) whose arguments begin with the ones it
 * serves with (serves, else args): every program's file is ordos.exe and its
 * first argument its role, so the first alone would take feed's views for its
 * listener. When its arguments name the socket, it is one that names this
 * server's. A copy the world didn't start isn't the world's and doesn't count.
 */
static int
at_program_running(struct at_program *p)
{
	char	**want = p->nserves != 0 ? p->serves : p->args;
	char	**lead, *socket = NULL;
	u_int	  nwant = p->nserves != 0 ? p->nserves : p->nargs, i;
	int	  found;

	lead = xcalloc(nwant + 1, sizeof *lead);
	for (i = 0; i < nwant; i++)
		lead[i] = at_fill_socket(want[i], world_socket_path());
	for (i = 0; i < p->nargs && socket == NULL; i++) {
		if (strstr(p->args[i], AT_PROGRAMS_SOCKET) != NULL)
			socket = at_fill_socket(p->args[i],
			    world_socket_path());
	}
	found = started_running(lead, nwant, socket);
	at_strings_free(lead, nwant);
	free(socket);
	return (found);
}

/*
 * Is start one this table composes itself? Then it is no start programs.conf
 * gave: composing over a composition already made (an upgraded build, which is
 * handed @at-programs-start) must give it again, not each start twice.
 */
static int
at_programs_own_start(struct at_programs *declared, const char *start)
{
	char	*own;
	u_int	 i;
	int	 found = 0;

	for (i = 0; i < declared->n && !found; i++) {
		if (declared->list[i]->window)
			continue;
		own = at_program_start(declared->list[i]);
		found = strcmp(own, start) == 0;
		free(own);
	}
	return (found);
}

/* Set @at-programs-start, and start what should be running and isn't. */
static void
at_programs_set_starts(struct at_programs *declared, int started)
{
	struct at_programs	 background = { NULL, 0 };
	struct at_program	*p;
	const char		*conf = "";
	char			*starts = NULL, *start, **parts, *error;
	u_int			 nparts, i;

	if (option_session_get("@at-programs-start") != NULL)
		conf = option_session_get("@at-programs-start");
	if (*conf != '\0') {
		parts = at_split(conf, &nparts);
		for (i = 0; i < nparts; i++) {
			if (at_programs_conf_start_declared(declared, parts[i]) ||
			    at_programs_own_start(declared, parts[i]))
				continue;
			at_cat(&starts, "%s%s", starts == NULL ? "" : " ; ",
			    parts[i]);
		}
		at_strings_free(parts, nparts);
	}

	for (i = 0; i < declared->n; i++) {
		if (!declared->list[i]->window)
			at_programs_add(&background, declared->list[i]);
	}
	if (background.n > 1) {
		qsort(background.list, background.n, sizeof *background.list,
		    at_order_cmp);
	}
	for (i = 0; i < background.n; i++) {
		p = background.list[i];
		start = at_program_start(p);
		at_cat(&starts, "%s%s", starts == NULL ? "" : " ; ", start);
		free(start);
		if (started && p->keep && !at_program_running(p)) {
			message_add("programs: started %s: it was not "
			    "running", p->name);
			start = at_program_start_for(p, 0);
			if (at_queue(start, &error) != 0) {
				message_add("programs: %s: %s",
				    p->name, error);
				free(error);
			}
			free(start);
		}
	}
	free(background.list);

	option_session_set("@at-programs-start", starts == NULL ? "" : starts);
	free(starts);
}

/*
 * A programs.conf is about to be sourced: what the last one set, and what was
 * composed over it, goes first, so afterwards the options hold what this one
 * sets, or nothing if it isn't there, and a program declared nowhere any more
 * is gone. The ready file stays, as the start's alone.
 */
void
at_programs_clear(void)
{
	char	*values[nitems(at_alias_options)] = { NULL };

	at_alias_values(values);
	option_session_remove("@at-programs-start");
}

/* Is this file a programs.conf, wherever it is? */
int
at_programs_conf(const char *path)
{
	return (strcmp(at_base(path), "programs.conf") == 0);
}

/*
 * Queued after a programs.conf has been sourced: what the table declares,
 * over what programs.conf just set. Each half is touched only where
 * the table has something to say, so with nothing declared what programs.conf
 * set stands as it is.
 */
void
at_programs_compose(void)
{
	struct at_programs	 declared = { NULL, 0 }, windows = { NULL, 0 };
	const char		*alias;
	char			*conf;
	u_int			 i, nwindows = 0;
	int			 started = 0;

	at_programs_read(&declared);
	for (i = 0; i < declared.n; i++)
		nwindows += declared.list[i]->window;

	if (nwindows != 0) {
		alias = at_option_index("command-alias", AT_PROGRAMS_ALIAS);
		conf = alias == NULL ? NULL : xstrdup(alias);
		at_programs_conf_windows(conf, &declared, &windows);
		free(conf);
		for (i = 0; i < declared.n; i++) {
			if (declared.list[i]->window && declared.list[i]->whole)
				at_programs_add(&windows, declared.list[i]);
		}
		at_programs_set_alias(&windows);
		for (i = 0; i < windows.n; i++) {
			if (windows.list[i]->words != NULL)
				at_program_free(windows.list[i]);
		}
		free(windows.list);
	}
	if (nwindows != declared.n) {
		if (option_session_get("@at-programs-started") != NULL) {
			started = *option_session_get(
			    "@at-programs-started") != '\0';
		}
		at_programs_set_starts(&declared, started);
	}

	at_programs_free(&declared);
}

/*
 * make-system-session: the system session made whole, as the system-session
 * alias this file composes from the declared programs does (gap d of ATT-55):
 * created with every system window, in order, when it isn't there. A tool asks
 * for it with a typed request, which no alias can be; a person may still type
 * the alias. The alias's commands run as this command's, before it is answered.
 */
static enum command_result	cmd_make_system_session_exec(struct command *,
				    struct command_item *);

/*
 * A verb of the sessions piece's noun session, which that piece lets roles
 * add (registry.c; ORD-23: make-system-session becomes a verb of session).
 */
const struct command_entry cmd_make_system_session_entry = {
	.piece = "roles",
	.noun = "session",
	.verb = "system",
	.name = "make-system-session",
	.alias = NULL,

	.args = "",
	.lower = 0,
	.upper = 0,
	.usage = "",

	.flags = 0,
	.exec = cmd_make_system_session_exec
};

static enum command_result
cmd_make_system_session_exec(__unused struct command *self,
    struct command_item *item)
{
	struct command_list	*list;
	char			*alias, *cause = NULL;

	if ((alias = command_alias("system-session")) == NULL) {
		command_error(item, "no program declares a system window");
		return (COMMAND_ERROR);
	}
	list = command_parse(alias, &cause);
	free(alias);
	if (list == NULL) {
		command_error(item, "the system session's commands: %s", cause);
		free(cause);
		return (COMMAND_ERROR);
	}
	/*
	 * Their own state: the request's answer is this command's (done), never
	 * one the alias's commands would give (new-window's).
	 */
	command_insert_after(item, list);
	command_list_free(list);
	return (COMMAND_NORMAL);
}
