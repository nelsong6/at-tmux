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

/* A writer or reader of its own, over bytes (the conductor's frame). */
struct handover_writer *handover_writer_new(void);
const void	*handover_writer_data(struct handover_writer *, size_t *);
void		 handover_writer_free(struct handover_writer *);
struct handover_reader *handover_reader_new(const void *, size_t);

/*
 * A part's restore called for its share of a stream from before parts (the
 * cutover's bridge from tmux's upgrade-server, stream version 5): the version
 * it is given is HANDOVER_OLD_STREAM plus that stream's version. No part's own
 * version reaches it. Only sessions has bytes there; every other piece takes
 * its state from where the old build kept it (a hidden option, the bytes after
 * a client's record: handover_old_client).
 */
#define HANDOVER_OLD_STREAM 0x80000000u
#define HANDOVER_IS_OLD(v) (((v) & HANDOVER_OLD_STREAM) != 0)

/*
 * In the bridge: the bytes a version 5 stream held after a client's own
 * record (a tool's subscriptions, a window's drawing state), which sessions
 * keeps by client number until it starts; NULL if there were none.
 */
const void	*handover_old_client(unsigned int, size_t *);

/*
 * The new build's process, which the platform copies handles into. On Linux
 * and macOS the new build is started from this one after the parts are saved
 * and inherits every descriptor at the same number: a part lists each it hands
 * over with handover_keep_fd.
 */
struct handover_child {
#ifdef _WIN32
	void		*process;	/* its process handle */
	unsigned long	 pid;
#else
	int		 pid;		/* -1: started once the parts are saved */
#endif
};
#ifndef _WIN32
void		 handover_keep_fd(int);
const int	*handover_kept_fds(unsigned int *);
void		 handover_kept_reset(void);
#endif

/*
 * The listening socket a part took over in the new build, which the server
 * goes on listening on (-1 if none was handed over).
 */
void		 handover_set_listen(int);
int		 handover_listen(void);

/*
 * How the server starts when an older build hands it over: the conductor
 * registers it (the move), the core calls it, and it returns the listening
 * socket or exits, leaving the old build to carry on.
 */
void		 handover_restore_set(int (*)(void));
int		 handover_restore_run(void);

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

/*
 * Waiting on a role instance the world started (a tool's WaitRole, or with
 * whole its WaitRoleEnded), which roles answer: wait returns 1 with the answer
 * now, 0 if it will call back, -1 with a cause; carried resumes a wait handed
 * over by the old build. The answer is the language's RoleState, given to the
 * waiter. A wait is only an event to come, never work in progress: the move
 * carries it rather than wait for it.
 */
typedef void (*role_wait_cb)(void *, void *, const char *);
struct role_waits {
	int	(*wait)(uint64_t, int, role_wait_cb, void *, void **, char **);
	void	(*cancel)(void *);
	void	(*carried)(uint64_t, int, role_wait_cb, void *);
};
void	role_waits_register(const struct role_waits *);
int	role_wait(uint64_t, int, role_wait_cb, void *, void **, char **);
void	role_wait_cancel(void *);
void	role_wait_carried(uint64_t, int, role_wait_cb, void *);

/* A piece's part, registered at start; the move orders and runs them. */
void	handover_part_register(const struct handover_part *);
/* The registered part named, or NULL. */
const struct handover_part *handover_part_find(const char *);
/* The i'th part registered, or NULL past the last. */
const struct handover_part *handover_part_at(unsigned int);

#endif /* ORDOS_HANDOVER_H */
