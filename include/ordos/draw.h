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
 * draw.h: how a client's screen is drawn (docs/split/interfaces.md 3.5).
 *
 * The core composes every client's screen and draws it through the client's
 * drawing backend: the escape-code terminal is the core's own, and a piece may
 * set another on a client (the window link's cells). The backend reads the
 * core's terminal model (cursor, scroll region, margins, pen, size) from
 * struct draw_terminal, which is part of this contract; its own state it keeps
 * by client number.
 *
 * A tap hears what is sent to a client or dropped for it (output recording).
 * A dialect extends the escape-code terminal (in-band at-protocol).
 */

#ifndef ORDOS_DRAW_H
#define ORDOS_DRAW_H

#include "ordos/base.h"

/* The core's terminal model of one client, as the backend may read it. */
struct draw_terminal {
	unsigned int	 sx;		/* size */
	unsigned int	 sy;
	unsigned int	 xpixel;	/* cell size, 0 if unknown */
	unsigned int	 ypixel;
	unsigned int	 cx;		/* cursor */
	unsigned int	 cy;
	unsigned int	 rupper;	/* scroll region */
	unsigned int	 rlower;
	unsigned int	 rleft;		/* margins */
	unsigned int	 rright;
	int		 mode;		/* the core's MODE_* bits */
	int		 cstyle;	/* cursor style, SCREEN_CURSOR_* */
	int		 ccolour;	/* cursor colour, -1 default */
	int		 margins;	/* left and right margins kept */
};

/* A cell's look: attributes and colours as the core keeps them. */
struct draw_pen {
	unsigned short	 attr;
	int		 fg;
	int		 bg;
	int		 us;
	const char	*link_uri;	/* a hyperlink, or NULL */
	const char	*link_id;
};

struct draw_backend {
	const char	*name;
	void	(*start)(unsigned int);
	void	(*stop)(unsigned int);
	void	(*free)(unsigned int);
	/*
	 * A terminal code the core would send (its TTYC_* number). This, put,
	 * putn and control may move the cursor in the model they are handed
	 * (cx, cy): the core keeps where they leave it.
	 */
	void	(*code)(unsigned int, struct draw_terminal *, int, int,
		    int, const char *, const char *);
	void	(*put)(unsigned int, struct draw_terminal *,
		    const char *, size_t, unsigned int);
	void	(*putn)(unsigned int, struct draw_terminal *,
		    const char *, size_t, unsigned int);
	void	(*control)(unsigned int, struct draw_terminal *,
		    unsigned char);
	void	(*clear)(unsigned int, const struct draw_terminal *,
		    unsigned int, unsigned int, unsigned int, unsigned int);
	void	(*line_size)(unsigned int, unsigned int, int);
	void	(*attributes)(unsigned int, const struct draw_pen *);
	void	(*discard)(unsigned int);
	void	(*flush)(unsigned int);
	void	(*title)(unsigned int, const char *);
	void	(*path)(unsigned int, const char *);
	void	(*mouse_mode)(unsigned int, int);
	void	(*bell)(unsigned int);
	void	(*raise)(unsigned int);
	void	(*selection)(unsigned int, const char *, const char *, size_t);
	void	(*set_colours)(unsigned int, int, int, const unsigned int *,
		    unsigned int);
	int	(*palette)(unsigned int, unsigned int);
	void	(*exit)(unsigned int);
};

/* Draw this client through a backend; NULL gives it back to the terminal. */
void	draw_backend_set(unsigned int client, const struct draw_backend *);

/* What a backend asks of the core's terminal model of its client. */
/* The model now, for a call that isn't handed one. */
const struct draw_terminal *draw_terminal_of(unsigned int);
/* Whether its drawing has started. */
int	draw_terminal_started(unsigned int);
/*
 * The backend starts drawing: the terminal is started, and the model knows
 * nothing of what it shows (cursor, region and modes unset).
 */
void	draw_terminal_begin(unsigned int);
/*
 * Whether it shows what the build before a move drew (so nothing need be
 * cleared), asked once: the answer is forgotten.
 */
int	draw_terminal_take_inherited(unsigned int);
/* Something meant for it was dropped while it is blocked. */
void	draw_terminal_discarding(unsigned int);
/*
 * It can't keep up: what was not sent is dropped (counted for the client),
 * nothing more is drawn for usec microseconds, and then it is drawn again
 * whole.
 */
void	draw_terminal_block(unsigned int, size_t, unsigned int);
/* Its default colours, as the client says they are. */
void	draw_terminal_set_colours(unsigned int, int, int);

/* What is sent to a client or dropped for it. */
struct draw_tap {
	/* Whether it wants what is sent now (the core copies it only then). */
	int	(*wanted)(void);
	void	(*sent)(unsigned int, const char *, size_t);
	void	(*sent_cells)(unsigned int, const void *, size_t);
	void	(*discarded)(unsigned int, size_t);
};
void	draw_tap_register(const struct draw_tap *);
/* What a backend tells the taps: whether any want it, sent and dropped. */
int	draw_tap_wanted(void);
void	draw_tap_sent_cells(unsigned int, const void *, size_t);
void	draw_tap_discarded(unsigned int, size_t);

/*
 * A picture a program placed in its pane, as the core hands it to a dialect:
 * a virtual image's pixels, by the ID terminals know it by.
 */
struct draw_picture {
	unsigned int		 id;		/* the core's, for the log */
	unsigned int		 at_id;		/* its ID on terminals */
	unsigned int		 width;		/* pixels */
	unsigned int		 height;
	unsigned int		 cols;		/* cells */
	unsigned int		 rows;
	unsigned int		 bpp;		/* bytes a pixel, 3 or 4 */
	const unsigned char	*pixels;
};

/*
 * A picture ID carried across a move is in use: no picture given an ID later
 * gets the same one.
 */
void	draw_picture_id_taken(unsigned int);

/* A colour as the core holds it: from 0xRRGGBB, or a 256-colour index. */
int	draw_colour_rgb(unsigned int);
int	draw_colour_indexed(unsigned int);

/* An extension of the escape-code terminal's conversation. */
struct terminal_dialect {
	const char	*name;
	/* The terminal is set up: say hello. */
	void	(*hello)(unsigned int);
	/*
	 * Input from the terminal: 0 if it starts with a reply in this
	 * dialect, whose length is put in the last argument; -1 if it doesn't;
	 * 1 if it is the start of one and more is needed.
	 */
	int	(*reply)(unsigned int, const char *, size_t, size_t *);
	/* The terminal was closed: nothing it was sent is known any more. */
	void	(*reset)(unsigned int);
	/* Whether the terminal takes pictures by ID in this dialect. */
	int	(*speaks)(unsigned int);
	/*
	 * Show cells sc,sr of a picture's grid, nx by ny, at x,y on the
	 * terminal, sending the picture first if it hasn't it.
	 */
	void	(*place)(unsigned int, const struct draw_picture *,
		    unsigned int, unsigned int, unsigned int, unsigned int,
		    unsigned int, unsigned int);
	/* A picture is going: every terminal that has it forgets it. */
	void	(*drop)(unsigned int);
};
void	terminal_dialect_register(const struct terminal_dialect *);

/* What a dialect asks of the escape-code terminal it extends. */
/* Whether the client's terminal is open. */
int	draw_terminal_open(unsigned int);
/*
 * Whether its output is blocked (it can't keep up, and what is written now is
 * discarded and redrawn later).
 */
int	draw_terminal_blocked(unsigned int);
/*
 * Write a string to it whole: nothing is discarded until the output has all
 * gone, so it can't be cut off part-way.
 */
void	draw_terminal_write_whole(unsigned int, const char *);

#endif /* ORDOS_DRAW_H */
