/* $OpenBSD$ */

/*
 * Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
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
#include <ctype.h>
#include <fnmatch.h>
#endif
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

/*
 * Environment - manipulate a set of environment variables.
 */

RB_HEAD(environ, environ_entry);
static int environ_cmp(struct environ_entry *, struct environ_entry *);
RB_GENERATE_STATIC(environ, environ_entry, entry, environ_cmp);

static int
environ_cmp(struct environ_entry *envent1, struct environ_entry *envent2)
{
#ifdef _WIN32
	/*
	 * Windows variable names ignore case: the system's "Path" is the PATH
	 * tmux looks for, and a separate "PATH" left panes with an empty one.
	 */
	return (_stricmp(envent1->name, envent2->name));
#else
	return (strcmp(envent1->name, envent2->name));
#endif
}

/* Initialise the environment. */
struct environ *
environ_create(void)
{
	struct environ	*env;

	env = xcalloc(1, sizeof *env);
	RB_INIT(env);

	return (env);
}

/* Free an environment. */
void
environ_free(struct environ *env)
{
	struct environ_entry	*envent, *envent1;

	RB_FOREACH_SAFE(envent, environ, env, envent1) {
		RB_REMOVE(environ, env, envent);
		free(envent->name);
		free(envent->value);
		free(envent);
	}
	free(env);
}

struct environ_entry *
environ_first(struct environ *env)
{
	return (RB_MIN(environ, env));
}

struct environ_entry *
environ_next(struct environ_entry *envent)
{
	return (RB_NEXT(environ, env, envent));
}

/* Copy one environment into another. */
void
environ_copy(struct environ *srcenv, struct environ *dstenv)
{
	struct environ_entry	*envent;

	RB_FOREACH(envent, environ, srcenv) {
		if (envent->value == NULL)
			environ_clear(dstenv, envent->name);
		else {
			environ_set(dstenv, envent->name, envent->flags,
			    "%s", envent->value);
		}
	}
}

/* Find an environment variable. */
struct environ_entry *
environ_find(struct environ *env, const char *name)
{
	struct environ_entry	envent;

	envent.name = (char *) name;
	return (RB_FIND(environ, env, &envent));
}

/* Set an environment variable. */
void
environ_set(struct environ *env, const char *name, int flags, const char *fmt,
    ...)
{
	struct environ_entry	*envent;
	va_list			 ap;

	va_start(ap, fmt);
	if ((envent = environ_find(env, name)) != NULL) {
		envent->flags = flags;
		free(envent->value);
		xvasprintf(&envent->value, fmt, ap);
	} else {
		envent = xmalloc(sizeof *envent);
		envent->name = xstrdup(name);
		envent->flags = flags;
		xvasprintf(&envent->value, fmt, ap);
		RB_INSERT(environ, env, envent);
	}
	va_end(ap);
}

/* Clear an environment variable. */
void
environ_clear(struct environ *env, const char *name)
{
	struct environ_entry	*envent;

	if ((envent = environ_find(env, name)) != NULL) {
		free(envent->value);
		envent->value = NULL;
	} else {
		envent = xmalloc(sizeof *envent);
		envent->name = xstrdup(name);
		envent->flags = 0;
		envent->value = NULL;
		RB_INSERT(environ, env, envent);
	}
}

/* Set an environment variable from a NAME=VALUE string. */
void
environ_put(struct environ *env, const char *var, int flags)
{
	char	*name, *value;

	value = strchr(var, '=');
	if (value == NULL)
		return;
	value++;

	name = xstrdup(var);
	name[strcspn(name, "=")] = '\0';

	environ_set(env, name, flags, "%s", value);
	free(name);
}

/* Unset an environment variable. */
void
environ_unset(struct environ *env, const char *name)
{
	struct environ_entry	*envent;

	if ((envent = environ_find(env, name)) == NULL)
		return;
	RB_REMOVE(environ, env, envent);
	free(envent->name);
	free(envent->value);
	free(envent);
}

/*
 * What a program started from env would have for name, copied: NULL if it
 * would have none (absent, removed with -r, or hidden).
 */
static char *
environ_visible_copy(struct environ *env, const char *name)
{
	struct environ_entry	*envent;

	envent = environ_find(env, name);
	if (envent == NULL || envent->value == NULL ||
	    (envent->flags & ENVIRON_HIDDEN))
		return (NULL);
	return (xstrdup(envent->value));
}

/*
 * The one way the world's environments change (kb
 * ordos-environment-changed-event): set-environment, a client's
 * update-environment and a config file's VAR=value all go through here. how
 * is ENVIRON_CHANGE_SET (to value, with flags), ENVIRON_CHANGE_UNSET (-u) or
 * ENVIRON_CHANGE_REMOVE (-r). When env is one of the world's environments
 * (the global one or a session's) and what a program would start with for
 * name differs after, EVENT_ENVIRONMENT_CHANGED is raised
 * (requests tells every role that subscribed: EnvironmentChanged).
 * A set to the value it had, a hidden variable, and an environment that is no
 * session's yet (new-session's) tell nothing. Nor does anything before the
 * startup config has finished (cfg_finished): before any role or subscriber
 * exists, its assignments are the starting environment, numbered 0; a config
 * loaded later (source-file) tells like any other change.
 */
void
environ_change(struct environ *env, const char *name, int how, int flags,
    const char *value)
{
	struct session		*s = NULL, *loop;
	struct event_facts	 ef;
	char			*before, *after;

	if (env != global_environ) {
		RB_FOREACH(loop, sessions, &sessions) {
			if (loop->environ == env) {
				s = loop;
				break;
			}
		}
	}
	before = environ_visible_copy(env, name);
	switch (how) {
	case ENVIRON_CHANGE_SET:
		environ_set(env, name, flags, "%s", value);
		break;
	case ENVIRON_CHANGE_UNSET:
		environ_unset(env, name);
		break;
	case ENVIRON_CHANGE_REMOVE:
		environ_clear(env, name);
		break;
	}
	if (!cfg_finished || (env != global_environ && s == NULL)) {
		free(before);
		return;
	}
	after = environ_visible_copy(env, name);
	if ((before == NULL) != (after == NULL) ||
	    (before != NULL && strcmp(before, after) != 0)) {
		event_facts_init(&ef, EVENT_ENVIRONMENT_CHANGED);
		if (s != NULL)
			ef.session = s->id;
		ef.name = name;
		ef.text = after;
		event_raise(&ef);
	}
	free(after);
	free(before);
}

/* The piece numbering the changes (requests) answers the last one's number. */
static uint64_t	(*environment_number_fn)(void);

void
environment_number_register(uint64_t (*fn)(void))
{
	environment_number_fn = fn;
}

uint64_t
environment_number(void)
{
	if (environment_number_fn == NULL)
		return (0);
	return (environment_number_fn());
}

/* environ_change of a NAME=VALUE string (a config file's assignment). */
void
environ_change_put(struct environ *env, const char *var, int flags)
{
	char	*name, *value;

	value = strchr(var, '=');
	if (value == NULL)
		return;
	value++;

	name = xstrdup(var);
	name[strcspn(name, "=")] = '\0';

	environ_change(env, name, ENVIRON_CHANGE_SET, flags, value);
	free(name);
}

/* Copy variables from a destination into a source environment. */
void
environ_update(struct options *oo, struct environ *src, struct environ *dst)
{
	struct environ_entry		*envent;
	struct environ_entry		*envent1;
	struct options_entry		*o;
	struct options_array_item	*a;
	union options_value		*ov;
	int				 found;

	o = options_get(oo, "update-environment");
	if (o == NULL)
		return;
	a = options_array_first(o);
	while (a != NULL) {
		ov = options_array_item_value(a);
		found = 0;
		RB_FOREACH_SAFE(envent, environ, src, envent1) {
			if (fnmatch(ov->string, envent->name, 0) == 0) {
				environ_change(dst, envent->name,
				    ENVIRON_CHANGE_SET, 0, envent->value);
				found = 1;
			}
		}
		if (!found) {
			environ_change(dst, ov->string, ENVIRON_CHANGE_REMOVE,
			    0, NULL);
		}
		a = options_array_next(a);
	}
}

/* Push environment into the real environment - use after fork(). */
void
environ_push(struct environ *env)
{
	struct environ_entry	*envent;

	environ = xcalloc(1, sizeof *environ);
	RB_FOREACH(envent, environ, env) {
		if (envent->value != NULL &&
		    *envent->name != '\0' &&
		    (~envent->flags & ENVIRON_HIDDEN))
			setenv(envent->name, envent->value, 1);
	}
}

/* Log the environment. */
void
environ_log(struct environ *env, const char *fmt, ...)
{
	struct environ_entry	*envent;
	va_list			 ap;
	char			*prefix;

	va_start(ap, fmt);
	vasprintf(&prefix, fmt, ap);
	va_end(ap);

	RB_FOREACH(envent, environ, env) {
		if (envent->value != NULL && *envent->name != '\0') {
			log_debug("%s%s=%s", prefix, envent->name,
			    envent->value);
		}
	}

	free(prefix);
}

/*
 * Whether two PATH entries name one folder: as Windows compares them, without
 * case, and either separator, a trailing one ignored.
 */
static int
environ_same_folder(const char *a, size_t alen, const char *b, size_t blen)
{
	size_t	i;
	char	ca, cb;

	while (alen > 0 && (a[alen - 1] == '/' || a[alen - 1] == '\\'))
		alen--;
	while (blen > 0 && (b[blen - 1] == '/' || b[blen - 1] == '\\'))
		blen--;
	if (alen != blen)
		return (0);
	for (i = 0; i < alen; i++) {
		ca = a[i];
		cb = b[i];
#ifdef _WIN32
		if (ca == '\\')
			ca = '/';
		if (cb == '\\')
			cb = '/';
		ca = tolower((u_char)ca);
		cb = tolower((u_char)cb);
#endif
		if (ca != cb)
			return (0);
	}
	return (1);
}

/*
 * The world's own build first on a child's PATH: the folder its file is in,
 * the one #{world_file} names, so a program the world starts finds the world's
 * roles by name in the build that started it, never in an older build's
 * folder nor through the desktop's links to whatever build is installed
 * (ORD-23). It is done to each child, not to the global environment, so a move
 * needs nothing undone: the new build's sessions role puts its own folder
 * first, and an older build's folder later on a PATH (a caller's) is
 * shadowed. A child with no PATH is left without one.
 */
void
environ_world_path(struct environ *env)
{
	struct environ_entry	*ee;
	char			 self[4096], *dir, *cp, *path;
	const char		*entry, *end;
	size_t			 dirlen;
#ifdef _WIN32
	const char		 sep = ';';
#else
	const char		 sep = ':';
#endif

	ee = environ_find(env, "PATH");
	if (ee == NULL || ee->value == NULL)
		return;
	if (platform_self_path(self, sizeof self) != 0)
		return;
	dir = NULL;
	for (cp = self; *cp != '\0'; cp++) {
		if (*cp == '/' || *cp == '\\')
			dir = cp;
	}
	if (dir == NULL || dir == self)
		return;
	*dir = '\0';
	dirlen = strlen(self);

	path = xstrdup(self);
	for (entry = ee->value; *entry != '\0'; entry = end) {
		end = strchr(entry, sep);
		if (end == NULL)
			end = entry + strlen(entry);
		if (end != entry &&
		    !environ_same_folder(entry, end - entry, self, dirlen)) {
			cp = path;
			xasprintf(&path, "%s%c%.*s", cp, sep,
			    (int)(end - entry), entry);
			free(cp);
		}
		if (*end == sep)
			end++;
	}
	environ_set(env, "PATH", 0, "%s", path);
	free(path);
}

/* Create initial environment for new child. */
struct environ *
environ_for_session(struct session *s, int no_TERM)
{
	struct environ	*env;
	const char	*value;
	int		 idx;

	env = environ_create();
	environ_copy(global_environ, env);
	if (s != NULL)
		environ_copy(s->environ, env);

	if (!no_TERM) {
		value = options_get_string(global_options, "default-terminal");
		environ_set(env, "TERM", 0, "%s", value);
		environ_set(env, "TERM_PROGRAM", 0, "%s", "ordos");
		environ_set(env, "TERM_PROGRAM_VERSION", 0, "%s", getversion());
		environ_set(env, "COLORTERM", 0, "truecolor");
	}

#ifdef HAVE_SYSTEMD
	environ_clear(env, "LISTEN_PID");
	environ_clear(env, "LISTEN_FDS");
	environ_clear(env, "LISTEN_FDNAMES");
#endif

	if (s != NULL)
		idx = s->id;
	else
		idx = -1;
	environ_set(env, "ORDOS", 0, "%s,%ld,%d", socket_path, (long)getpid(),
	    idx);
	/*
	 * Which of the world's environments this is: the number of its last
	 * change, from which the program can subscribe to the ones after
	 * (Subscribe.environment_after), none missed and none twice.
	 */
	environ_set(env, "ORDOS_ENVIRONMENT", 0, "%llu",
	    (unsigned long long)environment_number());

	environ_world_path(env);

	return (env);
}
