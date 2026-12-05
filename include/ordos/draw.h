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


/*
 * The contract's constants, the core's own values (moved from tmux.h): the
 * terminal codes a backend is handed (code), the modes, a cell's attributes
 * and colours (attributes), a line's size (line_size), and the cursor styles
 * in the model (cstyle).
 */

/* Termcap codes. */
enum tty_code_code {
	TTYC_ACSC,
	TTYC_AM,
	TTYC_AX,
	TTYC_BCE,
	TTYC_BEL,
	TTYC_BIDI,
	TTYC_BLINK,
	TTYC_BOLD,
	TTYC_CIVIS,
	TTYC_CLEAR,
	TTYC_CLMG,
	TTYC_CMG,
	TTYC_CNORM,
	TTYC_COLORS,
	TTYC_CR,
	TTYC_CS,
	TTYC_CSR,
	TTYC_CUB,
	TTYC_CUB1,
	TTYC_CUD,
	TTYC_CUD1,
	TTYC_CUF,
	TTYC_CUF1,
	TTYC_CUP,
	TTYC_CUU,
	TTYC_CUU1,
	TTYC_CVVIS,
	TTYC_DCH,
	TTYC_DCH1,
	TTYC_DIM,
	TTYC_DL,
	TTYC_DL1,
	TTYC_DSBP,
	TTYC_DSEKS,
	TTYC_DSFCS,
	TTYC_DSMG,
	TTYC_E3,
	TTYC_ECH,
	TTYC_ED,
	TTYC_EL,
	TTYC_EL1,
	TTYC_ENACS,
	TTYC_ENBP,
	TTYC_ENEKS,
	TTYC_ENFCS,
	TTYC_ENMG,
	TTYC_FSL,
	TTYC_HLS,
	TTYC_HOME,
	TTYC_HPA,
	TTYC_ICH,
	TTYC_ICH1,
	TTYC_IL,
	TTYC_IL1,
	TTYC_INDN,
	TTYC_INVIS,
	TTYC_KCBT,
	TTYC_KCUB1,
	TTYC_KCUD1,
	TTYC_KCUF1,
	TTYC_KCUU1,
	TTYC_KDC2,
	TTYC_KDC3,
	TTYC_KDC4,
	TTYC_KDC5,
	TTYC_KDC6,
	TTYC_KDC7,
	TTYC_KDCH1,
	TTYC_KDN2,
	TTYC_KDN3,
	TTYC_KDN4,
	TTYC_KDN5,
	TTYC_KDN6,
	TTYC_KDN7,
	TTYC_KEND,
	TTYC_KEND2,
	TTYC_KEND3,
	TTYC_KEND4,
	TTYC_KEND5,
	TTYC_KEND6,
	TTYC_KEND7,
	TTYC_KF1,
	TTYC_KF10,
	TTYC_KF11,
	TTYC_KF12,
	TTYC_KF13,
	TTYC_KF14,
	TTYC_KF15,
	TTYC_KF16,
	TTYC_KF17,
	TTYC_KF18,
	TTYC_KF19,
	TTYC_KF2,
	TTYC_KF20,
	TTYC_KF21,
	TTYC_KF22,
	TTYC_KF23,
	TTYC_KF24,
	TTYC_KF25,
	TTYC_KF26,
	TTYC_KF27,
	TTYC_KF28,
	TTYC_KF29,
	TTYC_KF3,
	TTYC_KF30,
	TTYC_KF31,
	TTYC_KF32,
	TTYC_KF33,
	TTYC_KF34,
	TTYC_KF35,
	TTYC_KF36,
	TTYC_KF37,
	TTYC_KF38,
	TTYC_KF39,
	TTYC_KF4,
	TTYC_KF40,
	TTYC_KF41,
	TTYC_KF42,
	TTYC_KF43,
	TTYC_KF44,
	TTYC_KF45,
	TTYC_KF46,
	TTYC_KF47,
	TTYC_KF48,
	TTYC_KF49,
	TTYC_KF5,
	TTYC_KF50,
	TTYC_KF51,
	TTYC_KF52,
	TTYC_KF53,
	TTYC_KF54,
	TTYC_KF55,
	TTYC_KF56,
	TTYC_KF57,
	TTYC_KF58,
	TTYC_KF59,
	TTYC_KF6,
	TTYC_KF60,
	TTYC_KF61,
	TTYC_KF62,
	TTYC_KF63,
	TTYC_KF7,
	TTYC_KF8,
	TTYC_KF9,
	TTYC_KHOM2,
	TTYC_KHOM3,
	TTYC_KHOM4,
	TTYC_KHOM5,
	TTYC_KHOM6,
	TTYC_KHOM7,
	TTYC_KHOME,
	TTYC_KIC2,
	TTYC_KIC3,
	TTYC_KIC4,
	TTYC_KIC5,
	TTYC_KIC6,
	TTYC_KIC7,
	TTYC_KICH1,
	TTYC_KIND,
	TTYC_KLFT2,
	TTYC_KLFT3,
	TTYC_KLFT4,
	TTYC_KLFT5,
	TTYC_KLFT6,
	TTYC_KLFT7,
	TTYC_KMOUS,
	TTYC_KNP,
	TTYC_KNXT2,
	TTYC_KNXT3,
	TTYC_KNXT4,
	TTYC_KNXT5,
	TTYC_KNXT6,
	TTYC_KNXT7,
	TTYC_KPP,
	TTYC_KPRV2,
	TTYC_KPRV3,
	TTYC_KPRV4,
	TTYC_KPRV5,
	TTYC_KPRV6,
	TTYC_KPRV7,
	TTYC_KRI,
	TTYC_KRIT2,
	TTYC_KRIT3,
	TTYC_KRIT4,
	TTYC_KRIT5,
	TTYC_KRIT6,
	TTYC_KRIT7,
	TTYC_KUP2,
	TTYC_KUP3,
	TTYC_KUP4,
	TTYC_KUP5,
	TTYC_KUP6,
	TTYC_KUP7,
	TTYC_MS,
	TTYC_NOBR,
	TTYC_OL,
	TTYC_OP,
	TTYC_RECT,
	TTYC_REV,
	TTYC_RGB,
	TTYC_RI,
	TTYC_RIN,
	TTYC_RMACS,
	TTYC_RMCUP,
	TTYC_RMKX,
	TTYC_SE,
	TTYC_SETAB,
	TTYC_SETAF,
	TTYC_SETAL,
	TTYC_SETRGBB,
	TTYC_SETRGBF,
	TTYC_SETULC,
	TTYC_SETULC1,
	TTYC_SGR0,
	TTYC_SITM,
	TTYC_SMACS,
	TTYC_SMCUP,
	TTYC_SMKX,
	TTYC_SMOL,
	TTYC_SMSO,
	TTYC_SMUL,
	TTYC_SMULX,
	TTYC_SMXX,
	TTYC_SXL,
	TTYC_SS,
	TTYC_SWD,
	TTYC_SYNC,
	TTYC_TC,
	TTYC_TSL,
	TTYC_U8,
	TTYC_VPA,
	TTYC_XT
};

/* Modes. */
#define MODE_CURSOR 0x1
#define MODE_INSERT 0x2
#define MODE_KCURSOR 0x4
#define MODE_KKEYPAD 0x8
#define MODE_WRAP 0x10
#define MODE_MOUSE_STANDARD 0x20
#define MODE_MOUSE_BUTTON 0x40
#define MODE_CURSOR_BLINKING 0x80
#define MODE_MOUSE_UTF8 0x100
#define MODE_MOUSE_SGR 0x200
#define MODE_BRACKETPASTE 0x400
#define MODE_FOCUSON 0x800
#define MODE_MOUSE_ALL 0x1000
#define MODE_ORIGIN 0x2000
#define MODE_CRLF 0x4000
#define MODE_KEYS_EXTENDED 0x8000
#define MODE_CURSOR_VERY_VISIBLE 0x10000
#define MODE_CURSOR_BLINKING_SET 0x20000
#define MODE_KEYS_EXTENDED_2 0x40000
#define MODE_THEME_UPDATES 0x80000
#define MODE_SYNC 0x100000

#define ALL_MODES 0xffffff
#define ALL_MOUSE_MODES (MODE_MOUSE_STANDARD|MODE_MOUSE_BUTTON|MODE_MOUSE_ALL)
#define MOTION_MOUSE_MODES (MODE_MOUSE_BUTTON|MODE_MOUSE_ALL)
#define CURSOR_MODES (MODE_CURSOR|MODE_CURSOR_BLINKING|MODE_CURSOR_VERY_VISIBLE)
#define EXTENDED_KEY_MODES (MODE_KEYS_EXTENDED|MODE_KEYS_EXTENDED_2)

/* Colour flags. */
#define COLOUR_FLAG_256 0x01000000
#define COLOUR_FLAG_RGB 0x02000000

/* Special colours. */
#define COLOUR_DEFAULT(c) ((c) == 8 || (c) == 9)

/* Grid attributes. Anything above 0xff is stored in an extended cell. */
#define GRID_ATTR_BRIGHT 0x1
#define GRID_ATTR_DIM 0x2
#define GRID_ATTR_UNDERSCORE 0x4
#define GRID_ATTR_BLINK 0x8
#define GRID_ATTR_REVERSE 0x10
#define GRID_ATTR_HIDDEN 0x20
#define GRID_ATTR_ITALICS 0x40
#define GRID_ATTR_CHARSET 0x80	/* alternative character set */
#define GRID_ATTR_STRIKETHROUGH 0x100
#define GRID_ATTR_UNDERSCORE_2 0x200
#define GRID_ATTR_UNDERSCORE_3 0x400
#define GRID_ATTR_UNDERSCORE_4 0x800
#define GRID_ATTR_UNDERSCORE_5 0x1000
#define GRID_ATTR_OVERLINE 0x2000
#define GRID_ATTR_NOATTR 0x4000

/* All underscore attributes. */
#define GRID_ATTR_ALL_UNDERSCORE \
	(GRID_ATTR_UNDERSCORE|	 \
	 GRID_ATTR_UNDERSCORE_2| \
	 GRID_ATTR_UNDERSCORE_3| \
	 GRID_ATTR_UNDERSCORE_4| \
	 GRID_ATTR_UNDERSCORE_5)

/* Grid line flags. */
#define GRID_LINE_WRAPPED 0x1
#define GRID_LINE_EXTENDED 0x2
#define GRID_LINE_DEAD 0x4
#define GRID_LINE_START_PROMPT 0x8
#define GRID_LINE_START_OUTPUT 0x10
#define GRID_LINE_DOUBLE_WIDTH 0x20
#define GRID_LINE_DOUBLE_TOP 0x40
#define GRID_LINE_DOUBLE_BOTTOM 0x80
#define GRID_LINE_HIDDEN_TEXT 0x100
#define GRID_LINE_SIZE \
	(GRID_LINE_DOUBLE_WIDTH|GRID_LINE_DOUBLE_TOP|GRID_LINE_DOUBLE_BOTTOM)

/* Cursor style. */
enum screen_cursor_style {
	SCREEN_CURSOR_DEFAULT,
	SCREEN_CURSOR_BLOCK,
	SCREEN_CURSOR_UNDERLINE,
	SCREEN_CURSOR_BAR
};

#endif /* ORDOS_DRAW_H */
