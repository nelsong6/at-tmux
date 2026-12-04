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
 * flight's own header (ORD-23): what its files share. It sees the core only
 * through the public headers (include/ordos/) and the platform's.
 */

#ifndef FLIGHT_H
#define FLIGHT_H

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"
#include "ordos/base.h"
#include "ordos/command.h"
#include "ordos/draw.h"
#include "ordos/events.h"
#include "ordos/objects.h"
#include "ordos/options.h"

/* flight.c: the flight record. */
int64_t		 flight_signed_in(void);
void		 flight_start(void);
void printflike(1, 2) flight_note(const char *, ...);
void		 flight_worked(time_t);
void		 flight_expanding(const char *);
void		 flight_crashed(const char *);
void printflike(1, 2) flight_end(const char *, ...);
enum ending_how	 flight_ended(long long, long long, char **, char **);
void		 flight_tell(u_int);
void		 flight_lost_server(void);

/* key-trace.c: where a key went and how long it took. */
void		 key_trace_pressed(uint64_t, pid_t);
void		 key_trace_read(key_code);
void		 key_trace_took(const char *);
void		 key_trace_sent(u_int);
void		 key_trace_answered(u_int);
void		 key_trace_print(struct command_item *);

/* tty-record.c: every byte sent to each client (record-output). */
int		 tty_record_wanted(void);
void		 tty_record_sent(u_int, const char *, size_t);
void		 tty_record_window(u_int, const void *, size_t);
void		 tty_record_discarded(u_int, size_t);
void		 tty_record_remove(void);
void		 tty_record_changed(void);

/* register.c */
void		 flight_register(void);

#endif /* FLIGHT_H */
