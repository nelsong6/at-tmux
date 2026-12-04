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
#include <sys/stat.h>

#ifdef __APPLE__
#include <libproc.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <at_protocol.h>

#include "window.h"

/*
 * at-protocol (ATT-7): the language the server speaks to an at-terminal
 * client, one package both compile (romaine-life/at-protocol). The server
 * says hello with its opening requests; a terminal that speaks it answers
 * with its own hello, and when the versions are the same the server sends
 * it each virtual image once, by ID, and draws a placeholder run as a
 * placement of the picture's cells instead of sixel (image-placeholder.c).
 * Any other client, and one whose version differs, keeps getting sixel.
 *
 * The versions are the commits each side's build pinned, so neither can
 * tell which is newer; on a mismatch the server says so to that client and,
 * if its own file on disk is newer than the running process (home-sync
 * switched the installed build under it), hands itself to it.
 */

/* #{at_protocol_version}: the version this build speaks (format.h). */
char *
tty_at_format_version(__unused const struct format_place *place)
{
	return (xstrdup(at_proto_version()));
}

static TAILQ_HEAD(, tty_at_client) tty_at_clients =
    TAILQ_HEAD_INITIALIZER(tty_at_clients);

/* The link's record of a client's terminal, if it has one. */
static struct tty_at_client *
tty_at_find(u_int client)
{
	struct tty_at_client	*tc;

	TAILQ_FOREACH(tc, &tty_at_clients, entry) {
		if (tc->client == client)
			return (tc);
	}
	return (NULL);
}

/* The link's record of a client's terminal, made empty the first time. */
struct tty_at_client *
tty_at_record(u_int client)
{
	struct tty_at_client	*tc;

	if ((tc = tty_at_find(client)) != NULL)
		return (tc);
	tc = xcalloc(1, sizeof *tc);
	tc->client = client;
	TAILQ_INSERT_TAIL(&tty_at_clients, tc, entry);
	return (tc);
}

/* A client has gone: its record goes with it (window_register hears it). */
void
tty_at_forget(u_int client)
{
	struct tty_at_client	*tc;
	u_int			 i;

	if ((tc = tty_at_find(client)) == NULL)
		return;
	TAILQ_REMOVE(&tty_at_clients, tc, entry);
	free(tc->at_images);
	for (i = 0; i < tc->at_neffects; i++)
		free(tc->at_effects[i]);
	free(tc->at_effects);
	free(tc->at_background);
	free(tc);
}

/* Whether a client's terminal takes pictures by ID (the dialect's question). */
static int
tty_at_speaks(u_int client)
{
	struct tty_at_client	*tc = tty_at_find(client);

	return (tc != NULL && tc->at_speaks);
}

/*
 * Send a message whole or not at all (TMUX-240). While the client can't keep
 * up, tmux discards what it would write (TTY_BLOCK) and later redraws, which
 * places every image again; a message discarded then is not sent, so a picture
 * is never thought delivered when it didn't go. Once a message is in the
 * output, nothing is discarded until the output has all gone (TTY_NOBLOCK, as
 * for passthrough and sixel), so it can't be cut off part-way.
 */
static int
tty_at_send(u_int client, const at_proto_msg *msg)
{
	char	*out;
	size_t	 len;

	if (draw_terminal_blocked(client)) {
		log_debug("%s: not sending %s while blocked",
		    client_name(client), at_proto_kind_name(msg->kind));
		return (-1);
	}
	/* A window gets the same message as a plain message of its own. */
	if (tty_cells_has(client))
		return (tty_cells_at_client(client, msg));
	if (at_proto_encode(msg, &out, &len) != 0) {

		log_debug("%s: can't encode %s", client_name(client),
		    at_proto_kind_name(msg->kind));
		return (-1);
	}
	draw_terminal_write_whole(client, out);
	free(out);
	return (0);
}

/* Say hello to the terminal. */
static void
tty_at_hello(u_int client)
{
	at_proto_msg	msg;

	memset(&msg, 0, sizeof msg);
	msg.kind = AT_PROTO_HELLO;
	strlcpy(msg.u.hello.version, at_proto_version(),
	    sizeof msg.u.hello.version);
	tty_at_send(client, &msg);
}

/*
 * The running server's file on disk is newer than the process: home-sync
 * installed a release and switched the current junction under it, or on a
 * Mac or Linux machine a new build was installed over it.
 */
static int
tty_at_installed_is_newer(char *path, size_t pathlen)
{
	struct stat	sb;

	/* Installed over on Linux, the running file's path is still found. */
	if (platform_self_path(path, pathlen) != 0)
		return (0);
	if (stat(path, &sb) != 0)
		return (0);
	return (sb.st_mtime > world_start_seconds());
}

static void	tty_at_effects_free(struct tty_at_client *);

/* The terminal answered hello with its version. */
static void
tty_at_answered(u_int client, const char *version)
{
	struct tty_at_client	*tc = tty_at_record(client);
	const char		*name = client_name(client);
	static int		 upgrading;
	char			 path[4096], *cause;

	strlcpy(tc->at_version, version, sizeof tc->at_version);
	tc->at_spare_sent = 0;
	/*
	 * Its background is sent again; the effects it draws are kept; the
	 * terminal sends them when it likes, and a new list replaces them.
	 */

	tc->at_background_sent = 0;
	free(tc->at_images);
	tc->at_images = NULL;
	tc->at_nimages = 0;
	/*
	 * An empty version names no build: two that say none are not the same
	 * (build.rs refuses to make one, but a terminal's hello is its own).
	 */
	if (*version != '\0' && strcmp(version, at_proto_version()) == 0) {
		log_debug("%s: at-protocol %s, the same as this build", name,
		    version);
		tc->at_speaks = 1;
		client_redraw(client);
		return;
	}
	tc->at_speaks = 0;
	log_debug("%s: at-protocol %s, this build %s", name, version,
	    at_proto_version());
	if (!upgrading && tty_at_installed_is_newer(path, sizeof path)) {
		upgrading = 1;
		if (server_upgrade_request(path, &cause) != 0) {
			client_status_message(client, 0, 1, 0, 0, "The "
			    "terminal speaks at-protocol %.12s and this server "
			    "%.12s; handing the server to the installed tmux "
			    "failed: %s", version, at_proto_version(), cause);
			free(cause);
			return;
		}
		client_status_message(client, 0, 1, 0, 0, "The terminal speaks "
		    "at-protocol %.12s and this server %.12s: handing the "
		    "server to the installed tmux", version,
		    at_proto_version());
		return;
	}
	client_status_message(client, 0, 1, 0, 1, "The terminal speaks "
	    "at-protocol %.12s and this server %.12s: avatars go as sixel "
	    "until both are built from the same at-protocol", version,
	    at_proto_version());
}

static int
tty_at_has(struct tty_at_client *tc, u_int id)
{
	u_int	i;

	for (i = 0; i < tc->at_nimages; i++) {
		if (tc->at_images[i] == id)
			return (1);
	}
	return (0);
}

/* Send a virtual image to the terminal, once; 0 once it has gone. */
static int
tty_at_store(u_int client, const struct draw_picture *pic)
{
	struct tty_at_client	*tc = tty_at_record(client);
	at_proto_msg		 msg;

	if (tty_at_has(tc, pic->at_id))
		return (0);
	memset(&msg, 0, sizeof msg);
	msg.kind = AT_PROTO_IMAGE_STORE;
	msg.u.image_store.id = pic->at_id;
	msg.u.image_store.width = pic->width;
	msg.u.image_store.height = pic->height;
	msg.u.image_store.cols = pic->cols;
	msg.u.image_store.rows = pic->rows;
	msg.u.image_store.format = pic->bpp == 4 ? AT_PROTO_RGBA : AT_PROTO_RGB;
	msg.u.image_store.pixels = pic->pixels;
	msg.u.image_store.len = (size_t)pic->width * pic->height * pic->bpp;
	if (tty_at_send(client, &msg) != 0)
		return (-1);
	tc->at_images = xreallocarray(tc->at_images, tc->at_nimages + 1,
	    sizeof *tc->at_images);
	tc->at_images[tc->at_nimages++] = pic->at_id;
	log_debug("%s: sent image %u as %u (%ux%u, %ux%u cells)",
	    client_name(client), pic->id, pic->at_id, pic->width, pic->height,
	    pic->cols, pic->rows);
	return (0);
}

/*
 * Show cells sc,sr of a virtual image's grid, nx by ny, at x,y on the
 * terminal.
 */
static void
tty_at_place(u_int client, const struct draw_picture *pic, u_int x, u_int y,
    u_int sc, u_int sr, u_int nx, u_int ny)
{
	at_proto_msg	msg;

	if (tty_at_store(client, pic) != 0)
		return;
	memset(&msg, 0, sizeof msg);
	msg.kind = AT_PROTO_IMAGE_PLACE;
	msg.u.image_place.id = pic->at_id;
	msg.u.image_place.col = x;
	msg.u.image_place.row = y;
	msg.u.image_place.src_col = sc;
	msg.u.image_place.src_row = sr;
	msg.u.image_place.cols = nx;
	msg.u.image_place.rows = ny;
	tty_at_send(client, &msg);
}

/*
 * A virtual image is going: every terminal that has it forgets it. The
 * terminals are the link's records (made for a client the first time it is
 * sent anything), so one that never was has none to forget.
 */
static void
tty_at_drop(u_int at_id)
{
	struct tty_at_client	*tc, *tc1;
	at_proto_msg		 msg;
	u_int			 i;

	TAILQ_FOREACH_SAFE(tc, &tty_at_clients, entry, tc1) {
		if (!draw_terminal_open(tc->client) || !tc->at_speaks)
			continue;
		for (i = 0; i < tc->at_nimages; i++) {
			if (tc->at_images[i] == at_id)
				break;
		}
		if (i == tc->at_nimages)
			continue;
		memmove(tc->at_images + i, tc->at_images + i + 1,
		    (tc->at_nimages - i - 1) * sizeof *tc->at_images);
		tc->at_nimages--;
		memset(&msg, 0, sizeof msg);
		msg.kind = AT_PROTO_IMAGE_DROP;
		msg.u.image_drop.id = at_id;
		tty_at_send(tc->client, &msg);
	}
}

/* The terminal is gone: nothing it was sent is known any more. */
static void
tty_at_reset(u_int client)
{
	struct tty_at_client	*tc;

	/* Not made here: a client that has gone has had its record taken. */
	if ((tc = tty_at_find(client)) == NULL)
		return;
	free(tc->at_images);
	tc->at_images = NULL;
	tc->at_nimages = 0;
	tc->at_speaks = 0;
	tc->at_version[0] = '\0';
	tc->at_spare_sent = 0;
	tty_at_effects_free(tc);
}

/*
 * Spare space (ATT-37): a fullscreen at-terminal's rows are whole pixels, so
 * less than a row is left over, which it draws under the last row unless told
 * to put it above a screen row. A program in a pane asks for it above a row
 * of its pane; the server keeps that per pane and tells each client that
 * speaks at-protocol the screen row it comes to, or none, whenever that
 * changes: after the client is drawn (a window or pane change, a resize, the
 * status line moving all redraw it) and when a pane's request changes.
 */

/* Send the terminal a spare-space row, if it isn't the one it has. */
static void
tty_at_spare_space(u_int client, u_int row)
{
	struct tty_at_client	*tc;
	at_proto_msg		 msg;

	if (!draw_terminal_open(client) || !tty_at_speaks(client))
		return;
	tc = tty_at_record(client);
	if (tc->at_spare_sent && tc->at_spare == row)
		return;
	memset(&msg, 0, sizeof msg);
	msg.kind = AT_PROTO_SPARE_SPACE;
	msg.u.spare_space.row = (row == UINT_MAX) ? AT_PROTO_SPARE_NONE : row;
	if (tty_at_send(client, &msg) != 0)
		return;
	tc->at_spare = row;
	tc->at_spare_sent = 1;
	if (row == UINT_MAX)
		log_debug("%s: spare space none", client_name(client));
	else {
		log_debug("%s: spare space above row %u", client_name(client),
		    row);
	}
}

/* A pane with a request whose rows are the whole width of its window. */
static int
tty_at_spare_pane(u_int tab, u_int pane)
{
	u_int	row, xoff, yoff, sx, sy, tsx, tsy;

	if (pane == ORDOS_NONE)
		return (0);
	if (pane_place(pane, &xoff, &yoff, &sx, &sy) != 0 ||
	    tab_size(tab, &tsx, &tsy) != 0)
		return (0);
	row = pane_spare_row(pane);
	return (row != UINT_MAX &&
	    row < sy &&
	    xoff == 0 &&
	    sx == tsx &&
	    pane_visible(pane));
}

/*
 * The screen row a client's spare space goes above: the row a full-width
 * pane of its window asked for (the active pane's first), below the status
 * lines drawn above the window, as screen_redraw_set_context places it.
 */
static u_int
tty_at_spare_row(u_int client)
{
	u_int	 tab = client_tab(client), pane, *panes, npanes, i;
	u_int	 xoff, yoff, psx, psy, ox, oy, sx, sy, y;

	if (tab == ORDOS_NONE)
		return (UINT_MAX);
	pane = tab_active_pane(tab);
	if (!tty_at_spare_pane(tab, pane)) {
		pane = ORDOS_NONE;
		npanes = tab_panes(tab, &panes);
		for (i = 0; i < npanes; i++) {
			if (tty_at_spare_pane(tab, panes[i])) {
				pane = panes[i];
				break;
			}
		}
		free(panes);
		if (pane == ORDOS_NONE)
			return (UINT_MAX);
	}
	pane_place(pane, &xoff, &yoff, &psx, &psy);
	y = yoff + pane_spare_row(pane);

	client_tab_view(client, &ox, &oy, &sx, &sy);
	if (y < oy || y - oy >= sy)
		return (UINT_MAX);
	y -= oy;

	return (y + client_rows_above(client));
}

/* Tell a client where its spare space goes now. */
void
tty_at_spare_update(u_int client)
{
	if (!client_exists(client))
		return;
	if (client_session(client) == ORDOS_NONE || client_is_control(client))
		return;
	if (!draw_terminal_open(client) || !tty_at_speaks(client))
		return;
	tty_at_spare_space(client, tty_at_spare_row(client));
}

/* A pane's request changed: tell every client showing its tab. */
void
tty_at_spare_tab(u_int tab)
{
	u_int	*clients, n, i;

	if (tab == ORDOS_NONE)
		return;
	n = client_list(&clients);
	for (i = 0; i < n; i++) {
		if (client_tab(clients[i]) == tab)
			tty_at_spare_update(clients[i]);
	}
	free(clients);
}

/* A pane's program has gone: its request goes with it. */
void
tty_at_pane_reset(u_int pane)
{
	if (pane_spare_row(pane) == UINT_MAX)
		return;
	pane_set_spare_row(pane, UINT_MAX);
	tty_at_spare_tab(pane_tab(pane));
}

/*
 * An APC string from a program in a pane (input_exit_apc). A spare-space
 * request is kept for the pane; returns 1 for that, 0 for anything else,
 * which goes on as any APC string does.
 */
int
tty_at_from_pane(u_int pane, const char *buf, size_t len)
{
	at_proto_msg	msg;
	u_int		row;

	if (len < 3 || memcmp(buf, "at;", 3) != 0)
		return (0);
	if (at_proto_decode(buf, len, &msg) != 1)
		return (0);
	if (msg.kind != AT_PROTO_SPARE_SPACE) {
		at_proto_msg_free(&msg);
		return (0);
	}
	row = msg.u.spare_space.row;
	at_proto_msg_free(&msg);
	if (row == AT_PROTO_SPARE_NONE)
		row = UINT_MAX;
	if (row == UINT_MAX)
		log_debug("%%%u: spare space none", pane);
	else
		log_debug("%%%u: spare space above pane row %u", pane, row);
	if (pane_spare_row(pane) != row) {
		pane_set_spare_row(pane, row);
		tty_at_spare_tab(pane_tab(pane));
	}
	return (1);
}

/*
 * Backgrounds (ATT-43): every tmux window is dealt an ambience effect, which
 * at-terminal draws behind it, so each window looks its own. The effect is
 * the window's option @ambience-effect and lives nowhere else: upgrade-server
 * carries it with the window's options, and the session set saves it with the
 * window and sets it again on a restore (session-set.c). A terminal sends the
 * effects it draws whenever it likes (at-terminal: after each hello), and the
 * client keeps the latest list until it goes. A window with none is dealt one
 * the first time it is shown to a client that has sent them, never when it is
 * made, since a restore at server start or a new-window -d has no terminal to
 * ask.
 * Each client that speaks at-protocol is sent its current window's effect
 * whenever that differs from the one it was last sent: after it is drawn (a
 * window or session change redraws it), when the option is set, and again
 * after a new hello.
 */

/* Forget the effects a terminal said it draws, and the background it has. */
static void
tty_at_effects_free(struct tty_at_client *tc)
{
	u_int	i;

	for (i = 0; i < tc->at_neffects; i++)
		free(tc->at_effects[i]);
	free(tc->at_effects);
	tc->at_effects = NULL;
	tc->at_neffects = 0;
	free(tc->at_background);
	tc->at_background = NULL;
	tc->at_background_sent = 0;
}

/* Keep the effects the terminal says it draws, in place of any before. */
static void
tty_at_effects_set(u_int client, const at_proto_effects *effects)
{
	struct tty_at_client	*tc = tty_at_record(client);
	const char		*name = effects->names, *end;
	u_int			 i;

	for (i = 0; i < tc->at_neffects; i++)
		free(tc->at_effects[i]);
	free(tc->at_effects);
	tc->at_effects = NULL;
	tc->at_neffects = 0;

	end = effects->names + effects->len;
	while (name < end && tc->at_neffects < effects->count) {
		tc->at_effects = xreallocarray(tc->at_effects,
		    tc->at_neffects + 1, sizeof *tc->at_effects);
		tc->at_effects[tc->at_neffects++] = xstrdup(name);
		name += strlen(name) + 1;
	}
	log_debug("%s: the terminal draws %u effects", client_name(client),
	    tc->at_neffects);
}

/* The effects a window says it draws, by name (its Effects message). */
void
tty_at_effects_names(u_int client, char **names, u_int n)
{
	struct tty_at_client	*tc = tty_at_record(client);
	u_int			 i;

	for (i = 0; i < tc->at_neffects; i++)
		free(tc->at_effects[i]);
	free(tc->at_effects);
	tc->at_effects = xreallocarray(NULL, n == 0 ? 1 : n,
	    sizeof *tc->at_effects);
	for (i = 0; i < n; i++)
		tc->at_effects[i] = xstrdup(names[i]);
	tc->at_neffects = n;
	log_debug("%s: the window draws %u effects", client_name(client), n);
	tty_at_background_update(client);
}

/* A window's own effect, or "" for none. */

static const char *
tty_at_window_effect(u_int tab)
{
	const char	*effect = option_tab_get(tab, AMBIENCE_EFFECT_OPTION);

	return (effect == NULL ? "" : effect);
}

/*
 * Deal a window one of the effects a terminal draws: one no other window
 * has, else one of the least used, picked at random.
 */
static void
tty_at_deal(struct tty_at_client *tc, u_int tab)
{
	static int	 seeded;
	const char	*effect;
	u_int		*used, *tabs, ntabs, t, i, least = UINT_MAX, n = 0;
	u_int		 pick;

	used = xcalloc(tc->at_neffects, sizeof *used);
	ntabs = tab_list(&tabs);
	for (t = 0; t < ntabs; t++) {
		if (tabs[t] == tab)
			continue;
		effect = tty_at_window_effect(tabs[t]);
		for (i = 0; i < tc->at_neffects; i++) {
			if (strcmp(effect, tc->at_effects[i]) == 0)
				used[i]++;
		}
	}
	free(tabs);
	for (i = 0; i < tc->at_neffects; i++) {
		if (used[i] < least) {
			least = used[i];
			n = 0;
		}
		if (used[i] == least)
			n++;
	}

	if (!seeded) {
		srand((u_int)time(NULL) ^ (u_int)getpid());
		seeded = 1;
	}
	pick = (u_int)rand() % n;
	for (i = 0; i < tc->at_neffects; i++) {
		if (used[i] == least && pick-- == 0)
			break;
	}
	free(used);

	option_tab_set(tab, AMBIENCE_EFFECT_OPTION, tc->at_effects[i]);
	log_debug("@%u: dealt effect %s (%u other windows have it)", tab,
	    tc->at_effects[i], least);
	session_set_changed();
}

/*
 * Tell a client the effect behind its current window, dealing the window one
 * if it has none, unless that is what it was last sent.
 */
void
tty_at_background_update(u_int client)
{
	struct tty_at_client	*tc;
	u_int			 tab;
	const char		*effect;
	at_proto_msg		 msg;

	if (!client_exists(client))
		return;
	if ((tab = client_tab(client)) == ORDOS_NONE ||
	    client_is_control(client))
		return;
	if (!draw_terminal_open(client) || !tty_at_speaks(client))
		return;
	tc = tty_at_record(client);

	effect = tty_at_window_effect(tab);
	if (*effect == '\0' && tc->at_neffects != 0) {
		tty_at_deal(tc, tab);
		effect = tty_at_window_effect(tab);
	}
	if (strlen(effect) > AT_PROTO_EFFECT_MAX) {
		log_debug("@%u: effect name too long: %s", tab, effect);
		effect = "";
	}
	if (tc->at_background_sent && strcmp(tc->at_background, effect) == 0)
		return;

	memset(&msg, 0, sizeof msg);
	msg.kind = AT_PROTO_BACKGROUND;
	strlcpy(msg.u.background.effect, effect,
	    sizeof msg.u.background.effect);
	if (tty_at_send(client, &msg) != 0)
		return;
	free(tc->at_background);
	tc->at_background = xstrdup(effect);
	tc->at_background_sent = 1;
	log_debug("%s: background %s", client_name(client),
	    *effect == '\0' ? "none" : effect);
}

/* A window's effect was set: tell every client what it shows now. */
void
tty_at_background_all(void)
{
	u_int	*clients, n, i;

	n = client_list(&clients);
	for (i = 0; i < n; i++)
		tty_at_background_update(clients[i]);
	free(clients);
}

/*
 * An at-protocol message from the terminal, in its input: ESC _ at; ... ESC
 * \. Returns 0 for one read, -1 for input that isn't one, 1 for part of one.
 */
static int
tty_at_reply(u_int client, const char *buf, size_t len, size_t *size)
{
	const char	prefix[] = "\033_at;";
	size_t		plen = sizeof prefix - 1, end;
	at_proto_msg	msg;

	*size = 0;
	if (len < plen) {
		if (memcmp(buf, prefix, len) != 0)
			return (-1);
		return (1);
	}
	if (memcmp(buf, prefix, plen) != 0)
		return (-1);
	for (end = plen; end < len; end++) {
		if (buf[end] == '\033')
			break;
	}
	if (end == len || end + 1 == len)
		return (1);
	if (buf[end + 1] != '\\')
		return (-1);
	*size = end + 2;

	switch (at_proto_decode(buf + 2, end - 2, &msg)) {
	case 1:
		if (msg.kind == AT_PROTO_HELLO)
			tty_at_answered(client, msg.u.hello.version);
		else if (msg.kind == AT_PROTO_EFFECTS) {
			tty_at_effects_set(client, &msg.u.effects);
			tty_at_background_update(client);
		} else {
			log_debug("%s: the terminal sent %s",
			    client_name(client), at_proto_kind_name(msg.kind));
		}
		at_proto_msg_free(&msg);
		break;
	default:
		log_debug("%s: malformed at-protocol message from the terminal",
		    client_name(client));
		break;
	}
	return (0);
}

/* The in-band at-protocol, a dialect of the escape-code terminal (draw.h). */
const struct terminal_dialect tty_at_dialect = {
	.name = "at-protocol",
	.hello = tty_at_hello,
	.reply = tty_at_reply,
	.reset = tty_at_reset,
	.speaks = tty_at_speaks,
	.place = tty_at_place,
	.drop = tty_at_drop
};
