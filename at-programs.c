/*
 * The programs at keeps running, as each app declares its own (AHT-231).
 *
 * home-sync declared them all and composed programs.conf from them: the
 * system-session alias and @at-programs-start (AHT-193). Each app now declares
 * its own in its manifest, and at-update writes them, one file an app, into
 * programs.d beside programs.conf: a line of JSON for each program, every field
 * present,
 *
 *	{"name":"alerts","entry":"C:\\...\\alerts.exe","args":["view"],
 *	 "place":"system-window","whole":true,"keep":false,"order":3,
 *	 "serves":[],"restart":[]}
 *
 * and this composes from every app's file what home-sync composed
 * (at-home-tools programs_windows.go, programsConf): system-session from the
 * whole system-window programs, by order then name, the first as new-session,
 * each window marked @<name>-window and relaunched on Enter; and
 * @at-programs-start, a run-shell -b for each at-background program.
 *
 * While home-sync still writes programs.conf both are read, and a program
 * declared in programs.d replaces programs.conf's of the same name. A window
 * of programs.conf's keeps its place there as its order. programs.conf's
 * starts carry no names, so one is the same program when it runs the same file
 * with the same first argument, which is how home-sync tells a running copy.
 * @session-set-ready-file is programs.conf's alone. With nothing declared in
 * programs.d, what programs.conf set is left as it is.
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

#include "tmux.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#endif

#define AT_PROGRAMS_ALIAS 112
#define AT_PROGRAMS_SOCKET "{socket}"
#define AT_PROGRAMS_FILE_MAX (1024 * 1024)

/* What home-sync writes around system-session's windows. */
#define AT_ALIAS_HEAD \
	"system-session=if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { "
#define AT_ALIAS_TAIL " ; set -t system bell-action none }"
#define AT_ALIAS_FIRST "new-session -d -s system -n "
#define AT_ALIAS_NEXT "new-window -d -M "
#define AT_ALIAS_NEXT_OPTIONS " -t system: -o remain-on-exit=relaunch "
#define AT_START_HEAD "run-shell -b 'call "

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
	"restart"
};

/* One line of a programs.d file as a program, or NULL and why not. */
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

/* The folder at-update writes, or the one ORDOS_PROGRAMS_D names instead. */
static char *
at_programs_dir(void)
{
	const char	*dir = getenv("ORDOS_PROGRAMS_D"), *base;
	char		*path;

	if (dir != NULL && *dir != '\0')
		return (xstrdup(dir));
#ifdef _WIN32
	if ((base = getenv("LOCALAPPDATA")) == NULL || *base == '\0')
		return (NULL);
	xasprintf(&path, "%s/at-home/programs.d", base);
#else
	if ((base = getenv("HOME")) == NULL || *base == '\0')
		return (NULL);
	xasprintf(&path, "%s/.local/share/at-home/programs.d", base);
#endif
	return (path);
}

static int
at_names_cmp(const void *a, const void *b)
{
	return (strcmp(*(char *const *)a, *(char *const *)b));
}

/* The .conf files in dir, by name. */
static char **
at_programs_files(const char *dir, u_int *n)
{
	char		**files = NULL;
	const char	 *name;
	size_t		  len;
#ifdef _WIN32
	WIN32_FIND_DATAA  data;
	HANDLE		  search;
	char		 *pattern;

	*n = 0;
	xasprintf(&pattern, "%s/*.conf", dir);
	search = FindFirstFileA(pattern, &data);
	free(pattern);
	if (search == INVALID_HANDLE_VALUE)
		return (NULL);
	do {
		name = data.cFileName;
		if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
#else
	DIR		 *d;
	struct dirent	 *entry;

	*n = 0;
	if ((d = opendir(dir)) == NULL)
		return (NULL);
	while ((entry = readdir(d)) != NULL) {
		name = entry->d_name;
#endif
		len = strlen(name);
		if (len <= 5 || strcmp(name + len - 5, ".conf") != 0)
			continue;
		files = xreallocarray(files, *n + 1, sizeof *files);
		files[(*n)++] = xstrdup(name);
#ifdef _WIN32
	} while (FindNextFileA(search, &data));
	FindClose(search);
#else
	}
	closedir(d);
#endif
	if (*n > 1)
		qsort(files, *n, sizeof *files, at_names_cmp);
	return (files);
}

/*
 * Every program declared in programs.d. A line that can't be taken is passed
 * over and said in the server's messages: one app's mistake costs only its
 * own program.
 */
static void
at_programs_read(struct at_programs *ps)
{
	struct at_program	 *p;
	char			 *dir, **files, *path, *buf, *line, *next;
	char			 *why;
	u_int			  nfiles, i, number;
	size_t			  size;
	FILE			 *f;

	if ((dir = at_programs_dir()) == NULL)
		return;
	files = at_programs_files(dir, &nfiles);
	for (i = 0; i < nfiles; i++) {
		xasprintf(&path, "%s/%s", dir, files[i]);
		f = fopen(path, "rb");
		free(path);
		if (f == NULL) {
			server_add_message("programs.d: %s can't be read",
			    files[i]);
			continue;
		}
		buf = xmalloc(AT_PROGRAMS_FILE_MAX + 1);
		size = fread(buf, 1, AT_PROGRAMS_FILE_MAX, f);
		fclose(f);
		buf[size] = '\0';
		if (strlen(buf) != size) {
			server_add_message("programs.d: %s isn't text",
			    files[i]);
			free(buf);
			continue;
		}

		number = 0;
		for (line = buf; line != NULL; line = next) {
			if ((next = strchr(line, '\n')) != NULL)
				*next++ = '\0';
			number++;
			if (line[strspn(line, " \t\r")] == '\0')
				continue;
			if ((p = at_program_parse(line, &why)) == NULL) {
				server_add_message("programs.d: %s line %u "
				    "skipped: %s", files[i], number, why);
				free(why);
				continue;
			}
			if (at_programs_find(ps, p->name) != NULL) {
				server_add_message("programs.d: %s line %u "
				    "skipped: %s is already declared",
				    files[i], number, p->name);
				at_program_free(p);
				continue;
			}
			at_programs_add(ps, p);
		}
		free(buf);
	}
	at_strings_free(files, nfiles);
	free(dir);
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

/*
 * A background program's start: through cmd.exe, run-shell's shell, where
 * call keeps a quoted path whole whatever follows it. run-shell fills in the
 * server's socket itself.
 */
static char *
at_program_start(struct at_program *p)
{
	char	*line = at_program_line(p, "#{socket_path}"), *start;

	xasprintf(&start, AT_START_HEAD "%s'", line);
	free(line);
	return (start);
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

static const char *
at_option_index(const char *name, u_int idx)
{
	struct options_entry	*o;
	union options_value	*ov;

	if ((o = options_get_only(global_options, name)) == NULL ||
	    (ov = options_array_get(o, idx)) == NULL)
		return (NULL);
	return (ov->string);
}

static void
at_option_set_index(const char *name, u_int idx, const char *value)
{
	struct options_entry	*o;
	char			*cause = NULL;

	if ((o = options_get(global_options, name)) == NULL)
		return;
	if (options_array_set(o, idx, value, 0, &cause) != 0) {
		server_add_message("programs.d: %s[%u]: %s", name, idx, cause);
		free(cause);
	}
}

/*
 * The windows of programs.conf's system-session that programs.d doesn't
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
	size_t			  head = strlen(AT_ALIAS_HEAD);
	size_t			  tail = strlen(AT_ALIAS_TAIL), len;
	u_int			  nparts, i, place = 0;

	if (alias == NULL)
		return;
	len = strlen(alias);
	if (len < head + tail || strncmp(alias, AT_ALIAS_HEAD, head) != 0 ||
	    strcmp(alias + len - tail, AT_ALIAS_TAIL) != 0) {
		server_add_message("programs.d: programs.conf's system-session "
		    "isn't in home-sync's form, so its windows are left out");
		return;
	}
	body = xstrndup(alias + head, len - head - tail);
	parts = at_split(body, &nparts);
	for (i = 0; i < nparts; i++) {
		cp = parts[i];
		if (strncmp(cp, AT_ALIAS_FIRST, strlen(AT_ALIAS_FIRST)) == 0) {
			cp += strlen(AT_ALIAS_FIRST);
			if ((end = strchr(cp, ' ')) == NULL)
				continue;
			p = xcalloc(1, sizeof *p);
			p->name = xstrndup(cp, end - cp);
			p->words = xstrdup(end + 1);
		} else if (strncmp(cp, AT_ALIAS_NEXT,
		    strlen(AT_ALIAS_NEXT)) == 0) {
			cp += strlen(AT_ALIAS_NEXT);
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

/* Is this start of programs.conf's a program programs.d declares? */
static int
at_programs_conf_start_declared(struct at_programs *declared, const char *start)
{
	struct at_program	*p;
	const char		*cp = start;
	char			*file, *first;
	u_int			 i;
	int			 found = 0;

	if (strncmp(cp, AT_START_HEAD, strlen(AT_START_HEAD)) != 0)
		return (0);
	cp += strlen(AT_START_HEAD);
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
	const char		*socket = socket_path;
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
			at_cat(&values[0], AT_ALIAS_FIRST "%s %s ; set -w -t "
			    "system:%s @%s-window 1 ; set -w -t system:%s "
			    "remain-on-exit relaunch", p->name, words, p->name,
			    p->name, p->name);
		} else {
			at_cat(&values[0], " ; " AT_ALIAS_NEXT "%s"
			    AT_ALIAS_NEXT_OPTIONS "%s", p->name, words);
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

#ifdef _WIN32
typedef LONG (NTAPI *at_nt_query_fn)(HANDLE, ULONG, PVOID, ULONG, PULONG);
struct at_unicode_string {
	USHORT	 length;	/* in bytes */
	USHORT	 size;
	PWSTR	 buffer;
};

static char *
at_from_wide(const WCHAR *w)
{
	int	 n;
	char	*s;

	n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
	if (n <= 0)
		return (xstrdup(""));
	s = xmalloc(n);
	WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
	return (s);
}

/* A process's arguments, or NULL if they can't be read. */
static char **
at_process_args(DWORD pid, int *argc)
{
	static at_nt_query_fn		 query;
	struct at_unicode_string	*us;
	HANDLE				 h;
	ULONG				 size = 0;
	void				*buf = NULL;
	WCHAR				*line, **wide;
	char				**argv = NULL;
	int				 i;

	if (query == NULL) {
		query = (at_nt_query_fn)(void *)GetProcAddress(
		    GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
		if (query == NULL)
			return (NULL);
	}
	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h == NULL)
		return (NULL);
	/* 60 is ProcessCommandLineInformation; the first call says how big. */
	query(h, 60, NULL, 0, &size);
	if (size != 0) {
		buf = xcalloc(1, size);
		if (query(h, 60, buf, size, &size) != 0) {
			free(buf);
			buf = NULL;
		}
	}
	CloseHandle(h);
	if (buf == NULL)
		return (NULL);

	us = buf;
	line = xcalloc(us->length / sizeof *line + 1, sizeof *line);
	memcpy(line, us->buffer, us->length);
	free(buf);
	wide = CommandLineToArgvW(line, argc);
	free(line);
	if (wide == NULL)
		return (NULL);
	argv = xcalloc(*argc + 1, sizeof *argv);
	for (i = 0; i < *argc; i++)
		argv[i] = at_from_wide(wide[i]);
	LocalFree(wide);
	return (argv);
}

/*
 * Is a copy of this background program running for this server? As home-sync
 * tells one: a process of the entry's file whose first argument is the one it
 * serves with (serves, else args), and, when its arguments name the socket,
 * one that names this server's; a program that doesn't is one for the PC.
 */
static int
at_program_running(struct at_program *p)
{
	PROCESSENTRY32W	 pe;
	HANDLE		 snap;
	WCHAR		 file[MAX_PATH];
	char		**want = p->nserves != 0 ? p->serves : p->args;
	char		**argv, *first = NULL, *socket = NULL;
	u_int		 nwant = p->nserves != 0 ? p->nserves : p->nargs, i;
	int		 argc, j, found = 0, has;

	if (MultiByteToWideChar(CP_UTF8, 0, at_base(p->entry), -1, file,
	    nitems(file)) == 0)
		return (1);
	if (nwant != 0)
		first = at_fill_socket(want[0], socket_path);
	for (i = 0; i < p->nargs && socket == NULL; i++) {
		if (strstr(p->args[i], AT_PROGRAMS_SOCKET) != NULL)
			socket = at_fill_socket(p->args[i], socket_path);
	}

	snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) {
		free(first);
		free(socket);
		return (1);	/* can't tell: start nothing */
	}
	pe.dwSize = sizeof pe;
	for (BOOL ok = Process32FirstW(snap, &pe); ok && !found;
	    ok = Process32NextW(snap, &pe)) {
		if (_wcsicmp(pe.szExeFile, file) != 0)
			continue;
		argv = at_process_args(pe.th32ProcessID, &argc);
		if (argv == NULL)
			continue;
		found = first == NULL ||
		    (argc > 1 && strcmp(argv[1], first) == 0);
		if (found && socket != NULL) {
			has = 0;
			for (j = 1; j < argc && !has; j++)
				has = strcmp(argv[j], socket) == 0;
			found = has;
		}
		at_strings_free(argv, argc);
	}
	CloseHandle(snap);
	free(first);
	free(socket);
	return (found);
}
#else
/* No process table read here: nothing is started again. */
static int
at_program_running(__unused struct at_program *p)
{
	return (1);
}
#endif

/* Set @at-programs-start, and start what should be running and isn't. */
static void
at_programs_set_starts(struct at_programs *declared, int started)
{
	struct at_programs	 background = { NULL, 0 };
	struct at_program	*p;
	const char		*conf = "";
	char			*starts = NULL, *start, **parts, *error;
	u_int			 nparts, i;

	if (options_get_only(global_s_options, "@at-programs-start") != NULL) {
		conf = options_get_string(global_s_options,
		    "@at-programs-start");
	}
	if (*conf != '\0') {
		parts = at_split(conf, &nparts);
		for (i = 0; i < nparts; i++) {
			if (at_programs_conf_start_declared(declared, parts[i]))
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
		if (started && p->keep && !at_program_running(p)) {
			server_add_message("programs.d: started %s: it was not "
			    "running", p->name);
			if (cmd_parse_and_append(start, NULL, NULL, NULL,
			    &error) == CMD_PARSE_ERROR) {
				server_add_message("programs.d: %s: %s",
				    p->name, error);
				free(error);
			}
		}
		free(start);
	}
	free(background.list);

	options_set_string(global_s_options, "@at-programs-start", 0, "%s",
	    starts == NULL ? "" : starts);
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
	struct options_entry	*o;
	char			*values[nitems(at_alias_options)] = { NULL };

	at_alias_values(values);
	o = options_get_only(global_s_options, "@at-programs-start");
	if (o != NULL)
		options_remove_or_default(o, -1, NULL);
}

/* Is this file a programs.conf, wherever it is? */
int
at_programs_conf(const char *path)
{
	return (strcmp(at_base(path), "programs.conf") == 0);
}

/*
 * Queued after a programs.conf has been sourced: what programs.d declares,
 * over what programs.conf just set. Each half is touched only where
 * programs.d has something to say, so with nothing declared what programs.conf
 * set stands as it is.
 */
enum cmd_retval
at_programs_compose(__unused struct cmdq_item *item, __unused void *data)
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
		if (options_get_only(global_s_options,
		    "@at-programs-started") != NULL) {
			started = *options_get_string(global_s_options,
			    "@at-programs-started") != '\0';
		}
		at_programs_set_starts(&declared, started);
	}

	at_programs_free(&declared);
	return (CMD_RETURN_NORMAL);
}

/*
 * make-system-session: the system session made whole, as the system-session
 * alias this file composes from the declared programs does (gap d of ATT-55):
 * created with every system window, in order, when it isn't there. A tool asks
 * for it with a typed request, which no alias can be; a person may still type
 * the alias. The alias's commands run as this command's, before it is answered.
 */
static enum cmd_retval	cmd_make_system_session_exec(struct cmd *,
			    struct cmdq_item *);

const struct cmd_entry cmd_make_system_session_entry = {
	.name = "make-system-session",
	.alias = NULL,

	.args = { "", 0, 0, NULL },
	.usage = "",

	.flags = 0,
	.exec = cmd_make_system_session_exec
};

static enum cmd_retval
cmd_make_system_session_exec(__unused struct cmd *self,
    struct cmdq_item *item)
{
	struct cmd_parse_result	*pr;
	struct cmdq_state	*state;
	char			*alias;

	if ((alias = cmd_get_alias("system-session")) == NULL) {
		cmdq_error(item, "no program declares a system window");
		return (CMD_RETURN_ERROR);
	}
	pr = cmd_parse_from_string(alias, NULL);
	free(alias);
	if (pr->status != CMD_PARSE_SUCCESS) {
		cmdq_error(item, "the system session's commands: %s", pr->error);
		free(pr->error);
		return (CMD_RETURN_ERROR);
	}
	/*
	 * Their own state: the request's answer is this command's (done), never
	 * one the alias's commands would give (new-window's).
	 */
	state = cmdq_new_state(cmdq_get_current(item), NULL, 0);
	cmdq_insert_after(item, cmdq_get_command(pr->cmdlist, state));
	cmdq_free_state(state);
	cmd_list_free(pr->cmdlist);
	return (CMD_RETURN_NORMAL);
}
