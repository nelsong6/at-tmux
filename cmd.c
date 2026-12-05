/* $OpenBSD$ */

/*
 * Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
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
#include <sys/time.h>
#endif

#ifndef _WIN32
#include <fnmatch.h>
#include <pwd.h>
#endif
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

extern const struct cmd_entry cmd_adopt_pane_entry;
extern const struct cmd_entry cmd_attach_session_entry;
extern const struct cmd_entry cmd_bind_key_entry;
extern const struct cmd_entry cmd_break_pane_entry;
extern const struct cmd_entry cmd_capture_pane_entry;
extern const struct cmd_entry cmd_choose_buffer_entry;
extern const struct cmd_entry cmd_choose_client_entry;
extern const struct cmd_entry cmd_choose_tree_entry;
extern const struct cmd_entry cmd_clear_history_entry;
extern const struct cmd_entry cmd_clear_prompt_history_entry;
extern const struct cmd_entry cmd_clock_mode_entry;
extern const struct cmd_entry cmd_close_pane_entry;
extern const struct cmd_entry cmd_close_session_entry;
extern const struct cmd_entry cmd_close_window_entry;
extern const struct cmd_entry cmd_command_prompt_entry;
extern const struct cmd_entry cmd_confirm_before_entry;
extern const struct cmd_entry cmd_copy_mode_entry;
extern const struct cmd_entry cmd_copy_session_name_entry;
extern const struct cmd_entry cmd_copy_window_name_entry;
extern const struct cmd_entry cmd_customize_mode_entry;
extern const struct cmd_entry cmd_delete_buffer_entry;
extern const struct cmd_entry cmd_detach_client_entry;
extern const struct cmd_entry cmd_display_menu_entry;
extern const struct cmd_entry cmd_display_message_entry;
extern const struct cmd_entry cmd_display_palette_entry;
extern const struct cmd_entry cmd_display_picker_entry;
extern const struct cmd_entry cmd_display_popup_entry;
extern const struct cmd_entry cmd_display_panes_entry;
extern const struct cmd_entry cmd_export_pane_entry;
extern const struct cmd_entry cmd_find_window_entry;
extern const struct cmd_entry cmd_has_session_entry;
extern const struct cmd_entry cmd_if_shell_entry;
extern const struct cmd_entry cmd_join_pane_entry;
extern const struct cmd_entry cmd_kill_pane_entry;
extern const struct cmd_entry cmd_kill_server_entry;
extern const struct cmd_entry cmd_kill_session_entry;
extern const struct cmd_entry cmd_kill_window_entry;
extern const struct cmd_entry cmd_last_pane_entry;
extern const struct cmd_entry cmd_last_window_entry;
extern const struct cmd_entry cmd_link_window_entry;
extern const struct cmd_entry cmd_list_buffers_entry;
extern const struct cmd_entry cmd_list_clients_entry;
extern const struct cmd_entry cmd_list_commands_entry;
extern const struct cmd_entry cmd_list_keys_entry;
extern const struct cmd_entry cmd_list_panes_entry;
extern const struct cmd_entry cmd_list_sessions_entry;
extern const struct cmd_entry cmd_list_windows_entry;
extern const struct cmd_entry cmd_load_buffer_entry;
extern const struct cmd_entry cmd_lock_client_entry;
extern const struct cmd_entry cmd_lock_server_entry;
extern const struct cmd_entry cmd_play_sound_entry;
extern const struct cmd_entry cmd_lock_session_entry;
extern const struct cmd_entry cmd_move_pane_entry;
extern const struct cmd_entry cmd_move_window_entry;
extern const struct cmd_entry cmd_new_session_entry;
extern const struct cmd_entry cmd_new_window_entry;
extern const struct cmd_entry cmd_next_layout_entry;
extern const struct cmd_entry cmd_next_window_entry;
extern const struct cmd_entry cmd_paste_buffer_entry;
extern const struct cmd_entry cmd_pipe_pane_entry;
extern const struct cmd_entry cmd_previous_layout_entry;
extern const struct cmd_entry cmd_previous_window_entry;
extern const struct cmd_entry cmd_refresh_client_entry;
extern const struct cmd_entry cmd_rename_session_entry;
extern const struct cmd_entry cmd_reorder_session_entry;
extern const struct cmd_entry cmd_rename_window_entry;
extern const struct cmd_entry cmd_reopen_window_entry;
extern const struct cmd_entry cmd_restore_set_entry;
extern const struct cmd_entry cmd_resize_pane_entry;
extern const struct cmd_entry cmd_resize_window_entry;
extern const struct cmd_entry cmd_respawn_pane_entry;
extern const struct cmd_entry cmd_respawn_window_entry;
extern const struct cmd_entry cmd_rotate_window_entry;
extern const struct cmd_entry cmd_run_shell_entry;
extern const struct cmd_entry cmd_save_buffer_entry;
extern const struct cmd_entry cmd_select_layout_entry;
extern const struct cmd_entry cmd_select_pane_entry;
extern const struct cmd_entry cmd_select_window_entry;
extern const struct cmd_entry cmd_send_keys_entry;
extern const struct cmd_entry cmd_send_prefix_entry;
extern const struct cmd_entry cmd_server_access_entry;
extern const struct cmd_entry cmd_set_buffer_entry;
extern const struct cmd_entry cmd_set_environment_entry;
extern const struct cmd_entry cmd_set_hook_entry;
extern const struct cmd_entry cmd_set_option_entry;
extern const struct cmd_entry cmd_set_session_status_entry;
extern const struct cmd_entry cmd_set_window_option_entry;
extern const struct cmd_entry cmd_set_window_status_entry;
extern const struct cmd_entry cmd_show_buffer_entry;
extern const struct cmd_entry cmd_show_environment_entry;
extern const struct cmd_entry cmd_show_hooks_entry;
extern const struct cmd_entry cmd_show_messages_entry;
extern const struct cmd_entry cmd_show_options_entry;
extern const struct cmd_entry cmd_show_prompt_history_entry;
extern const struct cmd_entry cmd_show_window_options_entry;
extern const struct cmd_entry cmd_source_file_entry;
extern const struct cmd_entry cmd_split_window_entry;
extern const struct cmd_entry cmd_start_server_entry;
extern const struct cmd_entry cmd_suspend_client_entry;
extern const struct cmd_entry cmd_swap_pane_entry;
extern const struct cmd_entry cmd_swap_window_entry;
extern const struct cmd_entry cmd_switch_client_entry;
extern const struct cmd_entry cmd_toggle_session_bar_entry;
extern const struct cmd_entry cmd_toggle_single_window_entry;
extern const struct cmd_entry cmd_toggle_status_bars_entry;
extern const struct cmd_entry cmd_toggle_window_bar_entry;
extern const struct cmd_entry cmd_unbind_key_entry;
extern const struct cmd_entry cmd_unlink_window_entry;
extern const struct cmd_entry cmd_wait_for_entry;

static const struct cmd_entry *cmd_builtin[] = {
	&cmd_adopt_pane_entry,
	&cmd_attach_session_entry,
	&cmd_bind_key_entry,
	&cmd_break_pane_entry,
	&cmd_capture_pane_entry,
	&cmd_choose_buffer_entry,
	&cmd_choose_client_entry,
	&cmd_choose_tree_entry,
	&cmd_clear_history_entry,
	&cmd_clear_prompt_history_entry,
	&cmd_clock_mode_entry,
	&cmd_close_pane_entry,
	&cmd_close_session_entry,
	&cmd_close_window_entry,
	&cmd_command_prompt_entry,
	&cmd_confirm_before_entry,
	&cmd_copy_mode_entry,
	&cmd_copy_session_name_entry,
	&cmd_copy_window_name_entry,
	&cmd_customize_mode_entry,
	&cmd_delete_buffer_entry,
	&cmd_detach_client_entry,
	&cmd_display_menu_entry,
	&cmd_display_message_entry,
	&cmd_display_palette_entry,
	&cmd_display_picker_entry,
	&cmd_display_popup_entry,
	&cmd_display_panes_entry,
	&cmd_export_pane_entry,
	&cmd_find_window_entry,
	&cmd_has_session_entry,
	&cmd_if_shell_entry,
	&cmd_join_pane_entry,
	&cmd_kill_pane_entry,
	&cmd_kill_server_entry,
	&cmd_kill_session_entry,
	&cmd_kill_window_entry,
	&cmd_last_pane_entry,
	&cmd_last_window_entry,
	&cmd_link_window_entry,
	&cmd_list_buffers_entry,
	&cmd_list_clients_entry,
	&cmd_list_commands_entry,
	&cmd_list_keys_entry,
	&cmd_list_panes_entry,
	&cmd_list_sessions_entry,
	&cmd_list_windows_entry,
	&cmd_load_buffer_entry,
	&cmd_lock_client_entry,
	&cmd_lock_server_entry,
	&cmd_play_sound_entry,
	&cmd_lock_session_entry,
	&cmd_move_pane_entry,
	&cmd_move_window_entry,
	&cmd_new_session_entry,
	&cmd_new_window_entry,
	&cmd_next_layout_entry,
	&cmd_next_window_entry,
	&cmd_paste_buffer_entry,
	&cmd_pipe_pane_entry,
	&cmd_previous_layout_entry,
	&cmd_previous_window_entry,
	&cmd_refresh_client_entry,
	&cmd_rename_session_entry,
	&cmd_reorder_session_entry,
	&cmd_rename_window_entry,
	&cmd_reopen_window_entry,
	&cmd_restore_set_entry,
	&cmd_resize_pane_entry,
	&cmd_resize_window_entry,
	&cmd_respawn_pane_entry,
	&cmd_respawn_window_entry,
	&cmd_rotate_window_entry,
	&cmd_run_shell_entry,
	&cmd_save_buffer_entry,
	&cmd_select_layout_entry,
	&cmd_select_pane_entry,
	&cmd_select_window_entry,
	&cmd_send_keys_entry,
	&cmd_send_prefix_entry,
	&cmd_server_access_entry,
	&cmd_set_buffer_entry,
	&cmd_set_environment_entry,
	&cmd_set_hook_entry,
	&cmd_set_option_entry,
	&cmd_set_session_status_entry,
	&cmd_set_window_option_entry,
	&cmd_set_window_status_entry,
	&cmd_show_buffer_entry,
	&cmd_show_environment_entry,
	&cmd_show_hooks_entry,
	&cmd_show_messages_entry,
	&cmd_show_options_entry,
	&cmd_show_prompt_history_entry,
	&cmd_show_window_options_entry,
	&cmd_source_file_entry,
	&cmd_split_window_entry,
	&cmd_start_server_entry,
	&cmd_suspend_client_entry,
	&cmd_swap_pane_entry,
	&cmd_swap_window_entry,
	&cmd_switch_client_entry,
	&cmd_toggle_session_bar_entry,
	&cmd_toggle_single_window_entry,
	&cmd_toggle_status_bars_entry,
	&cmd_toggle_window_bar_entry,
	&cmd_unbind_key_entry,
	&cmd_unlink_window_entry,
	&cmd_wait_for_entry,
	NULL
};

/*
 * Every command: the core's own, then those the pieces registered
 * (registry.c), NULL-terminated.
 */
const struct cmd_entry **cmd_table = cmd_builtin;

/*
 * A command is found by its noun and verb, which each entry carries, or by
 * today's name, alias or a unique prefix of its name until the old names go
 * (ORD-23). A noun and verb is typed whole, never shortened.
 *
 * The spellings below are the names an entry's own noun and verb can't give:
 * one entry named by several verbs, each setting a flag (channel signal is
 * wait-for -S), or one of several entries named by a third word (bar toggle
 * session). A spelling with a third word is tried before one without.
 */
struct cmd_spelling {
	const char		*noun;
	const char		*verb;
	const char		*object;	/* a third word, or NULL */
	const struct cmd_entry	*entry;
	char			 flag;		/* a flag it sets, or 0 */
};
static const struct cmd_spelling cmd_spellings[] = {
	/* wait-for is channel wait; its flags are verbs of their own. */
	{ "channel", "signal", NULL, &cmd_wait_for_entry, 'S' },
	{ "channel", "lock", NULL, &cmd_wait_for_entry, 'L' },
	{ "channel", "unlock", NULL, &cmd_wait_for_entry, 'U' },

	/* toggle-status-bars is bar toggle; one bar is named after it. */
	{ "bar", "toggle", "session", &cmd_toggle_session_bar_entry, 0 },
	{ "bar", "toggle", "tab", &cmd_toggle_window_bar_entry, 0 },

	{ NULL, NULL, NULL, NULL, 0 }
};

/*
 * Add a command (command_register), before the first whose name sorts after
 * it, so every list of commands keeps the order the one table had.
 */
void
cmd_table_add(const struct cmd_entry *entry)
{
	const struct cmd_entry	**table;
	u_int			  n = 0, at;

	while (cmd_table[n] != NULL)
		n++;
	for (at = 0; at < n; at++) {
		if (strcmp(cmd_table[at]->name, entry->name) > 0)
			break;
	}
	table = xcalloc(n + 2, sizeof *table);
	memcpy(table, cmd_table, at * sizeof *table);
	table[at] = entry;
	memcpy(table + at + 1, cmd_table + at, (n - at) * sizeof *table);
	if (cmd_table != cmd_builtin)
		free((void *)cmd_table);
	cmd_table = table;
}

/* Instance of a command. */
/*
 * A positional argument a hook fills from the event it runs for: the field of
 * the event's subject whose value it takes (a tool's typed hook action names
 * it, ATT-55; it replaces #{hook_pane} in command text).
 */
struct cmd_event_arg {
	u_int			  position;
	char			 *field;
};

struct cmd {
	const struct cmd_entry	 *entry;
	struct args		 *args;
	u_int			  group;

	char			 *file;
	u_int			  line;
	int			  parse_flags;

	struct cmd_event_arg	 *event_args;
	u_int			  nevent_args;

	TAILQ_ENTRY(cmd)	  qentry;
};
TAILQ_HEAD(cmds, cmd);

/* Next group number for new command list. */
static u_int cmd_list_next_group = 1;

/* Log an argument vector. */
void printflike(3, 4)
cmd_log_argv(int argc, char **argv, const char *fmt, ...)
{
	char	*prefix;
	va_list	 ap;
	int	 i;

	va_start(ap, fmt);
	xvasprintf(&prefix, fmt, ap);
	va_end(ap);

	for (i = 0; i < argc; i++)
		log_debug("%s: argv[%d]=%s", prefix, i, argv[i]);
	free(prefix);
}

/* Prepend to an argument vector. */
void
cmd_prepend_argv(int *argc, char ***argv, const char *arg)
{
	char	**new_argv;
	int	  i;

	new_argv = xreallocarray(NULL, (*argc) + 1, sizeof *new_argv);
	new_argv[0] = xstrdup(arg);
	for (i = 0; i < *argc; i++)
		new_argv[1 + i] = (*argv)[i];

	free(*argv);
	*argv = new_argv;
	(*argc)++;
}

/* Append to an argument vector. */
void
cmd_append_argv(int *argc, char ***argv, const char *arg)
{
	*argv = xreallocarray(*argv, (*argc) + 1, sizeof **argv);
	(*argv)[(*argc)++] = xstrdup(arg);
}

/* Pack an argument vector up into a buffer. */
int
cmd_pack_argv(int argc, char **argv, char *buf, size_t len)
{
	size_t	arglen;
	int	i;

	if (argc == 0)
		return (0);
	cmd_log_argv(argc, argv, "%s", __func__);

	*buf = '\0';
	for (i = 0; i < argc; i++) {
		if (strlcpy(buf, argv[i], len) >= len)
			return (-1);
		arglen = strlen(argv[i]) + 1;
		buf += arglen;
		len -= arglen;
	}

	return (0);
}

/* Unpack an argument vector from a packed buffer. */
int
cmd_unpack_argv(char *buf, size_t len, int argc, char ***argv)
{
	int	i;
	size_t	arglen;

	if (argc == 0)
		return (0);
	*argv = xcalloc(argc, sizeof **argv);

	buf[len - 1] = '\0';
	for (i = 0; i < argc; i++) {
		if (len == 0) {
			cmd_free_argv(argc, *argv);
			return (-1);
		}

		arglen = strlen(buf) + 1;
		(*argv)[i] = xstrdup(buf);

		buf += arglen;
		len -= arglen;
	}
	cmd_log_argv(argc, *argv, "%s", __func__);

	return (0);
}

/* Copy an argument vector, ensuring it is terminated by NULL. */
char **
cmd_copy_argv(int argc, char **argv)
{
	char	**new_argv;
	int	  i;

	if (argc == 0)
		return (NULL);
	new_argv = xcalloc(argc + 1, sizeof *new_argv);
	for (i = 0; i < argc; i++) {
		if (argv[i] != NULL)
			new_argv[i] = xstrdup(argv[i]);
	}
	return (new_argv);
}

/* Free an argument vector. */
void
cmd_free_argv(int argc, char **argv)
{
	int	i;

	if (argc == 0)
		return;
	for (i = 0; i < argc; i++)
		free(argv[i]);
	free(argv);
}

/* Convert argument vector to a string. */
char *
cmd_stringify_argv(int argc, char **argv)
{
	char	*buf = NULL, *s;
	size_t	 len = 0;
	int	 i;

	if (argc == 0)
		return (xstrdup(""));

	for (i = 0; i < argc; i++) {
		s = args_escape(argv[i]);
		log_debug("%s: %u %s = %s", __func__, i, argv[i], s);

		len += strlen(s) + 1;
		buf = xrealloc(buf, len);

		if (i == 0)
			*buf = '\0';
		else
			strlcat(buf, " ", len);
		strlcat(buf, s, len);

		free(s);
	}
	return (buf);
}

/* Get entry for command. */
const struct cmd_entry *
cmd_get_entry(struct cmd *cmd)
{
	return (cmd->entry);
}

/* Get arguments for command. */
struct args *
cmd_get_args(struct cmd *cmd)
{
	return (cmd->args);
}

/* Get group for command. */
u_int
cmd_get_group(struct cmd *cmd)
{
	return (cmd->group);
}

/* Get file and line for command. */
void
cmd_get_source(struct cmd *cmd, const char **file, u_int *line)
{
	if (file != NULL)
		*file = cmd->file;
	if (line != NULL)
		*line = cmd->line;
}

/* Get parse flags for command. */
int
cmd_get_parse_flags(struct cmd *cmd)
{
	return (cmd->parse_flags);
}

/* Find the command with this full or short name, taking no prefix. */
const struct cmd_entry *
cmd_find_exact(const char *name)
{
	const struct cmd_entry	**loop;

	for (loop = cmd_table; *loop != NULL; loop++) {
		if (strcmp((*loop)->name, name) == 0)
			return (*loop);
		if ((*loop)->alias != NULL && strcmp((*loop)->alias, name) == 0)
			return (*loop);
	}
	return (NULL);
}

/*
 * The command its first words name by noun and verb (and object), or NULL.
 * *used is how many words the name took, *flag a flag its spelling sets.
 */
static const struct cmd_entry *
cmd_find_spoken(u_int count, const char **words, u_int *used, char *flag)
{
	const struct cmd_spelling	 *sp;
	const struct cmd_entry		**loop;
	int				  object;

	*flag = '\0';
	if (count < 2)
		return (NULL);
	for (object = 1; object >= 0; object--) {
		for (sp = cmd_spellings; sp->noun != NULL; sp++) {
			if ((sp->object != NULL) != object)
				continue;
			if (strcmp(sp->noun, words[0]) != 0 ||
			    strcmp(sp->verb, words[1]) != 0)
				continue;
			if (object &&
			    (count < 3 || strcmp(sp->object, words[2]) != 0))
				continue;
			*used = object ? 3 : 2;
			*flag = sp->flag;
			return (sp->entry);
		}
	}
	for (loop = cmd_table; *loop != NULL; loop++) {
		if ((*loop)->noun == NULL || (*loop)->verb == NULL)
			continue;
		if (strcmp((*loop)->noun, words[0]) == 0 &&
		    strcmp((*loop)->verb, words[1]) == 0) {
			*used = 2;
			return (*loop);
		}
	}
	return (NULL);
}

/* Whether a word is a command's noun. */
int
cmd_is_noun(const char *word)
{
	const struct cmd_spelling	 *sp;
	const struct cmd_entry		**loop;

	for (sp = cmd_spellings; sp->noun != NULL; sp++) {
		if (strcmp(sp->noun, word) == 0)
			return (1);
	}
	for (loop = cmd_table; *loop != NULL; loop++) {
		if ((*loop)->noun != NULL && strcmp((*loop)->noun, word) == 0)
			return (1);
	}
	return (0);
}

/* Add a word to a list once. */
static void
cmd_add_word(char ***list, u_int *n, const char *word)
{
	u_int	i;

	for (i = 0; i < *n; i++) {
		if (strcmp((*list)[i], word) == 0)
			return;
	}
	*list = xreallocarray(*list, (*n) + 1, sizeof **list);
	(*list)[(*n)++] = xstrdup(word);
}

/* The verbs of a noun, each once, in the table's order; the caller frees. */
void
cmd_noun_verbs(const char *noun, char ***list, u_int *n)
{
	const struct cmd_spelling	 *sp;
	const struct cmd_entry		**loop;

	*list = NULL;
	*n = 0;
	for (loop = cmd_table; *loop != NULL; loop++) {
		if ((*loop)->noun != NULL && (*loop)->verb != NULL &&
		    strcmp((*loop)->noun, noun) == 0)
			cmd_add_word(list, n, (*loop)->verb);
	}
	for (sp = cmd_spellings; sp->noun != NULL; sp++) {
		if (strcmp(sp->noun, noun) == 0)
			cmd_add_word(list, n, sp->verb);
	}
}

/* Words joined by a separator; the caller frees. */
static char *
cmd_join_words(char **words, u_int n, const char *separator)
{
	char	*out, *old;
	u_int	 i;

	out = xstrdup(n == 0 ? "" : words[0]);
	for (i = 1; i < n; i++) {
		old = out;
		xasprintf(&out, "%s%s%s", old, separator, words[i]);
		free(old);
	}
	return (out);
}

/*
 * The command the first words of a command name: by noun and verb (and
 * object) first, then by today's name, alias or prefix. *used is how many
 * words the name took; *flag is a flag its spelling sets, or 0.
 */
const struct cmd_entry *
cmd_find_words(u_int count, const char **words, u_int *used, char *flag,
    char **cause)
{
	const struct cmd_entry	 *entry;
	char			**verbs, *list;
	u_int			  nverbs, i;

	if ((entry = cmd_find_spoken(count, words, used, flag)) != NULL)
		return (entry);
	*used = 1;
	*flag = '\0';
	if (!cmd_is_noun(words[0]))
		return (cmd_find(words[0], cause));
	if ((entry = cmd_find(words[0], cause)) != NULL)
		return (entry);
	free(*cause);

	/* A noun with no verb it has: say which it has. */
	cmd_noun_verbs(words[0], &verbs, &nverbs);
	list = cmd_join_words(verbs, nverbs, ", ");
	for (i = 0; i < nverbs; i++)
		free(verbs[i]);
	free(verbs);
	if (count < 2)
		xasprintf(cause, "%s needs a verb: %s", words[0], list);
	else {
		xasprintf(cause, "unknown command: %s %s (the verbs of %s: %s)",
		    words[0], words[1], words[0], list);
	}
	free(list);
	return (NULL);
}

/*
 * The command the first words name exactly, by noun and verb or by today's
 * name or alias, taking no prefix. *used is how many words the name took.
 */
const struct cmd_entry *
cmd_find_exact_words(u_int count, const char **words, u_int *used)
{
	const struct cmd_entry	*entry;
	char			 flag;

	if (count == 0)
		return (NULL);
	if ((entry = cmd_find_spoken(count, words, used, &flag)) != NULL)
		return (entry);
	*used = 1;
	return (cmd_find_exact(words[0]));
}

/* A spelling's words, joined. */
static const char *
cmd_spelling_spoken(u_int i)
{
	static char			*spoken[nitems(cmd_spellings)];
	const struct cmd_spelling	*sp = &cmd_spellings[i];

	if (spoken[i] == NULL) {
		if (sp->object != NULL) {
			xasprintf(&spoken[i], "%s %s %s", sp->noun, sp->verb,
			    sp->object);
		} else
			xasprintf(&spoken[i], "%s %s", sp->noun, sp->verb);
	}
	return (spoken[i]);
}

/*
 * The idx'th spelling naming an entry, besides its own noun and verb, or NULL
 * past the last.
 */
const char *
cmd_entry_spelling(const struct cmd_entry *entry, u_int idx)
{
	u_int	i;

	for (i = 0; cmd_spellings[i].noun != NULL; i++) {
		if (cmd_spellings[i].entry != entry)
			continue;
		if (idx-- == 0)
			return (cmd_spelling_spoken(i));
	}
	return (NULL);
}

/*
 * The name a command is spoken by: its noun and verb, or the spelling naming
 * it with no flag (bar toggle session), or its name while it has neither.
 */
struct cmd_spoken {
	const struct cmd_entry	*entry;
	char			*spoken;
};
const char *
cmd_entry_spoken(const struct cmd_entry *entry)
{
	static struct cmd_spoken	*spoken;
	static u_int			 nspoken;
	u_int				 i;

	if (entry->noun == NULL || entry->verb == NULL) {
		for (i = 0; cmd_spellings[i].noun != NULL; i++) {
			if (cmd_spellings[i].entry == entry &&
			    cmd_spellings[i].flag == '\0')
				return (cmd_spelling_spoken(i));
		}
		return (entry->name);
	}
	for (i = 0; i < nspoken; i++) {
		if (spoken[i].entry == entry)
			return (spoken[i].spoken);
	}
	spoken = xreallocarray(spoken, nspoken + 1, sizeof *spoken);
	spoken[nspoken].entry = entry;
	xasprintf(&spoken[nspoken].spoken, "%s %s", entry->noun, entry->verb);
	return (spoken[nspoken++].spoken);
}

/* Look for an alias for a command. */
char *
cmd_get_alias(const char *name)
{
	struct options_entry		*o;
	struct options_array_item	*a;
	union options_value		*ov;
	size_t				 wanted, n;
	const char			*equals;

	o = options_get_only(global_options, "command-alias");
	if (o == NULL)
		return (NULL);
	wanted = strlen(name);

	a = options_array_first(o);
	while (a != NULL) {
		ov = options_array_item_value(a);

		equals = strchr(ov->string, '=');
		if (equals != NULL) {
			n = equals - ov->string;
			if (n == wanted && strncmp(name, ov->string, n) == 0)
				return (xstrdup(equals + 1));
		}

		a = options_array_next(a);
	}
	return (NULL);
}

/*
 * Look up a command entry by its one-word name. The old names are gone (ORD-23,
 * inventory 4.2 step 7): a command with a noun and verb is found only by them
 * (cmd_find_spoken), never by its hyphenated name, its short alias or a prefix.
 * Only an entry with no noun and verb, one that retires with the old names
 * (start-server, upgrade-server, the -w option entries), is found here, by its
 * exact name.
 */
const struct cmd_entry *
cmd_find(const char *name, char **cause)
{
	const struct cmd_entry	**loop, *entry;

	for (loop = cmd_table; *loop != NULL; loop++) {
		entry = *loop;
		if (entry->noun == NULL && strcmp(entry->name, name) == 0)
			return (entry);
	}
	xasprintf(cause, "unknown command: %s", name);
	return (NULL);
}

/*
 * The cutover's bridge (ORD-23): command text an older build sent (tmux's
 * release, before the old names went) is parsed with CMD_PARSE_OLDNAMES, which
 * only the v5 reader passes. A command is then also found by its old name or
 * short alias, exactly as that build printed it (no prefix), and the command
 * text inside its arguments (confirm-before's command, if-shell's, a menu's,
 * bind-key's) is translated the same way, so every command it holds prints by
 * noun and verb from then on. A part that isn't a command on its own (a
 * template such as '%%', a format that makes one) stays as it was; if it names
 * a command the old way it is noted here, for the reader to report with the
 * setting it came from.
 */
static char	*cmd_old_kept;

/*
 * Whether text holds a word that is an old command name or alias. The word
 * after a noun is its verb (tab new), not the old alias it may share a
 * spelling with (new, for new-session).
 */
static int
cmd_names_old(const char *text)
{
	const struct cmd_entry	*entry;
	char			*copy, *next, *word;
	int			 found = 0, verb = 0;

	next = copy = xstrdup(text);
	/* A format's own separators too: #{?#{==:%%,y},kill-window,}. */
	while (!found && (word = strsep(&next, " \t\n;{}'\",:?")) != NULL) {
		if (*word == '\0')
			continue;
		if (verb) {
			verb = 0;
			continue;
		}
		if (cmd_is_noun(word)) {
			verb = 1;
			continue;
		}
		entry = cmd_find_exact(word);
		found = (entry != NULL && entry->noun != NULL);
	}
	free(copy);
	return (found);
}

/* Note command text kept as an older build sent it. */
static void
cmd_note_kept(const char *text)
{
	char	*old = cmd_old_kept;

	if (old == NULL)
		cmd_old_kept = xstrdup(text);
	else {
		xasprintf(&cmd_old_kept, "%s | %s", old, text);
		free(old);
	}
}

/*
 * The command text an older build sent noted as kept as it was since the last
 * call, or NULL; the caller frees.
 */
char *
cmd_old_kept_take(void)
{
	char	*kept = cmd_old_kept;

	cmd_old_kept = NULL;
	return (kept);
}

/*
 * Command text an older build sent, parsed with its old names allowed and
 * printed by noun and verb, or NULL with the parser's error in *cause. Aliases
 * are not expanded (the text is kept as commands, not run).
 */
char *
cmd_translate_old(const char *text, char **cause)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	char			*s;

	memset(&pi, 0, sizeof pi);
	pi.flags = CMD_PARSE_OLDNAMES|CMD_PARSE_NOALIAS;
	/*
	 * This can run inside a parse (an argument's command text): the
	 * parser's result is static, but the outer parse sets every field it
	 * reads again once cmd_parse returns (cmd_parse_build_command).
	 */
	pr = cmd_parse_from_string(text, &pi);
	if (pr->status != CMD_PARSE_SUCCESS) {
		*cause = pr->error;
		return (NULL);
	}
	s = cmd_list_print(pr->cmdlist, 0);
	cmd_list_free(pr->cmdlist);
	/*
	 * Text that reads as no command at all, a format a template makes one
	 * from (#{?...} is a comment to the parser), is not command text.
	 */
	if (*s == '\0' && text[strspn(text, " \t\n")] != '\0') {
		free(s);
		xasprintf(cause, "not a command on its own: %s", text);
		return (NULL);
	}
	return (s);
}

/* One argument's command text, translated in place if it reads. */
static void
cmd_translate_value(struct args_value *value)
{
	char	*s, *cause;

	if (value->type != ARGS_STRING)
		return;
	if ((s = cmd_translate_old(value->string, &cause)) == NULL) {
		free(cause);
		if (cmd_names_old(value->string))
			cmd_note_kept(value->string);
		return;
	}
	free(value->string);
	value->string = s;
	free(value->cached);
	value->cached = NULL;
}

/*
 * The command text in a command's arguments, from an older build: each
 * argument its entry takes as commands or a string. bind-key with more than
 * one word after the key takes them as one command's words: they become that
 * command, printed, as one argument.
 */
static void
cmd_translate_args(const struct cmd_entry *entry, struct args *args,
    int parse_flags)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	u_int			 count = args_count(args), i;
	char			*cause = NULL, *s;

	if (entry->args.cb == NULL)
		return;
	if (entry == &cmd_bind_key_entry && count > 2) {
		memset(&pi, 0, sizeof pi);
		pi.flags = (parse_flags & CMD_PARSE_OLDNAMES)|CMD_PARSE_NOALIAS;
		pr = cmd_parse_from_arguments(args_values(args) + 1, count - 1,
		    &pi);
		if (pr->status != CMD_PARSE_SUCCESS) {
			free(pr->error);
			s = args_print(args);
			if (cmd_names_old(s))
				cmd_note_kept(s);
			free(s);
			return;
		}
		s = cmd_list_print(pr->cmdlist, 0);
		cmd_list_free(pr->cmdlist);
		args_replace_tail(args, 1, s);
		return;
	}
	for (i = 0; i < count; i++) {
		if (entry->args.cb(args, i, &cause) !=
		    ARGS_PARSE_COMMANDS_OR_STRING) {
			free(cause);
			cause = NULL;
			continue;
		}
		cmd_translate_value(args_value(args, i));
	}
}

/*
 * The check that every default this build reads at start reads with the old
 * names gone (ORD-23; the at-tmux test defaults_all_read): command text is
 * parsed as the server parses it, with no CMD_PARSE_OLDNAMES, and so is the
 * command text inside its arguments, which the server parses only when it
 * runs. A part that is no command on its own (a template, a format that makes
 * one) is wrong only if it names a command the old way. The parser's result
 * is one static struct, so each list is taken from it before a nested parse
 * can overwrite it.
 */
static char	*cmd_check_list(struct cmd_list *);

static char *
cmd_check_inner(const char *text)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	struct cmd_list		*cmdlist;
	char			*cause, *s;

	memset(&pi, 0, sizeof pi);
	pi.flags = CMD_PARSE_NOALIAS;
	pr = cmd_parse_from_string(text, &pi);
	if (pr->status != CMD_PARSE_SUCCESS) {
		if (!cmd_names_old(text)) {
			free(pr->error);
			return (NULL);
		}
		xasprintf(&cause, "%s, in: %s", pr->error, text);
		free(pr->error);
		return (cause);
	}
	cmdlist = pr->cmdlist;
	s = cmd_list_print(cmdlist, 0);
	if (*s == '\0' && cmd_names_old(text))
		xasprintf(&cause, "names a command the old way: %s", text);
	else
		cause = cmd_check_list(cmdlist);
	free(s);
	cmd_list_free(cmdlist);
	return (cause);
}

static char *
cmd_check_list(struct cmd_list *cmdlist)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	struct cmd_list		*inner;
	struct cmd		*cmd;
	const struct cmd_entry	*entry;
	struct args		*args;
	struct args_value	*value;
	u_int			 count, i;
	char			*cause = NULL, *ignore;

	for (cmd = cmd_list_first(cmdlist); cmd != NULL && cause == NULL;
	    cmd = cmd_list_next(cmd)) {
		entry = cmd_get_entry(cmd);
		args = cmd_get_args(cmd);
		count = args_count(args);
		if (entry == &cmd_bind_key_entry && count > 2) {
			memset(&pi, 0, sizeof pi);
			pi.flags = CMD_PARSE_NOALIAS;
			pr = cmd_parse_from_arguments(args_values(args) + 1,
			    count - 1, &pi);
			if (pr->status != CMD_PARSE_SUCCESS)
				return (pr->error);
			inner = pr->cmdlist;
			cause = cmd_check_list(inner);
			cmd_list_free(inner);
			continue;
		}
		for (i = 0; i < count && cause == NULL; i++) {
			value = args_value(args, i);
			if (value->type == ARGS_COMMANDS) {
				cause = cmd_check_list(value->cmdlist);
				continue;
			}
			if (entry->args.cb == NULL)
				continue;
			ignore = NULL;
			if (entry->args.cb(args, i, &ignore) !=
			    ARGS_PARSE_COMMANDS_OR_STRING) {
				free(ignore);
				continue;
			}
			cause = cmd_check_inner(value->string);
		}
	}
	return (cause);
}

/* The idx'th built-in command text no table holds, or NULL past the last. */
const char *
cmd_default_command(u_int idx)
{
	static const char *const commands[] = {
		WINDOW_BUFFER_DEFAULT_COMMAND,
		WINDOW_CLIENT_DEFAULT_COMMAND,
		WINDOW_TREE_DEFAULT_COMMAND
	};

	if (idx >= nitems(commands))
		return (NULL);
	return (commands[idx]);
}

/* Whether default command text reads: NULL, or why not; the caller frees. */
char *
cmd_check_text(const char *text)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	struct cmd_list		*cmdlist;
	char			*cause;

	/* The parser expands $VAR from the global environment. */
	if (global_environ == NULL)
		global_environ = environ_create();
	memset(&pi, 0, sizeof pi);
	pi.flags = CMD_PARSE_NOALIAS;
	pr = cmd_parse_from_string(text, &pi);
	if (pr->status != CMD_PARSE_SUCCESS)
		return (pr->error);
	cmdlist = pr->cmdlist;
	cause = cmd_check_list(cmdlist);
	cmd_list_free(cmdlist);
	return (cause);
}

/* Parse a single command from an argument vector. */
struct cmd *
cmd_parse(struct args_value *values, u_int count, const char *file, u_int line,
    int parse_flags, char **cause)
{
	const struct cmd_entry	*entry;
	struct cmd		*cmd;
	struct args		*args;
	struct args_value	*given = values, *after = NULL;
	const char		*words[3];
	char			*error = NULL, *typed, flag, flagword[3];
	u_int			 nwords, used, n = 0, first = 0, i;

	if (count == 0 || values[0].type != ARGS_STRING) {
		xasprintf(cause, "no command");
		return (NULL);
	}
	for (nwords = 0; nwords < count && nwords < nitems(words); nwords++) {
		if (values[nwords].type != ARGS_STRING)
			break;
		words[nwords] = values[nwords].string;
	}
	entry = cmd_find_words(nwords, words, &used, &flag, cause);
	if (entry == NULL && (parse_flags & CMD_PARSE_OLDNAMES) &&
	    (entry = cmd_find_exact(words[0])) != NULL) {
		/* An older build's name for it, exactly as it printed it. */
		free(*cause);
		*cause = NULL;
		used = 1;
		flag = '\0';
	}
	if (entry == NULL)
		return (NULL);

	/*
	 * A name of more than one word, or one setting a flag: the arguments
	 * are what follows it, after the flag. args_parse skips the first
	 * value, as it skips a one-word name.
	 */
	if (used != 1 || flag != '\0') {
		n = 1 + (flag != '\0') + (count - used);
		after = xcalloc(n, sizeof *after);
		after[0] = values[0];
		first = 1;
		if (flag != '\0') {
			flagword[0] = '-';
			flagword[1] = flag;
			flagword[2] = '\0';
			after[first].type = ARGS_STRING;
			after[first++].string = flagword;
		}
		memcpy(after + first, values + used,
		    (count - used) * sizeof *after);
		values = after;
		count = n;
	}

	args = args_parse(&entry->args, values, count, &error);
	if (after != NULL) {
		/* A string args_parse cached is freed with the given values. */
		for (i = first; i < n; i++)
			given[used + i - first].cached = after[i].cached;
		free(after);
	}
	if (args == NULL) {
		/* By the words typed, or by its name if it took one. */
		if (used == 1)
			typed = xstrdup(entry->name);
		else
			typed = cmd_join_words((char **)words, used, " ");
		if (error == NULL)
			xasprintf(cause, "usage: %s %s", typed, entry->usage);
		else {
			xasprintf(cause, "command %s: %s", typed, error);
			free(error);
		}
		free(typed);
		return (NULL);
	}

	if (parse_flags & CMD_PARSE_OLDNAMES)
		cmd_translate_args(entry, args, parse_flags);

	cmd = xcalloc(1, sizeof *cmd);
	cmd->entry = entry;
	cmd->args = args;
	cmd->parse_flags = parse_flags & ~CMD_PARSE_OLDNAMES;

	if (file != NULL)
		cmd->file = xstrdup(file);
	cmd->line = line;

	return (cmd);
}

/* Free a command. */
void
cmd_free(struct cmd *cmd)
{
	u_int	i;

	free(cmd->file);
	for (i = 0; i < cmd->nevent_args; i++)
		free(cmd->event_args[i].field);
	free(cmd->event_args);

	args_free(cmd->args);
	free(cmd);
}

/* Copy a command. */
struct cmd *
cmd_copy(struct cmd *cmd, int argc, char **argv)
{
	struct cmd	*new_cmd;
	u_int		 i;

	new_cmd = xcalloc(1, sizeof *new_cmd);
	new_cmd->entry = cmd->entry;
	new_cmd->args = args_copy(cmd->args, argc, argv);

	if (cmd->file != NULL)
		new_cmd->file = xstrdup(cmd->file);
	new_cmd->line = cmd->line;

	for (i = 0; i < cmd->nevent_args; i++) {
		cmd_add_event_arg(new_cmd, cmd->event_args[i].position,
		    cmd->event_args[i].field);
	}

	return (new_cmd);
}

/* Fill a positional argument from the event a hook runs for. */
void
cmd_add_event_arg(struct cmd *cmd, u_int position, const char *field)
{
	cmd->event_args = xreallocarray(cmd->event_args, cmd->nevent_args + 1,
	    sizeof *cmd->event_args);
	cmd->event_args[cmd->nevent_args].position = position;
	cmd->event_args[cmd->nevent_args].field = xstrdup(field);
	cmd->nevent_args++;
}

/*
 * The formats a hook's event gives its actions: the hook's own (hook_pane
 * and the rest, as notify.c captured them) and its subject's, the pane,
 * window or session the event is about, while it still exists.
 */
static struct format_tree *
cmd_event_formats(struct cmdq_item *item)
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
	if ((id = format_lookup(ft, "hook_tab")) != NULL) {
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
static char *
cmd_event_value(struct format_tree *ft, const char *field)
{
	static const char	*captured[][2] = {
		{ "pane_id", "hook_pane" },
		{ "window_id", "hook_tab" },
		{ "window_name", "hook_tab_name" },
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

/*
 * The command as it runs for an item: a copy with the arguments the event
 * fills, from the fields of the event's subject; NULL if none are filled. An
 * argument whose field has no value is empty.
 */
struct cmd *
cmd_fill_event_args(struct cmd *cmd, struct cmdq_item *item)
{
	struct cmd		*new_cmd;
	struct format_tree	*ft;
	char			*value;
	u_int			 i;

	if (cmd->nevent_args == 0)
		return (NULL);
	new_cmd = cmd_copy(cmd, 0, NULL);
	ft = cmd_event_formats(item);
	for (i = 0; i < cmd->nevent_args; i++) {
		value = cmd_event_value(ft, cmd->event_args[i].field);
		args_set_string(new_cmd->args, cmd->event_args[i].position,
		    value != NULL ? value : "");
		free(value);
	}
	format_free(ft);
	return (new_cmd);
}

/*
 * The name a command is printed by: its noun and verb (ORD-23), which no
 * alias can take; or, for one with none, its short name when an alias takes
 * its name, so the string parses back to this command, not the alias.
 */
static const char *
cmd_print_name(const struct cmd_entry *entry)
{
	char	*alias;

	if (cmd_entry_spoken(entry) != entry->name)
		return (cmd_entry_spoken(entry));
	if (entry->alias == NULL || (alias = cmd_get_alias(entry->name)) == NULL)
		return (entry->name);
	free(alias);
	return (entry->alias);
}

/* Get a command as a string. */
char *
cmd_print(struct cmd *cmd)
{
	const char	*name = cmd_print_name(cmd->entry);
	char		*out, *s;

	s = args_print(cmd->args);
	if (*s != '\0')
		xasprintf(&out, "%s %s", name, s);
	else
		out = xstrdup(name);
	free(s);

	return (out);
}

/* Create a new command list. */
struct cmd_list *
cmd_list_new(void)
{
	struct cmd_list	*cmdlist;

	cmdlist = xcalloc(1, sizeof *cmdlist);
	cmdlist->references = 1;
	cmdlist->group = cmd_list_next_group++;
	cmdlist->list = xcalloc(1, sizeof *cmdlist->list);
	TAILQ_INIT(cmdlist->list);
	return (cmdlist);
}

/* Append a command to a command list. */
void
cmd_list_append(struct cmd_list *cmdlist, struct cmd *cmd)
{
	cmd->group = cmdlist->group;
	TAILQ_INSERT_TAIL(cmdlist->list, cmd, qentry);
}

/* Append all commands from one list to another.  */
void
cmd_list_append_all(struct cmd_list *cmdlist, struct cmd_list *from)
{
	struct cmd	*cmd;

	TAILQ_FOREACH(cmd, from->list, qentry)
		cmd->group = cmdlist->group;
	TAILQ_CONCAT(cmdlist->list, from->list, qentry);
}

/* Move all commands from one command list to another. */
void
cmd_list_move(struct cmd_list *cmdlist, struct cmd_list *from)
{
	TAILQ_CONCAT(cmdlist->list, from->list, qentry);
	cmdlist->group = cmd_list_next_group++;
}

/* Free a command list. */
void
cmd_list_free(struct cmd_list *cmdlist)
{
	struct cmd	*cmd, *cmd1;

	if (--cmdlist->references != 0)
		return;

	TAILQ_FOREACH_SAFE(cmd, cmdlist->list, qentry, cmd1) {
		TAILQ_REMOVE(cmdlist->list, cmd, qentry);
		cmd_free(cmd);
	}
	free(cmdlist->list);
	free(cmdlist);
}

/* Copy a command list, expanding %s in arguments. */
struct cmd_list *
cmd_list_copy(const struct cmd_list *cmdlist, int argc, char **argv)
{
	struct cmd	*cmd;
	struct cmd_list	*new_cmdlist;
	struct cmd	*new_cmd;
	u_int		 group = cmdlist->group;
	char		*s;

	s = cmd_list_print(cmdlist, 0);
	log_debug("%s: %s", __func__, s);
	free(s);

	new_cmdlist = cmd_list_new();
	TAILQ_FOREACH(cmd, cmdlist->list, qentry) {
		if (cmd->group != group) {
			new_cmdlist->group = cmd_list_next_group++;
			group = cmd->group;
		}
		new_cmd = cmd_copy(cmd, argc, argv);
		cmd_list_append(new_cmdlist, new_cmd);
	}

	s = cmd_list_print(new_cmdlist, 0);
	log_debug("%s: %s", __func__, s);
	free(s);

	return (new_cmdlist);
}

/* Get a command list as a string. */
char *
cmd_list_print(const struct cmd_list *cmdlist, int flags)
{
	struct cmd	*cmd, *next;
	char		*buf, *this;
	size_t		 len;
	const char	*separator;
	int		 escaped = flags & CMD_LIST_PRINT_ESCAPED;
	int		 no_groups = flags & CMD_LIST_PRINT_NO_GROUPS;
	const char	*single_separator = escaped ? " \\; " : " ; ";
	const char	*double_separator = escaped ? " \\;\\; " : " ;; ";

	len = 1;
	buf = xcalloc(1, len);

	TAILQ_FOREACH(cmd, cmdlist->list, qentry) {
		this = cmd_print(cmd);

		len += strlen(this) + 6;
		buf = xrealloc(buf, len);

		strlcat(buf, this, len);

		next = TAILQ_NEXT(cmd, qentry);
		if (next != NULL) {
			if (!no_groups && cmd->group != next->group)
				separator = double_separator;
			else
				separator = single_separator;
			strlcat(buf, separator, len);
		}

		free(this);
	}

	return (buf);
}

/* Get first command in list. */
struct cmd *
cmd_list_first(struct cmd_list *cmdlist)
{
	return (TAILQ_FIRST(cmdlist->list));
}

/* Get next command in list. */
struct cmd *
cmd_list_next(struct cmd *cmd)
{
	return (TAILQ_NEXT(cmd, qentry));
}

/* Do all of the commands in this command list have this flag? */
int
cmd_list_all_have(struct cmd_list *cmdlist, int flag)
{
	struct cmd	*cmd;

	TAILQ_FOREACH(cmd, cmdlist->list, qentry) {
		if (~cmd->entry->flags & flag)
			return (0);
	}
	return (1);
}

/* Do any of the commands in this command list have this flag? */
int
cmd_list_any_have(struct cmd_list *cmdlist, int flag)
{
	struct cmd	*cmd;

	TAILQ_FOREACH(cmd, cmdlist->list, qentry) {
		if (cmd->entry->flags & flag)
			return (1);
	}
	return (0);
}

/* Adjust current mouse position for a pane. */
int
cmd_mouse_at(struct window_pane *wp, struct mouse_event *m, u_int *xp,
    u_int *yp, int last)
{
	u_int	x, y;

	if (last) {
		x = m->lx + m->ox;
		y = m->ly + m->oy;
	} else {
		x = m->x + m->ox;
		y = m->y + m->oy;
	}
	log_debug("%s: x=%u, y=%u%s", __func__, x, y, last ? " (last)" : "");

	if (m->statusat == 0 && y >= m->statuslines)
		y -= m->statuslines;

	if (x < wp->xoff || x >= wp->xoff + wp->sx)
		return (-1);
	if (y < wp->yoff || y >= wp->yoff + wp->sy)
		return (-1);

	if (xp != NULL)
		*xp = x - wp->xoff;
	if (yp != NULL)
		*yp = y - wp->yoff;
	return (0);
}

/* Get current mouse window if any. */
struct winlink *
cmd_mouse_window(struct mouse_event *m, struct session **sp)
{
	struct session	*s;
	struct window	*w;
	struct winlink	*wl;

	if (!m->valid)
		return (NULL);
	if (m->s == -1 || (s = session_find_by_id(m->s)) == NULL)
		return (NULL);
	if (m->w == -1)
		wl = s->curw;
	else {
		if ((w = window_find_by_id(m->w)) == NULL)
			return (NULL);
		wl = winlink_find_by_window(&s->windows, w);
	}
	if (sp != NULL)
		*sp = s;
	return (wl);
}

/* Get current mouse pane if any. */
struct window_pane *
cmd_mouse_pane(struct mouse_event *m, struct session **sp,
    struct winlink **wlp)
{
	struct winlink		*wl;
	struct window_pane     	*wp;

	if ((wl = cmd_mouse_window(m, sp)) == NULL)
		return (NULL);
	if (m->wp == -1)
		wp = wl->window->active;
	else {
		if ((wp = window_pane_find_by_id(m->wp)) == NULL)
			return (NULL);
		if (!window_has_pane(wl->window, wp))
			return (NULL);
	}

	if (wlp != NULL)
		*wlp = wl;
	return (wp);
}

/* Replace the first %% or %idx in template by s. */
char *
cmd_template_replace(const char *template, const char *s, int idx)
{
	char		 ch, *buf;
	const char	*ptr, *cp, quote[] = "\"\\$;~";
	int		 replaced, quoted;
	size_t		 len;

	if (strchr(template, '%') == NULL)
		return (xstrdup(template));

	buf = xmalloc(1);
	*buf = '\0';
	len = 0;
	replaced = 0;

	ptr = template;
	while (*ptr != '\0') {
		switch (ch = *ptr++) {
		case '%':
			if (*ptr < '1' || *ptr > '9' || *ptr - '0' != idx) {
				if (*ptr != '%' || replaced)
					break;
				replaced = 1;
			}
			ptr++;

			quoted = (*ptr == '%');
			if (quoted)
				ptr++;

			buf = xrealloc(buf, len + (strlen(s) * 3) + 1);
			for (cp = s; *cp != '\0'; cp++) {
				if (quoted && strchr(quote, *cp) != NULL)
					buf[len++] = '\\';
				buf[len++] = *cp;
			}
			buf[len] = '\0';
			continue;
		}
		buf = xrealloc(buf, len + 2);
		buf[len++] = ch;
		buf[len] = '\0';
	}

	return (buf);
}
