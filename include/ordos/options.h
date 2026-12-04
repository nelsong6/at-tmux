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
 * options.h: options a piece adds to the table, and reading and setting
 * options and the environment by scope and number (docs/split/interfaces.md
 * 2.2 and 3.3).
 */

#ifndef ORDOS_OPTIONS_H
#define ORDOS_OPTIONS_H

#include "ordos/base.h"

/* An option's kind; the values are the core's own. */
enum option_type {
	OPTION_STRING,
	OPTION_NUMBER,
	OPTION_KEY,
	OPTION_COLOUR,
	OPTION_FLAG,
	OPTION_CHOICE,
	OPTION_COMMAND
};

/* Where an option lives (an entry's scope may hold several). */
#define OPTION_SERVER 0x1
#define OPTION_SESSION 0x2
#define OPTION_TAB 0x4
#define OPTION_PANE 0x8

#define OPTION_IS_ARRAY 0x1
#define OPTION_IS_HOOK 0x2
#define OPTION_IS_STYLE 0x4

/* The same fields, in the same order, as the core's table entries. */
struct option_entry {
	const char		 *name;
	const char		 *alternative_name;
	enum option_type	  type;
	int			  scope;
	int			  flags;

	unsigned int		  minimum;
	unsigned int		  maximum;
	const char		**choices;

	const char		 *default_str;
	long long		  default_num;
	const char		**default_arr;

	const char		 *separator;
	const char		 *pattern;

	const char		 *text;
	const char		 *unit;
};

/*
 * Add a piece's options to the table, before the configuration is read; the
 * entries are kept, not copied. A name already in the table is fatal.
 */
void	option_table_register(const struct option_entry *, unsigned int);

struct format_typed;
/*
 * Where the options an option-changed event names are: their OPTION_* scope
 * and owner (ORDOS_NONE for a global one); -1 if nothing owns them.
 */
int		 option_where(const void *, int *, unsigned int *,
		     unsigned int *, unsigned int *);
/* An option's value there, typed: 1, or 0 when it has none of its own. */
int		 option_typed(const void *, const char *, struct format_typed *);

/* A server option as text, or NULL if unset; set; remove. */
const char	*option_server_get(const char *);
void		 option_server_set(const char *, const char *);
void		 option_server_remove(const char *);

/* A server option's number (a flag or number option). */
long long	option_server_number(const char *);

/*
 * A server option's array item, or NULL; set one: 0, 1 for no such option, or -1
 * with *cause set.
 */
const char	*option_server_array_get(const char *, unsigned int);
int		 option_server_array_set(const char *, unsigned int,
		     const char *, char **);

/* The global session options (set -g), as the server's above. */
const char	*option_session_get(const char *);
void		 option_session_set(const char *, const char *);
void		 option_session_remove(const char *);

/*
 * The tab option holding the ambience effect drawn behind a tab (ATT-43):
 * dealt by the window link, saved and restored with the session set.
 */
#define AMBIENCE_EFFECT_OPTION "@ambience-effect"

/* A tab's own option as text, or NULL if it has none of its own; set one. */
const char	*option_tab_get(unsigned int, const char *);
void		 option_tab_set(unsigned int, const char *, const char *);
/*
 * A pane's own option, NULL when the pane has none; a pane's number option as
 * it applies there (inherited), and setting it.
 */
const char	*option_pane_get(unsigned int, const char *);
long long	 option_pane_number(unsigned int, const char *);
void		 option_pane_set_number(unsigned int, const char *, long long);

/*
 * An option as EVENT_OPTION_DEFAULT gives it (data): its name; set it from
 * text, or one item of its array: 0, or -1 with *cause set.
 */
const char	*option_entry_name(const void *);
int		 option_entry_set(const void *, const char *, char **);
int		 option_entry_array_set(const void *, unsigned int, const char *,
		     char **);

/*
 * An environment (the core's): the one a program with no session starts with
 * (the global environment, TERM and the like included), a NAME=value put in
 * it, a variable set, made the process's own (in a child, before exec), freed;
 * and on Windows as a CreateProcess block (freed by the caller).
 */
struct environment;
struct environment *environment_for_session(unsigned int);
void		 environment_put(struct environment *, const char *);
void		 environment_set(struct environment *, const char *,
		     const char *);
void		 environment_push(struct environment *);
void		 environment_free(struct environment *);
char		*environment_block(struct environment *);

/*
 * The number of the world's last environment change, which every program it
 * starts is given (ORDOS_ENVIRONMENT): the piece that numbers the changes
 * (requests, which tells them as EnvironmentChanged) answers it; 0 with none
 * registered.
 */
void		 environment_number_register(uint64_t (*)(void));
uint64_t	 environment_number(void);

#endif /* ORDOS_OPTIONS_H */
