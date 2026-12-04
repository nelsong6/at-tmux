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
 * The window's drawing (ATT-55): the screen tmux composes, sent to the window
 * as cells over its connection, never as escape codes.
 *
 * tty.c keeps composing exactly as it does for a terminal and keeps its model
 * of the terminal (the cursor, the scroll region and margins, the pen). Where
 * it would write bytes, a window's tty (TTY_CELLS) comes here instead: text
 * becomes RUN at the model's cursor, the codes that change the screen become
 * CLEAR, SCROLL, SHIFT, LINE_SIZE and SYNC with the rectangle they act on, and
 * the rest (moves, regions, colours) change only the model. The operations
 * collect into a batch, sent as one Draw at the end of the server loop when the
 * window has taken the last one; the window applies each whole before it
 * renders. The cursor goes with the batch when it moved.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include <at_protocol.h>

#include "window.h"
#include "at/wire.pb-c.h"

static TAILQ_HEAD(, tty_cells) tty_cells_all =
    TAILQ_HEAD_INITIALIZER(tty_cells_all);
extern const struct draw_backend tty_cells_backend;
static struct tty_cells *tty_cells_find(u_int);
static void	tty_cells_bell(struct tty_cells *);

/* How long the window has to take a batch before tmux stops drawing. */
#define TTY_CELLS_BLOCK_INTERVAL (100000 /* 100 milliseconds */)
#define TTY_CELLS_BLOCK_START(dt) (1 + ((dt)->sx * (dt)->sy) * 8)

struct tty_cells {
	/* The client it draws for, by number (ORD-23). */
	u_int		  client;
	TAILQ_ENTRY(tty_cells) entry;

	/* The batch: operations in the order they apply. */
	At__DrawOp	**ops;
	size_t		  nops;
	size_t		  aops;
	size_t		  ncells;

	/* The run text is added to, while the next cell continues it. */
	At__Run		 *run;
	u_int		  run_end;

	/*
	 * The pen: the look of the cells written next, resolved (its attr,
	 * fg, bg and us; the hyperlink is link_uri and link_id below).
	 */
	struct draw_pen	  pen;
	char		 *link_uri;
	char		 *link_id;

	/* The cursor last put in a batch. */
	int		  cursor_sent;
	u_int		  cursor_x;
	u_int		  cursor_y;
	int		  cursor_visible;
	int		  cursor_style;
	int		  cursor_blinking;
	int		  cursor_colour;

	/* The window's colours, from its Attach and Colours. */
	int		  palette[256];

	/* Clipboard requests asked of the window. */
	u_int		  clipboard_request;

	/*
	 * The number of the last Draw sent (Draw.update, from 1, rising on the
	 * connection), and how far the window says it has shown (Shown), with
	 * its handle on the OS: what wait-shown answers.
	 */
	uint64_t	  update;
	uint64_t	  shown;
	uint64_t	  native;
};

/* Make the cell state of a window's tty. */
void
tty_cells_create(u_int client)
{
	struct tty_cells	*tc;
	u_int			 i;

	tc = xcalloc(1, sizeof *tc);
	/* The default cell's look (grid_default_cell): no attributes, 8s. */
	tc->pen.attr = 0;
	tc->pen.fg = 8;
	tc->pen.bg = 8;
	tc->pen.us = 8;
	for (i = 0; i < nitems(tc->palette); i++)
		tc->palette[i] = -1;
	tc->client = client;
	TAILQ_INSERT_TAIL(&tty_cells_all, tc, entry);
	draw_backend_set(client, &tty_cells_backend);
}

/* Forget what was not sent. */
static void
tty_cells_discard(struct tty_cells *tc)
{
	size_t			 i;

	if (tc == NULL)
		return;
	for (i = 0; i < tc->nops; i++)
		at__draw_op__free_unpacked(tc->ops[i], NULL);
	tc->nops = 0;
	tc->ncells = 0;
	tc->run = NULL;
}

/* Free the cell state. */
static void
tty_cells_free(struct tty_cells *tc)
{

	if (tc == NULL)
		return;
	tty_cells_discard(tc);
	TAILQ_REMOVE(&tty_cells_all, tc, entry);
	free(tc->ops);
	free(tc->link_uri);
	free(tc->link_id);
	free(tc);
}

/* Send the window one message. */
static void
tty_cells_send(u_int client, At__ToWindow *tw)
{
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	size_t			 size;
	uint8_t			*buf;

	fs.message_case = AT__FROM_SESSIONS__MESSAGE_WINDOW;
	fs.window = tw;
	size = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(size == 0 ? 1 : size);
	at__from_sessions__pack(&fs, buf);
	if (connection_send(client, CONNECTION_LANGUAGE_WINDOW, -1, buf,
	    size) != 0) {
		log_debug("%s: message %d not sent", client_name(client),
		    tw->message_case);
	} else if (draw_tap_wanted())
		draw_tap_sent_cells(client, buf, size);
	free(buf);
}

/*
 * Ask the window for the frame holding Draw through and to write it to file
 * (window picture, ATT-128): it answers with PictureTaken.
 */
void
tty_cells_picture(u_int client, uint64_t through, const char *file)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Picture	p = AT__PICTURE__INIT;

	p.through = through;
	p.file = (char *)file;
	tw.message_case = AT__TO_WINDOW__MESSAGE_PICTURE;
	tw.picture = &p;
	tty_cells_send(client, &tw);
	log_debug("%s: picture through %llu asked", client_name(client),
	    (unsigned long long)through);
}

/* A colour as tmux holds it, for the window. */
static At__Colour *
tty_cells_colour(int colour)
{
	At__Colour	*ac;

	ac = xmalloc(sizeof *ac);
	at__colour__init(ac);
	if (colour == -1 || COLOUR_DEFAULT(colour))
		ac->kind = AT__COLOUR_KIND__COLOUR_DEFAULT;
	else if (colour & COLOUR_FLAG_RGB) {
		ac->kind = AT__COLOUR_KIND__COLOUR_RGB;
		ac->value = colour & 0xffffff;
	} else if (colour & COLOUR_FLAG_256) {
		ac->kind = AT__COLOUR_KIND__COLOUR_INDEXED;
		ac->value = colour & 0xff;
	} else if (colour >= 0 && colour <= 7) {
		ac->kind = AT__COLOUR_KIND__COLOUR_INDEXED;
		ac->value = colour;
	} else if (colour >= 90 && colour <= 97) {
		ac->kind = AT__COLOUR_KIND__COLOUR_INDEXED;
		ac->value = 8 + colour - 90;
	} else if (colour >= 100 && colour <= 107) {
		ac->kind = AT__COLOUR_KIND__COLOUR_INDEXED;
		ac->value = 8 + colour - 100;
	} else
		ac->kind = AT__COLOUR_KIND__COLOUR_DEFAULT;
	return (ac);
}

/* The screen row of the scroll region's top and bottom, and its sides. */
static void
tty_cells_region(const struct draw_terminal *dt, u_int *top, u_int *bottom,
    u_int *left,
    u_int *right)
{
	*top = (dt->rupper == UINT_MAX) ? 0 : dt->rupper;
	*bottom = (dt->rlower == UINT_MAX) ? dt->sy - 1 : dt->rlower;
	if (dt->margins &&
	    dt->rleft != UINT_MAX && dt->rright != UINT_MAX) {
		*left = dt->rleft;
		*right = dt->rright;
	} else {
		*left = 0;
		*right = dt->sx - 1;
	}
}

/*
 * Stop drawing for the window when it is far behind, as tty.c does for a
 * terminal: what was not sent is dropped, and the timer redraws it all once
 * the window has caught up.
 */
static int
tty_cells_blocked(struct tty_cells *tc, const struct draw_terminal *dt)
{

	size_t			 ncells;

	if (draw_terminal_blocked(tc->client)) {
		draw_terminal_discarding(tc->client);
		return (1);
	}
	if (tc->ncells < TTY_CELLS_BLOCK_START(dt))
		return (0);

	log_debug("%s: can't keep up, %zu cells discarded",
	    client_name(tc->client), tc->ncells);
	draw_tap_discarded(tc->client, tc->nops);
	ncells = tc->ncells;
	tty_cells_discard(tc);
	draw_terminal_block(tc->client, ncells, TTY_CELLS_BLOCK_INTERVAL);
	return (1);
}

/* Add an operation to the batch. */
static At__DrawOp *
tty_cells_op(struct tty_cells *tc, const struct draw_terminal *dt,
    At__DrawOp__OpCase kind)
{
	At__DrawOp		*op;

	if (tc == NULL || tty_cells_blocked(tc, dt))
		return (NULL);
	if (tc->nops == tc->aops) {
		tc->aops = (tc->aops == 0) ? 64 : tc->aops * 2;
		tc->ops = xreallocarray(tc->ops, tc->aops, sizeof *tc->ops);
	}
	op = xmalloc(sizeof *op);
	at__draw_op__init(op);
	op->op_case = kind;
	tc->ops[tc->nops++] = op;
	if (kind != AT__DRAW_OP__OP_RUN)
		tc->run = NULL;
	return (op);
}

/* A rectangle of blanks in the pen's background. */
static void
tty_cells_clear(struct tty_cells *tc, const struct draw_terminal *dt, u_int px,
    u_int py, u_int nx, u_int ny)
{
	At__DrawOp	*op;
	At__Clear	*cl;

	if (px >= dt->sx || py >= dt->sy || nx == 0 || ny == 0)
		return;
	if (px + nx > dt->sx)
		nx = dt->sx - px;
	if (py + ny > dt->sy)
		ny = dt->sy - py;
	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_CLEAR)) == NULL)
		return;
	cl = op->clear = xmalloc(sizeof *cl);
	at__clear__init(cl);
	cl->col = px;
	cl->row = py;
	cl->cols = nx;
	cl->rows = ny;
	cl->bg = tty_cells_colour(tc->pen.bg);
}

/* Rows top to bottom, columns left to right, moved up by lines (down if less). */
static void
tty_cells_scroll(struct tty_cells *tc, const struct draw_terminal *dt,
    u_int top, u_int bottom, u_int left,
    u_int right, int lines)
{
	At__DrawOp	*op;
	At__Scroll	*sc;

	if (top > bottom || bottom >= dt->sy || left > right ||
	    right >= dt->sx || lines == 0)
		return;
	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_SCROLL)) == NULL)
		return;
	sc = op->scroll = xmalloc(sizeof *sc);
	at__scroll__init(sc);
	sc->top = top;
	sc->bottom = bottom;
	sc->left = left;
	sc->right = right;
	sc->lines = lines;
	sc->bg = tty_cells_colour(tc->pen.bg);
}

/* The scroll region moved up (or down), as a terminal's line feed does. */
static void
tty_cells_scroll_region(struct tty_cells *tc, const struct draw_terminal *dt,
    int lines)
{
	u_int	top, bottom, left, right;

	tty_cells_region(dt, &top, &bottom, &left, &right);
	tty_cells_scroll(tc, dt, top, bottom, left, right, lines);
}

/* Lines inserted (positive) or deleted at the cursor's row. */
static void
tty_cells_lines(struct tty_cells *tc, const struct draw_terminal *dt, int n)
{
	u_int	top, bottom, left, right;

	if (dt->cy == UINT_MAX)
		return;
	tty_cells_region(dt, &top, &bottom, &left, &right);
	if (dt->cy < top || dt->cy > bottom)
		return;
	tty_cells_scroll(tc, dt, dt->cy, bottom, left, right, -n);
}

/* Cells inserted (positive) or deleted at the cursor, up to the right margin. */
static void
tty_cells_shift(struct tty_cells *tc, const struct draw_terminal *dt, int n)
{
	At__DrawOp	*op;
	At__Shift	*sh;
	u_int		 top, bottom, left, right;

	if (dt->cx >= dt->sx || dt->cy >= dt->sy || n == 0)
		return;
	tty_cells_region(dt, &top, &bottom, &left, &right);
	if (dt->cx < left || dt->cx > right)
		right = dt->sx - 1;
	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_SHIFT)) == NULL)
		return;
	sh = op->shift = xmalloc(sizeof *sh);
	at__shift__init(sh);
	sh->row = dt->cy;
	sh->col = dt->cx;
	sh->right = right;
	sh->cells = n;
	sh->bg = tty_cells_colour(tc->pen.bg);
}

/* A row's line size. */
static void
tty_cells_line_size(struct tty_cells *tc, const struct draw_terminal *dt,
    u_int py, int size)
{
	At__DrawOp	*op;
	At__RowSize	*rs;

	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_LINE_SIZE)) == NULL)
		return;
	rs = op->line_size = xmalloc(sizeof *rs);
	at__row_size__init(rs);
	rs->row = py;
	switch (size) {
	case GRID_LINE_DOUBLE_WIDTH:
		rs->size = AT__LINE_SIZE__LINE_SIZE_DOUBLE_WIDTH;
		break;
	case GRID_LINE_DOUBLE_TOP:
		rs->size = AT__LINE_SIZE__LINE_SIZE_DOUBLE_TOP;
		break;
	case GRID_LINE_DOUBLE_BOTTOM:
		rs->size = AT__LINE_SIZE__LINE_SIZE_DOUBLE_BOTTOM;
		break;
	default:
		rs->size = AT__LINE_SIZE__LINE_SIZE_NORMAL;
		break;
	}
}

/* The start or end of an update the window shows whole. */
static void
tty_cells_sync(struct tty_cells *tc, const struct draw_terminal *dt, int begin)
{
	At__DrawOp	*op;

	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_SYNC)) == NULL)
		return;
	op->sync = xmalloc(sizeof *op->sync);
	at__sync__init(op->sync);
	op->sync->begin = begin;
}

/* Keep the pen the next cells are written with. */
static void
tty_cells_attributes(struct tty_cells *tc, const struct draw_pen *gc)
{
	const char		*uri = gc->link_uri, *id = gc->link_id;

	if (tc == NULL)
		return;
	if (tc->pen.fg == gc->fg && tc->pen.bg == gc->bg &&
	    tc->pen.us == gc->us && tc->pen.attr == gc->attr &&
	    ((uri == NULL && tc->link_uri == NULL) ||
	    (uri != NULL && tc->link_uri != NULL &&
	    strcmp(uri, tc->link_uri) == 0 &&
	    strcmp(id == NULL ? "" : id, tc->link_id) == 0)))
		return;

	/* The look is all the pen is read for (tty_cells_style, clears). */
	tc->pen.attr = gc->attr;
	tc->pen.fg = gc->fg;
	tc->pen.bg = gc->bg;
	tc->pen.us = gc->us;
	free(tc->link_uri);
	free(tc->link_id);
	tc->link_uri = (uri == NULL) ? NULL : xstrdup(uri);
	tc->link_id = (uri == NULL) ? NULL : xstrdup(id == NULL ? "" : id);
	tc->run = NULL;
}

/* The pen as a run's style. */
static At__Style *
tty_cells_style(struct tty_cells *tc)
{
	At__Style	*st;
	int		 attr = tc->pen.attr;

	st = xmalloc(sizeof *st);
	at__style__init(st);
	st->fg = tty_cells_colour(tc->pen.fg);
	st->bg = tty_cells_colour(tc->pen.bg);
	st->underline_colour = tty_cells_colour(tc->pen.us == 0 ? -1 :
	    tc->pen.us);
	st->bright = !!(attr & GRID_ATTR_BRIGHT);
	st->dim = !!(attr & GRID_ATTR_DIM);
	st->italics = !!(attr & GRID_ATTR_ITALICS);
	if (attr & GRID_ATTR_UNDERSCORE)
		st->underline = AT__UNDERLINE__UNDERLINE_SINGLE;
	else if (attr & GRID_ATTR_UNDERSCORE_2)
		st->underline = AT__UNDERLINE__UNDERLINE_DOUBLE;
	else if (attr & GRID_ATTR_UNDERSCORE_3)
		st->underline = AT__UNDERLINE__UNDERLINE_CURLY;
	else if (attr & GRID_ATTR_UNDERSCORE_4)
		st->underline = AT__UNDERLINE__UNDERLINE_DOTTED;
	else if (attr & GRID_ATTR_UNDERSCORE_5)
		st->underline = AT__UNDERLINE__UNDERLINE_DASHED;
	st->blink = !!(attr & GRID_ATTR_BLINK);
	st->reverse = !!(attr & GRID_ATTR_REVERSE);
	st->hidden = !!(attr & GRID_ATTR_HIDDEN);
	st->strikethrough = !!(attr & GRID_ATTR_STRIKETHROUGH);
	st->overline = !!(attr & GRID_ATTR_OVERLINE);
	return (st);
}

/*
 * The column a cell written at the cursor can't pass: the right margin when
 * the cursor is inside the margins (or just past the right one, after the
 * cell written there), as a terminal with left and right margins wraps; the
 * screen's edge otherwise.
 */
static u_int
tty_cells_edge(struct tty_cells *tc, const struct draw_terminal *dt,
    u_int *left)
{
	u_int			 top, bottom, right;

	tty_cells_region(dt, &top, &bottom, left, &right);
	if (*left == 0 && right == dt->sx - 1)
		return (dt->sx);
	if (dt->cx >= *left && dt->cx <= right)
		return (right + 1);
	if (dt->cx == right + 1 && tc->run != NULL &&
	    tc->run->row == dt->cy && tc->run_end == dt->cx &&
	    tc->run->col >= *left)
		return (right + 1);
	*left = 0;
	return (dt->sx);
}

/*
 * The cursor is past the edge and a cell is written: the row wraps onto the
 * next at the left margin, scrolling the region (inside the margins) at its
 * bottom, as a terminal's does.
 */
static void
tty_cells_wrap(struct tty_cells *tc, struct draw_terminal *dt, u_int edge,
    u_int left)
{
	u_int			 top, bottom, l, r;

	if (tc->run != NULL && tc->run->row == dt->cy && tc->run_end >= edge)
		tc->run->wraps = 1;
	tc->run = NULL;
	dt->cx = left;
	tty_cells_region(dt, &top, &bottom, &l, &r);
	if (dt->cy == bottom)
		tty_cells_scroll(tc, dt, top, bottom, left, edge - 1, 1);
	else if (dt->cy < dt->sy - 1)
		dt->cy++;
}

/* One cell, a grapheme cluster of width columns, at the cursor. */
static void
tty_cells_put(struct tty_cells *tc, struct draw_terminal *dt, const char *data,
    size_t size, u_int width)
{
	At__DrawOp		*op;
	At__Run			*run;
	At__Cell		*cell;
	u_int			 edge, left;

	if (tc == NULL)
		return;
	if (dt->cx == UINT_MAX || dt->cy == UINT_MAX) {
		log_debug("%s: a cell with no cursor", client_name(tc->client));
		return;
	}
	edge = tty_cells_edge(tc, dt, &left);
	if (dt->cx >= edge || dt->cx + width > edge)
		tty_cells_wrap(tc, dt, edge, left);
	if (dt->cy >= dt->sy)
		return;
	if (tty_cells_blocked(tc, dt))
		return;

	run = tc->run;
	if (run == NULL || run->row != dt->cy || tc->run_end != dt->cx) {
		if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_RUN)) == NULL)
			return;
		run = op->run = xmalloc(sizeof *run);
		at__run__init(run);
		run->row = dt->cy;
		run->col = dt->cx;
		run->style = tty_cells_style(tc);
		if (tc->link_uri != NULL) {
			run->link = xmalloc(sizeof *run->link);
			at__link__init(run->link);
			run->link->uri = xstrdup(tc->link_uri);
			run->link->id = xstrdup(tc->link_id);
		}
		tc->run = run;
	}

	cell = xmalloc(sizeof *cell);
	at__cell__init(cell);
	cell->text = xmalloc(size + 1);
	memcpy(cell->text, data, size);
	cell->text[size] = '\0';
	cell->width = width;
	run->cells = xreallocarray(run->cells, run->n_cells + 1,
	    sizeof *run->cells);
	run->cells[run->n_cells++] = cell;
	tc->ncells++;

	dt->cx += width;
	tc->run_end = dt->cx;
}

/*
 * Text tty.c writes as one piece: one cell, unless it is plain ASCII of one
 * column a byte (spaces, digits), which is a cell a byte.
 */
static void
tty_cells_putn(struct tty_cells *tc, struct draw_terminal *dt, const char *buf,
    size_t len, u_int width)
{
	size_t	i;

	if (len == 0)
		return;
	if (len == width) {
		for (i = 0; i < len; i++) {
			if ((u_char)buf[i] >= 0x80)
				break;
		}
		if (i == len) {
			for (i = 0; i < len; i++)
				tty_cells_put(tc, dt, buf + i, 1, 1);
			return;
		}
	}
	tty_cells_put(tc, dt, buf, len, width);
}

/* A control character tty.c writes: only a line feed moves anything. */
static void
tty_cells_control(struct tty_cells *tc, struct draw_terminal *dt, u_char ch)
{
	u_int	top, bottom, left, right;

	if (ch != '\n' || dt->cy == UINT_MAX)
		return;
	tty_cells_region(dt, &top, &bottom, &left, &right);
	if (dt->cy == bottom)
		tty_cells_scroll(tc, dt, top, bottom, left, right, 1);
	else if (dt->cy < dt->sy - 1)
		dt->cy++;
}

/* Ask the window for its clipboard; Clipboard answers. */
static void
tty_cells_clipboard_get(struct tty_cells *tc)
{
	At__ToWindow	 tw = AT__TO_WINDOW__INIT;
	At__ClipboardGet cg = AT__CLIPBOARD_GET__INIT;

	cg.request = ++tc->clipboard_request;
	tw.message_case = AT__TO_WINDOW__MESSAGE_CLIPBOARD_GET;
	tw.clipboard_get = &cg;
	tty_cells_send(tc->client, &tw);
}

/* What a terminal code would do, done to the window's cells or the model. */
static void
tty_cells_code(struct tty_cells *tc, struct draw_terminal *dt,
    enum tty_code_code code, int a, int b,
    const char *s1, const char *s2)
{
	u_int	n = (a > 0) ? (u_int)a : 1;

	(void)b;
	(void)s1;
	switch (code) {
	case TTYC_ICH:
	case TTYC_ICH1:
		tty_cells_shift(tc, dt, n);
		break;
	case TTYC_DCH:
	case TTYC_DCH1:
		tty_cells_shift(tc, dt, -(int)n);
		break;
	case TTYC_ECH:
		tty_cells_clear(tc, dt, dt->cx, dt->cy, n, 1);
		break;
	case TTYC_EL:
		if (dt->cx < dt->sx)
			tty_cells_clear(tc, dt, dt->cx, dt->cy,
			    dt->sx - dt->cx, 1);
		break;
	case TTYC_EL1:
		if (dt->cx != UINT_MAX)
			tty_cells_clear(tc, dt, 0, dt->cy,
			    (dt->cx >= dt->sx ? dt->sx : dt->cx + 1), 1);
		break;
	case TTYC_ED:
		if (dt->cy == UINT_MAX)
			break;
		if (dt->cx < dt->sx)
			tty_cells_clear(tc, dt, dt->cx, dt->cy,
			    dt->sx - dt->cx, 1);
		if (dt->cy + 1 < dt->sy)
			tty_cells_clear(tc, dt, 0, dt->cy + 1, dt->sx,
			    dt->sy - dt->cy - 1);
		break;
	case TTYC_CLEAR:
		tty_cells_clear(tc, dt, 0, 0, dt->sx, dt->sy);
		dt->cx = dt->cy = 0;
		break;
	case TTYC_IL:
	case TTYC_IL1:
		tty_cells_lines(tc, dt, n);
		break;
	case TTYC_DL:
	case TTYC_DL1:
		tty_cells_lines(tc, dt, -(int)n);
		break;
	case TTYC_INDN:
		tty_cells_scroll_region(tc, dt, n);
		break;
	case TTYC_RI:
		if (dt->cy == ((dt->rupper == UINT_MAX) ? 0 : dt->rupper))
			tty_cells_scroll_region(tc, dt, -1);
		else if (dt->cy != UINT_MAX && dt->cy > 0)
			dt->cy--;
		break;
	case TTYC_RIN:
		tty_cells_scroll_region(tc, dt, -(int)n);
		break;
	case TTYC_SYNC:
		tty_cells_sync(tc, dt, a == 1);
		break;
	case TTYC_BEL:
		tty_cells_bell(tc);
		break;
	case TTYC_MS:
		if (s2 != NULL && strcmp(s2, "?") == 0)
			tty_cells_clipboard_get(tc);
		break;
	default:
		/* Moves, regions, margins, colours: the model has them. */
		break;
	}
}

/* The cursor, appended to the batch when it changed. */
static void
tty_cells_cursor(struct tty_cells *tc, const struct draw_terminal *dt)
{
	At__DrawOp		*op;
	At__Cursor		*cu;
	u_int			 x = dt->cx, y = dt->cy;
	int			 visible, blinking;

	if (x == UINT_MAX || y == UINT_MAX || draw_terminal_blocked(tc->client))
		return;
	if (x >= dt->sx)
		x = dt->sx - 1;
	if (y >= dt->sy)
		y = dt->sy - 1;
	visible = !!(dt->mode & MODE_CURSOR);
	blinking = !!(dt->mode & MODE_CURSOR_BLINKING);
	if (tc->cursor_sent && tc->cursor_x == x && tc->cursor_y == y &&
	    tc->cursor_visible == visible && tc->cursor_blinking == blinking &&
	    tc->cursor_style == (int)dt->cstyle &&
	    tc->cursor_colour == dt->ccolour)
		return;

	if ((op = tty_cells_op(tc, dt, AT__DRAW_OP__OP_CURSOR)) == NULL)
		return;
	cu = op->cursor = xmalloc(sizeof *cu);
	at__cursor__init(cu);
	cu->col = x;
	cu->row = y;
	cu->visible = visible;
	cu->blinking = blinking;
	switch (dt->cstyle) {
	case SCREEN_CURSOR_BLOCK:
		cu->shape = AT__CURSOR_SHAPE__CURSOR_BLOCK;
		break;
	case SCREEN_CURSOR_UNDERLINE:
		cu->shape = AT__CURSOR_SHAPE__CURSOR_UNDERLINE;
		break;
	case SCREEN_CURSOR_BAR:
		cu->shape = AT__CURSOR_SHAPE__CURSOR_BAR;
		break;
	default:
		cu->shape = AT__CURSOR_SHAPE__CURSOR_DEFAULT;
		break;
	}
	cu->colour = tty_cells_colour(dt->ccolour);

	tc->cursor_sent = 1;
	tc->cursor_x = x;
	tc->cursor_y = y;
	tc->cursor_visible = visible;
	tc->cursor_blinking = blinking;
	tc->cursor_style = dt->cstyle;
	tc->cursor_colour = dt->ccolour;
}

/*
 * Send the batch, once the window has taken the last message: while it hasn't,
 * the batch grows, and is sent when the connection drains.
 */
static void
tty_cells_flush(struct tty_cells *tc)
{
	At__ToWindow		 tw = AT__TO_WINDOW__INIT;
	At__Draw		 draw = AT__DRAW__INIT;

	if (tc == NULL || !draw_terminal_started(tc->client))
		return;
	tty_cells_cursor(tc, draw_terminal_of(tc->client));
	if (tc->nops == 0 || connection_queued(tc->client) != 0)
		return;

	draw.n_ops = tc->nops;
	draw.ops = tc->ops;
	draw.update = ++tc->update;
	tw.message_case = AT__TO_WINDOW__MESSAGE_DRAW;
	tw.draw = &draw;
	log_debug("%s: draw %zu operations, %zu cells", client_name(tc->client),
	    tc->nops, tc->ncells);
	tty_cells_send(tc->client, &tw);
	tty_cells_discard(tc);
}

/* The number of the last Draw sent to the window. */
uint64_t
tty_cells_update(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	return (tc == NULL ? 0 : tc->update);
}

/* How far the window has shown, and its handle; 0 for nothing yet. */
uint64_t
tty_cells_shown(u_int client, uint64_t *native)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (native != NULL)
		*native = (tc == NULL) ? 0 : tc->native;
	return (tc == NULL ? 0 : tc->shown);
}

/* The window has shown every Draw up to through (Shown): it never goes back. */
void
tty_cells_set_shown(u_int client, uint64_t through, uint64_t native)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc == NULL)
		return;
	if (through > tc->shown)
		tc->shown = through;
	tc->native = native;
}

/* The window is drawn on: a blank screen and nothing it was told. */
static void
tty_cells_start(struct tty_cells *tc)
{
	const struct draw_terminal	*dt;


	tty_at_record(tc->client)->at_speaks = 1;
	tc->cursor_sent = 0;
	draw_terminal_begin(tc->client);
	/*
	 * A window carried across upgrade-server shows what the build before
	 * drew; the redraw that follows writes each cell over itself, so
	 * nothing on it moves. Any other starts blank.
	 */
	if (!draw_terminal_take_inherited(tc->client)) {
		dt = draw_terminal_of(tc->client);
		tty_cells_clear(tc, dt, 0, 0, dt->sx, dt->sy);
	}
}

/* The window is no longer drawn on. */
static void
tty_cells_stop(struct tty_cells *tc)
{
	tty_cells_discard(tc);
}

/* The window's title. */
static void
tty_cells_title(struct tty_cells *tc, const char *title)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Title	t = AT__TITLE__INIT;

	t.text = (char *)title;
	tw.message_case = AT__TO_WINDOW__MESSAGE_TITLE;
	tw.title = &t;
	tty_cells_send(tc->client, &tw);
}

/* The active pane's folder. */
static void
tty_cells_path(struct tty_cells *tc, const char *path)
{
	At__ToWindow		tw = AT__TO_WINDOW__INIT;
	At__WorkingDirectory	wd = AT__WORKING_DIRECTORY__INIT;

	wd.path = (char *)path;
	tw.message_case = AT__TO_WINDOW__MESSAGE_WORKING_DIRECTORY;
	tw.working_directory = &wd;
	tty_cells_send(tc->client, &tw);
}

/* Which mouse events are tmux's. */
static void
tty_cells_mouse_mode(struct tty_cells *tc, int mode)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Mode	m = AT__MODE__INIT;

	if (mode & MODE_MOUSE_ALL)
		m.mouse = AT__MOUSE_MODE__MOUSE_MODE_ANY;
	else if (mode & MODE_MOUSE_BUTTON)
		m.mouse = AT__MOUSE_MODE__MOUSE_MODE_BUTTON;
	else if (mode & MODE_MOUSE_STANDARD)
		m.mouse = AT__MOUSE_MODE__MOUSE_MODE_STANDARD;
	else
		m.mouse = AT__MOUSE_MODE__MOUSE_MODE_NONE;
	tw.message_case = AT__TO_WINDOW__MESSAGE_MODE;
	tw.mode = &m;
	tty_cells_send(tc->client, &tw);
}

/* A bell. */
static void
tty_cells_bell(struct tty_cells *tc)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Bell	b = AT__BELL__INIT;

	tw.message_case = AT__TO_WINDOW__MESSAGE_BELL;
	tw.bell = &b;
	tty_cells_send(tc->client, &tw);
}

/* Come to the front (raise-window). */
static void
tty_cells_raise(struct tty_cells *tc)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Raise	r = AT__RAISE__INIT;

	tw.message_case = AT__TO_WINDOW__MESSAGE_RAISE;
	tw.raise = &r;
	tty_cells_send(tc->client, &tw);
}

/* Text for the system clipboard. */
static void
tty_cells_selection(struct tty_cells *tc, const char *flags, const char *buf,
    size_t len)
{
	At__ToWindow	 tw = AT__TO_WINDOW__INIT;
	At__ClipboardSet cs = AT__CLIPBOARD_SET__INIT;

	cs.targets = (char *)(flags == NULL ? "" : flags);
	cs.text.data = (uint8_t *)buf;
	cs.text.len = len;
	tw.message_case = AT__TO_WINDOW__MESSAGE_CLIPBOARD_SET;
	tw.clipboard_set = &cs;
	tty_cells_send(tc->client, &tw);
}

/*
 * An at-protocol message (tty-at.c) as the window's own: a picture placed
 * goes in the batch, after the run that blanked its cells; the rest are
 * messages of their own. A picture is sent before the batch that places it,
 * and the batch is sent before a picture is dropped.
 */
static int
tty_cells_at(struct tty_cells *tc, const struct at_proto_msg *msg)
{
	At__ToWindow		 tw = AT__TO_WINDOW__INIT;
	At__ImageStore		 is = AT__IMAGE_STORE__INIT;
	At__ImageDrop		 id = AT__IMAGE_DROP__INIT;
	At__SpareSpace		 ss = AT__SPARE_SPACE__INIT;
	At__Background		 bg = AT__BACKGROUND__INIT;
	At__DrawOp		*op;
	At__ImagePlace		*ip;
	const at_proto_image_place *p;

	switch (msg->kind) {
	case AT_PROTO_IMAGE_STORE:
		is.id = msg->u.image_store.id;
		is.width = msg->u.image_store.width;
		is.height = msg->u.image_store.height;
		is.cols = msg->u.image_store.cols;
		is.rows = msg->u.image_store.rows;
		if (msg->u.image_store.format == AT_PROTO_RGB)
			is.format = AT__PIXEL_FORMAT__PIXEL_FORMAT_RGB;
		else
			is.format = AT__PIXEL_FORMAT__PIXEL_FORMAT_RGBA;
		is.pixels.data = (uint8_t *)msg->u.image_store.pixels;
		is.pixels.len = msg->u.image_store.len;
		tw.message_case = AT__TO_WINDOW__MESSAGE_IMAGE_STORE;
		tw.image_store = &is;
		break;
	case AT_PROTO_IMAGE_PLACE:
		if ((op = tty_cells_op(tc, draw_terminal_of(tc->client),
		    AT__DRAW_OP__OP_IMAGE_PLACE)) == NULL)
			return (-1);
		p = &msg->u.image_place;
		ip = op->image_place = xmalloc(sizeof *ip);
		at__image_place__init(ip);
		ip->id = p->id;
		ip->col = p->col;
		ip->row = p->row;
		ip->src_col = p->src_col;
		ip->src_row = p->src_row;
		ip->cols = p->cols;
		ip->rows = p->rows;
		return (0);
	case AT_PROTO_IMAGE_DROP:
		tty_cells_flush(tc);
		id.id = msg->u.image_drop.id;
		tw.message_case = AT__TO_WINDOW__MESSAGE_IMAGE_DROP;
		tw.image_drop = &id;
		break;
	case AT_PROTO_SPARE_SPACE:
		if (msg->u.spare_space.row != AT_PROTO_SPARE_NONE) {
			ss._row_case = AT__SPARE_SPACE___ROW_ROW;
			ss.row = msg->u.spare_space.row;
		}
		tw.message_case = AT__TO_WINDOW__MESSAGE_SPARE_SPACE;
		tw.spare_space = &ss;
		break;
	case AT_PROTO_BACKGROUND:
		bg.effect = (char *)msg->u.background.effect;
		tw.message_case = AT__TO_WINDOW__MESSAGE_BACKGROUND;
		tw.background = &bg;
		break;
	default:
		/* Hello and effects come from a terminal, never go to one. */
		return (-1);
	}
	tty_cells_send(tc->client, &tw);
	return (0);
}

/*
 * The window's attachment has ended: tell it why, with what was drawn first,
 * and let it go, as a terminal client's MSG_EXITING does. The connection
 * closes once Exit has gone, so a window that closes leaves nothing open.
 */
static void
tty_cells_exit(struct tty_cells *tc)
{
	At__ToWindow	 tw = AT__TO_WINDOW__INIT;
	At__Exit	 ex = AT__EXIT__INIT;
	const char	*message;

	tty_cells_flush(tc);
	switch (client_leaving(tc->client, &message)) {
	case CLIENT_LEAVING_SERVER_ENDED:
		ex.reason = AT__EXIT_REASON__EXIT_SERVER_ENDED;
		break;
	case CLIENT_LEAVING_REPLACED:
		ex.reason = AT__EXIT_REASON__EXIT_REPLACED;
		break;
	case CLIENT_LEAVING_DETACHED:
		ex.reason = AT__EXIT_REASON__EXIT_DETACHED;
		if (message != NULL)
			ex.message = (char *)message;
		break;
	default:
		ex.reason = AT__EXIT_REASON__EXIT_SESSION_ENDED;
		if (message != NULL)
			ex.message = (char *)message;
		break;
	}
	tw.message_case = AT__TO_WINDOW__MESSAGE_EXIT;
	tw.exit = &ex;
	tty_cells_send(tc->client, &tw);
}

/* The window's colours: its foreground, background and palette. */
void
tty_cells_set_colours(u_int client, int fg, int bg, const u_int *palette,
    u_int n)
{
	struct tty_cells	*tc = tty_cells_find(client);
	u_int			 i;

	draw_terminal_set_colours(client, fg, bg);
	if (tc == NULL)
		return;
	for (i = 0; i < nitems(tc->palette); i++) {
		if (i < n)
			tc->palette[i] = draw_colour_rgb(palette[i]);
		else
			tc->palette[i] = -1;
	}
}

/* A palette entry as the window shows it, or -1. */
static int
tty_cells_palette(struct tty_cells *tc, u_int idx)
{
	if (tc == NULL || idx >= nitems(tc->palette))
		return (-1);
	return (tc->palette[idx]);
}

#ifdef HAVE_SERVER_UPGRADE
/*
 * What a window was told and told the server, carried by upgrade-server so
 * the new build tells it nothing again and it sees no change: its palette,
 * the pictures it holds by ID, the spare-space row and background last sent,
 * and the effects it draws. Its size, cell pixels, theme and colours go as
 * any client's.
 */
static void
tty_cells_upgrade_save(struct handover_writer *w, u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);
	struct handover_writer	*o = handover_object_new();
	u_int			 i;

	for (i = 0; i < 256; i++)
		handover_put_u32(o, (uint32_t)(tty_cells_palette(tc, i) + 1));
	handover_put_u32(o, tty_at_record(client)->at_nimages);
	for (i = 0; i < tty_at_record(client)->at_nimages; i++)
		handover_put_u32(o, tty_at_record(client)->at_images[i]);
	handover_put_u32(o, tty_at_record(client)->at_spare_sent);
	handover_put_u32(o, tty_at_record(client)->at_spare);
	handover_put_u32(o, tty_at_record(client)->at_background_sent);
	handover_put_str(o, tty_at_record(client)->at_background);
	handover_put_u32(o, tty_at_record(client)->at_neffects);
	for (i = 0; i < tty_at_record(client)->at_neffects; i++)
		handover_put_str(o, tty_at_record(client)->at_effects[i]);
	/* The Draw numbering goes on rising on the carried connection. */
	handover_put_u64(o, tc->update);
	handover_put_u64(o, tc->shown);
	handover_put_u64(o, tc->native);
	handover_put_object(w, o);
	handover_object_free(o);
}

/* 0, or -1 if what was carried can't be read. */
static int
tty_cells_upgrade_restore(struct handover_reader *r, u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);
	struct handover_reader	*o;
	u_int			 i, n;
	char			**names;
	int			 failed;

	o = handover_get_object(r);
	for (i = 0; i < 256; i++)
		tc->palette[i] = (int)handover_get_u32(o) - 1;

	n = handover_get_u32(o);
	if (n > handover_left(o) / sizeof (uint32_t)) {
		handover_done(o);
		return (-1);
	}
	free(tty_at_record(client)->at_images);
	tty_at_record(client)->at_images = (n == 0) ? NULL :
	    xcalloc(n, sizeof *tty_at_record(client)->at_images);
	for (i = 0; i < n; i++) {
		tty_at_record(client)->at_images[i] = handover_get_u32(o);
		draw_picture_id_taken(tty_at_record(client)->at_images[i]);
	}
	tty_at_record(client)->at_nimages = n;

	tty_at_record(client)->at_spare_sent = handover_get_u32(o);
	tty_at_record(client)->at_spare = handover_get_u32(o);
	tty_at_record(client)->at_background_sent = handover_get_u32(o);
	free(tty_at_record(client)->at_background);
	tty_at_record(client)->at_background = handover_get_str(o);
	if (tty_at_record(client)->at_background == NULL)
		tty_at_record(client)->at_background_sent = 0;

	n = handover_get_u32(o);
	if (n > handover_left(o) / sizeof (uint32_t)) {
		handover_done(o);
		return (-1);
	}
	names = xcalloc(n == 0 ? 1 : n, sizeof *names);
	for (i = 0; i < n; i++) {
		if ((names[i] = handover_get_str(o)) == NULL)
			names[i] = xstrdup("");
	}
	tty_at_effects_names(client, names, n);
	for (i = 0; i < n; i++)
		free(names[i]);
	free(names);
	/* The Draw numbering, which a build before it didn't write. */
	if (handover_left(o) != 0) {
		tc->update = handover_get_u64(o);
		tc->shown = handover_get_u64(o);
		tc->native = handover_get_u64(o);
	}
	failed = handover_failed(o);
	handover_done(o);
	return (failed ? -1 : 0);
}
#endif

/*
 * The drawing backend (draw.h, ORD-23): the core draws a window's client
 * through these, by its number; each finds the window's cells.
 */
static struct tty_cells *
tty_cells_find(u_int client)
{
	struct tty_cells	*tc;

	TAILQ_FOREACH(tc, &tty_cells_all, entry) {
		if (tc->client == client)
			return (tc);
	}
	return (NULL);
}

/* Bring a window to the front (raise-window). */
void
tty_cells_raise_client(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_raise(tc);
}

/* Whether a client is a window (its drawing is cells). */
int
tty_cells_has(u_int client)
{
	return (tty_cells_find(client) != NULL);
}

/* An at-protocol message to a window, by its client's number. */
int
tty_cells_at_client(u_int client, const struct at_proto_msg *msg)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc == NULL)
		return (-1);
	return (tty_cells_at(tc, msg));
}

static void
tty_cells_backend_start(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_start(tc);
}

static void
tty_cells_backend_stop(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_stop(tc);
}

static void
tty_cells_backend_free(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_free(tc);
}

static void
tty_cells_backend_code(u_int client, struct draw_terminal *dt,
    int code, int a, int b, const char *sa, const char *sb)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_code(tc, dt, (enum tty_code_code)code, a, b, sa, sb);
}

static void
tty_cells_backend_put(u_int client, struct draw_terminal *dt,
    const char *data, size_t size, u_int width)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_put(tc, dt, data, size, width);
}

static void
tty_cells_backend_putn(u_int client, struct draw_terminal *dt,
    const char *data, size_t size, u_int width)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_putn(tc, dt, data, size, width);
}

static void
tty_cells_backend_control(u_int client, struct draw_terminal *dt,
    u_char ch)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_control(tc, dt, ch);
}

static void
tty_cells_backend_clear(u_int client, const struct draw_terminal *dt,
    u_int px, u_int py, u_int nx, u_int ny)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_clear(tc, dt, px, py, nx, ny);
}

static void
tty_cells_backend_line_size(u_int client, u_int py, int size)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_line_size(tc, draw_terminal_of(client), py, size);
}

static void
tty_cells_backend_attributes(u_int client, const struct draw_pen *pen)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_attributes(tc, pen);
}

static void
tty_cells_backend_discard(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_discard(tc);
}

static void
tty_cells_backend_flush(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_flush(tc);
}

static void
tty_cells_backend_title(u_int client, const char *title)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_title(tc, title);
}

static void
tty_cells_backend_path(u_int client, const char *path)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_path(tc, path);
}

static void
tty_cells_backend_mouse_mode(u_int client, int mode)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_mouse_mode(tc, mode);
}

static void
tty_cells_backend_bell(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_bell(tc);
}

static void
tty_cells_backend_raise(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_raise(tc);
}

static void
tty_cells_backend_selection(u_int client, const char *flags, const char *buf,
    size_t len)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_selection(tc, flags, buf, len);
}

static void
tty_cells_backend_set_colours(u_int client, int fg, int bg,
    const u_int *palette, u_int n)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_set_colours(client, fg, bg, palette, n);
}

static int
tty_cells_backend_palette(u_int client, u_int idx)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc == NULL)
		return (-1);
	return (tty_cells_palette(tc, idx));
}

static void
tty_cells_backend_exit(u_int client)
{
	struct tty_cells	*tc = tty_cells_find(client);

	if (tc != NULL)
		tty_cells_exit(tc);
}

const struct draw_backend tty_cells_backend = {
	.name = "cells",
	.start = tty_cells_backend_start,
	.stop = tty_cells_backend_stop,
	.free = tty_cells_backend_free,
	.code = tty_cells_backend_code,
	.put = tty_cells_backend_put,
	.putn = tty_cells_backend_putn,
	.control = tty_cells_backend_control,
	.clear = tty_cells_backend_clear,
	.line_size = tty_cells_backend_line_size,
	.attributes = tty_cells_backend_attributes,
	.discard = tty_cells_backend_discard,
	.flush = tty_cells_backend_flush,
	.title = tty_cells_backend_title,
	.path = tty_cells_backend_path,
	.mouse_mode = tty_cells_backend_mouse_mode,
	.bell = tty_cells_backend_bell,
	.raise = tty_cells_backend_raise,
	.selection = tty_cells_backend_selection,
	.set_colours = tty_cells_backend_set_colours,
	.palette = tty_cells_backend_palette,
	.exit = tty_cells_backend_exit
};

#ifdef HAVE_SERVER_UPGRADE
/*
 * The window's part of the move (docs/split/interfaces.md 4.2): each window
 * client by number with its drawing state. Restored after sessions, which has
 * made each window client's tty; the cells are made here, before anything
 * draws (drawing starts once the old build has gone).
 */
static int
tty_cells_part_save(struct handover_writer *w,
    __unused const struct handover_child *child, __unused char **cause)
{
	unsigned int	*ids, n, i, windows = 0;

	n = client_list(&ids);
	for (i = 0; i < n; i++)
		windows += (tty_cells_find(ids[i]) != NULL);
	handover_put_u32(w, windows);
	for (i = 0; i < n; i++) {
		if (tty_cells_find(ids[i]) == NULL)
			continue;
		handover_put_u32(w, ids[i]);
		tty_cells_upgrade_save(w, ids[i]);
	}
	free(ids);
	return (0);
}

/* The bridge: each window's bytes after its record, kept by sessions. */
static int
tty_cells_part_restore_old(char **cause)
{
	struct handover_reader	*o;
	unsigned int		*ids, n, i;
	const void		*data;
	size_t			 size;
	int			 failed = 0;

	n = client_list(&ids);
	for (i = 0; i < n && !failed; i++) {
		if (!client_is_window(ids[i]))
			continue;
		tty_cells_create(ids[i]);
		if ((data = handover_old_client(ids[i], &size)) == NULL)
			continue;
		o = handover_reader_new(data, size);
		failed = (tty_cells_upgrade_restore(o, ids[i]) != 0);
		handover_done(o);
	}
	free(ids);
	if (failed) {
		*cause = xstrdup("can't take over the clients");
		return (-1);
	}
	return (0);
}

static int
tty_cells_part_restore(struct handover_reader *r, uint32_t version,
    char **cause)
{
	unsigned int	n, i, c;

	if (HANDOVER_IS_OLD(version))
		return (tty_cells_part_restore_old(cause));
	n = handover_get_u32(r);
	if (handover_failed(r) || n > handover_left(r))
		goto fail;
	for (i = 0; i < n; i++) {
		c = handover_get_u32(r);
		if (handover_failed(r) || !client_is_window(c) ||
		    tty_cells_find(c) != NULL)
			goto fail;
		tty_cells_create(c);
		if (tty_cells_upgrade_restore(r, c) != 0 || handover_failed(r))
			goto fail;
	}
	return (0);

fail:
	*cause = xstrdup("can't take over the windows");
	return (-1);
}

static const struct handover_part tty_cells_part = {
	.name = "window",
	.version = 1,
	.oldest = 1,
	.may_start_empty = 0,

	.save = tty_cells_part_save,
	.restore = tty_cells_part_restore,
};
#endif

/* The window's part of the move, from window_register. */
void
tty_cells_part_register(void)
{
#ifdef HAVE_SERVER_UPGRADE
	handover_part_register(&tty_cells_part);
#endif
}
