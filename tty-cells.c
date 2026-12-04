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

#include "tmux.h"
#include "at/wire.pb-c.h"

static TAILQ_HEAD(, tty_cells) tty_cells_all =
    TAILQ_HEAD_INITIALIZER(tty_cells_all);
extern const struct draw_backend tty_cells_backend;

/* How long the window has to take a batch before tmux stops drawing. */
#define TTY_CELLS_BLOCK_INTERVAL (100000 /* 100 milliseconds */)
#define TTY_CELLS_BLOCK_START(tty) (1 + ((tty)->sx * (tty)->sy) * 8)

struct tty_cells {
	/* The client it draws for, by number, and its terminal (ORD-23). */
	u_int		  client;
	struct tty	 *tty;
	TAILQ_ENTRY(tty_cells) entry;

	/* The batch: operations in the order they apply. */
	At__DrawOp	**ops;
	size_t		  nops;
	size_t		  aops;
	size_t		  ncells;

	/* The run text is added to, while the next cell continues it. */
	At__Run		 *run;
	u_int		  run_end;

	/* The pen: the look of the cells written next, resolved. */
	struct grid_cell  pen;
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
tty_cells_create(struct tty *tty)
{
	struct tty_cells	*tc;
	u_int			 i;

	tc = xcalloc(1, sizeof *tc);
	memcpy(&tc->pen, &grid_default_cell, sizeof tc->pen);
	for (i = 0; i < nitems(tc->palette); i++)
		tc->palette[i] = -1;
	tc->client = tty->client->id;
	tc->tty = tty;
	TAILQ_INSERT_TAIL(&tty_cells_all, tc, entry);
	tty->cells = tc;
	tty->flags |= TTY_CELLS;
	tty->backend = &tty_cells_backend;
}

/* Forget what was not sent. */
void
tty_cells_discard(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;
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
void
tty_cells_free(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;

	if (tc == NULL)
		return;
	tty_cells_discard(tty);
	TAILQ_REMOVE(&tty_cells_all, tc, entry);
	free(tc->ops);
	free(tc->link_uri);
	free(tc->link_id);
	free(tc);
	tty->cells = NULL;
}

/* Send the window one message. */
static void
tty_cells_send(struct client *c, At__ToWindow *tw)
{
	At__FromSessions	 fs = AT__FROM_SESSIONS__INIT;
	size_t			 size;
	uint8_t			*buf;

	fs.message_case = AT__FROM_SESSIONS__MESSAGE_WINDOW;
	fs.window = tw;
	size = at__from_sessions__get_packed_size(&fs);
	buf = xmalloc(size == 0 ? 1 : size);
	at__from_sessions__pack(&fs, buf);
	if (proc_send(c->peer, MSG_WINDOW, -1, buf, size) != 0)
		log_debug("%s: message %d not sent", c->name, tw->message_case);
	else if (draw_tap_wanted())
		draw_tap_sent_cells(c, buf, size);
	free(buf);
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
tty_cells_region(struct tty *tty, u_int *top, u_int *bottom, u_int *left,
    u_int *right)
{
	*top = (tty->rupper == UINT_MAX) ? 0 : tty->rupper;
	*bottom = (tty->rlower == UINT_MAX) ? tty->sy - 1 : tty->rlower;
	if ((tty->term->flags & TERM_DECSLRM) &&
	    (~tty->flags & TTY_LINESIZED) &&
	    tty->rleft != UINT_MAX && tty->rright != UINT_MAX) {
		*left = tty->rleft;
		*right = tty->rright;
	} else {
		*left = 0;
		*right = tty->sx - 1;
	}
}

/*
 * Stop drawing for the window when it is far behind, as tty.c does for a
 * terminal: what was not sent is dropped, and the timer redraws it all once
 * the window has caught up.
 */
static int
tty_cells_blocked(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;
	struct timeval		 tv = { .tv_usec = TTY_CELLS_BLOCK_INTERVAL };

	if (tty->flags & TTY_BLOCK) {
		tty->discarded++;
		return (1);
	}
	if (tc->ncells < TTY_CELLS_BLOCK_START(tty))
		return (0);

	log_debug("%s: can't keep up, %zu cells discarded", tty->client->name,
	    tc->ncells);
	draw_tap_discarded(tty->client, tc->nops);
	tty->client->discarded += tc->ncells;
	tty_cells_discard(tty);
	tty->flags |= TTY_BLOCK;
	tty->discarded = 0;
	evtimer_add(&tty->timer, &tv);
	return (1);
}

/* Add an operation to the batch. */
static At__DrawOp *
tty_cells_op(struct tty *tty, At__DrawOp__OpCase kind)
{
	struct tty_cells	*tc = tty->cells;
	At__DrawOp		*op;

	if (tc == NULL || tty_cells_blocked(tty))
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
void
tty_cells_clear(struct tty *tty, u_int px, u_int py, u_int nx, u_int ny)
{
	At__DrawOp	*op;
	At__Clear	*cl;

	if (px >= tty->sx || py >= tty->sy || nx == 0 || ny == 0)
		return;
	if (px + nx > tty->sx)
		nx = tty->sx - px;
	if (py + ny > tty->sy)
		ny = tty->sy - py;
	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_CLEAR)) == NULL)
		return;
	cl = op->clear = xmalloc(sizeof *cl);
	at__clear__init(cl);
	cl->col = px;
	cl->row = py;
	cl->cols = nx;
	cl->rows = ny;
	cl->bg = tty_cells_colour(tty->cells->pen.bg);
}

/* Rows top to bottom, columns left to right, moved up by lines (down if less). */
static void
tty_cells_scroll(struct tty *tty, u_int top, u_int bottom, u_int left,
    u_int right, int lines)
{
	At__DrawOp	*op;
	At__Scroll	*sc;

	if (top > bottom || bottom >= tty->sy || left > right ||
	    right >= tty->sx || lines == 0)
		return;
	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_SCROLL)) == NULL)
		return;
	sc = op->scroll = xmalloc(sizeof *sc);
	at__scroll__init(sc);
	sc->top = top;
	sc->bottom = bottom;
	sc->left = left;
	sc->right = right;
	sc->lines = lines;
	sc->bg = tty_cells_colour(tty->cells->pen.bg);
}

/* The scroll region moved up (or down), as a terminal's line feed does. */
static void
tty_cells_scroll_region(struct tty *tty, int lines)
{
	u_int	top, bottom, left, right;

	tty_cells_region(tty, &top, &bottom, &left, &right);
	tty_cells_scroll(tty, top, bottom, left, right, lines);
}

/* Lines inserted (positive) or deleted at the cursor's row. */
static void
tty_cells_lines(struct tty *tty, int n)
{
	u_int	top, bottom, left, right;

	if (tty->cy == UINT_MAX)
		return;
	tty_cells_region(tty, &top, &bottom, &left, &right);
	if (tty->cy < top || tty->cy > bottom)
		return;
	tty_cells_scroll(tty, tty->cy, bottom, left, right, -n);
}

/* Cells inserted (positive) or deleted at the cursor, up to the right margin. */
static void
tty_cells_shift(struct tty *tty, int n)
{
	At__DrawOp	*op;
	At__Shift	*sh;
	u_int		 top, bottom, left, right;

	if (tty->cx >= tty->sx || tty->cy >= tty->sy || n == 0)
		return;
	tty_cells_region(tty, &top, &bottom, &left, &right);
	if (tty->cx < left || tty->cx > right)
		right = tty->sx - 1;
	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_SHIFT)) == NULL)
		return;
	sh = op->shift = xmalloc(sizeof *sh);
	at__shift__init(sh);
	sh->row = tty->cy;
	sh->col = tty->cx;
	sh->right = right;
	sh->cells = n;
	sh->bg = tty_cells_colour(tty->cells->pen.bg);
}

/* A row's line size. */
void
tty_cells_line_size(struct tty *tty, u_int py, int size)
{
	At__DrawOp	*op;
	At__RowSize	*rs;

	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_LINE_SIZE)) == NULL)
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
tty_cells_sync(struct tty *tty, int begin)
{
	At__DrawOp	*op;

	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_SYNC)) == NULL)
		return;
	op->sync = xmalloc(sizeof *op->sync);
	at__sync__init(op->sync);
	op->sync->begin = begin;
}

/* Keep the pen the next cells are written with. */
static void
tty_cells_attributes(struct tty *tty, const struct draw_pen *gc)
{
	struct tty_cells	*tc = tty->cells;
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
tty_cells_edge(struct tty *tty, u_int *left)
{
	struct tty_cells	*tc = tty->cells;
	u_int			 top, bottom, right;

	tty_cells_region(tty, &top, &bottom, left, &right);
	if (*left == 0 && right == tty->sx - 1)
		return (tty->sx);
	if (tty->cx >= *left && tty->cx <= right)
		return (right + 1);
	if (tty->cx == right + 1 && tc->run != NULL &&
	    tc->run->row == tty->cy && tc->run_end == tty->cx &&
	    tc->run->col >= *left)
		return (right + 1);
	*left = 0;
	return (tty->sx);
}

/*
 * The cursor is past the edge and a cell is written: the row wraps onto the
 * next at the left margin, scrolling the region (inside the margins) at its
 * bottom, as a terminal's does.
 */
static void
tty_cells_wrap(struct tty *tty, u_int edge, u_int left)
{
	struct tty_cells	*tc = tty->cells;
	u_int			 top, bottom, l, r;

	if (tc->run != NULL && tc->run->row == tty->cy && tc->run_end >= edge)
		tc->run->wraps = 1;
	tc->run = NULL;
	tty->cx = left;
	tty_cells_region(tty, &top, &bottom, &l, &r);
	if (tty->cy == bottom)
		tty_cells_scroll(tty, top, bottom, left, edge - 1, 1);
	else if (tty->cy < tty->sy - 1)
		tty->cy++;
}

/* One cell, a grapheme cluster of width columns, at the cursor. */
void
tty_cells_put(struct tty *tty, const char *data, size_t size, u_int width)
{
	struct tty_cells	*tc = tty->cells;
	At__DrawOp		*op;
	At__Run			*run;
	At__Cell		*cell;
	u_int			 edge, left;

	if (tc == NULL || tty->cx == UINT_MAX || tty->cy == UINT_MAX) {
		log_debug("%s: a cell with no cursor", tty->client->name);
		return;
	}
	edge = tty_cells_edge(tty, &left);
	if (tty->cx >= edge || tty->cx + width > edge)
		tty_cells_wrap(tty, edge, left);
	if (tty->cy >= tty->sy)
		return;
	if (tty_cells_blocked(tty))
		return;

	run = tc->run;
	if (run == NULL || run->row != tty->cy || tc->run_end != tty->cx) {
		if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_RUN)) == NULL)
			return;
		run = op->run = xmalloc(sizeof *run);
		at__run__init(run);
		run->row = tty->cy;
		run->col = tty->cx;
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

	tty->cx += width;
	tc->run_end = tty->cx;
}

/*
 * Text tty.c writes as one piece: one cell, unless it is plain ASCII of one
 * column a byte (spaces, digits), which is a cell a byte.
 */
void
tty_cells_putn(struct tty *tty, const char *buf, size_t len, u_int width)
{
	const char	*acs;
	size_t		 i;

	if (len == 0)
		return;
	if (len == 1 && (tty->cell.attr & GRID_ATTR_CHARSET) &&
	    (acs = tty_acs_get(tty, (u_char)*buf)) != NULL) {
		tty_cells_put(tty, acs, strlen(acs), 1);
		return;
	}
	if (len == width) {
		for (i = 0; i < len; i++) {
			if ((u_char)buf[i] >= 0x80)
				break;
		}
		if (i == len) {
			for (i = 0; i < len; i++)
				tty_cells_put(tty, buf + i, 1, 1);
			return;
		}
	}
	tty_cells_put(tty, buf, len, width);
}

/* A control character tty.c writes: only a line feed moves anything. */
void
tty_cells_control(struct tty *tty, u_char ch)
{
	u_int	top, bottom, left, right;

	if (ch != '\n' || tty->cy == UINT_MAX)
		return;
	tty_cells_region(tty, &top, &bottom, &left, &right);
	if (tty->cy == bottom)
		tty_cells_scroll(tty, top, bottom, left, right, 1);
	else if (tty->cy < tty->sy - 1)
		tty->cy++;
}

/* Ask the window for its clipboard; Clipboard answers. */
static void
tty_cells_clipboard_get(struct tty *tty)
{
	At__ToWindow	 tw = AT__TO_WINDOW__INIT;
	At__ClipboardGet cg = AT__CLIPBOARD_GET__INIT;

	cg.request = ++tty->cells->clipboard_request;
	tw.message_case = AT__TO_WINDOW__MESSAGE_CLIPBOARD_GET;
	tw.clipboard_get = &cg;
	tty_cells_send(tty->client, &tw);
}

/* What a terminal code would do, done to the window's cells or the model. */
void
tty_cells_code(struct tty *tty, enum tty_code_code code, int a, int b,
    const char *s1, const char *s2)
{
	u_int	n = (a > 0) ? (u_int)a : 1;

	(void)b;
	(void)s1;
	switch (code) {
	case TTYC_ICH:
	case TTYC_ICH1:
		tty_cells_shift(tty, n);
		break;
	case TTYC_DCH:
	case TTYC_DCH1:
		tty_cells_shift(tty, -(int)n);
		break;
	case TTYC_ECH:
		tty_cells_clear(tty, tty->cx, tty->cy, n, 1);
		break;
	case TTYC_EL:
		if (tty->cx < tty->sx)
			tty_cells_clear(tty, tty->cx, tty->cy,
			    tty->sx - tty->cx, 1);
		break;
	case TTYC_EL1:
		if (tty->cx != UINT_MAX)
			tty_cells_clear(tty, 0, tty->cy,
			    (tty->cx >= tty->sx ? tty->sx : tty->cx + 1), 1);
		break;
	case TTYC_ED:
		if (tty->cy == UINT_MAX)
			break;
		if (tty->cx < tty->sx)
			tty_cells_clear(tty, tty->cx, tty->cy,
			    tty->sx - tty->cx, 1);
		if (tty->cy + 1 < tty->sy)
			tty_cells_clear(tty, 0, tty->cy + 1, tty->sx,
			    tty->sy - tty->cy - 1);
		break;
	case TTYC_CLEAR:
		tty_cells_clear(tty, 0, 0, tty->sx, tty->sy);
		tty->cx = tty->cy = 0;
		break;
	case TTYC_IL:
	case TTYC_IL1:
		tty_cells_lines(tty, n);
		break;
	case TTYC_DL:
	case TTYC_DL1:
		tty_cells_lines(tty, -(int)n);
		break;
	case TTYC_INDN:
		tty_cells_scroll_region(tty, n);
		break;
	case TTYC_RI:
		if (tty->cy == ((tty->rupper == UINT_MAX) ? 0 : tty->rupper))
			tty_cells_scroll_region(tty, -1);
		else if (tty->cy != UINT_MAX && tty->cy > 0)
			tty->cy--;
		break;
	case TTYC_RIN:
		tty_cells_scroll_region(tty, -(int)n);
		break;
	case TTYC_SYNC:
		tty_cells_sync(tty, a == 1);
		break;
	case TTYC_BEL:
		tty_cells_bell(tty);
		break;
	case TTYC_MS:
		if (s2 != NULL && strcmp(s2, "?") == 0)
			tty_cells_clipboard_get(tty);
		break;
	default:
		/* Moves, regions, margins, colours: the model has them. */
		break;
	}
}

/* The cursor, appended to the batch when it changed. */
static void
tty_cells_cursor(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;
	At__DrawOp		*op;
	At__Cursor		*cu;
	u_int			 x = tty->cx, y = tty->cy;
	int			 visible, blinking;

	if (x == UINT_MAX || y == UINT_MAX || (tty->flags & TTY_BLOCK))
		return;
	if (x >= tty->sx)
		x = tty->sx - 1;
	if (y >= tty->sy)
		y = tty->sy - 1;
	visible = !!(tty->mode & MODE_CURSOR);
	blinking = !!(tty->mode & MODE_CURSOR_BLINKING);
	if (tc->cursor_sent && tc->cursor_x == x && tc->cursor_y == y &&
	    tc->cursor_visible == visible && tc->cursor_blinking == blinking &&
	    tc->cursor_style == (int)tty->cstyle &&
	    tc->cursor_colour == tty->ccolour)
		return;

	if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_CURSOR)) == NULL)
		return;
	cu = op->cursor = xmalloc(sizeof *cu);
	at__cursor__init(cu);
	cu->col = x;
	cu->row = y;
	cu->visible = visible;
	cu->blinking = blinking;
	switch (tty->cstyle) {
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
	cu->colour = tty_cells_colour(tty->ccolour);

	tc->cursor_sent = 1;
	tc->cursor_x = x;
	tc->cursor_y = y;
	tc->cursor_visible = visible;
	tc->cursor_blinking = blinking;
	tc->cursor_style = tty->cstyle;
	tc->cursor_colour = tty->ccolour;
}

/*
 * Send the batch, once the window has taken the last message: while it hasn't,
 * the batch grows, and is sent when the connection drains.
 */
void
tty_cells_flush(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;
	struct client		*c = tty->client;
	At__ToWindow		 tw = AT__TO_WINDOW__INIT;
	At__Draw		 draw = AT__DRAW__INIT;

	if (tc == NULL || (~tty->flags & TTY_STARTED))
		return;
	tty_cells_cursor(tty);
	if (tc->nops == 0 || proc_peer_queued(c->peer) != 0)
		return;

	draw.n_ops = tc->nops;
	draw.ops = tc->ops;
	draw.update = ++tc->update;
	tw.message_case = AT__TO_WINDOW__MESSAGE_DRAW;
	tw.draw = &draw;
	log_debug("%s: draw %zu operations, %zu cells", c->name, tc->nops,
	    tc->ncells);
	tty_cells_send(c, &tw);
	tty_cells_discard(tty);
}

/* The number of the last Draw sent to the window. */
uint64_t
tty_cells_update(struct tty *tty)
{
	return (tty->cells == NULL ? 0 : tty->cells->update);
}

/* How far the window has shown, and its handle; 0 for nothing yet. */
uint64_t
tty_cells_shown(struct tty *tty, uint64_t *native)
{
	struct tty_cells	*tc = tty->cells;

	if (native != NULL)
		*native = (tc == NULL) ? 0 : tc->native;
	return (tc == NULL ? 0 : tc->shown);
}

/* The window has shown every Draw up to through (Shown): it never goes back. */
void
tty_cells_set_shown(struct tty *tty, uint64_t through, uint64_t native)
{
	struct tty_cells	*tc = tty->cells;

	if (tc == NULL)
		return;
	if (through > tc->shown)
		tc->shown = through;
	tc->native = native;
}

/* The window is drawn on: a blank screen and nothing it was told. */
void
tty_cells_start(struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;

	tty->flags |= TTY_STARTED;
	tty_at_record(tty->client->id)->at_speaks = 1;
	tc->cursor_sent = 0;
	tty_invalidate(tty);
	/*
	 * A window carried across upgrade-server shows what the build before
	 * drew; the redraw that follows writes each cell over itself, so
	 * nothing on it moves. Any other starts blank.
	 */
	if (tty->flags & TTY_INHERITED)
		tty->flags &= ~TTY_INHERITED;
	else
		tty_cells_clear(tty, 0, 0, tty->sx, tty->sy);

	tty->mouse_drag_flag = 0;
	tty->mouse_drag_update = NULL;
	tty->mouse_drag_release = NULL;
}

/* The window is no longer drawn on. */
void
tty_cells_stop(struct tty *tty)
{
	tty_cells_discard(tty);
}

/* The window's title. */
void
tty_cells_title(struct tty *tty, const char *title)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Title	t = AT__TITLE__INIT;

	t.text = (char *)title;
	tw.message_case = AT__TO_WINDOW__MESSAGE_TITLE;
	tw.title = &t;
	tty_cells_send(tty->client, &tw);
}

/* The active pane's folder. */
void
tty_cells_path(struct tty *tty, const char *path)
{
	At__ToWindow		tw = AT__TO_WINDOW__INIT;
	At__WorkingDirectory	wd = AT__WORKING_DIRECTORY__INIT;

	wd.path = (char *)path;
	tw.message_case = AT__TO_WINDOW__MESSAGE_WORKING_DIRECTORY;
	tw.working_directory = &wd;
	tty_cells_send(tty->client, &tw);
}

/* Which mouse events are tmux's. */
void
tty_cells_mouse_mode(struct tty *tty, int mode)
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
	tty_cells_send(tty->client, &tw);
}

/* A bell. */
void
tty_cells_bell(struct tty *tty)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Bell	b = AT__BELL__INIT;

	tw.message_case = AT__TO_WINDOW__MESSAGE_BELL;
	tw.bell = &b;
	tty_cells_send(tty->client, &tw);
}

/* Come to the front (raise-window). */
void
tty_cells_raise(struct tty *tty)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Raise	r = AT__RAISE__INIT;

	tw.message_case = AT__TO_WINDOW__MESSAGE_RAISE;
	tw.raise = &r;
	tty_cells_send(tty->client, &tw);
}

/* Text for the system clipboard. */
void
tty_cells_selection(struct tty *tty, const char *flags, const char *buf,
    size_t len)
{
	At__ToWindow	 tw = AT__TO_WINDOW__INIT;
	At__ClipboardSet cs = AT__CLIPBOARD_SET__INIT;

	cs.targets = (char *)(flags == NULL ? "" : flags);
	cs.text.data = (uint8_t *)buf;
	cs.text.len = len;
	tw.message_case = AT__TO_WINDOW__MESSAGE_CLIPBOARD_SET;
	tw.clipboard_set = &cs;
	tty_cells_send(tty->client, &tw);
}

/*
 * An at-protocol message (tty-at.c) as the window's own: a picture placed
 * goes in the batch, after the run that blanked its cells; the rest are
 * messages of their own. A picture is sent before the batch that places it,
 * and the batch is sent before a picture is dropped.
 */
int
tty_cells_at(struct tty *tty, const struct at_proto_msg *msg)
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
		if ((op = tty_cells_op(tty, AT__DRAW_OP__OP_IMAGE_PLACE)) == NULL)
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
		tty_cells_flush(tty);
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
	tty_cells_send(tty->client, &tw);
	return (0);
}

/*
 * The window's attachment has ended: tell it why, with what was drawn first,
 * and let it go, as a terminal client's MSG_EXITING does. The connection
 * closes once Exit has gone, so a window that closes leaves nothing open.
 */
void
tty_cells_exit(struct client *c)
{
	At__ToWindow	tw = AT__TO_WINDOW__INIT;
	At__Exit	ex = AT__EXIT__INIT;

	tty_cells_flush(&c->tty);
	switch (c->exit_type) {
	case CLIENT_EXIT_SHUTDOWN:
		ex.reason = AT__EXIT_REASON__EXIT_SERVER_ENDED;
		break;
	case CLIENT_EXIT_REPLACED:
		ex.reason = AT__EXIT_REASON__EXIT_REPLACED;
		break;
	case CLIENT_EXIT_DETACH:
		ex.reason = AT__EXIT_REASON__EXIT_DETACHED;
		if (c->exit_session != NULL)
			ex.message = c->exit_session;
		break;
	default:
		ex.reason = AT__EXIT_REASON__EXIT_SESSION_ENDED;
		if (c->exit_message != NULL)
			ex.message = c->exit_message;
		break;
	}
	tw.message_case = AT__TO_WINDOW__MESSAGE_EXIT;
	tw.exit = &ex;
	tty_cells_send(c, &tw);

	server_client_set_session(c, NULL);
	recalculate_sizes();
	tty_close(&c->tty);
	proc_kill_peer(c->peer);
}

/* The window's colours: its foreground, background and palette. */
void
tty_cells_set_colours(struct tty *tty, int fg, int bg, const u_int *palette,
    u_int n)
{
	struct tty_cells	*tc = tty->cells;
	u_int			 i;

	tty->fg = fg;
	tty->bg = bg;
	if (tc == NULL)
		return;
	for (i = 0; i < nitems(tc->palette); i++) {
		if (i < n)
			tc->palette[i] = colour_join_rgb(palette[i] >> 16,
			    (palette[i] >> 8) & 0xff, palette[i] & 0xff);
		else
			tc->palette[i] = -1;
	}
}

/* A palette entry as the window shows it, or -1. */
int
tty_cells_palette(struct tty *tty, u_int idx)
{
	if (tty->cells == NULL || idx >= nitems(tty->cells->palette))
		return (-1);
	return (tty->cells->palette[idx]);
}

#ifdef HAVE_SERVER_UPGRADE
/*
 * What a window was told and told the server, carried by upgrade-server so
 * the new build tells it nothing again and it sees no change: its palette,
 * the pictures it holds by ID, the spare-space row and background last sent,
 * and the effects it draws. Its size, cell pixels, theme and colours go as
 * any client's.
 */
void
tty_cells_upgrade_save(struct evbuffer *evb, struct tty *tty)
{
	struct evbuffer	*o = evbuffer_new();
	u_int		 i;

	for (i = 0; i < 256; i++)
		upw_u32(o, (uint32_t)(tty_cells_palette(tty, i) + 1));
	upw_u32(o, tty_at_record(tty->client->id)->at_nimages);
	for (i = 0; i < tty_at_record(tty->client->id)->at_nimages; i++)
		upw_u32(o, tty_at_record(tty->client->id)->at_images[i]);
	upw_u32(o, tty_at_record(tty->client->id)->at_spare_sent);
	upw_u32(o, tty_at_record(tty->client->id)->at_spare);
	upw_u32(o, tty_at_record(tty->client->id)->at_background_sent);
	upw_str(o, tty_at_record(tty->client->id)->at_background);
	upw_u32(o, tty_at_record(tty->client->id)->at_neffects);
	for (i = 0; i < tty_at_record(tty->client->id)->at_neffects; i++)
		upw_str(o, tty_at_record(tty->client->id)->at_effects[i]);
	/* The Draw numbering goes on rising on the carried connection. */
	upw_u64(o, tty->cells->update);
	upw_u64(o, tty->cells->shown);
	upw_u64(o, tty->cells->native);
	upw_obj(evb, o);
	evbuffer_free(o);
}

void
tty_cells_upgrade_restore(struct upgrade_reader *r, struct tty *tty)
{
	struct tty_cells	*tc = tty->cells;
	struct upgrade_reader	 o;
	u_int			 i, n;
	char			**names;

	upr_obj(r, &o);
	for (i = 0; i < 256; i++)
		tc->palette[i] = (int)upr_u32(&o) - 1;

	n = upr_u32(&o);
	if (n > o.left / sizeof (uint32_t)) {
		r->error = 1;
		return;
	}
	free(tty_at_record(tty->client->id)->at_images);
	tty_at_record(tty->client->id)->at_images = (n == 0) ? NULL : xcalloc(n, sizeof *tty_at_record(tty->client->id)->at_images);
	for (i = 0; i < n; i++) {
		tty_at_record(tty->client->id)->at_images[i] = upr_u32(&o);
		image_at_id_taken(tty_at_record(tty->client->id)->at_images[i]);
	}
	tty_at_record(tty->client->id)->at_nimages = n;

	tty_at_record(tty->client->id)->at_spare_sent = upr_u32(&o);
	tty_at_record(tty->client->id)->at_spare = upr_u32(&o);
	tty_at_record(tty->client->id)->at_background_sent = upr_u32(&o);
	free(tty_at_record(tty->client->id)->at_background);
	tty_at_record(tty->client->id)->at_background = upr_str(&o);
	if (tty_at_record(tty->client->id)->at_background == NULL)
		tty_at_record(tty->client->id)->at_background_sent = 0;

	n = upr_u32(&o);
	if (n > o.left / sizeof (uint32_t)) {
		r->error = 1;
		return;
	}
	names = xcalloc(n == 0 ? 1 : n, sizeof *names);
	for (i = 0; i < n; i++) {
		if ((names[i] = upr_str(&o)) == NULL)
			names[i] = xstrdup("");
	}
	tty_at_effects_names(tty->client->id, names, n);
	for (i = 0; i < n; i++)
		free(names[i]);
	free(names);
	/* The Draw numbering, which a build before it didn't write. */
	if (o.left != 0) {
		tc->update = upr_u64(&o);
		tc->shown = upr_u64(&o);
		tc->native = upr_u64(&o);
	}
	if (o.error)
		r->error = 1;
}
#endif

/*
 * The drawing backend (draw.h, ORD-23): the core draws a window's client
 * through these, by its number; each finds the window's cells.
 */
static struct tty *
tty_cells_tty(u_int client)
{
	struct tty_cells	*tc;

	TAILQ_FOREACH(tc, &tty_cells_all, entry) {
		if (tc->client == client)
			return (tc->tty);
	}
	return (NULL);
}

/* Whether a client is a window (its drawing is cells). */
int
tty_cells_has(u_int client)
{
	return (tty_cells_tty(client) != NULL);
}

/* An at-protocol message to a window, by its client's number. */
int
tty_cells_at_client(u_int client, const struct at_proto_msg *msg)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty == NULL)
		return (-1);
	return (tty_cells_at(tty, msg));
}

static void
tty_cells_backend_start(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_start(tty);
}

static void
tty_cells_backend_stop(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_stop(tty);
}

static void
tty_cells_backend_free(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_free(tty);
}

static void
tty_cells_backend_code(u_int client, __unused const struct draw_terminal *dt,
    int code, int a, int b, const char *sa, const char *sb)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_code(tty, (enum tty_code_code)code, a, b, sa, sb);
}

static void
tty_cells_backend_put(u_int client, __unused const struct draw_terminal *dt,
    const char *data, size_t size, u_int width)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_put(tty, data, size, width);
}

static void
tty_cells_backend_putn(u_int client, __unused const struct draw_terminal *dt,
    const char *data, size_t size, u_int width)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_putn(tty, data, size, width);
}

static void
tty_cells_backend_control(u_int client,
    __unused const struct draw_terminal *dt, u_char ch)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_control(tty, ch);
}

static void
tty_cells_backend_clear(u_int client, __unused const struct draw_terminal *dt,
    u_int px, u_int py, u_int nx, u_int ny)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_clear(tty, px, py, nx, ny);
}

static void
tty_cells_backend_line_size(u_int client, u_int py, int size)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_line_size(tty, py, size);
}

static void
tty_cells_backend_attributes(u_int client, const struct draw_pen *pen)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_attributes(tty, pen);
}

static void
tty_cells_backend_discard(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_discard(tty);
}

static void
tty_cells_backend_flush(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_flush(tty);
}

static void
tty_cells_backend_title(u_int client, const char *title)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_title(tty, title);
}

static void
tty_cells_backend_path(u_int client, const char *path)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_path(tty, path);
}

static void
tty_cells_backend_mouse_mode(u_int client, int mode)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_mouse_mode(tty, mode);
}

static void
tty_cells_backend_bell(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_bell(tty);
}

static void
tty_cells_backend_raise(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_raise(tty);
}

static void
tty_cells_backend_selection(u_int client, const char *flags, const char *buf,
    size_t len)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_selection(tty, flags, buf, len);
}

static void
tty_cells_backend_set_colours(u_int client, int fg, int bg,
    const u_int *palette, u_int n)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_set_colours(tty, fg, bg, palette, n);
}

static int
tty_cells_backend_palette(u_int client, u_int idx)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty == NULL)
		return (-1);
	return (tty_cells_palette(tty, idx));
}

static void
tty_cells_backend_exit(u_int client)
{
	struct tty	*tty = tty_cells_tty(client);

	if (tty != NULL)
		tty_cells_exit(tty->client);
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
