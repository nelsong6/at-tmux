/* $OpenBSD$ */

/*
 * Copyright (c) 2026 Nelson Grip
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
#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * What a client below the server's integrity level may do. On Windows an agent
 * runs under the user's own account at Low integrity, so Windows refuses its
 * writes outside folders labelled Low; the server runs at the user's level, so
 * anything it ran or wrote for such a client would be the agent's write as the
 * user. A client below the server's level can open only the server's low pipe
 * (win32-ipc.c), and is marked (CLIENT_LOWTRUST); the commands they send carry CMDQ_STATE_LOWTRUST, which
 * if-shell -F and source-file pass to the commands they run, while hooks get a
 * state of their own and run with the server's rights.
 *
 * A low client may run only the commands below, each with the checks it needs,
 * and nothing else: every one either reads, or sets a window's or pane's state
 * the agent tools keep there. None starts a program, writes a file, makes a
 * pane or window, or sends input to a pane. Formats it expands run no #()
 * (format_create), and one with #() in it is refused outright.
 *
 * The options it may set are named here, since the server's built-in settings
 * read user options as commands: a key binding runs #{E:@at-menu}, so setting
 * @at-menu on the pane Nelson is in would choose what his Ctrl+B runs, and the
 * agents' session IDs and folders are put into the commands that reload and
 * restore them. So each named option's value is checked by what it holds.
 */

/* What an option a low client may set holds. */
enum server_low_value {
	SERVER_LOW_TEXT,	/* text, which formats may show but not expand */
	SERVER_LOW_ID,		/* an agent's session ID: put into commands */
	SERVER_LOW_PATH		/* an agent's folder: put into commands */
};

static const struct {
	const char		*name;
	enum server_low_value	 value;
} server_low_options[] = {
	/* claude-pane: Claude Code and Codex hooks. */
	{ "@claude", SERVER_LOW_TEXT },
	{ "@claude-hold", SERVER_LOW_TEXT },
	{ "@claude-session", SERVER_LOW_ID },
	{ "@claude-cwd", SERVER_LOW_PATH },
	{ "@codex-session", SERVER_LOW_ID },
	{ "@codex-cwd", SERVER_LOW_PATH },
	{ "@codex-turn", SERVER_LOW_TEXT },
	{ "@codex-end-turn", SERVER_LOW_TEXT },
	{ "@codex-end-state", SERVER_LOW_TEXT },
	{ "@codex-stopped-turn", SERVER_LOW_TEXT },
	{ "@codex-monitor-bell", SERVER_LOW_TEXT },
	{ "@agent-question-sync", SERVER_LOW_TEXT },
	{ "@agent-question-async", SERVER_LOW_TEXT },
	{ "@strip-active", SERVER_LOW_ID },

	/* tmux-strip's panel, and strip-owner's strip. */
	{ "@strip-panel", SERVER_LOW_TEXT },
	{ "@claude-closed", SERVER_LOW_TEXT },
	{ "@strip-who", SERVER_LOW_TEXT },
	{ "@strip-plan", SERVER_LOW_TEXT },
	{ "@strip-pr", SERVER_LOW_TEXT },
	{ "@strip-pr-colour", SERVER_LOW_TEXT },
	{ "@strip-pr-url", SERVER_LOW_TEXT },
	{ "@strip-ticket", SERVER_LOW_TEXT },
	{ "@strip-focus-ticket", SERVER_LOW_TEXT },
	{ "@strip-more", SERVER_LOW_TEXT },
	{ "@strip-followups", SERVER_LOW_TEXT },
	{ "@strip-reviews", SERVER_LOW_TEXT },
	{ "@strip-agents", SERVER_LOW_TEXT },
	{ "@strip-usage", SERVER_LOW_TEXT },
	{ "@strip-ci", SERVER_LOW_TEXT },
};

/* Options of tmux's own a low client may set: none runs or writes anything. */
static const char *server_low_real_options[] = {
	"monitor-bell",		/* claude-pane, while Codex works */
};

/* A refusal for COMMAND: what a client at Low integrity can't do. */
static int
server_low_refuse(char **cause, const char *command, const char *fmt, ...)
{
	va_list	 ap;
	char	*why;

	va_start(ap, fmt);
	xvasprintf(&why, fmt, ap);
	va_end(ap);
	xasprintf(cause, "%s: %s (a client at Low integrity, such as an agent, "
	    "can't)", command, why);
	free(why);
	return (-1);
}

static int
server_low_has_job(const char *s)
{
	return (s != NULL && strstr(s, "#(") != NULL);
}

static int
server_low_display_message(struct args *args, char **cause)
{
	if (args_has(args, 'I'))
		return (server_low_refuse(cause, "message show",
		    "-I sends input to a pane"));
	return (0);
}

static int
server_low_capture_pane(struct args *args, char **cause)
{
	if (!args_has(args, 'p'))
		return (server_low_refuse(cause, "pane capture",
		    "only -p, printing it, is allowed; a buffer is pasted "
		    "into panes"));
	return (0);
}

static int
server_low_if_shell(struct args *args, char **cause)
{
	if (!args_has(args, 'F'))
		return (server_low_refuse(cause, "shell if",
		    "without -F it runs a shell command"));
	return (0);
}

static int
server_low_set_option(struct args *args, char **cause)
{
	if (args_has(args, 'g') || args_has(args, 's'))
		return (server_low_refuse(cause, "option set",
		    "-g and -s set what every pane reads"));
	if (args_has(args, 'a'))
		return (server_low_refuse(cause, "option set", "-a appends"));
	return (0);
}

static int
server_low_set_pane_option(struct args *args, char **cause)
{
	if (server_low_set_option(args, cause) != 0)
		return (-1);
	if (!args_has(args, 'p') && !args_has(args, 'w'))
		return (server_low_refuse(cause, "option set",
		    "only a window's (-w) or pane's (-p) option is allowed"));
	return (0);
}

static const struct {
	const char	*name;
	int		(*check)(struct args *, char **);
} server_low_commands[] = {
	/*
	 * By the name a command is spoken by (cmd_entry_spoken): its noun and
	 * verb, or the old name of the two that have none (option set -w and
	 * option show -w are set-window-option and show-window-options).
	 */
	/* Reading. */
	{ "message show", server_low_display_message },
	{ "option show", NULL },
	{ "show-window-options", NULL },
	{ "session list", NULL },
	{ "tab list", NULL },
	{ "pane list", NULL },
	{ "client list", NULL },
	{ "command list", NULL },
	{ "key list", NULL },
	{ "session has", NULL },
	{ "pane capture", server_low_capture_pane },

	/* A window's or pane's state, kept by the agent tools. */
	{ "option set", server_low_set_pane_option },
	{ "set-window-option", server_low_set_option },
	{ "tab set-status", NULL },
	{ "session set-status", NULL },
	{ "sound play", NULL },
	{ "channel wait", NULL },

	/* Running others of these, which are checked in turn. */
	{ "shell if", server_low_if_shell },
	{ "config load", NULL },
};

/* Whether a low client may run CMD; if not, why in CAUSE. */
int
server_low_command(struct cmd *cmd, char **cause)
{
	const struct cmd_entry	*entry = cmd_get_entry(cmd);
	struct args		*args = cmd_get_args(cmd);
	struct args_entry	*ae;
	struct args_value	*av;
	u_char			 flag;
	u_int			 i;

	for (i = 0; i < nitems(server_low_commands); i++) {
		if (strcmp(cmd_entry_spoken(entry), server_low_commands[i].name) == 0)
			break;
	}
	if (i == nitems(server_low_commands)) {
		return (server_low_refuse(cause, cmd_entry_spoken(entry),
		    "it isn't one of the commands allowed"));
	}

	/* No argument may hold a job: a format would run it as the user. */
	for (flag = args_first(args, &ae); flag != 0; flag = args_next(&ae)) {
		av = args_first_value(args, flag);
		for (; av != NULL; av = args_next_value(av)) {
			if (av->type == ARGS_STRING &&
			    server_low_has_job(av->string)) {
				return (server_low_refuse(cause, cmd_entry_spoken(entry),
				    "a format with #() runs a command"));
			}
		}
	}
	for (i = 0; i < args_count(args); i++) {
		av = args_value(args, i);
		if (av->type == ARGS_STRING && server_low_has_job(av->string)) {
			return (server_low_refuse(cause, cmd_entry_spoken(entry),
			    "a format with #() runs a command"));
		}
	}

	for (i = 0; i < nitems(server_low_commands); i++) {
		if (strcmp(cmd_entry_spoken(entry), server_low_commands[i].name) != 0)
			continue;
		if (server_low_commands[i].check == NULL)
			return (0);
		return (server_low_commands[i].check(args, cause));
	}
	return (0);
}

/* Whether VALUE is right for an option of type TYPE. */
static const char *
server_low_bad_value(enum server_low_value type, const char *value)
{
	const char	*cp;

	for (cp = value; *cp != '\0'; cp++) {
		if ((u_char)*cp < 0x20 || *cp == 0x7f)
			return ("a control character");
	}
	switch (type) {
	case SERVER_LOW_ID:
		if (strlen(value) > 128)
			return ("more than 128 characters");
		for (cp = value; *cp != '\0'; cp++) {
			if (!isalnum((u_char)*cp) && strchr("._-", *cp) == NULL)
				return ("other than letters, digits, . _ and -");
		}
		break;
	case SERVER_LOW_PATH:
		if (strpbrk(value, "\"'`;#{}$&|<>%^") != NULL)
			return ("a quote or a character commands treat specially");
		break;
	case SERVER_LOW_TEXT:
		if (strstr(value, "#(") != NULL || strstr(value, "#{") != NULL)
			return ("a format, which a status line could expand");
		break;
	}
	return (NULL);
}

/*
 * Whether a low client may set option NAME (after its format is expanded) at
 * index IDX to VALUE (after -F); if not, why in CAUSE. VALUE is NULL to unset.
 */
int
server_low_option(const char *name, int idx, const char *value, char **cause)
{
	const char	*bad;
	u_int		 i;

	if (idx != -1) {
		return (server_low_refuse(cause, "option set",
		    "an array option's index can't be set"));
	}
	for (i = 0; i < nitems(server_low_real_options); i++) {
		if (strcmp(name, server_low_real_options[i]) == 0)
			return (0);
	}
	for (i = 0; i < nitems(server_low_options); i++) {
		if (strcmp(name, server_low_options[i].name) == 0)
			break;
	}
	if (i == nitems(server_low_options)) {
		return (server_low_refuse(cause, "option set",
		    "%s isn't one of the options allowed", name));
	}
	if (value == NULL)
		return (0);
	bad = server_low_bad_value(server_low_options[i].value, value);
	if (bad != NULL) {
		return (server_low_refuse(cause, "option set",
		    "%s's value has %s", name, bad));
	}
	return (0);
}

/* The gate on commands from a client at Low (command.h), the core's own. */
static int
server_low_gate_command(struct command *cmd, char **cause)
{
	return (server_low_command((struct cmd *)cmd, cause));
}

static const struct command_gate server_low_gate = {
	.command = server_low_gate_command,
	.option = server_low_option
};

void
server_low_register(void)
{
	command_gate_set(&server_low_gate);
}
