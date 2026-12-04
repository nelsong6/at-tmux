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
#include <string.h>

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

struct handover_writer *
handover_writer_new(void)
{
	return (handover_object_new());
}

const void *
handover_writer_data(struct handover_writer *w, size_t *size)
{
	*size = EVBUFFER_LENGTH(HW(w));
	return (EVBUFFER_DATA(HW(w)));
}

void
handover_writer_free(struct handover_writer *w)
{
	evbuffer_free(HW(w));
}

struct handover_reader *
handover_reader_new(const void *data, size_t size)
{
	struct upgrade_reader	*r;

	r = xcalloc(1, sizeof *r);
	r->p = data;
	r->left = size;
	return ((struct handover_reader *)r);
}

#ifndef _WIN32
/* The descriptors the new build inherits at the same number. */
static int	*handover_fds;
static u_int	 handover_nfds;

void
handover_keep_fd(int fd)
{
	handover_fds = xreallocarray(handover_fds, handover_nfds + 1,
	    sizeof *handover_fds);
	handover_fds[handover_nfds++] = fd;
}

const int *
handover_kept_fds(u_int *n)
{
	*n = handover_nfds;
	return (handover_fds);
}

void
handover_kept_reset(void)
{
	free(handover_fds);
	handover_fds = NULL;
	handover_nfds = 0;
}
#endif

static int	handover_listen_fd = -1;

void
handover_set_listen(int fd)
{
	handover_listen_fd = fd;
}

int
handover_listen(void)
{
	return (handover_listen_fd);
}

static int	(*handover_restorer)(void);

void
handover_restore_set(int (*restore)(void))
{
	handover_restorer = restore;
}

/* No conductor registered: this build can't take a server over. */
int
handover_restore_run(void)
{
	if (handover_restorer == NULL)
		fatalx("no move is registered to take the server over");
	return (handover_restorer());
}

/* The bytes after each client's record in a version 5 stream (the bridge). */
struct handover_old {
	u_int	 client;
	void	*data;
	size_t	 size;
};
static struct handover_old	*handover_olds;
static u_int			 handover_nolds;

void
handover_old_client_keep(u_int client, const void *data, size_t size)
{
	struct handover_old	*ho;

	handover_olds = xreallocarray(handover_olds, handover_nolds + 1,
	    sizeof *handover_olds);
	ho = &handover_olds[handover_nolds++];
	ho->client = client;
	ho->data = xmalloc(size == 0 ? 1 : size);
	memcpy(ho->data, data, size);
	ho->size = size;
}

const void *
handover_old_client(u_int client, size_t *size)
{
	u_int	i;

	for (i = 0; i < handover_nolds; i++) {
		if (handover_olds[i].client == client) {
			*size = handover_olds[i].size;
			return (handover_olds[i].data);
		}
	}
	*size = 0;
	return (NULL);
}

void
handover_old_clear(void)
{
	u_int	i;

	for (i = 0; i < handover_nolds; i++)
		free(handover_olds[i].data);
	free(handover_olds);
	handover_olds = NULL;
	handover_nolds = 0;
}

#endif
