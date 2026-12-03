/* $OpenBSD$ */

/*
 * Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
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

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

#define SIXEL_WIDTH_LIMIT 10000
#define SIXEL_HEIGHT_LIMIT 10000

struct sixel_line {
	u_int		 x;
	uint16_t	*data;
};

struct sixel_image {
	u_int			 x;
	u_int			 y;
	u_int			 xpixel;
	u_int			 ypixel;

	u_int			 set_ra;
	u_int			 ra_x;
	u_int			 ra_y;

	u_int			*colours;
	u_int			 ncolours;
	u_int			 used_colours;
	u_int			 p2;

	u_int			 dx;
	u_int			 dy;
	u_int			 dc;

	struct sixel_line	*lines;
};

struct sixel_chunk {
	u_int	 next_x;
	u_int	 next_y;

	u_int	 count;
	char	 pattern;
	char	 next_pattern;

	size_t	 len;
	size_t	 used;
	char	*data;
};

static int
sixel_parse_expand_lines(struct sixel_image *si, u_int y)
{
	if (y <= si->y)
		return (0);
	if (y > SIXEL_HEIGHT_LIMIT)
		return (1);
	si->lines = xrecallocarray(si->lines, si->y, y, sizeof *si->lines);
	si->y = y;
	return (0);
}

static int
sixel_parse_expand_line(struct sixel_image *si, struct sixel_line *sl, u_int x)
{
	if (x <= sl->x)
		return (0);
	if (x > SIXEL_WIDTH_LIMIT)
		return (1);
	if (x > si->x)
		si->x = x;
	sl->data = xrecallocarray(sl->data, sl->x, si->x, sizeof *sl->data);
	sl->x = si->x;
	return (0);
}

static u_int
sixel_get_pixel(struct sixel_image *si, u_int x, u_int y)
{
	struct sixel_line	*sl;

	if (y >= si->y)
		return (0);
	sl = &si->lines[y];
	if (x >= sl->x)
		return (0);
	return (sl->data[x]);
}

static int
sixel_set_pixel(struct sixel_image *si, u_int x, u_int y, u_int c)
{
	struct sixel_line	*sl;

	if (sixel_parse_expand_lines(si, y + 1) != 0)
		return (1);
	sl = &si->lines[y];
	if (sixel_parse_expand_line(si, sl, x + 1) != 0)
		return (1);
	sl->data[x] = c;
	return (0);
}

static int
sixel_parse_write(struct sixel_image *si, u_int ch)
{
	struct sixel_line	*sl;
	u_int			 i;

	if (sixel_parse_expand_lines(si, si->dy + 6) != 0)
		return (1);
	sl = &si->lines[si->dy];

	for (i = 0; i < 6; i++) {
		if (sixel_parse_expand_line(si, sl, si->dx + 1) != 0)
			return (1);
		if (ch & (1 << i))
			sl->data[si->dx] = si->dc;
		sl++;
	}
	return (0);
}

static const char *
sixel_parse_attributes(struct sixel_image *si, const char *cp, const char *end)
{
	const char	*last;
	char		*endptr;
	u_int		 x, y;

	last = cp;
	while (last != end) {
		if (*last != ';' && (*last < '0' || *last > '9'))
			break;
		last++;
	}
	strtoul(cp, &endptr, 10);
	if (endptr == last || *endptr != ';')
		return (last);
	strtoul(endptr + 1, &endptr, 10);
	if (endptr == last)
		return (last);
	if (*endptr != ';') {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}

	x = strtoul(endptr + 1, &endptr, 10);
	if (endptr == last || *endptr != ';') {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}
	if (x > SIXEL_WIDTH_LIMIT) {
		log_debug("%s: image is too wide", __func__);
		return (NULL);
	}
	y = strtoul(endptr + 1, &endptr, 10);
	if (endptr != last) {
		log_debug("%s: extra ;", __func__);
		return (NULL);
	}
	if (y > SIXEL_HEIGHT_LIMIT) {
		log_debug("%s: image is too tall", __func__);
		return (NULL);
	}

	si->x = x;
	sixel_parse_expand_lines(si, y);

	si->set_ra = 1;
	si->ra_x = x;
	si->ra_y = y;

	return (last);
}

static const char *
sixel_parse_colour(struct sixel_image *si, const char *cp, const char *end)
{
	const char	*last;
	char		*endptr;
	u_int		 c, type, c1, c2, c3;

	last = cp;
	while (last != end) {
		if (*last != ';' && (*last < '0' || *last > '9'))
			break;
		last++;
	}

	c = strtoul(cp, &endptr, 10);
	if (c > SIXEL_COLOUR_REGISTERS) {
		log_debug("%s: too many colours", __func__);
		return (NULL);
	}
	if (si->used_colours <= c)
		si->used_colours = c + 1;
	si->dc = c + 1;
	if (endptr == last || *endptr != ';')
		return (last);

	type = strtoul(endptr + 1, &endptr, 10);
	if (endptr == last || *endptr != ';') {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}
	c1 = strtoul(endptr + 1, &endptr, 10);
	if (endptr == last || *endptr != ';') {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}
	c2 = strtoul(endptr + 1, &endptr, 10);
	if (endptr == last || *endptr != ';') {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}
	c3 = strtoul(endptr + 1, &endptr, 10);
	if (endptr != last) {
		log_debug("%s: missing ;", __func__);
		return (NULL);
	}

	if ((type != 1 && type != 2) ||
	    (type == 1 && (c1 > 360 || c2 > 100 || c3 > 100)) ||
	    (type == 2 && (c1 > 100 || c2 > 100 || c3 > 100))) {
		log_debug("%s: invalid color %u;%u;%u;%u", __func__, type,
		    c1, c2, c3);
		return (NULL);
	}

	if (c + 1 > si->ncolours) {
		si->colours = xrecallocarray(si->colours, si->ncolours, c + 1,
		    sizeof *si->colours);
		si->ncolours = c + 1;
	}
	si->colours[c] = (type << 25) | (c1 << 16) | (c2 << 8) | c3;
	return (last);
}

static const char *
sixel_parse_repeat(struct sixel_image *si, const char *cp, const char *end)
{
	const char	*last;
	char		 tmp[32], ch;
	u_int		 n = 0, i;
	const char	*errstr = NULL;

	last = cp;
	while (last != end) {
		if (*last < '0' || *last > '9')
			break;
		tmp[n++] = *last++;
		if (n == (sizeof tmp) - 1) {
			log_debug("%s: repeat not terminated", __func__);
			return (NULL);
		}
	}
	if (n == 0 || last == end) {
		log_debug("%s: repeat not terminated", __func__);
		return (NULL);
	}
	tmp[n] = '\0';

	n = strtonum(tmp, 1, SIXEL_WIDTH_LIMIT, &errstr);
	if (n == 0 || errstr != NULL) {
		log_debug("%s: repeat too wide", __func__);
		return (NULL);
	}

	ch = (*last++) - 0x3f;
	for (i = 0; i < n; i++) {
		if (sixel_parse_write(si, ch) != 0) {
			log_debug("%s: width limit reached", __func__);
			return (NULL);
		}
		si->dx++;
	}
	return (last);
}

struct sixel_image *
sixel_parse(const char *buf, size_t len, u_int p2, u_int xpixel, u_int ypixel)
{
	struct sixel_image	*si;
	const char		*cp = buf, *end = buf + len;
	char			 ch;

	if (len == 0 || len == 1 || *cp++ != 'q') {
		log_debug("%s: empty image", __func__);
		return (NULL);
	}

	si = xcalloc (1, sizeof *si);
	si->xpixel = xpixel;
	si->ypixel = ypixel;
	si->p2 = p2;

	while (cp != end) {
		ch = *cp++;
		switch (ch) {
		case '"':
			cp = sixel_parse_attributes(si, cp, end);
			if (cp == NULL)
				goto bad;
			break;
		case '#':
			cp = sixel_parse_colour(si, cp, end);
			if (cp == NULL)
				goto bad;
			break;
		case '!':
			cp = sixel_parse_repeat(si, cp, end);
			if (cp == NULL)
				goto bad;
			break;
		case '-':
			si->dx = 0;
			si->dy += 6;
			break;
		case '$':
			si->dx = 0;
			break;
		default:
			if (ch < 0x20)
				break;
			if (ch < 0x3f || ch > 0x7e)
				goto bad;
			if (sixel_parse_write(si, ch - 0x3f) != 0) {
				log_debug("%s: width limit reached", __func__);
				goto bad;
			}
			si->dx++;
			break;
		}
	}

	if (si->x == 0 || si->y == 0)
		goto bad;
	return (si);

bad:
	free(si);
	return (NULL);
}

void
sixel_free(struct sixel_image *si)
{
	u_int	y;

	for (y = 0; y < si->y; y++)
		free(si->lines[y].data);
	free(si->lines);

	free(si->colours);
	free(si);
}

void
sixel_log(struct sixel_image *si)
{
	struct sixel_line	*sl;
	char			 s[SIXEL_WIDTH_LIMIT + 1];
	u_int			 i, x, y, cx, cy;

	sixel_size_in_cells(si, &cx, &cy);
	log_debug("%s: image %ux%u (%ux%u)", __func__, si->x, si->y, cx, cy);
	for (i = 0; i < si->ncolours; i++)
		log_debug("%s: colour %u is %07x", __func__, i, si->colours[i]);
	for (y = 0; y < si->y; y++) {
		sl = &si->lines[y];
		for (x = 0; x < si->x; x++) {
			if (x >= sl->x)
				s[x] = '_';
			else if (sl->data[x] != 0)
				s[x] = '0' + (sl->data[x] - 1) % 10;
			else
				s[x] = '.';
			}
		s[x] = '\0';
		log_debug("%s: %4u: %s", __func__, y, s);
	}
}

void
sixel_size_in_cells(struct sixel_image *si, u_int *x, u_int *y)
{
	if ((si->x % si->xpixel) == 0)
		*x = (si->x / si->xpixel);
	else
		*x = 1 + (si->x / si->xpixel);
	if ((si->y % si->ypixel) == 0)
		*y = (si->y / si->ypixel);
	else
		*y = 1 + (si->y / si->ypixel);
}

struct sixel_image *
sixel_scale(struct sixel_image *si, u_int xpixel, u_int ypixel, u_int ox,
    u_int oy, u_int sx, u_int sy, int colours)
{
	struct sixel_image	*new;
	u_int			 cx, cy, pox, poy, psx, psy, tsx, tsy, px, py;
	u_int			 x, y, i;

	/*
	 * We want to get the section of the image at ox,oy in image cells and
	 * map it onto the same size in terminal cells.
	 */

	sixel_size_in_cells(si, &cx, &cy);
	if (ox >= cx)
		return (NULL);
	if (oy >= cy)
		return (NULL);
	if (ox + sx >= cx)
		sx = cx - ox;
	if (oy + sy >= cy)
		sy = cy - oy;

	if (xpixel == 0)
		xpixel = si->xpixel;
	if (ypixel == 0)
		ypixel = si->ypixel;

	pox = ox * si->xpixel;
	poy = oy * si->ypixel;
	psx = sx * si->xpixel;
	psy = sy * si->ypixel;

	tsx = sx * xpixel;
	tsy = sy * ypixel;

	new = xcalloc (1, sizeof *si);
	new->xpixel = xpixel;
	new->ypixel = ypixel;
	new->p2 = si->p2;

	new->set_ra = si->set_ra;
	/* subtract offset */
	new->ra_x = new->ra_x > pox ? new->ra_x - pox : 0;
	new->ra_y = new->ra_y > poy ? new->ra_y - poy : 0;
	/* clamp to size */
	new->ra_x = si->ra_x < psx ? si->ra_x : psx;
	new->ra_y = si->ra_y < psy ? si->ra_y : psy;
	/* resize */
	new->ra_x = new->ra_x * xpixel / si->xpixel;
	new->ra_y = new->ra_y * ypixel / si->ypixel;

	new->used_colours = si->used_colours;
	for (y = 0; y < tsy; y++) {
		py = poy + ((double)y * psy / tsy);
		for (x = 0; x < tsx; x++) {
			px = pox + ((double)x * psx / tsx);
			sixel_set_pixel(new, x, y, sixel_get_pixel(si, px, py));
		}
	}

	if (colours && si->ncolours != 0) {
		new->colours = xmalloc(si->ncolours * sizeof *new->colours);
		for (i = 0; i < si->ncolours; i++)
			new->colours[i] = si->colours[i];
		new->ncolours = si->ncolours;
	}
	return (new);
}

static void
sixel_print_add(char **buf, size_t *len, size_t *used, const char *s,
    size_t slen)
{
	if (*used + slen >= *len + 1) {
		(*len) *= 2;
		*buf = xrealloc(*buf, *len);
	}
	memcpy(*buf + *used, s, slen);
	(*used) += slen;
}

static void
sixel_print_repeat(char **buf, size_t *len, size_t *used, u_int count, char ch)
{
	char	tmp[16];
	size_t	tmplen;

	if (count == 1)
		sixel_print_add(buf, len, used, &ch, 1);
	else if (count == 2) {
		sixel_print_add(buf, len, used, &ch, 1);
		sixel_print_add(buf, len, used, &ch, 1);
	} else if (count == 3) {
		sixel_print_add(buf, len, used, &ch, 1);
		sixel_print_add(buf, len, used, &ch, 1);
		sixel_print_add(buf, len, used, &ch, 1);
	} else if (count != 0) {
		tmplen = xsnprintf(tmp, sizeof tmp, "!%u%c", count, ch);
		sixel_print_add(buf, len, used, tmp, tmplen);
	}
}

static void
sixel_print_compress_colors(struct sixel_image *si, struct sixel_chunk *chunks,
    u_int y, u_int *active, u_int *nactive)
{
	u_int			 i, x, c, dx, colors[6];
	struct sixel_chunk	*chunk = NULL;
	struct sixel_line	*sl;

	for (x = 0; x < si->x; x++) {
		for (i = 0; i < 6; i++) {
			colors[i] = 0;
			if (y + i < si->y) {
				sl = &si->lines[y + i];
				if (x < sl->x && sl->data[x] != 0) {
					colors[i] = sl->data[x];
					c = sl->data[x] - 1;
					chunks[c].next_pattern |= 1 << i;
				}
			}
		}

		for (i = 0; i < 6; i++) {
			if (colors[i] == 0)
				continue;

			c = colors[i] - 1;
			chunk = &chunks[c];
			if (chunk->next_x == x + 1)
				continue;

			if (chunk->next_y < y + 1) {
				chunk->next_y = y + 1;
				active[(*nactive)++] = c;
			}

			dx = x - chunk->next_x;
			if (chunk->pattern != chunk->next_pattern || dx != 0) {
				sixel_print_repeat(&chunk->data, &chunk->len,
				    &chunk->used, chunk->count,
				    chunk->pattern + 0x3f);
				sixel_print_repeat(&chunk->data, &chunk->len,
				    &chunk->used, dx, '?');
				chunk->pattern = chunk->next_pattern;
				chunk->count = 0;
			}
			chunk->count++;
			chunk->next_pattern = 0;
			chunk->next_x = x + 1;
		}
	}
}

char *
sixel_print(struct sixel_image *si, struct sixel_image *map, size_t *size)
{
	char			*buf, tmp[64];
	size_t			 len, used = 0, tmplen;
	u_int			*colours, ncolours, used_colours, i, c, y;
	u_int			*active, nactive;
	struct sixel_chunk	*chunks, *chunk;

	if (map != NULL) {
		colours = map->colours;
		ncolours = map->ncolours;
	} else {
		colours = si->colours;
		ncolours = si->ncolours;
	}

	used_colours = si->used_colours;
	if (used_colours == 0)
		return (NULL);

	len = 8192;
	buf = xmalloc(len);

	tmplen = xsnprintf(tmp, sizeof tmp, "\033P0;%uq", si->p2);
	sixel_print_add(&buf, &len, &used, tmp, tmplen);

	if (si->set_ra) {
		tmplen = xsnprintf(tmp, sizeof tmp, "\"1;1;%u;%u", si->ra_x,
		    si->ra_y);
		sixel_print_add(&buf, &len, &used, tmp, tmplen);
	}

	chunks = xcalloc(used_colours, sizeof *chunks);
	active = xcalloc(used_colours, sizeof *active);

	for (i = 0; i < ncolours; i++) {
		c = colours[i];
		/*
		 * A register the program never set is left out: "#i;0;0;0;0"
		 * is no colour, and sixel_parse refuses it, so the image would
		 * be lost across upgrade-server.
		 */
		if (c == 0)
			continue;
		tmplen = xsnprintf(tmp, sizeof tmp, "#%u;%u;%u;%u;%u",
		    i, c >> 25, (c >> 16) & 0x1ff, (c >> 8) & 0xff, c & 0xff);
		sixel_print_add(&buf, &len, &used, tmp, tmplen);
	}

	for (i = 0; i < used_colours; i++) {
		chunk = &chunks[i];
		chunk->len = 8;
		chunk->data = xmalloc(chunk->len);
	}

	for (y = 0; y < si->y; y += 6) {
		nactive = 0;
		sixel_print_compress_colors(si, chunks, y, active, &nactive);

		for (i = 0; i < nactive; i++) {
			c = active[i];
			chunk = &chunks[c];
			tmplen = xsnprintf(tmp, sizeof tmp, "#%u", c);
			sixel_print_add(&buf, &len, &used, tmp, tmplen);
			sixel_print_add(&buf, &len, &used, chunk->data,
			    chunk->used);
			sixel_print_repeat(&buf, &len, &used, chunk->count,
			    chunk->pattern + 0x3f);
			sixel_print_add(&buf, &len, &used, "$", 1);
			chunk->used = chunk->next_x = chunk->count = 0;
		}

		if (buf[used - 1] == '$')
			used--;
		sixel_print_add(&buf, &len, &used, "-", 1);
	}
	if (buf[used - 1] == '-')
		used--;

	sixel_print_add(&buf, &len, &used, "\033\\", 2);

	buf[used] = '\0';
	if (size != NULL)
		*size = used;

	for (i = 0; i < used_colours; i++)
		free(chunks[i].data);
	free(active);
	free(chunks);

	return (buf);
}

struct screen *
sixel_to_screen(struct sixel_image *si)
{
	struct screen		*s;
	struct screen_write_ctx	 ctx;
	struct grid_cell	 gc;
	u_int			 x, y, sx, sy;

	sixel_size_in_cells(si, &sx, &sy);

	s = xmalloc(sizeof *s);
	screen_init(s, sx, sy, 0);

	memcpy(&gc, &grid_default_cell, sizeof gc);
	gc.attr |= (GRID_ATTR_CHARSET|GRID_ATTR_DIM);
	utf8_set(&gc.data, '~');

	screen_write_start(&ctx, s);
	if (sx == 1 || sy == 1) {
		for (y = 0; y < sy; y++) {
			for (x = 0; x < sx; x++)
				grid_view_set_cell(s->grid, x, y, &gc);
		}
	} else {
		screen_write_box(&ctx, sx, sy, BOX_LINES_DEFAULT, NULL, NULL);
		for (y = 1; y < sy - 1; y++) {
			for (x = 1; x < sx - 1; x++)
				grid_view_set_cell(s->grid, x, y, &gc);
		}
	}
	screen_write_stop(&ctx);
	return (s);
}

/* The cell size in pixels an image was made for. */
void
sixel_cell_size(struct sixel_image *si, u_int *xpixel, u_int *ypixel)
{
	*xpixel = si->xpixel;
	*ypixel = si->ypixel;
}

/* A colour as a sixel register holds it: RGB, each 0 to 100. */
static u_int
sixel_rgb(u_int r, u_int g, u_int b)
{
	return ((2 << 25) | (((r * 100 + 127) / 255) << 16) |
	    (((g * 100 + 127) / 255) << 8) | ((b * 100 + 127) / 255));
}

#define SIXEL_BIN_BITS 5
#define SIXEL_BINS (1 << (3 * SIXEL_BIN_BITS))
#define SIXEL_PALETTE 256

static u_int
sixel_bin(const u_char *p)
{
	u_int	shift = 8 - SIXEL_BIN_BITS;

	return (((p[0] >> shift) << (2 * SIXEL_BIN_BITS)) |
	    ((p[1] >> shift) << SIXEL_BIN_BITS) | (p[2] >> shift));
}

/* Bins that hold pixels, fullest first. */
struct sixel_bin_count {
	u_int		bin;
	uint64_t	count;
};

static int
sixel_bin_cmp(const void *a0, const void *b0)
{
	const struct sixel_bin_count	*a = a0, *b = b0;

	if (a->count != b->count)
		return (a->count > b->count ? -1 : 1);
	return (a->bin < b->bin ? -1 : (a->bin > b->bin));
}

/*
 * Make an image from pixels, RGB (bpp 3) or RGBA (bpp 4) a row at a time, for
 * cells xpixel by ypixel. A pixel less than half opaque is left out. Sixel
 * holds 256 colours: colours are put in bins of 5 bits a channel, the 256
 * fullest bins become the palette, each the average of its pixels, and every
 * other bin takes the nearest of them.
 */
struct sixel_image *
sixel_from_pixels(const u_char *pixels, u_int w, u_int h, u_int bpp,
    u_int xpixel, u_int ypixel)
{
	struct sixel_image	*si;
	const u_char		*p;
	struct sixel_bin_count	*order;
	uint64_t		*count, *sum, d, bestd;
	u_int			*map, x, y, i, j, n, bin, best;
	int			 dr, dg, db;
	u_int			 pal[SIXEL_PALETTE][3], mean[3];

	if (w == 0 || h == 0 || w > SIXEL_WIDTH_LIMIT ||
	    h > SIXEL_HEIGHT_LIMIT || (bpp != 3 && bpp != 4) ||
	    xpixel == 0 || ypixel == 0)
		return (NULL);

	count = xcalloc(SIXEL_BINS, sizeof *count);
	sum = xcalloc(SIXEL_BINS * 3, sizeof *sum);
	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			p = pixels + ((size_t)y * w + x) * bpp;
			if (bpp == 4 && p[3] < 128)
				continue;
			bin = sixel_bin(p);
			count[bin]++;
			sum[bin * 3] += p[0];
			sum[bin * 3 + 1] += p[1];
			sum[bin * 3 + 2] += p[2];
		}
	}

	/* The fullest bins, most pixels first. */
	order = xcalloc(SIXEL_BINS, sizeof *order);
	for (n = 0, i = 0; i < SIXEL_BINS; i++) {
		if (count[i] != 0) {
			order[n].bin = i;
			order[n++].count = count[i];
		}
	}
	qsort(order, n, sizeof *order, sixel_bin_cmp);
	if (n > SIXEL_PALETTE)
		n = SIXEL_PALETTE;

	si = xcalloc(1, sizeof *si);
	si->xpixel = xpixel;
	si->ypixel = ypixel;
	si->p2 = 1;
	si->set_ra = 1;
	si->ra_x = w;
	si->ra_y = h;
	si->ncolours = si->used_colours = (n == 0 ? 1 : n);
	si->colours = xcalloc(si->ncolours, sizeof *si->colours);

	map = xcalloc(SIXEL_BINS, sizeof *map);
	for (i = 0; i < n; i++) {
		bin = order[i].bin;
		for (j = 0; j < 3; j++)
			pal[i][j] = (u_int)(sum[bin * 3 + j] / count[bin]);
		si->colours[i] = sixel_rgb(pal[i][0], pal[i][1], pal[i][2]);
		map[bin] = i + 1;
	}
	for (bin = 0; bin < SIXEL_BINS; bin++) {
		if (count[bin] == 0 || map[bin] != 0)
			continue;
		for (j = 0; j < 3; j++)
			mean[j] = (u_int)(sum[bin * 3 + j] / count[bin]);
		best = 0;
		bestd = UINT64_MAX;
		for (i = 0; i < n; i++) {
			dr = (int)mean[0] - (int)pal[i][0];
			dg = (int)mean[1] - (int)pal[i][1];
			db = (int)mean[2] - (int)pal[i][2];
			d = (uint64_t)(dr * dr + dg * dg + db * db);
			if (d < bestd) {
				bestd = d;
				best = i;
			}
		}
		map[bin] = best + 1;
	}

	si->x = w;
	si->y = h;
	si->lines = xcalloc(h, sizeof *si->lines);
	for (y = 0; y < h; y++) {
		si->lines[y].x = w;
		si->lines[y].data = xcalloc(w, sizeof *si->lines[y].data);
		for (x = 0; x < w; x++) {
			p = pixels + ((size_t)y * w + x) * bpp;
			if (bpp == 4 && p[3] < 128)
				continue;
			si->lines[y].data[x] = map[sixel_bin(p)];
		}
	}

	free(map);
	free(order);
	free(sum);
	free(count);
	return (si);
}

/* The VT340's colour registers before a program sets them, RGB 0 to 100. */
static const u_char sixel_default_colours[16][3] = {
	{  0,  0,  0 }, { 20, 20, 80 }, { 80, 13, 13 }, { 20, 80, 20 },
	{ 80, 20, 80 }, { 20, 80, 80 }, { 80, 80, 20 }, { 53, 53, 53 },
	{ 26, 26, 26 }, { 33, 33, 60 }, { 60, 26, 26 }, { 33, 60, 33 },
	{ 60, 33, 60 }, { 33, 60, 60 }, { 60, 60, 33 }, { 80, 80, 80 }
};

/* One HLS channel, as sixel's HLS (hue 0 blue, 120 red, 240 green) gives it. */
static u_int
sixel_hls_channel(double m1, double m2, double hue)
{
	double	v;

	if (hue < 0)
		hue += 360;
	if (hue >= 360)
		hue -= 360;
	if (hue < 60)
		v = m1 + (m2 - m1) * hue / 60;
	else if (hue < 180)
		v = m2;
	else if (hue < 240)
		v = m1 + (m2 - m1) * (240 - hue) / 60;
	else
		v = m1;
	return ((u_int)(v * 255 + 0.5));
}

/* A colour register as 8-bit RGB. */
static void
sixel_register_rgb(struct sixel_image *si, u_int c, u_char *out)
{
	u_int	reg, type, c1, c2, c3;
	double	h, l, s, m1, m2;

	reg = (c < si->ncolours) ? si->colours[c] : 0;
	if (reg == 0) {
		c %= nitems(sixel_default_colours);
		out[0] = (sixel_default_colours[c][0] * 255 + 50) / 100;
		out[1] = (sixel_default_colours[c][1] * 255 + 50) / 100;
		out[2] = (sixel_default_colours[c][2] * 255 + 50) / 100;
		return;
	}
	type = reg >> 25;
	c1 = (reg >> 16) & 0x1ff;
	c2 = (reg >> 8) & 0xff;
	c3 = reg & 0xff;
	if (type == 2) {
		out[0] = (c1 * 255 + 50) / 100;
		out[1] = (c2 * 255 + 50) / 100;
		out[2] = (c3 * 255 + 50) / 100;
		return;
	}

	/* HLS, with sixel's hue turned to the usual (0 red). */
	h = (double)((c1 + 240) % 360);
	l = c2 / 100.0;
	s = c3 / 100.0;
	if (s == 0) {
		out[0] = out[1] = out[2] = (u_char)(l * 255 + 0.5);
		return;
	}
	m2 = (l <= 0.5) ? l * (1 + s) : l + s - l * s;
	m1 = 2 * l - m2;
	out[0] = sixel_hls_channel(m1, m2, h + 120);
	out[1] = sixel_hls_channel(m1, m2, h);
	out[2] = sixel_hls_channel(m1, m2, h - 120);
}

/*
 * An image's pixels as RGBA, a row at a time, for a window that draws
 * pictures (tty-cells.c): a pixel no sixel set is transparent. The reverse of
 * sixel_from_pixels.
 */
u_char *
sixel_to_pixels(struct sixel_image *si, u_int *w, u_int *h)
{
	struct sixel_line	*sl;
	u_char			*pixels, *p, *rgb;
	u_int			 x, y, c, n;

	if (si->x == 0 || si->y == 0)
		return (NULL);
	*w = si->x;
	*h = si->y;
	pixels = xcalloc((size_t)si->x * si->y, 4);

	/* Each register's colour once, not once a pixel. */
	n = (si->ncolours > si->used_colours ? si->ncolours : si->used_colours);
	if (n < 16)
		n = 16;
	rgb = xcalloc(n, 3);
	for (c = 0; c < n; c++)
		sixel_register_rgb(si, c, rgb + c * 3);

	for (y = 0; y < si->y; y++) {
		sl = &si->lines[y];
		for (x = 0; x < sl->x && x < si->x; x++) {
			c = sl->data[x];
			if (c == 0)
				continue;
			p = pixels + ((size_t)y * si->x + x) * 4;
			if (c - 1 < n)
				memcpy(p, rgb + (c - 1) * 3, 3);
			p[3] = 255;
		}
	}
	free(rgb);
	return (pixels);
}
