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
 * jobs.h: programs the server runs outside panes, owned by it in a job of their
 * own (job.c): roles' residents run so. The output and input are the job's
 * buffered event; the job is freed by the core once its program ends and its
 * complete callback has run, or by job_free.
 */

#ifndef ORDOS_JOBS_H
#define ORDOS_JOBS_H

#include <sys/types.h>

#include "ordos/base.h"

struct job;
struct bufferevent;

typedef void (*job_update_cb) (struct job *);
typedef void (*job_complete_cb) (struct job *);
typedef void (*job_free_cb) (void *);
#define JOB_NOWAIT 0x1
#define JOB_KEEPWRITE 0x2
#define JOB_PTY 0x4
#define JOB_DEFAULTSHELL 0x8
#define JOB_SHOWSTDERR 0x10
#define JOB_HOLDSQUEUE 0x20

/*
 * Run a program's words with no session, in cwd (NULL for the server's), sx by
 * sy for one on a console of its own (JOB_PTY), or NULL if it can't start.
 */
struct job	*job_start(int, char **, const char *, job_update_cb,
		     job_complete_cb, job_free_cb, void *, int, int, int);
void		 job_free(struct job *);
int		 job_get_status(struct job *);
pid_t		 job_get_pid(struct job *);
void		*job_get_data(struct job *);
struct bufferevent *job_get_event(struct job *);

#endif /* ORDOS_JOBS_H */
