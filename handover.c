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
 * The hand-over's encoding as the pieces see it (include/ordos/handover.h):
 * a writer is the core's buffer and a reader its upgrade reader, under names
 * of their own, so a piece writes its part without the core's types.
 */

#include <sys/types.h>

#include <stdlib.h>

#include "tmux.h"

#ifdef HAVE_SERVER_UPGRADE

#define HW(w) ((struct evbuffer *)(w))
#define HR(r) ((struct upgrade_reader *)(r))

void
handover_put_u32(struct handover_writer *w, uint32_t v)
{
	upw_u32(HW(w), v);
}

void
handover_put_u64(struct handover_writer *w, uint64_t v)
{
	upw_u64(HW(w), v);
}

void
handover_put_str(struct handover_writer *w, const char *s)
{
	upw_str(HW(w), s);
}

void
handover_put_data(struct handover_writer *w, const void *data, size_t size)
{
	upw_data(HW(w), data, size);
}

struct handover_writer *
handover_object_new(void)
{
	struct evbuffer	*evb;

	evb = evbuffer_new();
	if (evb == NULL)
		fatalx("out of memory");
	return ((struct handover_writer *)evb);
}

void
handover_put_object(struct handover_writer *w, struct handover_writer *obj)
{
	upw_obj(HW(w), HW(obj));
}

void
handover_object_free(struct handover_writer *obj)
{
	evbuffer_free(HW(obj));
}

uint32_t
handover_get_u32(struct handover_reader *r)
{
	return (upr_u32(HR(r)));
}

uint64_t
handover_get_u64(struct handover_reader *r)
{
	return (upr_u64(HR(r)));
}

char *
handover_get_str(struct handover_reader *r)
{
	return (upr_str(HR(r)));
}

const void *
handover_get_data(struct handover_reader *r, size_t *size)
{
	return (upr_data(HR(r), size));
}

struct handover_reader *
handover_get_object(struct handover_reader *r)
{
	struct upgrade_reader	*obj;

	obj = xcalloc(1, sizeof *obj);
	upr_obj(HR(r), obj);
	return ((struct handover_reader *)obj);
}

void
handover_done(struct handover_reader *obj)
{
	free(obj);
}

size_t
handover_left(struct handover_reader *r)
{
	return (HR(r)->left);
}

int
handover_failed(struct handover_reader *r)
{
	return (HR(r)->error);
}

#endif
