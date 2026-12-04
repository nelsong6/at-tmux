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
 * command.h: commands a piece adds, and what a command asks of the queue
 * that runs it (docs/split/interfaces.md 2.2, 3.1 and 3.7).
 *
 * A piece registers each command once at start (command_register). An entry
 * names its noun and verb (kb ordos-command-names: "role" "start"), by which
 * it is typed (role start), and today's name and alias, by which it is also
 * found until the old names go (ORD-23).
 *
 * A noun belongs to the piece that registers it first; another piece's verb
 * under it is refused, unless the noun is shared (command_noun_share). The
 * core's own nouns (pane, tab, session and the rest) are the sessions
 * piece's, and ordos is shared.
 */

#ifndef ORDOS_COMMAND_H
#define ORDOS_COMMAND_H

#include "ordos/base.h"

/* A command as parsed, and the queue item running it; both the core's. */
struct command;
struct command_item;

/* What a command's exec returns; the values are the core's own. */
enum command_result {
	COMMAND_ERROR = -1,
	COMMAND_NORMAL = 0,
	COMMAND_WAIT,
	COMMAND_STOP
};

/* What a command's -t or -s names. */
enum command_find {
	COMMAND_FIND_PANE,
	COMMAND_FIND_TAB,
	COMMAND_FIND_SESSION
};
#define COMMAND_FIND_PREFER_UNATTACHED 0x1
#define COMMAND_FIND_QUIET 0x2
#define COMMAND_FIND_TAB_INDEX 0x4
#define COMMAND_FIND_DEFAULT_MARKED 0x8
#define COMMAND_FIND_EXACT_SESSION 0x10
#define COMMAND_FIND_EXACT_TAB 0x20
#define COMMAND_FIND_CANFAIL 0x40

struct command_flag {
	char			 flag;	/* 't', 's', or 0 for none */
	enum command_find	 type;
	int			 flags;	/* COMMAND_FIND_* */
};

/* Entry flags; the values are the core's own. */
#define COMMAND_STARTSERVER 0x1
#define COMMAND_READONLY 0x2
#define COMMAND_AFTERHOOK 0x4
#define COMMAND_CLIENT_CFLAG 0x8
#define COMMAND_CLIENT_TFLAG 0x10
#define COMMAND_CLIENT_CANFAIL 0x20
#define COMMAND_WAITS_RESTORE 0x40

struct command_entry {
	const char		*piece;	/* "roles": who registers it */
	const char		*noun;	/* "role" */
	const char		*verb;	/* "start" */
	const char		*name;	/* today's name, "start-program" */
	const char		*alias;	/* today's alias, or NULL */

	const char		*args;	/* getopt-style flags, as tmux's */
	int			 lower;	/* fewest words after the flags */
	int			 upper;	/* most, -1 for any */
	const char		*usage;

	struct command_flag	 source;
	struct command_flag	 target;
	int			 flags;	/* COMMAND_* */

	enum command_result	 (*exec)(struct command *, struct command_item *);
};

/*
 * Add a command. Refused (fatal at start, which is a build fault) when its
 * name, alias or noun and verb are taken, or its noun belongs to another piece
 * and is not shared.
 */
void	command_register(const struct command_entry *);
/* Let any piece add verbs under this noun. */
void	command_noun_share(const char *);
/* The piece owning a noun, or NULL. */
const char *command_noun_owner(const char *);

/*
 * The command gate (3.7): asked before a command from a client below the
 * server's integrity level runs, and before such a command sets an option.
 * Returns 0 to allow, or -1 with *cause set (freed by the core). One gate; a
 * second command_gate_set replaces it. server-low.c's rules are the gate.
 */
struct command_gate {
	int	(*command)(struct command *, char **cause);
	int	(*option)(const char *name, int index, const char *value,
		    char **cause);
};
void	command_gate_set(const struct command_gate *);

/* A command list and a queue state, both the core's. */
struct command_list;
struct command_state;

/* A queue state for commands a piece queues for a client. */
struct command_state *command_state_new(void);
void	command_state_free(struct command_state *);
struct answer_sink;
/* Commands queued with this state fill their answers through the sink. */
void	command_state_set_sink(struct command_state *,
	    const struct answer_sink *, void *);

/* Queue a list's commands for a client (they are copied). */
void	command_queue_list(unsigned int, struct command_list *,
	    struct command_state *);
void	command_list_free(struct command_list *);
/* Queue a function for a client, after what is queued; name is its log's. */
typedef enum command_result (*command_callback)(struct command_item *,
	    void *);
void	command_queue_callback(unsigned int, const char *, command_callback,
	    void *);
/* Drop a client's commands not yet run: 1 if some still run. */
int	command_queue_drop(unsigned int);
/* Whether a client's queue is empty. */
int	command_queue_empty(unsigned int);
/* Run what a client has queued: how many ran. */
unsigned int command_queue_next(unsigned int);

/*
 * Wait on a wait-for channel (signal or, with lock, its lock) without holding
 * a queue: 1 if no wait is needed, else 0 and the callback is called with 1
 * when signalled or locked, 0 when the server ends. Cancel by its data.
 */
int	channel_wait(const char *, int, void (*)(void *, int), void *);
void	channel_wait_cancel(void *);

/* Whether the command was given this flag. */
int	command_has(struct command *, unsigned char);
/* Print a line of the command's output. */
void	command_print(struct command_item *, const char *, ...)
	    ORDOS_PRINTF(2, 3);
/* Fail the command with this error (its answer's, or the client's). */
void	command_error(struct command_item *, const char *, ...)
	    ORDOS_PRINTF(2, 3);

/*
 * A command's arguments: a flag's value (the last given), or NULL; the words
 * after the flags, by index, or NULL; how many there are; a flag's value as a
 * number between the bounds, or 0 with *cause set (freed by the caller); and
 * the words as a program's (a copy, freed with words_free).
 */
const char	*command_args_get(struct command *, unsigned char);
/* Whether a flag was given (a flag that takes no value). */
int		 command_args_has(struct command *, unsigned char);
const char	*command_args_string(struct command *, unsigned int);
unsigned int	 command_args_count(struct command *);
long long	 command_args_strtonum(struct command *, unsigned char,
		     long long, long long, char **);
void		 command_args_vector(struct command *, int *, char ***);
/* Each value of a flag given more than once, in order, as text. */
struct command_value;
struct command_value *command_args_first_value(struct command *,
		     unsigned char);
struct command_value *command_args_next_value(struct command_value *);
/* A value's text, or NULL when it is commands ({ ... }), not text. */
const char	*command_value_string(struct command_value *);

/*
 * A command built from its words, as the language's glue builds one: its
 * name's words (pane, split), its flags and arguments, each text or commands.
 * _add_commands takes the caller's reference to the list.
 */
struct command_values;
struct command_values *command_values_new(void);
void		 command_values_add(struct command_values *, const char *);
void		 command_values_add_commands(struct command_values *,
		     struct command_list *);
void		 command_values_free(struct command_values *);
/*
 * The command the words make, found by its first words as a person's typed
 * command is, or NULL with *cause set (freed by the caller). The values stay
 * the caller's.
 */
struct command	*command_parse_values(struct command_values *, char **);
/* A hook's event fills this argument with one of its fields. */
void		 command_add_event_arg(struct command *, unsigned int,
		     const char *);
/* The name a command is spoken by: "pane split", "bar toggle session". */
const char	*command_spoken(struct command *);
struct command_list *command_list_new(void);
/* Add a command to a list, which takes it. */
void		 command_list_append(struct command_list *, struct command *);

/* The client a queue item runs for, or ORDOS_NONE. */
unsigned int	 command_item_client(struct command_item *);
/* The session a command's target names, or ORDOS_NONE. */
unsigned int	 command_target_session(struct command_item *);
/* A command that waited (COMMAND_WAIT) goes on. */
void		 command_continue(struct command_item *);

/*
 * Parse a command line into a list (freed with command_list_free), or NULL
 * with *cause set (freed by the caller).
 */
struct command_list *command_parse(const char *, char **);
/* The same from a command's words, each an argument as it is. */
struct command_list *command_parse_words(int, char **, char **);
/* Queue an error for a client, as a command that fails with it. */
void		 command_queue_error(unsigned int, const char *);
/* A queue state for a client below the server's integrity level. */
struct command_state *command_state_new_low_trust(void);
/*
 * Run a list's commands right after this item, with its target as theirs (a
 * command running the commands an alias stands for).
 */
void		 command_insert_after(struct command_item *,
		     struct command_list *);
/* What a command alias (command-alias) stands for (freed by the caller), or NULL. */
char		*command_alias(const char *);

#endif /* ORDOS_COMMAND_H */
