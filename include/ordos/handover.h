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
 * handover.h: the move's hand-over (docs/split/interfaces.md 4.2 and 4.5).
 *
 * Each piece writes and reads its own part of the state one build hands the
 * next, with its own version; the conductor (the move) only orders the parts
 * and frames the stream. A part refers to another piece's objects by number
 * (session $N, tab @N, pane %N, client, image, role instance), never by memory.
 *
 * The encoding: numbers, strings and data, and objects, each length-prefixed so
 * a newer reader sees zeroes for fields an older writer did not have.
 */

#ifndef ORDOS_HANDOVER_H
#define ORDOS_HANDOVER_H

#include "ordos/base.h"

/* A move to another build exists here (Windows, Linux, macOS). */
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
#define HAVE_SERVER_UPGRADE
#endif

struct handover_writer;
struct handover_reader;

void		 handover_put_u32(struct handover_writer *, uint32_t);
void		 handover_put_u64(struct handover_writer *, uint64_t);
void		 handover_put_str(struct handover_writer *, const char *);
void		 handover_put_data(struct handover_writer *, const void *,
		     size_t);
/* An object: write its fields into a writer of its own, then put it. */
struct handover_writer *handover_object_new(void);
void		 handover_put_object(struct handover_writer *,
		     struct handover_writer *);
void		 handover_object_free(struct handover_writer *);

uint32_t	 handover_get_u32(struct handover_reader *);
uint64_t	 handover_get_u64(struct handover_reader *);
/* Allocated; the caller frees it. NULL for a NULL string. */
char		*handover_get_str(struct handover_reader *);
const void	*handover_get_data(struct handover_reader *, size_t *);
/* The next object, to read its fields from; free it with handover_done. */
struct handover_reader *handover_get_object(struct handover_reader *);
void		 handover_done(struct handover_reader *);
/* How many bytes are left to read. */
size_t		 handover_left(struct handover_reader *);
/* Whether anything read so far was short or malformed. */
int		 handover_failed(struct handover_reader *);

/* The new build's process, which the platform copies handles into. */
struct handover_child;

/* One piece's part. A function it doesn't need is NULL. */
struct handover_part {
	const char	*name;		/* "sessions", "roles" */
	uint32_t	 version;	/* the version this build writes */
	uint32_t	 oldest;	/* the oldest it reads */
	int		 may_start_empty; /* restoring from nothing is allowed */

	/* The old build. */
	char	*(*busy)(void);		/* what would be lost now, or NULL */
	int	 (*prepare)(char **);	/* before the new build starts */
	int	 (*quiesce)(char **);	/* stop taking input */
	int	 (*save)(struct handover_writer *,
		     const struct handover_child *, char **);
	void	 (*resume)(void);	/* the move failed: carry on */
	void	 (*failed)(const char *); /* tell whoever waits */

	/* The new build. */
	int	 (*restore)(struct handover_reader *, uint32_t, char **);
	int	 (*adopt)(char **);	/* hold what must outlive the old */
	void	 (*start)(void);	/* the old build has gone */
	void	 (*moved)(void);	/* everything is up */
};

/*
 * Waiting on a move (a tool's WaitMove), which the move answers: wait returns 1
 * with the answer now, 0 if it will call back, -1 with a cause; carried
 * resumes a wait handed over by the old build. The answer is the language's
 * MoveAnswer, given to the waiter.
 */
typedef void (*move_wait_cb)(void *, void *, const char *);
struct move_waits {
	int	(*wait)(uint64_t, move_wait_cb, void *, void **, char **);
	void	(*cancel)(void *);
	void	(*carried)(uint64_t, move_wait_cb, void *);
};
void	move_waits_register(const struct move_waits *);
int	move_wait(uint64_t, move_wait_cb, void *, void **, char **);
void	move_wait_cancel(void *);
void	move_wait_carried(uint64_t, move_wait_cb, void *);

/* A piece's part, registered at start; the move orders and runs them. */
void	handover_part_register(const struct handover_part *);
/* The registered part named, or NULL. */
const struct handover_part *handover_part_find(const char *);

#endif /* ORDOS_HANDOVER_H */
