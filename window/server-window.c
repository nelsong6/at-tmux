/* $OpenBSD$ */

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
 * The window's messages to the sessions role (ATT-55): the window takes a
 * terminal client's place, but has no console. Its Attach carries what a
 * terminal client's identify sequence and command did; its input is typed
 * (keys as tmux keys, mouse events, paste, focus, its size) and goes straight
 * to where tty-keys.c would have delivered what it parsed. Its drawing is
 * tty-cells.c.
 */

#include <sys/types.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "window.h"
#include "at/wire.pb-c.h"
#include "ordos/roles.h"

static void	server_window_shown_check(u_int);
static void	server_window_picture_sent(void);
static void	server_window_picture_lost(u_int);
static void	server_window_picture_taken(u_int, const At__PictureTaken *);
static void	server_window_held_carried(u_int, int, held_answer_cb, void *);
static void	server_window_held_cancel(void *);

/* Held waits on what a window shows (answer.h), which this piece answers. */
static const struct shown_waits server_window_held = {
	.carried = server_window_held_carried,
	.cancel = server_window_held_cancel
};

/* After the attach command: a window that didn't attach ends. */
static enum command_result
server_window_attached(struct command_item *item, __unused void *data)
{
	u_int	client = command_item_client(item);

	if (!client_is_attached(client))
		client_exit(client);
	return (COMMAND_NORMAL);
}

/* A colour from the window, as tmux holds it. */
static int
server_window_colour(const At__Colour *ac)
{
	if (ac == NULL)
		return (-1);
	switch (ac->kind) {
	case AT__COLOUR_KIND__COLOUR_RGB:
		return (draw_colour_rgb(ac->value));
	case AT__COLOUR_KIND__COLOUR_INDEXED:
		return (draw_colour_indexed(ac->value));
	default:
		return (-1);
	}
}

/* The window's colours and theme. */
static void
server_window_colours(u_int client, const At__Colours *co)
{
	enum terminal_theme	theme;

	if (co == NULL)
		return;
	tty_cells_set_colours(client, server_window_colour(co->fg),
	    server_window_colour(co->bg), co->palette, co->n_palette);
	switch (co->theme) {
	case AT__THEME__THEME_DARK:
		theme = TERMINAL_THEME_DARK;
		break;
	case AT__THEME__THEME_LIGHT:
		theme = TERMINAL_THEME_LIGHT;
		break;
	default:
		theme = TERMINAL_THEME_UNKNOWN;
		break;
	}
	client_set_theme(client, theme);
}

/* The window's size, in cells and a cell's pixels. */
static void
server_window_size(u_int client, const At__Resize *rs)
{
	client_window_size(client, rs->cols, rs->rows, rs->cell_width,
	    rs->cell_height);
}

/*
 * A window's tty: no console, its drawing as cells (tty-cells.c). Its size
 * and colours come next, from its Attach or, carried by upgrade-server, from
 * the build before.
 */
static void
server_window_tty(u_int client)
{
	client_window_tty(client);
	tty_cells_create(client);
}

/* The window attaches: a terminal client's identify and command, typed. */
static void
server_window_attach(u_int client, const At__Attach *at)
{
	struct client_window_facts	 wf;
	struct command_list		*list;
	struct command_state		*state = NULL;
	const char			**names, **values;
	char				*argv[5], *cause;
	int				 argc = 0;
	size_t				 i;

	memset(&wf, 0, sizeof wf);
	wf.read_only = at->read_only;
	wf.ignore_size = at->ignore_size;
	wf.cwd = at->working_directory;
	wf.pid = at->pid;
	names = xcalloc(at->n_environment + 1, sizeof *names);
	values = xcalloc(at->n_environment + 1, sizeof *values);
	for (i = 0; i < at->n_environment; i++) {
		names[i] = at->environment[i]->name;
		values[i] = at->environment[i]->value;
	}
	wf.names = names;
	wf.values = values;
	wf.nenvironment = at->n_environment;
	client_become_window(client, &wf);
	free(names);
	free(values);

	server_window_tty(client);
	if (at->size != NULL)
		server_window_size(client, at->size);
	server_window_colours(client, at->colours);
	client_identify_window(client);

	/* A window ready once it connects (the move's new one) is up now. */
	if (client_pid(client) > 0)
		started_connected((pid_t)client_pid(client));
	/* Asks for the world's window waiting for one are answered. */
	raise_window_connected(client);

	client_start_config(client);

	if (at->create) {
		argv[argc++] = xstrdup("session");
		argv[argc++] = xstrdup("new");
		if (*at->session != '\0') {
			argv[argc++] = xstrdup("-A");
			argv[argc++] = xstrdup("-s");
			argv[argc++] = xstrdup(at->session);
		}
	} else {
		argv[argc++] = xstrdup("session");
		argv[argc++] = xstrdup("attach");
		if (*at->session != '\0') {
			argv[argc++] = xstrdup("-t");
			argv[argc++] = xstrdup(at->session);
		}
	}
	list = command_parse_words(argc, argv, &cause);
	for (i = 0; i < (size_t)argc; i++)
		free(argv[i]);
	if (list == NULL) {
		command_queue_error(client, cause);
		free(cause);
		client_exit(client);
		return;
	}
	if (client_is_low_trust(client))
		state = command_state_new_low_trust();
	command_queue_list(client, list, state);
	if (state != NULL)
		command_state_free(state);
	command_list_free(list);
	command_queue_callback(client, "server_window_attached",
	    server_window_attached, NULL);
}

/* A tmux key code from a typed key. */
static key_code
server_window_key_code(const At__Key *k)
{
	key_code	key;

	switch (k->key_case) {
	case AT__KEY__KEY_TEXT:
		key = key_of_text(k->text);
		if (key == KEYC_NONE || key == KEYC_UNKNOWN)
			return (key);
		/* C-a is a with Ctrl, as tty-keys.c makes ^A. */
		if (k->ctrl) {
			if (key < 0x80)
				key = tolower((int)key);
			key |= KEYC_CTRL;
		}
		break;
	case AT__KEY__KEY_NAMED:
		switch (k->named) {
		case AT__NAMED_KEY__KEY_ENTER:
			key = C0_CR;
			break;
		case AT__NAMED_KEY__KEY_TAB:
			key = C0_HT;
			break;
		case AT__NAMED_KEY__KEY_ESCAPE:
			key = C0_ESC;
			break;
		case AT__NAMED_KEY__KEY_WIN:
			key = KEYC_WIN;
			break;
		default:
			/* Backspace to keypad period are tmux's order. */
			if (k->named < AT__NAMED_KEY__KEY_BACKSPACE ||
			    k->named > AT__NAMED_KEY__KEY_KP_PERIOD)
				return (KEYC_UNKNOWN);
			key = KEYC_BSPACE +
			    (k->named - AT__NAMED_KEY__KEY_BACKSPACE);
			break;
		}
		if (k->ctrl)
			key |= KEYC_CTRL;
		if (k->shift)
			key |= KEYC_SHIFT;
		break;
	default:
		return (KEYC_UNKNOWN);
	}
	if (k->meta)
		key |= KEYC_META;
	return (key);
}

/* Fire a key event as tty-keys.c does. */

/* A key. */
static void
server_window_key(u_int client, const At__Key *k)
{
	key_code	key = server_window_key_code(k);

	if (key == KEYC_NONE || key == KEYC_UNKNOWN) {
		log_debug("%s: a key with no tmux key", client_name(client));
		return;
	}
	log_debug("%s: key %#llx", client_name(client), key);
	if (k->key_case == AT__KEY__KEY_TEXT)
		client_key(client, key, k->text, strlen(k->text));
	else
		client_key(client, key, NULL, 0);
}

/* A mouse event, filled as tty-keys.c fills one from SGR mouse input. */
static void
server_window_mouse(u_int client, const At__Mouse *mo)
{
	struct client_mouse_event	cm;

	memset(&cm, 0, sizeof cm);
	switch (mo->button) {
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_LEFT:
		cm.button = CLIENT_MOUSE_LEFT;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_MIDDLE:
		cm.button = CLIENT_MOUSE_MIDDLE;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_RIGHT:
		cm.button = CLIENT_MOUSE_RIGHT;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_UP:
		cm.button = CLIENT_MOUSE_WHEEL_UP;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_DOWN:
		cm.button = CLIENT_MOUSE_WHEEL_DOWN;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_LEFT:
		cm.button = CLIENT_MOUSE_WHEEL_LEFT;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_RIGHT:
		cm.button = CLIENT_MOUSE_WHEEL_RIGHT;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_8:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_9:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_10:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_11:
		cm.button = CLIENT_MOUSE_8 +
		    (mo->button - AT__MOUSE_BUTTON__MOUSE_BUTTON_8);
		break;
	default:
		cm.button = CLIENT_MOUSE_NONE;
		break;
	}
	if (mo->action == AT__MOUSE_ACTION__MOUSE_RELEASE)
		cm.action = CLIENT_MOUSE_RELEASE;
	else if (mo->action == AT__MOUSE_ACTION__MOUSE_MOTION)
		cm.action = CLIENT_MOUSE_MOTION;
	else
		cm.action = CLIENT_MOUSE_PRESS;
	cm.shift = mo->shift;
	cm.meta = mo->meta;
	cm.ctrl = mo->ctrl;
	cm.col = mo->col;
	cm.row = mo->row;
	client_mouse(client, &cm);
}

/* Pasted text, to the active pane, in bracketed-paste marks if it asked. */

/* The window gained or lost the focus, as tty-keys.c does for focus reports. */

/* The window's new size, as MSG_RESIZE does with pixels included. */

/* The system clipboard's text, answering a ClipboardGet. */

/*
 * The window is detaching: as a terminal client detached, it is answered
 * with Exit (Detached) and its connection closes (tty_cells_exit); its
 * session stays.
 */

/* One message from a window. */
static void
server_window_dispatch(u_int client, const void *data, size_t len)
{
	At__ToSessions	*ts;
	At__FromWindow	*fw;

	ts = at__to_sessions__unpack(NULL, len, data);
	if (ts == NULL || ts->message_case != AT__TO_SESSIONS__MESSAGE_WINDOW) {
		log_debug("client %u: not a window's message", client);
		goto bad;
	}
	fw = ts->window;

	if (fw->message_case == AT__FROM_WINDOW__MESSAGE_ATTACH) {
		if (client_is_window(client) || client_is_identified(client))
			goto bad;
		server_window_attach(client, fw->attach);
		goto out;
	}
	if (!client_is_window(client))
		goto bad;
	if (client_is_exiting(client))
		goto out;

	switch (fw->message_case) {
	case AT__FROM_WINDOW__MESSAGE_RESIZE:
		client_resized(client, fw->resize->cols, fw->resize->rows,
		    fw->resize->cell_width, fw->resize->cell_height);
		break;
	case AT__FROM_WINDOW__MESSAGE_COLOURS:
		server_window_colours(client, fw->colours);
		break;
	case AT__FROM_WINDOW__MESSAGE_KEY:
		server_window_key(client, fw->key);
		break;
	case AT__FROM_WINDOW__MESSAGE_MOUSE:
		server_window_mouse(client, fw->mouse);
		break;
	case AT__FROM_WINDOW__MESSAGE_PASTE:
		client_paste(client, (const char *)fw->paste->text.data,
		    fw->paste->text.len);
		break;
	case AT__FROM_WINDOW__MESSAGE_FOCUS:
		client_focus(client, fw->focus->focused);
		break;
	case AT__FROM_WINDOW__MESSAGE_CLIPBOARD:
		client_clipboard_answer(client,
		    (const char *)fw->clipboard->text.data,
		    fw->clipboard->text.len);
		break;
	case AT__FROM_WINDOW__MESSAGE_EFFECTS:
		tty_at_effects_names(client, fw->effects->names,
		    fw->effects->n_names);
		break;
	case AT__FROM_WINDOW__MESSAGE_DETACH:
		client_detach_asked(client);
		break;
	case AT__FROM_WINDOW__MESSAGE_SHOWN:
		tty_cells_set_shown(client, fw->shown->through,
		    fw->shown->native);
		server_window_shown_check(client);
		break;
	case AT__FROM_WINDOW__MESSAGE_PICTURE_TAKEN:
		server_window_picture_taken(client, fw->picture_taken);
		break;
	default:
		goto bad;
	}

out:
	at__to_sessions__free_unpacked(ts, NULL);
	return;

bad:
	if (ts != NULL)
		at__to_sessions__free_unpacked(ts, NULL);
	connection_end(client);
}

/* ----------------------------------------------------------- wait-shown */

/*
 * wait-shown: answered once the window showing a session has shown every Draw
 * sent to it before the ask, as the window tells it (Shown), never asked again
 * or timed (kb ordos-no-polling-between-our-pieces). What the commands before
 * it changed is drawn at the end of the server's pass, so the ask's mark is
 * the last Draw sent once that pass's batches have gone (server_window_shown_sent).
 */
struct shown_wait {
	struct command_item		*item;		/* NULL: held */
	held_answer_cb			 cb;		/* a held one's answer */
	void				*data;
	int				 moved_picture;	/* a window-picture a move cut */
	u_int				 client;
	uint64_t			 through;	/* 0: not fixed yet */
	TAILQ_ENTRY(shown_wait)		 entry;
};
static TAILQ_HEAD(, shown_wait) shown_waits = TAILQ_HEAD_INITIALIZER(shown_waits);

/* Free an answer no sink took (answer_message). */
static void
server_window_message_free(void *m)
{
	protobuf_c_message_free_unpacked(m, NULL);
}

static void
server_window_shown_answer(struct shown_wait *sw)
{
	At__Shown	*m;
	uint64_t	 native, through;

	through = tty_cells_shown(sw->client, &native);
	m = xcalloc(1, sizeof *m);
	at__shown__init(m);
	m->through = through;
	m->native = native;
	if (sw->item == NULL) {
		sw->cb(sw->data, AT__ANSWER__ANSWER_SHOWN, m, NULL);
		return;
	}
	command_print(sw->item, "shown through %llu native %llu",
	    (unsigned long long)through, (unsigned long long)native);
	answer_message(sw->item, AT__ANSWER__ANSWER_SHOWN, m,
	    server_window_message_free);
	command_continue(sw->item);
}

/* A wait-shown ends without its answer: its asker is told why. */
static void
server_window_shown_fail(struct shown_wait *sw, const char *why)
{
	if (sw->item == NULL) {
		sw->cb(sw->data, 0, NULL, why);
		return;
	}
	command_error(sw->item, "%s", why);
	command_continue(sw->item);
}

/* Answer c's waits whose mark its window has shown. */
static void
server_window_shown_check(u_int client)
{
	struct shown_wait	*sw, *sw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->client != client || sw->through == 0 ||
		    tty_cells_shown(client, NULL) < sw->through)
			continue;
		TAILQ_REMOVE(&shown_waits, sw, entry);
		server_window_shown_answer(sw);
		free(sw);
	}
}

/* This pass's batches have gone: each new wait's mark is its window's last Draw. */
void
server_window_shown_sent(void)
{
	struct shown_wait	*sw, *sw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->through != 0)
			continue;
		/* Carried by a move: told now the new build draws. */
		if (sw->moved_picture || !client_exists(sw->client) ||
		    !client_is_window(sw->client)) {
			TAILQ_REMOVE(&shown_waits, sw, entry);
			server_window_shown_fail(sw, sw->moved_picture ?
			    "ordos moved while the window was taking the "
			    "picture; ask again" :
			    "the window went before it showed what was drawn");
			free(sw);
			continue;
		}
		sw->through = tty_cells_update(sw->client);
		if (sw->through == 0 ||
		    tty_cells_shown(sw->client, NULL) >= sw->through) {
			/* Nothing drawn yet, or shown already. */
			TAILQ_REMOVE(&shown_waits, sw, entry);
			server_window_shown_answer(sw);
			free(sw);
		}
	}
	server_window_picture_sent();
}

/* A window's connection has gone: what waited on it is told so. */
static void
server_window_shown_lost(u_int client)
{
	struct shown_wait	*sw, *sw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->client != client)
			continue;
		TAILQ_REMOVE(&shown_waits, sw, entry);
		server_window_shown_fail(sw, "the window went before it showed "
		    "what was drawn");
		free(sw);
	}
	server_window_picture_lost(client);
}

/*
 * A client has gone (an event, ORD-23): a raise-window waiting on it, and what
 * waited for a window to show, end.
 */
static void
server_window_client_lost(struct event_facts *ef, __unused void *data)
{
#ifdef HAVE_AT_PROTOCOL
	tty_at_forget(ef->client);
#endif
	if (!client_exists(ef->client))
		return;
	raise_window_client_lost(ef->client);
	server_window_shown_lost(ef->client);
}

/* A window's message on its connection (connection.h). */
static void
server_window_message(u_int id, const struct connection_message *cm)
{
	if (client_exists(id))
		server_window_dispatch(id, cm->data, cm->size);
}

/* Every client's drawing of this pass is sent: what wait-shown waits for. */
static void
server_window_drawn(__unused struct event_facts *ef, __unused void *data)
{
	server_window_shown_sent();
}

#ifdef HAVE_AT_PROTOCOL
/* A pane's program wrote an at-protocol message: the link's, if it is one. */
static void
server_window_pane_message(struct event_facts *ef, __unused void *data)
{
	if (pane_exists(ef->pane) &&
	    tty_at_from_pane(ef->pane, ef->data, ef->size))
		ef->answer = 1;
}

/* A pane's program is replaced or gone: its spare-space request goes. */
static void
server_window_pane_reset(struct event_facts *ef, __unused void *data)
{
	if (pane_exists(ef->pane))
		tty_at_pane_reset(ef->pane);
}

/*
 * A client was drawn again: what it shows may have moved its spare space
 * (ATT-37), or be another window, with another effect (ATT-43).
 */
static void
server_window_redrawn(struct event_facts *ef, __unused void *data)
{
	if (!client_exists(ef->client))
		return;
	tty_at_spare_update(ef->client);
	tty_at_background_update(ef->client);
}

/* A window's effect set by hand reaches the terminal (ATT-43). */
static void
server_window_option(struct event_facts *ef, __unused void *data)
{
	if (strcmp(ef->name, AMBIENCE_EFFECT_OPTION) == 0)
		tty_at_background_all();
}
#endif

/* The window link's registrations with the core (ORD-23), before it starts. */
void
window_register(void)
{
	tty_cells_part_register();
	connection_handle(CONNECTION_LANGUAGE_WINDOW, CONNECTION_LANGUAGE_WINDOW,
	    server_window_message);
	event_listen(EVENT_CLIENT_LOST, server_window_client_lost, NULL);
	event_listen(EVENT_DRAWN, server_window_drawn, NULL);
	command_register(&cmd_raise_window_entry);
	command_register(&cmd_wait_shown_entry);
	command_register(&cmd_window_picture_entry);
	shown_waits_register(&server_window_held);
#ifdef HAVE_AT_PROTOCOL
	terminal_dialect_register(&tty_at_dialect);
	format_register("at_protocol_version", tty_at_format_version);
	event_listen(EVENT_PANE_MESSAGE, server_window_pane_message, NULL);
	event_listen(EVENT_PANE_RESET, server_window_pane_reset, NULL);
	event_listen(EVENT_CLIENT_REDRAWN, server_window_redrawn, NULL);
	event_listen(EVENT_OPTION_APPLIED, server_window_option, NULL);
#endif
}

static enum command_result	cmd_wait_shown_exec(struct command *,
				    struct command_item *);

/* Registered by the window link (window_register). */
const struct command_entry cmd_wait_shown_entry = {
	.piece = "window",
	.noun = "window",
	.verb = "wait-shown",
	.name = "wait-shown",
	.alias = NULL,

	.args = "t:",
	.lower = 0,
	.upper = 0,
	.usage = "[-t target-session]",

	.target = { 't', COMMAND_FIND_SESSION, 0 },

	.flags = 0,
	.exec = cmd_wait_shown_exec
};

static enum command_result
cmd_wait_shown_exec(__unused struct command *self, struct command_item *item)
{
	u_int			 s = command_target_session(item);
	u_int			*clients, n, i, found = ORDOS_NONE;
	struct shown_wait	*sw;

	/* The window showing it; of several, the one used last. */
	n = client_list(&clients);
	for (i = 0; i < n; i++) {
		if (!client_is_window(clients[i]) ||
		    client_is_dead(clients[i]) ||
		    client_is_exiting(clients[i]) ||
		    client_session(clients[i]) != s)
			continue;
		if (found == ORDOS_NONE ||
		    client_activity(clients[i]) > client_activity(found))
			found = clients[i];
	}
	free(clients);
	if (found == ORDOS_NONE) {
		command_error(item, "no window shows session %s",
		    session_name(s));
		return (COMMAND_ERROR);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->client = found;
	/* A tool's is held off its queue, carried by a move. */
	if (answer_hold(item, found, 1, &sw->cb, &sw->data)) {
		TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
		return (COMMAND_NORMAL);
	}
	sw->item = item;
	TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
	return (COMMAND_WAIT);
}

/* -------------------------------------------------------- window-picture */

/*
 * window-picture: the picture of the window showing a session, from the
 * window's own renderer, never a capture API (ATT-128). Its mark is wait-shown's:
 * the last Draw sent to that window once the pass the ask ran in has sent its
 * batches. Once fixed, the window is asked for the frame holding it (ToWindow
 * Picture) and writes it to the file; its PictureTaken answers the asker. The
 * window answers its asks in order, so each answer is the oldest ask sent to it.
 * A picture is never of no Draw at all: an ask whose window has been sent
 * nothing yet makes it draw, and waits for a pass that sends a batch.
 */
struct picture_wait {
	struct command_item		*item;		/* NULL: held, or stale */
	held_answer_cb			 cb;		/* a held one's answer */
	void				*data;
	int				 stale;		/* nobody waits for it */
	u_int				 client;
	char				*file;
	uint64_t			 through;	/* 0: not fixed yet */
	int				 asked;		/* Picture sent */
	TAILQ_ENTRY(picture_wait)	 entry;
};
static TAILQ_HEAD(, picture_wait) picture_waits =
    TAILQ_HEAD_INITIALIZER(picture_waits);

static void
server_window_picture_free(struct picture_wait *pw)
{
	TAILQ_REMOVE(&picture_waits, pw, entry);
	free(pw->file);
	free(pw);
}

/* Ask the window for the frame holding pw's mark. */
static void
server_window_picture_ask(struct picture_wait *pw)
{
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	At__ToWindow		 tw = AT__TO_WINDOW__INIT;
	At__Picture		 p = AT__PICTURE__INIT;
	size_t			 size;
	uint8_t			*buf;

	p.through = pw->through;
	p.file = pw->file;
	tw.message_case = AT__TO_WINDOW__MESSAGE_PICTURE;
	tw.picture = &p;
	fs.message_case = AT__FROM_SESSIONS__MESSAGE_WINDOW;
	fs.window = &tw;
	size = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(size == 0 ? 1 : size);
	at__from_sessions__pack(&fs, buf);
	if (connection_send(pw->client, CONNECTION_LANGUAGE_WINDOW, -1, buf,
	    size) != 0)
		log_debug("%s: picture not asked", client_name(pw->client));
	else if (draw_tap_wanted())
		draw_tap_sent_cells(pw->client, buf, size);
	free(buf);
	pw->asked = 1;
	log_debug("%s: picture through %llu asked", client_name(pw->client),
	    (unsigned long long)pw->through);
}

/* This pass's batches have gone: each new ask's mark is its window's last Draw. */
static void
server_window_picture_sent(void)
{
	struct picture_wait	*pw, *pw1;

	TAILQ_FOREACH_SAFE(pw, &picture_waits, entry, pw1) {
		if (pw->through != 0)
			continue;
		pw->through = tty_cells_update(pw->client);
		if (pw->through != 0)
			server_window_picture_ask(pw);
	}
}

/* A window-picture ends without its picture: its asker is told why. */
static void
server_window_picture_fail(struct picture_wait *pw, const char *why)
{
	if (pw->stale)
		return;
	if (pw->item == NULL) {
		pw->cb(pw->data, 0, NULL, why);
		return;
	}
	command_error(pw->item, "%s", why);
	command_continue(pw->item);
}

/* The window has written a picture, or says why not: the oldest ask sent to it. */
static void
server_window_picture_taken(u_int client, const At__PictureTaken *taken)
{
	struct picture_wait	*pw;
	At__PictureTaken	*m;
	char			*why;

	TAILQ_FOREACH(pw, &picture_waits, entry) {
		if (pw->client == client && pw->asked)
			break;
	}
	if (pw == NULL) {
		log_debug("%s: a picture nobody asked for", client_name(client));
		return;
	}
	if (pw->stale) {
		/* Asked before a move, or by an asker that has gone. */
		log_debug("%s: picture through %llu nobody waits for",
		    client_name(client), (unsigned long long)taken->through);
		server_window_picture_free(pw);
		return;
	}
	if (taken->error != NULL && *taken->error != '\0')
		server_window_picture_fail(pw, taken->error);
	else if (taken->through < pw->through) {
		xasprintf(&why, "the window wrote a frame older than what was "
		    "drawn (through %llu, drawn through %llu)",
		    (unsigned long long)taken->through,
		    (unsigned long long)pw->through);
		server_window_picture_fail(pw, why);
		free(why);
	} else {
		m = xcalloc(1, sizeof *m);
		at__picture_taken__init(m);
		m->through = taken->through;
		m->width = taken->width;
		m->height = taken->height;
		m->file = xstrdup(pw->file);
		m->error = xstrdup("");
		if (pw->item == NULL)
			pw->cb(pw->data, AT__ANSWER__ANSWER_PICTURE, m, NULL);
		else {
			command_print(pw->item, "picture through %llu %ux%u %s",
			    (unsigned long long)m->through, m->width, m->height,
			    m->file);
			answer_message(pw->item, AT__ANSWER__ANSWER_PICTURE, m,
			    server_window_message_free);
			command_continue(pw->item);
		}
	}
	server_window_picture_free(pw);
}

/* A window's connection has gone: its asks are told so. */
static void
server_window_picture_lost(u_int client)
{
	struct picture_wait	*pw, *pw1;

	TAILQ_FOREACH_SAFE(pw, &picture_waits, entry, pw1) {
		if (pw->client != client)
			continue;
		server_window_picture_fail(pw, "the window went before it "
		    "wrote the picture");
		server_window_picture_free(pw);
	}
}

/* Whether a file names its folder from the root: the window writes it, not the asker. */
static int
server_window_full_path(const char *f)
{
#ifdef _WIN32
	if (((f[0] >= 'A' && f[0] <= 'Z') || (f[0] >= 'a' && f[0] <= 'z')) &&
	    f[1] == ':' && (f[2] == '\\' || f[2] == '/'))
		return (1);
	return ((f[0] == '\\' || f[0] == '/') && (f[1] == '\\' || f[1] == '/'));
#else
	return (f[0] == '/');
#endif
}

static enum command_result	cmd_window_picture_exec(struct command *,
				    struct command_item *);

/* Registered by the window link (window_register); the names phase names it. */
const struct command_entry cmd_window_picture_entry = {
	.piece = "window",
	.noun = "window",
	.verb = "picture",
	.name = "window-picture",
	.alias = NULL,

	.args = "t:",
	.lower = 1,
	.upper = 1,
	.usage = "[-t target-session] file",

	.target = { 't', COMMAND_FIND_SESSION, 0 },

	.flags = 0,
	.exec = cmd_window_picture_exec
};

static enum command_result
cmd_window_picture_exec(struct command *self, struct command_item *item)
{
	u_int			 s = command_target_session(item);
	const char		*file = command_args_string(self, 0);
	u_int			*clients, n, i, found = ORDOS_NONE;
	struct picture_wait	*pw;

	if (!server_window_full_path(file)) {
		command_error(item, "%s is not a full path: the window writes "
		    "it, from its own folder", file);
		return (COMMAND_ERROR);
	}
	/* The window showing it; of several, the one used last (as wait-shown). */
	n = client_list(&clients);
	for (i = 0; i < n; i++) {
		if (!client_is_window(clients[i]) ||
		    client_is_dead(clients[i]) ||
		    client_is_exiting(clients[i]) ||
		    client_session(clients[i]) != s)
			continue;
		if (found == ORDOS_NONE ||
		    client_activity(clients[i]) > client_activity(found))
			found = clients[i];
	}
	free(clients);
	if (found == ORDOS_NONE) {
		command_error(item, "no window shows session %s",
		    session_name(s));
		return (COMMAND_ERROR);
	}
	/* A window sent nothing yet draws now: no picture is of no Draw. */
	if (tty_cells_update(found) == 0)
		client_redraw(found);
	pw = xcalloc(1, sizeof *pw);
	pw->client = found;
	pw->file = xstrdup(file);
	/* A tool's is held off its queue; a move answers it, to ask again. */
	if (answer_hold(item, found, 0, &pw->cb, &pw->data)) {
		TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
		return (COMMAND_NORMAL);
	}
	pw->item = item;
	TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
	return (COMMAND_WAIT);
}

/* ------------------------------------------------ held waits and a move */

/*
 * A held wait the old build carried (answer.h's shown_waits): a wait-shown
 * waits again, its mark fixed by the new build's first pass, which follows
 * its redraw of every window, so it is answered by the new build's drawing; a
 * window-picture is told at that pass that ordos moved and to ask again, since
 * the picture the old build asked for may be half taken.
 */
static void
server_window_held_carried(u_int client, int shown, held_answer_cb cb,
    void *data)
{
	struct shown_wait	*sw;

	sw = xcalloc(1, sizeof *sw);
	sw->client = client;
	sw->cb = cb;
	sw->data = data;
	sw->moved_picture = !shown;
	TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
}

/* A held wait's asker has gone: it is forgotten, an asked picture kept stale. */
static void
server_window_held_cancel(void *data)
{
	struct shown_wait	*sw, *sw1;
	struct picture_wait	*pw, *pw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->item == NULL && sw->data == data) {
			TAILQ_REMOVE(&shown_waits, sw, entry);
			free(sw);
		}
	}
	TAILQ_FOREACH_SAFE(pw, &picture_waits, entry, pw1) {
		if (pw->item != NULL || pw->stale || pw->data != data)
			continue;
		if (pw->asked)
			pw->stale = 1;	/* its PictureTaken is still to come */
		else
			server_window_picture_free(pw);
	}
}

/*
 * The pictures a window has been asked for and not yet sent back (the move
 * carries the count, tty-cells.c), and on the new build that many it will
 * send that nobody waits for any more: each is dropped as it comes, so an ask
 * made after the move gets its own picture.
 */
u_int
server_window_pictures_asked(u_int client)
{
	struct picture_wait	*pw;
	u_int			 n = 0;

	TAILQ_FOREACH(pw, &picture_waits, entry)
		n += (pw->client == client && pw->asked);
	return (n);
}

void
server_window_pictures_stale(u_int client, u_int n)
{
	struct picture_wait	*pw;

	while (n-- != 0) {
		pw = xcalloc(1, sizeof *pw);
		pw->client = client;
		pw->file = xstrdup("");
		pw->through = 1;
		pw->asked = 1;
		pw->stale = 1;
		TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
	}
}
