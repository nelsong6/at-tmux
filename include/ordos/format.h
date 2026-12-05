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
 * format.h: format fields a piece adds (#{name}), and expanding formats
 * (docs/split/interfaces.md 2.2 and 3.3).
 */

#ifndef ORDOS_FORMAT_H
#define ORDOS_FORMAT_H

#include "ordos/base.h"

/* What a field is expanded for: numbers, ORDOS_NONE where none. */
struct format_place {
	unsigned int	 client;
	unsigned int	 session;
	unsigned int	 tab;
	unsigned int	 pane;
};

/*
 * A field's value, allocated (the core frees it), or NULL for an empty one.
 */
typedef char *(*format_field_cb)(const struct format_place *);

/* A format tree the core made (a record of one object); the core's own. */
struct format_record;

/* A field's value as its callback types it. */
enum format_typed_type {
	FORMAT_TYPED_TEXT,
	FORMAT_TYPED_NUMBER,
	FORMAT_TYPED_FLAG,
	FORMAT_TYPED_TIME,
	FORMAT_TYPED_PANE,
	FORMAT_TYPED_TAB,
	FORMAT_TYPED_SESSION
};
struct format_typed {
	enum format_typed_type	 type;
	int			 set;	/* 0: no value */
	char			*text;	/* allocated; the reader frees it */
	long long		 number;
	int			 flag;
	long long		 time;	/* unix ms */
	unsigned int		 id;	/* a pane, tab or session */
};

struct command_item;
/* A record of nothing, for a command item (its client and caller only). */
struct format_record *format_record_new(struct command_item *);
void		 format_record_free(struct format_record *);
/* A variable's value as #{key} shows it, allocated, or NULL. */
char		*format_record_lookup(struct format_record *, const char *);
/* A field typed; 0 if key is not a field. */
int		 format_record_field(struct format_record *, const char *,
		     struct format_typed *);

/*
 * Add the field #{name}. A name the core or another piece has is fatal; the
 * core's own table is looked in first.
 */
void	format_register(const char *, format_field_cb);

#endif /* ORDOS_FORMAT_H */
