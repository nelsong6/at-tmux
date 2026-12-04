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
 * answer.h: typed answers (docs/split/interfaces.md 3.6).
 *
 * A command that prints also fills a typed answer when whoever queued it asked
 * for one. The commands call the answer_* functions; each does nothing (and
 * returns 0) unless the command's queue has a sink, which the piece that queued
 * it set (requests, turning what arrives into the language's Answer). So the
 * core depends on no language, and no piece's command depends on requests.
 *
 * A record is a format tree the core made; the sink reads its fields with
 * format.h and the core frees it.
 */

#ifndef ORDOS_ANSWER_H
#define ORDOS_ANSWER_H

#include "ordos/base.h"

struct command_item;
struct format_record;

struct answer_sink {
	void	(*print)(void *, const char *, size_t);
	void	(*error)(void *, const char *);
	void	(*not_found)(void *);
	int	(*new_pane)(void *, unsigned int pane);
	int	(*new_tab)(void *, unsigned int session, unsigned int tab,
		    unsigned int pane);
	int	(*new_session)(void *, unsigned int session);
	int	(*query)(void *, struct format_record *);
	void	(*list)(void *);
	void	(*add_record)(void *, struct format_record *);
	int	(*options)(void *);
	int	(*add_option)(void *, const char *name, const char *value,
		    int index, int inherited);
	int	(*environment)(void *);
	int	(*add_variable)(void *, const char *name, const char *value);
	int	(*captured)(void *, const char *, size_t);
	void	(*popup_closed)(void *, int);
	int	(*picker_rows)(void *, char ***, unsigned int *);
	void	(*picked)(void *, int, const char *, size_t);
	/* One of the language's own messages, which the sink takes and frees. */
	int	(*message)(void *, void *);
};

/* The core's side: called by commands; 0 when nobody asked for an answer. */
int	answer_wanted(struct command_item *);
void	answer_print(struct command_item *, const char *, size_t);
void	answer_error(struct command_item *, const char *);
void	answer_not_found(struct command_item *);
int	answer_new_pane(struct command_item *, unsigned int);
int	answer_new_tab(struct command_item *, unsigned int, unsigned int,
	    unsigned int);
int	answer_new_session(struct command_item *, unsigned int);
int	answer_query(struct command_item *, struct format_record *);
void	answer_list(struct command_item *);
void	answer_add_record(struct command_item *, struct format_record *);
int	answer_message(struct command_item *, void *);

#endif /* ORDOS_ANSWER_H */
