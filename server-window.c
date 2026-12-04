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

#include "tmux.h"
#include "at/wire.pb-c.h"
#include "at-glue.h"

static void	server_window_shown_check(struct client *);
static void	server_window_picture_sent(void);
static void	server_window_picture_lost(struct client *);
static void	server_window_picture_taken(struct client *,
		    const At__PictureTaken *);

/* After the attach command: a window that didn't attach ends. */
static enum cmd_retval
server_window_attached(struct cmdq_item *item, __unused void *data)
{
	struct client	*c = cmdq_get_client(item);

	if (~c->flags & CLIENT_ATTACHED)
		c->flags |= CLIENT_EXIT;
	return (CMD_RETURN_NORMAL);
}

/* A colour from the window, as tmux holds it. */
static int
server_window_colour(const At__Colour *ac)
{
	if (ac == NULL)
		return (-1);
	switch (ac->kind) {
	case AT__COLOUR_KIND__COLOUR_RGB:
		return (colour_join_rgb(ac->value >> 16, (ac->value >> 8) & 0xff,
		    ac->value & 0xff));
	case AT__COLOUR_KIND__COLOUR_INDEXED:
		return ((ac->value & 0xff) | COLOUR_FLAG_256);
	default:
		return (-1);
	}
}

/* The window's colours and theme. */
static void
server_window_colours(struct client *c, const At__Colours *co)
{
	enum client_theme	theme;

	if (co == NULL)
		return;
	tty_cells_set_colours(&c->tty, server_window_colour(co->fg),
	    server_window_colour(co->bg), co->palette, co->n_palette);

	switch (co->theme) {
	case AT__THEME__THEME_DARK:
		theme = THEME_DARK;
		break;
	case AT__THEME__THEME_LIGHT:
		theme = THEME_LIGHT;
		break;
	default:
		theme = THEME_UNKNOWN;
		break;
	}
	if (c->session != NULL) {
		/* Panes that asked to be told (mode 2031) hear of it. */
		session_theme_changed(c->session);
	}
	if (theme == c->theme)
		return;
	c->theme = theme;
	if (c->session == NULL)
		return;
	if (theme == THEME_LIGHT)
		notify_client("client-light-theme", c);
	else if (theme == THEME_DARK)
		notify_client("client-dark-theme", c);
}

/* The window's size, in cells and a cell's pixels. */
static void
server_window_size(struct client *c, const At__Resize *rs)
{
	u_int	sx = rs->cols, sy = rs->rows;

	if (sx == 0)
		sx = 80;
	if (sy == 0)
		sy = 24;
	tty_set_size(&c->tty, sx, sy, rs->cell_width, rs->cell_height);
}

/*
 * A window's tty: no console, its drawing as cells (tty-cells.c). Its size
 * and colours come next, from its Attach or, carried by upgrade-server, from
 * the build before.
 */
void
server_window_tty(struct client *c)
{
	memset(&c->tty, 0, sizeof c->tty);
	c->tty.client = c;
	c->tty.cstyle = SCREEN_CURSOR_DEFAULT;
	c->tty.ccolour = -1;
	c->tty.fg = c->tty.bg = -1;
	c->tty.sx = 80;
	c->tty.sy = 24;
	tty_cells_create(&c->tty);
	c->flags |= CLIENT_CELLS|CLIENT_TERMINAL;
}

/* The window attaches: a terminal client's identify and command, typed. */
static void
server_window_attach(struct client *c, const At__Attach *at)
{
	struct cmd_parse_result	*pr;
	struct cmdq_state	*state = NULL;
	struct args_value	*values;
	char			*argv[4], *var;
	const char		*home;
	int			 argc = 0;
	size_t			 i;

	c->flags |= CLIENT_CELLS|CLIENT_UTF8|CLIENT_TERMINAL;
	/* Its focus comes from its Focus messages, never assumed. */
	c->flags &= ~CLIENT_FOCUSED;
	if (at->read_only)
		c->flags |= CLIENT_READONLY;
	if (at->ignore_size)
		c->flags |= CLIENT_IGNORESIZE;

	if (*at->working_directory != '\0' &&
	    access(at->working_directory, X_OK) == 0)
		c->cwd = xstrdup(at->working_directory);
	else if ((home = find_home()) != NULL)
		c->cwd = xstrdup(home);
	else
		c->cwd = xstrdup("/");
	c->pid = at->pid;
	for (i = 0; i < at->n_environment; i++) {
		xasprintf(&var, "%s=%s", at->environment[i]->name,
		    at->environment[i]->value);
		environ_put(c->environ, var, 0);
		free(var);
	}
	c->term_name = xstrdup("at-terminal");
	c->ttyname = xstrdup(""); /* a window is no terminal device */

	server_window_tty(c);
	if (at->size != NULL)
		server_window_size(c, at->size);
	server_window_colours(c, at->colours);

	c->flags |= CLIENT_IDENTIFIED;
	server_client_set_name(c);
	log_debug("client %p is a window (%ux%u)", c, c->tty.sx, c->tty.sy);
	/* A window ready once it connects (the move's new one) is up now. */
	if (c->pid > 0)
		started_connected(c->pid);
	/* Asks for the world's window waiting for one are answered. */
	raise_window_connected(c);

	/* The first client loads the configuration, as identify does. */
	if (!cfg_finished && c == TAILQ_FIRST(&clients))
		start_cfg();

	if (at->create) {
		argv[argc++] = xstrdup("new-session");
		if (*at->session != '\0') {
			argv[argc++] = xstrdup("-A");
			argv[argc++] = xstrdup("-s");
			argv[argc++] = xstrdup(at->session);
		}
	} else {
		argv[argc++] = xstrdup("attach-session");
		if (*at->session != '\0') {
			argv[argc++] = xstrdup("-t");
			argv[argc++] = xstrdup(at->session);
		}
	}
	values = args_from_vector(argc, argv);
	pr = cmd_parse_from_arguments(values, argc, NULL);
	args_free_values(values, argc);
	free(values);
	for (i = 0; i < (size_t)argc; i++)
		free(argv[i]);

	if (pr->status == CMD_PARSE_ERROR) {
		cmdq_append(c, cmdq_get_error(pr->error));
		free(pr->error);
		c->flags |= CLIENT_EXIT;
		return;
	}
	if (c->flags & CLIENT_LOWTRUST)
		state = cmdq_new_state(NULL, NULL, CMDQ_STATE_LOWTRUST);
	cmdq_append(c, cmdq_get_command(pr->cmdlist, state));
	if (state != NULL)
		cmdq_free_state(state);
	cmd_list_free(pr->cmdlist);
	cmdq_append(c, cmdq_get_callback(server_window_attached, NULL));
}

/* A tmux key code from a typed key. */
static key_code
server_window_key_code(const At__Key *k)
{
	struct utf8_data	 ud;
	enum utf8_state		 more;
	utf8_char		 uc;
	key_code		 key;
	size_t			 len, i;

	switch (k->key_case) {
	case AT__KEY__KEY_TEXT:
		len = strlen(k->text);
		if (len == 0)
			return (KEYC_NONE);
		if (len == 1 && (u_char)k->text[0] < 0x80)
			key = (u_char)k->text[0];
		else {
			if (len > sizeof ud.data)
				return (KEYC_UNKNOWN);
			more = utf8_open(&ud, (u_char)k->text[0]);
			for (i = 1; i < len && more == UTF8_MORE; i++)
				more = utf8_append(&ud, (u_char)k->text[i]);
			if (more != UTF8_DONE ||
			    utf8_from_data(&ud, &uc) != UTF8_DONE)
				return (KEYC_UNKNOWN);
			key = uc;
		}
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
static void
server_window_fire(struct client *c, key_code key, const struct mouse_event *m,
    const char *buf, size_t len)
{
	struct key_event	*event;

	event = xcalloc(1, sizeof *event);
	event->key = key;
	if (m != NULL)
		memcpy(&event->m, m, sizeof event->m);
	if (len != 0) {
		event->buf = xmalloc(len);
		memcpy(event->buf, buf, len);
		event->len = len;
	}
	if (!server_client_handle_key(c, event)) {
		free(event->buf);
		free(event);
	}
}

/* A key. */
static void
server_window_key(struct client *c, const At__Key *k)
{
	key_code	key = server_window_key_code(k);

	if (key == KEYC_NONE || key == KEYC_UNKNOWN) {
		log_debug("%s: a key with no tmux key", c->name);
		return;
	}
	log_debug("%s: key %#llx", c->name, key);
	if (k->key_case == AT__KEY__KEY_TEXT)
		server_window_fire(c, key, NULL, k->text, strlen(k->text));
	else
		server_window_fire(c, key, NULL, NULL, 0);
}

/* A mouse event, filled as tty-keys.c fills one from SGR mouse input. */
static void
server_window_mouse(struct client *c, const At__Mouse *mo)
{
	struct tty		*tty = &c->tty;
	struct mouse_event	 m;
	u_int			 b;

	switch (mo->button) {
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_LEFT:
		b = MOUSE_BUTTON_1;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_MIDDLE:
		b = MOUSE_BUTTON_2;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_RIGHT:
		b = MOUSE_BUTTON_3;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_UP:
		b = MOUSE_WHEEL_UP;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_DOWN:
		b = MOUSE_WHEEL_DOWN;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_LEFT:
		b = MOUSE_BUTTON_6;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_WHEEL_RIGHT:
		b = MOUSE_BUTTON_7;
		break;
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_8:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_9:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_10:
	case AT__MOUSE_BUTTON__MOUSE_BUTTON_11:
		b = MOUSE_BUTTON_8 +
		    (mo->button - AT__MOUSE_BUTTON__MOUSE_BUTTON_8);
		break;
	default:
		b = 3; /* no button: motion alone */
		break;
	}
	if (mo->action == AT__MOUSE_ACTION__MOUSE_RELEASE && MOUSE_WHEEL(b))
		return;
	if (mo->shift)
		b |= MOUSE_MASK_SHIFT;
	if (mo->meta)
		b |= MOUSE_MASK_META;
	if (mo->ctrl)
		b |= MOUSE_MASK_CTRL;
	if (mo->action == AT__MOUSE_ACTION__MOUSE_MOTION)
		b |= MOUSE_MASK_DRAG;

	memset(&m, 0, sizeof m);
	m.lx = tty->mouse_last_x;
	m.x = mo->col;
	m.ly = tty->mouse_last_y;
	m.y = mo->row;
	m.lb = tty->mouse_last_b;
	m.sgr_b = b;
	if (mo->action == AT__MOUSE_ACTION__MOUSE_RELEASE) {
		m.sgr_type = 'm';
		m.b = 3;
	} else {
		m.sgr_type = 'M';
		m.b = b;
	}
	tty->mouse_last_x = m.x;
	tty->mouse_last_y = m.y;
	tty->mouse_last_b = m.b;

	server_window_fire(c, KEYC_MOUSE, &m, NULL, 0);
}

/* Pasted text, to the active pane, in bracketed-paste marks if it asked. */
static void
server_window_paste(struct client *c, const At__Paste *pa)
{
	struct window_pane	*wp;

	if (c->session == NULL || (c->flags & CLIENT_READONLY))
		return;
	wp = c->session->curw->window->active;
	if (wp == NULL || pa->text.len == 0)
		return;
	server_client_update_latest(c);
	window_pane_paste(wp, KEYC_PASTE_START, (char *)"\033[200~", 6);
	window_pane_paste(wp, KEYC_NONE, (char *)pa->text.data, pa->text.len);
	window_pane_paste(wp, KEYC_PASTE_END, (char *)"\033[201~", 6);
}

/* The window gained or lost the focus, as tty-keys.c does for focus reports. */
static void
server_window_focus(struct client *c, const At__Focus *fo)
{
	struct window	*w;

	if (c->session == NULL || c->session->curw == NULL)
		return;
	w = c->session->curw->window;
	if (fo->focused) {
		c->flags |= CLIENT_FOCUSED;
		window_status_seen();
		notify_client("client-focus-in", c);
		window_update_focus(w);
		server_window_fire(c, KEYC_FOCUS_IN, NULL, NULL, 0);
	} else {
		c->flags &= ~CLIENT_FOCUSED;
		window_update_focus(w);
		notify_client("client-focus-out", c);
		server_window_fire(c, KEYC_FOCUS_OUT, NULL, NULL, 0);
	}
}

/* The window's new size, as MSG_RESIZE does with pixels included. */
static void
server_window_resize(struct client *c, const At__Resize *rs)
{
	server_client_update_latest(c);
	server_window_size(c, rs);
	tty_invalidate(&c->tty);
	recalculate_sizes();
	if (c->overlay_resize == NULL)
		server_client_clear_overlay(c);
	else
		c->overlay_resize(c, c->overlay_data);
	server_redraw_client(c);
	if (c->session != NULL) {
		notify_client("client-resized", c);
		session_set_offer_soon();
	}
}

/* The system clipboard's text, answering a ClipboardGet. */
static void
server_window_clipboard(struct client *c, const At__Clipboard *cb)
{
	struct tty				*tty = &c->tty;
	struct input_request_clipboard_data	 cd;
	char					*out;

	out = xmalloc(cb->text.len + 1);
	memcpy(out, cb->text.data, cb->text.len);
	out[cb->text.len] = '\0';

	cd.buf = out;
	cd.len = cb->text.len;
	input_request_reply(c, INPUT_REQUEST_CLIPBOARD, &cd);

	if (tty->flags & TTY_OSC52QUERY) {
		paste_add(NULL, out, cb->text.len);
		out = NULL;
		evtimer_del(&tty->clipboard_timer);
		tty->flags &= ~TTY_OSC52QUERY;
	}
	free(out);
}

/*
 * The window is detaching: as a terminal client detached, it is answered
 * with Exit (Detached) and its connection closes (tty_cells_exit); its
 * session stays.
 */
static void
server_window_detach(struct client *c)
{
	if (c->session != NULL && (~c->flags & CLIENT_NODETACHFLAGS))
		server_client_detach(c, MSG_DETACH);
	else {
		c->flags |= CLIENT_EXIT;
		c->exit_type = CLIENT_EXIT_DETACH;
	}
}

/* One message from a window. */
void
server_window_dispatch(struct client *c, struct imsg *imsg)
{
	At__ToSessions	*ts;
	At__FromWindow	*fw;
	size_t		 len = imsg->hdr.len - IMSG_HEADER_SIZE;

	ts = at__to_sessions__unpack(NULL, len, imsg->data);
	if (ts == NULL || ts->message_case != AT__TO_SESSIONS__MESSAGE_WINDOW) {
		log_debug("client %p: not a window's message", c);
		goto bad;
	}
	fw = ts->window;

	if (fw->message_case == AT__FROM_WINDOW__MESSAGE_ATTACH) {
		if (c->flags & (CLIENT_CELLS|CLIENT_IDENTIFIED))
			goto bad;
		server_window_attach(c, fw->attach);
		goto out;
	}
	if (~c->flags & CLIENT_CELLS)
		goto bad;
	if (c->flags & CLIENT_EXIT)
		goto out;

	switch (fw->message_case) {
	case AT__FROM_WINDOW__MESSAGE_RESIZE:
		server_window_resize(c, fw->resize);
		break;
	case AT__FROM_WINDOW__MESSAGE_COLOURS:
		server_window_colours(c, fw->colours);
		break;
	case AT__FROM_WINDOW__MESSAGE_KEY:
		server_window_key(c, fw->key);
		break;
	case AT__FROM_WINDOW__MESSAGE_MOUSE:
		server_window_mouse(c, fw->mouse);
		break;
	case AT__FROM_WINDOW__MESSAGE_PASTE:
		server_window_paste(c, fw->paste);
		break;
	case AT__FROM_WINDOW__MESSAGE_FOCUS:
		server_window_focus(c, fw->focus);
		break;
	case AT__FROM_WINDOW__MESSAGE_CLIPBOARD:
		server_window_clipboard(c, fw->clipboard);
		break;
	case AT__FROM_WINDOW__MESSAGE_EFFECTS:
		tty_at_effects_names(&c->tty, fw->effects->names,
		    fw->effects->n_names);
		break;
	case AT__FROM_WINDOW__MESSAGE_DETACH:
		server_window_detach(c);
		break;
	case AT__FROM_WINDOW__MESSAGE_SHOWN:
		tty_cells_set_shown(&c->tty, fw->shown->through,
		    fw->shown->native);
		server_window_shown_check(c);
		break;
	case AT__FROM_WINDOW__MESSAGE_PICTURE_TAKEN:
		server_window_picture_taken(c, fw->picture_taken);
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
	proc_kill_peer(c->peer);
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
	struct cmdq_item		*item;		/* NULL: held */
	held_answer_cb			 cb;		/* a held one's answer */
	void				*data;
	int				 moved_picture;	/* a window-picture a move cut */
	char				*name;		/* carried: its window's name */
	struct client			*c;
	uint64_t			 through;	/* 0: not fixed yet */
	TAILQ_ENTRY(shown_wait)		 entry;
};
static TAILQ_HEAD(, shown_wait) shown_waits = TAILQ_HEAD_INITIALIZER(shown_waits);

static void
server_window_shown_answer(struct shown_wait *sw)
{
	At__Shown	*m;
	uint64_t	 native, through;

	through = tty_cells_shown(&sw->c->tty, &native);
	m = xcalloc(1, sizeof *m);
	at__shown__init(m);
	m->through = through;
	m->native = native;
	if (sw->item == NULL) {
		sw->cb(sw->data, AT__ANSWER__ANSWER_SHOWN, m, NULL);
		return;
	}
	cmdq_print(sw->item, "shown through %llu native %llu",
	    (unsigned long long)through, (unsigned long long)native);
	at_glue_answer_shown(sw->item, m);
	cmdq_continue(sw->item);
}

/* A wait-shown ends without its answer: its asker is told why. */
static void
server_window_shown_fail(struct shown_wait *sw, const char *why)
{
	if (sw->item == NULL) {
		sw->cb(sw->data, 0, NULL, why);
		return;
	}
	cmdq_error(sw->item, "%s", why);
	cmdq_continue(sw->item);
}

static void
server_window_shown_free(struct shown_wait *sw)
{
	free(sw->name);
	free(sw);
}

/* A carried wait's window, by the name it had, or NULL. */
static struct client *
server_window_by_name(const char *name)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if ((c->flags & CLIENT_CELLS) &&
		    (~c->flags & (CLIENT_DEAD|CLIENT_EXIT)) &&
		    c->name != NULL && strcmp(c->name, name) == 0)
			return (c);
	}
	return (NULL);
}

/* Answer c's waits whose mark its window has shown. */
static void
server_window_shown_check(struct client *c)
{
	struct shown_wait	*sw, *sw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->c != c || sw->through == 0 ||
		    tty_cells_shown(&c->tty, NULL) < sw->through)
			continue;
		TAILQ_REMOVE(&shown_waits, sw, entry);
		server_window_shown_answer(sw);
		server_window_shown_free(sw);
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
		if (sw->name != NULL)
			sw->c = server_window_by_name(sw->name);
		if (sw->moved_picture || sw->c == NULL) {
			TAILQ_REMOVE(&shown_waits, sw, entry);
			server_window_shown_fail(sw, sw->moved_picture ?
			    "ordos moved while the window was taking the "
			    "picture; ask again" :
			    "the window went before it showed what was drawn");
			server_window_shown_free(sw);
			continue;
		}
		sw->through = tty_cells_update(&sw->c->tty);
		if (sw->through == 0 ||
		    tty_cells_shown(&sw->c->tty, NULL) >= sw->through) {
			/* Nothing drawn yet, or shown already. */
			TAILQ_REMOVE(&shown_waits, sw, entry);
			server_window_shown_answer(sw);
			server_window_shown_free(sw);
		}
	}
	server_window_picture_sent();
}

/* A window's connection has gone: what waited on it is told so. */
void
server_window_shown_lost(struct client *c)
{
	struct shown_wait	*sw, *sw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->c != c)
			continue;
		TAILQ_REMOVE(&shown_waits, sw, entry);
		server_window_shown_fail(sw, "the window went before it showed "
		    "what was drawn");
		server_window_shown_free(sw);
	}
	server_window_picture_lost(c);
}

static enum cmd_retval	cmd_wait_shown_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_wait_shown_entry = {
	.name = "wait-shown",
	.alias = NULL,

	.args = { "t:", 0, 0, NULL },
	.usage = CMD_TARGET_SESSION_USAGE,

	.target = { 't', CMD_FIND_SESSION, 0 },

	.flags = 0,
	.exec = cmd_wait_shown_exec
};

static enum cmd_retval
cmd_wait_shown_exec(__unused struct cmd *self, struct cmdq_item *item)
{
	struct session		*s = cmdq_get_target(item)->s;
	struct client		*c, *found = NULL;
	struct shown_wait	*sw;

	/* The window showing it; of several, the one used last. */
	TAILQ_FOREACH(c, &clients, entry) {
		if ((~c->flags & CLIENT_CELLS) ||
		    (c->flags & (CLIENT_DEAD|CLIENT_EXIT)) || c->session != s)
			continue;
		if (found == NULL || timercmp(&c->activity_time,
		    &found->activity_time, >))
			found = c;
	}
	if (found == NULL) {
		cmdq_error(item, "no window shows session %s", s->name);
		return (CMD_RETURN_ERROR);
	}
	sw = xcalloc(1, sizeof *sw);
	sw->c = found;
	/* A tool's is held off its queue, carried by a move. */
	if (server_tool_hold(item, found, 1, &sw->cb, &sw->data)) {
		TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
		return (CMD_RETURN_NORMAL);
	}
	sw->item = item;
	TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
	return (CMD_RETURN_WAIT);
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
	struct cmdq_item		*item;		/* NULL: held, or stale */
	held_answer_cb			 cb;		/* a held one's answer */
	void				*data;
	int				 stale;		/* nobody waits for it */
	struct client			*c;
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
	struct client		*c = pw->c;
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
	if (proc_send(c->peer, MSG_WINDOW, -1, buf, size) != 0)
		log_debug("%s: picture not asked", c->name);
	else if (tty_record_wanted())
		tty_record_window(c, buf, size);
	free(buf);
	pw->asked = 1;
	log_debug("%s: picture through %llu asked", c->name,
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
		pw->through = tty_cells_update(&pw->c->tty);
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
	cmdq_error(pw->item, "%s", why);
	cmdq_continue(pw->item);
}

/* The window has written a picture, or says why not: the oldest ask sent to it. */
static void
server_window_picture_taken(struct client *c, const At__PictureTaken *taken)
{
	struct picture_wait	*pw;
	At__PictureTaken	*m;
	char			*why;

	TAILQ_FOREACH(pw, &picture_waits, entry) {
		if (pw->c == c && pw->asked)
			break;
	}
	if (pw == NULL) {
		log_debug("%s: a picture nobody asked for", c->name);
		return;
	}
	if (pw->stale) {
		/* Asked before a move, or by an asker that has gone. */
		log_debug("%s: picture through %llu nobody waits for", c->name,
		    (unsigned long long)taken->through);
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
			cmdq_print(pw->item, "picture through %llu %ux%u %s",
			    (unsigned long long)m->through, m->width, m->height,
			    m->file);
			at_glue_answer_picture(pw->item, m);
			cmdq_continue(pw->item);
		}
	}
	server_window_picture_free(pw);
}

/* A window's connection has gone: its asks are told so. */
static void
server_window_picture_lost(struct client *c)
{
	struct picture_wait	*pw, *pw1;

	TAILQ_FOREACH_SAFE(pw, &picture_waits, entry, pw1) {
		if (pw->c != c)
			continue;
		server_window_picture_fail(pw, "the window went before it wrote "
		    "the picture");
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

static enum cmd_retval	cmd_window_picture_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_window_picture_entry = {
	.name = "window-picture",
	.alias = NULL,

	.args = { "t:", 1, 1, NULL },
	.usage = CMD_TARGET_SESSION_USAGE " file",

	.target = { 't', CMD_FIND_SESSION, 0 },

	.flags = 0,
	.exec = cmd_window_picture_exec
};

static enum cmd_retval
cmd_window_picture_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args		*args = cmd_get_args(self);
	struct session		*s = cmdq_get_target(item)->s;
	const char		*file = args_string(args, 0);
	struct client		*c, *found = NULL;
	struct picture_wait	*pw;

	if (!server_window_full_path(file)) {
		cmdq_error(item, "%s is not a full path: the window writes it, "
		    "from its own folder", file);
		return (CMD_RETURN_ERROR);
	}
	/* The window showing it; of several, the one used last (as wait-shown). */
	TAILQ_FOREACH(c, &clients, entry) {
		if ((~c->flags & CLIENT_CELLS) ||
		    (c->flags & (CLIENT_DEAD|CLIENT_EXIT)) || c->session != s)
			continue;
		if (found == NULL || timercmp(&c->activity_time,
		    &found->activity_time, >))
			found = c;
	}
	if (found == NULL) {
		cmdq_error(item, "no window shows session %s", s->name);
		return (CMD_RETURN_ERROR);
	}
	/* A window sent nothing yet draws now: no picture is of no Draw. */
	if (tty_cells_update(&found->tty) == 0)
		server_redraw_client(found);
	pw = xcalloc(1, sizeof *pw);
	pw->c = found;
	pw->file = xstrdup(file);
	/* A tool's is held off its queue; a move answers it, to ask again. */
	if (server_tool_hold(item, found, 0, &pw->cb, &pw->data)) {
		TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
		return (CMD_RETURN_NORMAL);
	}
	pw->item = item;
	TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
	return (CMD_RETURN_WAIT);
}

/* ------------------------------------------------ held waits and a move */

/*
 * A held wait the old build carried (server_tool_upgrade_restore), by its
 * window's name: a wait-shown waits again, its mark fixed by the new build's
 * first pass, which follows its redraw of every window, so it is answered by
 * the new build's drawing; a window-picture is told at that pass that ordos
 * moved and to ask again, since the picture the old build asked for may be
 * half taken.
 */
void
server_window_held_carried(const char *name, int shown, held_answer_cb cb,
    void *data)
{
	struct shown_wait	*sw;

	sw = xcalloc(1, sizeof *sw);
	sw->name = xstrdup(name);
	sw->cb = cb;
	sw->data = data;
	sw->moved_picture = !shown;
	TAILQ_INSERT_TAIL(&shown_waits, sw, entry);
}

/* A held wait's asker has gone: it is forgotten, an asked picture kept stale. */
void
server_window_held_cancel(void *data)
{
	struct shown_wait	*sw, *sw1;
	struct picture_wait	*pw, *pw1;

	TAILQ_FOREACH_SAFE(sw, &shown_waits, entry, sw1) {
		if (sw->item == NULL && sw->data == data) {
			TAILQ_REMOVE(&shown_waits, sw, entry);
			server_window_shown_free(sw);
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
server_window_pictures_asked(struct client *c)
{
	struct picture_wait	*pw;
	u_int			 n = 0;

	TAILQ_FOREACH(pw, &picture_waits, entry)
		n += (pw->c == c && pw->asked);
	return (n);
}

void
server_window_pictures_stale(struct client *c, u_int n)
{
	struct picture_wait	*pw;

	while (n-- != 0) {
		pw = xcalloc(1, sizeof *pw);
		pw->c = c;
		pw->file = xstrdup("");
		pw->through = 1;
		pw->asked = 1;
		pw->stale = 1;
		TAILQ_INSERT_TAIL(&picture_waits, pw, entry);
	}
}
