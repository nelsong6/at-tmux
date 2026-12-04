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
 * window.h: the window link's own header (window/). A window file includes
 * this and nothing of the core's but its public headers (include/ordos/), the
 * platform's, roles' public interface (the window is started as a role) and
 * the link's own (window/include/ordos/window.h).
 */

#ifndef WINDOW_H
#define WINDOW_H

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"
#include "ordos/base.h"
#include "ordos/answer.h"
#include "ordos/command.h"
#include "ordos/connection.h"
#include "ordos/draw.h"
#include "ordos/events.h"
#include "ordos/format.h"
#include "ordos/handover.h"
#include "ordos/objects.h"
#include "ordos/options.h"
#include "ordos/roles.h"
#include "ordos/window.h"

/*
 * The move's, which the link calls until the move only conducts (step 4):
 * whether the move is starting a window (raise-window waits for it), and
 * handing the world to the installed build when a terminal speaks another
 * at-protocol (tty-at.c; interfaces.md 4.9 drops it, a change of its own).
 */
int		 server_move_window_coming(void);
int		 server_upgrade_request(const char *, char **);

/* cmd-raise-window.c */
extern const struct command_entry cmd_raise_window_entry;
void		 raise_window_connected(unsigned int);
void		 raise_window_client_lost(unsigned int);

/* server-window.c */
extern const struct command_entry cmd_wait_shown_entry;
extern const struct command_entry cmd_window_picture_entry;
void		 server_window_shown_sent(void);

#ifdef HAVE_AT_PROTOCOL
/* tty-cells.c: a window's drawing as cells, by its client's number */
struct at_proto_msg;
void		 tty_cells_create(unsigned int);
void		 tty_cells_part_register(void);
uint64_t	 tty_cells_update(unsigned int);
uint64_t	 tty_cells_shown(unsigned int, uint64_t *);
void		 tty_cells_set_shown(unsigned int, uint64_t, uint64_t);
void		 tty_cells_raise_client(unsigned int);
void		 tty_cells_picture(unsigned int, uint64_t, const char *);
int		 tty_cells_has(unsigned int);
int		 tty_cells_at_client(unsigned int, const struct at_proto_msg *);
void		 tty_cells_set_colours(unsigned int, int, int,
		     const unsigned int *, unsigned int);

/* tty-at.c */
/*
 * What the window link knows of a client's terminal (at-protocol), kept by
 * the link by client number (ORD-23), not in struct tty: the version the
 * terminal said in its hello, whether it is this build's, the virtual images
 * sent to it by ID, the spare-space row last sent, the ambience effects it
 * draws and the background last sent.
 */
struct tty_at_client {
	unsigned int	 client;
	char		 at_version[64];
	int		 at_speaks;
	unsigned int	*at_images;
	unsigned int	 at_nimages;
	unsigned int	 at_spare;
	int		 at_spare_sent;
	char		**at_effects;
	unsigned int	 at_neffects;
	char		*at_background;
	int		 at_background_sent;
	TAILQ_ENTRY(tty_at_client) entry;
};
struct tty_at_client *tty_at_record(unsigned int);
void		 tty_at_forget(unsigned int);
extern const struct terminal_dialect tty_at_dialect;
char		*tty_at_format_version(const struct format_place *);
int		 tty_at_from_pane(unsigned int, const char *, size_t);
void		 tty_at_pane_reset(unsigned int);
void		 tty_at_spare_update(unsigned int);
void		 tty_at_spare_tab(unsigned int);
void		 tty_at_background_update(unsigned int);
void		 tty_at_effects_names(unsigned int, char **, unsigned int);
void		 tty_at_background_all(void);
#endif

#endif /* WINDOW_H */
