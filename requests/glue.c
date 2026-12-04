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
 * The language's generated glue (at-protocol gen/c/at-glue.c), as requests
 * uses it. The glue builds tmux's own argument values and calls the core by
 * tmux's names, and its header includes the core's private tmux.h, so this
 * file is requests' one known reach past the public headers (ORD-23): it ends
 * when the generator targets the public command interface (the names phase;
 * docs/split/progress.md lists what that interface needs). Everything here
 * only passes through: the hooks the glue declares, and the glue's functions
 * under requests' own names.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "at-glue.h"
#include "requests.h"

int
requests_commands(const At__Request *r, const At__CallerFacts *caller,
    struct command_list **list, char **cause)
{
	return (at_glue_request_to_cmds(r, caller, (struct cmd_list **)list,
	    cause));
}

const char *
requests_field_name(At__Field field)
{
	const struct at_glue_field	*f;

	f = at_glue_field_by_id(field);
	return (f == NULL ? NULL : f->name);
}

u_int
requests_nfields(void)
{
	return (at_glue_nfields);
}

At__Field
requests_field_at(u_int i)
{
	return (at_glue_fields[i].field);
}

/* The answer setters the glue declares: each gives an item its answer. */
#define GLUE_SETTER(name, type, member, answer_case)			\
void									\
at_glue_answer_##name(struct command_item *item, type *m)	\
{									\
	At__Answer	*a;						\
									\
	a = requests_new_answer(answer_case);				\
	a->member = m;							\
	requests_put(item, a);						\
}
GLUE_SETTER(done, At__Done, done, AT__ANSWER__ANSWER_DONE)
GLUE_SETTER(error, At__Error, error, AT__ANSWER__ANSWER_ERROR)
GLUE_SETTER(record, At__Record, record, AT__ANSWER__ANSWER_RECORD)
GLUE_SETTER(records, At__Records, records, AT__ANSWER__ANSWER_RECORDS)
GLUE_SETTER(options, At__Options, options, AT__ANSWER__ANSWER_OPTIONS)
GLUE_SETTER(environment, At__Environment, environment,
    AT__ANSWER__ANSWER_ENVIRONMENT)
GLUE_SETTER(tab_new, At__TabNewAnswer, tab_new,
    AT__ANSWER__ANSWER_TAB_NEW)
GLUE_SETTER(new_pane, At__NewPaneAnswer, new_pane,
    AT__ANSWER__ANSWER_NEW_PANE)
GLUE_SETTER(session_new, At__SessionNewAnswer, session_new,
    AT__ANSWER__ANSWER_SESSION_NEW)
GLUE_SETTER(popup, At__PopupAnswer, popup, AT__ANSWER__ANSWER_POPUP)
GLUE_SETTER(picker, At__PickerAnswer, picker, AT__ANSWER__ANSWER_PICKER)
GLUE_SETTER(captured, At__Captured, captured, AT__ANSWER__ANSWER_CAPTURED)
GLUE_SETTER(answers, At__Answers, answers, AT__ANSWER__ANSWER_ANSWERS)
GLUE_SETTER(config_errors, At__ConfigErrors, config_errors,
    AT__ANSWER__ANSWER_CONFIG_ERRORS)
GLUE_SETTER(bindings, At__Bindings, bindings, AT__ANSWER__ANSWER_BINDINGS)
GLUE_SETTER(move, At__MoveAnswer, move, AT__ANSWER__ANSWER_MOVE)
GLUE_SETTER(roles, At__RunningRoles, roles, AT__ANSWER__ANSWER_ROLES)
GLUE_SETTER(output, At__Output, output, AT__ANSWER__ANSWER_OUTPUT)
GLUE_SETTER(started, At__RoleInstance, started, AT__ANSWER__ANSWER_STARTED)
GLUE_SETTER(role_state, At__RoleState, role_state,
    AT__ANSWER__ANSWER_ROLE_STATE)
GLUE_SETTER(processes, At__Processes, processes,
    AT__ANSWER__ANSWER_PROCESSES)
GLUE_SETTER(usages, At__Usages, usages, AT__ANSWER__ANSWER_USAGES)
GLUE_SETTER(window, At__WindowShown, window, AT__ANSWER__ANSWER_WINDOW)
GLUE_SETTER(shown, At__Shown, shown, AT__ANSWER__ANSWER_SHOWN)
GLUE_SETTER(picture, At__PictureTaken, picture, AT__ANSWER__ANSWER_PICTURE)

/* The caller's pane (server-tool.c). */
int
at_glue_caller_pane(const At__CallerFacts *caller, u_int *pane)
{
	return (requests_caller_pane(caller, pane));
}

/*
 * One argument of a tool's program (gap a): Windows joins a pane's words into
 * one command line as given, so each is quoted as CreateProcess and the C
 * runtime read it back; elsewhere the words are the argv itself.
 */
char *
at_glue_program_word(const char *word)
{
#ifdef _WIN32
	char	*w = (char *)word;

	return (win32_argv_to_cmdline(1, &w));
#else
	return (xstrdup(word));
#endif
}

/* A Query's fields are read from the request when it is answered. */
int
at_glue_extra_to_query(__unused struct at_glue_argv *v,
    __unused const At__Query *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A List's fields are read from the request when it is answered. */
int
at_glue_extra_to_list(__unused struct at_glue_argv *v,
    __unused const At__List *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A Picker's rows are read from the request by display-picker. */
int
at_glue_extra_to_picker_open(__unused struct at_glue_argv *v,
    __unused const At__PickerOpen *m, __unused const At__CallerFacts *caller,
    __unused char **cause)
{
	return (0);
}

/* A Capture is lines of text; cells come with the window's cell type. */
int
at_glue_extra_to_pane_capture(__unused struct at_glue_argv *v,
    const At__PaneCapture *m, __unused const At__CallerFacts *caller,
    char **cause)
{
	if (m->form == AT__CAPTURE_FORM__CAPTURE_CELLS) {
		*cause = xstrdup("a capture as cells is not built yet");
		return (-1);
	}
	return (0);
}

/*
 * The command role's half: a person's command as the fields the options
 * don't place. The command role is a later task (section 5).
 */
int
at_glue_extra_from_query(__unused struct command *cmd, __unused At__Query *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_list(__unused struct command *cmd, __unused At__List *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_picker_open(__unused struct command *cmd,
    __unused At__PickerOpen *m,
    char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_pane_capture(__unused struct command *cmd,
    __unused At__PaneCapture *m, char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}

int
at_glue_extra_from_hook_set(__unused struct command *cmd,
    __unused At__HookSet *m, char **cause)
{
	*cause = xstrdup("the command role is not built yet");
	return (-1);
}
